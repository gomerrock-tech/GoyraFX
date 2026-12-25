// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/gfx/CfxfgBackend.h"
#include "OrtDml.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <vector>

namespace veyra::gfx {
using Microsoft::WRL::ComPtr;
namespace {
struct Size { uint32_t width, height; };
// CapturaFX's "normal" quality: blocks of 128 pixels, up to 1152 wide.
Size tensorSize(uint32_t width, uint32_t height) {
    const uint32_t w = std::min(1152u, (width + 127u) / 128u * 128u);
    return {w, std::max(1u, uint32_t(std::lround(double(w) * height / width / 128.0))) * 128u};
}
}
std::filesystem::path CfxfgBackend::modelFile() { return runtime::applicationRoot() / L"runtime" / L"cfxfg" / L"cfxfg.onnx"; }
bool CfxfgBackend::runtimeInstalled() {
    std::error_code ec;
    return ortDmlInstalled() && std::filesystem::is_regular_file(modelFile(), ec);
}
uint64_t CfxfgBackend::estimatedVramBytes(uint32_t width, uint32_t height) {
    const auto t = tensorSize(width, height);
    // Two frames; tensors and textures of the network; its own working memory (about 1 KB per tensor pixel).
    return uint64_t(width) * height * 8 + uint64_t(t.width) * t.height * (6 + 8 + 22 + 24 + 1024);
}

#ifdef VEYRA_HAS_RIFE_DML
struct CfxfgBackend::Impl {
    static constexpr UINT kOutputs = 8;
    OrtDmlRuntime rt;
    ID3D12Device* device = nullptr;
    ComPtr<IDMLDevice> dmlDevice;
    OrtSessionOptions* options = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* memory = nullptr;
    Size frame{}, tensor{};
    unsigned multiplier = 2;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    struct Tensor { ComPtr<ID3D12Resource> buffer; void* allocation = nullptr; OrtValue* value = nullptr; UINT words = 0; };
    std::array<Tensor, 2> images, counts;   // the counter's input and output swap after each generated pair
    std::vector<Tensor> times;              // k/multiplier, then 1/2
    Tensor flow, aux, res;
    std::vector<OrtIoBinding*> bindings;    // [current][counter][time]
    std::array<ComPtr<ID3D12Resource>, 2> frames;
    std::array<D3D12_RESOURCE_STATES, 2> frameStates{};
    ComPtr<ID3D12Resource> flowTexture, auxTexture, resTexture, work, cut;
    D3D12_RESOURCE_STATES textureState = D3D12_RESOURCE_STATE_COMMON, cutState = D3D12_RESOURCE_STATE_COMMON;
    pipeline::ComputePass pack, unpack, warp, shot;
    std::vector<ID3D12Resource*> outputs;
    unsigned current = 1, counter = 0;
    bool haveFrame = false, havePrevious = false, generated = false, clearCounter = true, timesFilled = false, ok = false;

    unsigned steps() const { return multiplier > 2 ? multiplier : 1u; }
    float time(unsigned step) const { return step + 1 < multiplier ? float(step + 1) / float(multiplier) : 0.5f; }
    int step(unsigned sub, unsigned of) const {
        if (sub < 1 || sub >= of) return -1;
        if (of == multiplier) return int(sub - 1);
        return of == 2 ? int(multiplier - 1) : -1;
    }
    bool check(OrtStatus* s, const char* what) {
        if (!s) return true;
        log::error("cfxfg", std::format("{} failed: {}", what, rt.api->GetErrorMessage(s)));
        rt.api->ReleaseStatus(s);
        return false;
    }
    ComPtr<ID3D12Resource> buffer(uint64_t bytes, D3D12_RESOURCE_STATES state) const {
        const D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        const D3D12_RESOURCE_DESC rd{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                     D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
        ComPtr<ID3D12Resource> out;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&out))))
            log::error("cfxfg", std::format("buffer of {} bytes failed", bytes));
        return out;
    }
    bool make(Tensor& t, std::vector<int64_t> shape, ONNXTensorElementDataType type, unsigned elementBytes) {
        uint64_t bytes = elementBytes;
        for (const auto d : shape) bytes *= uint64_t(d);
        t.words = UINT((bytes + 3) / 4);
        t.buffer = buffer(uint64_t(t.words) * 4, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        return t.buffer && check(rt.dml->CreateGPUAllocationFromD3DResource(t.buffer.Get(), &t.allocation), "CreateGPUAllocationFromD3DResource") &&
            check(rt.api->CreateTensorWithDataAsOrtValue(memory, t.allocation, size_t(bytes), shape.data(), shape.size(), type, &t.value), "CreateTensor");
    }
    void release(Tensor& t) {
        if (t.value) rt.api->ReleaseValue(t.value);
        if (t.allocation) (void)rt.dml->FreeGPUAllocation(t.allocation);
        t = {};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(const pipeline::ComputePass& pass, UINT slot) const { return {pass.heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(slot) * pass.increment}; }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(const pipeline::ComputePass& pass, UINT slot) const { return {pass.heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(slot) * pass.increment}; }
    void rawUav(ID3D12Resource* resource, UINT words, D3D12_CPU_DESCRIPTOR_HANDLE to) const {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = words; u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device->CreateUnorderedAccessView(resource, nullptr, &u, to);
    }
    static void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES to) {
        if (state == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, state, to};
        list->ResourceBarrier(1, &b);
        state = to;
    }
    static void uavBarrier(ID3D12GraphicsCommandList* list) {   // every UAV
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        list->ResourceBarrier(1, &b);
    }
    static void run(ID3D12GraphicsCommandList* list, const pipeline::ComputePass& pass, const std::array<uint32_t, 8>& constants,
                    D3D12_GPU_DESCRIPTOR_HANDLE srv, D3D12_GPU_DESCRIPTOR_HANDLE uav, uint32_t width, uint32_t height) {
        pass.bind(list, reinterpret_cast<const float*>(constants.data()), srv.ptr, uav.ptr);
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    }
    bool openSession(ID3D12CommandQueue* queue);
    bool createPasses();
};

bool CfxfgBackend::Impl::openSession(ID3D12CommandQueue* queue) {
    const auto* api = rt.api;
    if (FAILED(rt.createDevice(device, DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&dmlDevice)))) { log::error("cfxfg", "DMLCreateDevice failed"); return false; }
    if (!check(api->CreateSessionOptions(&options), "CreateSessionOptions") ||
        !check(api->DisableMemPattern(options), "DisableMemPattern") ||
        !check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL), "SetSessionExecutionMode") ||
        !check(api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL), "SetSessionGraphOptimizationLevel") ||
        !check(api->AddFreeDimensionOverrideByName(options, "h", int64_t(tensor.height)), "height override") ||
        !check(api->AddFreeDimensionOverrideByName(options, "w", int64_t(tensor.width)), "width override") ||
        !check(rt.dml->SessionOptionsAppendExecutionProvider_DML1(options, dmlDevice.Get(), queue), "AppendExecutionProvider_DML1") ||
        !check(api->CreateSession(rt.env, modelFile().c_str(), options, &session), "CreateSession") ||
        !check(api->CreateMemoryInfo("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault, &memory), "CreateMemoryInfo")) return false;
    const int64_t w = tensor.width, h = tensor.height;
    times.resize(steps());
    for (auto& t : images) if (!make(t, {1, h, w, 3}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, 1)) return false;
    for (auto& t : counts) if (!make(t, {1, 1, h, w}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4)) return false;
    for (auto& t : times) if (!make(t, {1}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4)) return false;
    if (!make(flow, {1, h, w, 4}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, 2) || !make(aux, {1, h, w, 4}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, 2) ||
        !make(res, {1, h, w, 3}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, 2)) return false;
    for (unsigned c = 0; c < 2; ++c) for (unsigned n = 0; n < 2; ++n) for (unsigned s = 0; s < steps(); ++s) {
        OrtIoBinding* b = nullptr;
        if (!check(api->CreateIoBinding(session, &b), "CreateIoBinding")) return false;
        bindings.push_back(b);
        if (!check(api->BindInput(b, "a", images[1 - c].value), "BindInput a") || !check(api->BindInput(b, "b", images[c].value), "BindInput b") ||
            !check(api->BindInput(b, "t", times[s].value), "BindInput t") || !check(api->BindInput(b, "count", counts[n].value), "BindInput count") ||
            !check(api->BindOutput(b, "flow", flow.value), "BindOutput flow") || !check(api->BindOutput(b, "aux", aux.value), "BindOutput aux") ||
            !check(api->BindOutput(b, "res", res.value), "BindOutput res") || !check(api->BindOutput(b, "count_out", counts[1 - n].value), "BindOutput count_out")) return false;
    }
    return true;
}

// Heaps. Pack: [0-1] frames, [2-3] images, [4-5] counters, [6..] times.
// Unpack: [0] unused SRV, [1-6] tensors and textures. Shot: [0-1] frames, then
// per frame: unused, work, cut. Warp: per frame 6 SRVs, then the outputs.
bool CfxfgBackend::Impl::createPasses() {
    constexpr auto half = DXGI_FORMAT_R16G16B16A16_FLOAT;
    constexpr UINT workWords = 2 * 128 * 72 + 32;   // RifeShotChange.hlsl
    for (auto& f : frames) if (!(f = pipeline::makeTexture(device, frame.width, frame.height, format, false))) return false;
    // ComPtr's & releases, so the three are named.
    flowTexture = pipeline::makeTexture(device, tensor.width, tensor.height, half, true);
    auxTexture = pipeline::makeTexture(device, tensor.width, tensor.height, half, true);
    resTexture = pipeline::makeTexture(device, tensor.width, tensor.height, half, true);
    if (!flowTexture || !auxTexture || !resTexture) return false;
    work = buffer(workWords * 4, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cut = buffer(256, D3D12_RESOURCE_STATE_COMMON);
    std::vector<uint8_t> cs;
    pipeline::DescriptorStager stager;
    if (!work || !cut || !stager.initialize(device, 32) ||
        !pack.loadShader("CfxfgPack.dxil", cs) || !pack.create(device, cs, 6 + steps(), 1, 1, 8, 0, true) ||
        !unpack.loadShader("CfxfgUnpack.dxil", cs) || !unpack.create(device, cs, 7, 1, 6) ||
        !shot.loadShader("RifeShotChange.dxil", cs) || !shot.create(device, cs, 8, 1, 3) ||
        !warp.loadShader("CfxfgWarp.dxil", cs) || !warp.create(device, cs, 12 + kOutputs, 6, 1, 8, 0, true)) return false;
    const auto srv = [&](ID3D12Resource* r, DXGI_FORMAT f, const pipeline::ComputePass& pass, UINT slot) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = f; d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Texture2D.MipLevels = 1;
        stager.stageSrv(r, &d, pass.heap.Get(), slot);
    };
    for (unsigned i = 0; i < 2; ++i) {
        srv(frames[i].Get(), format, pack, i);
        rawUav(images[i].buffer.Get(), images[i].words, cpu(pack, 2 + i));
        rawUav(counts[i].buffer.Get(), counts[i].words, cpu(pack, 4 + i));
        srv(frames[i].Get(), format, shot, i);
        rawUav(images[i].buffer.Get(), images[i].words, cpu(shot, 2 + i * 3));
        rawUav(work.Get(), workWords, cpu(shot, 3 + i * 3));
        rawUav(cut.Get(), 64, cpu(shot, 4 + i * 3));
        srv(frames[1 - i].Get(), format, warp, i * 6);
        srv(frames[i].Get(), format, warp, i * 6 + 1);
        srv(flowTexture.Get(), half, warp, i * 6 + 2);
        srv(auxTexture.Get(), half, warp, i * 6 + 3);
        srv(resTexture.Get(), half, warp, i * 6 + 4);
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R32_TYPELESS; d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Buffer.NumElements = 64; d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        stager.stageSrv(cut.Get(), &d, warp.heap.Get(), i * 6 + 5);
    }
    for (unsigned s = 0; s < steps(); ++s) rawUav(times[s].buffer.Get(), 1, cpu(pack, 6 + s));
    srv(nullptr, half, unpack, 0);
    rawUav(flow.buffer.Get(), flow.words, cpu(unpack, 1)); rawUav(aux.buffer.Get(), aux.words, cpu(unpack, 2)); rawUav(res.buffer.Get(), res.words, cpu(unpack, 3));
    pipeline::makeUav(device, flowTexture.Get(), half, cpu(unpack, 4)); pipeline::makeUav(device, auxTexture.Get(), half, cpu(unpack, 5)); pipeline::makeUav(device, resTexture.Get(), half, cpu(unpack, 6));
    return true;
}

CfxfgBackend::CfxfgBackend() : p_(std::make_unique<Impl>()) {}
CfxfgBackend::~CfxfgBackend() { shutdown(); }

bool CfxfgBackend::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height, DXGI_FORMAT format, unsigned multiplier) {
    shutdown();
    auto& p = *p_;
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM || !width || !height) { log::error("cfxfg", std::format("SDR colour only (format {})", int(format))); return false; }
    if (multiplier < 2 || multiplier > kMaxMultiplier) { log::error("cfxfg", std::format("multiplier {} not supported", multiplier)); return false; }
    p.rt = ortDmlRuntime();
    if (!p.rt.api) { log::error("cfxfg", "runtime unavailable: " + p.rt.error); return false; }
    p.device = device; p.frame = {width, height}; p.tensor = tensorSize(width, height); p.multiplier = multiplier; p.format = format;
    p.ok = p.openSession(queue) && p.createPasses();
    if (p.ok) log::info("cfxfg", std::format("ready {}x{} tensor {}x{} {}X", width, height, p.tensor.width, p.tensor.height, multiplier));
    return p.ok;
}

bool CfxfgBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* color) {
    auto& p = *p_;
    if (!p.ok) return false;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (p.generated) { p.counter = 1 - p.counter; p.generated = false; }   // that pair wrote the other counter
    const unsigned next = 1 - p.current;
    Impl::transition(list, p.frames[next].Get(), p.frameStates[next], D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(p.frames[next].Get(), color);
    Impl::transition(list, p.frames[next].Get(), p.frameStates[next], read);
    std::array<uint32_t, 8> c{p.frame.width, p.frame.height, p.tensor.width, p.tensor.height, 0, 0, 0, 0};
    p.run(list, p.pack, c, p.gpu(p.pack, next), p.gpu(p.pack, 2 + next), p.tensor.width / 4, p.tensor.height);
    if (!p.timesFilled) {
        c[4] = 1;
        for (unsigned s = 0; s < p.steps(); ++s) { c[5] = std::bit_cast<uint32_t>(p.time(s)); p.run(list, p.pack, c, p.gpu(p.pack, next), p.gpu(p.pack, 6 + s), 1, 1); }
        p.timesFilled = true;
    }
    if (p.clearCounter) {
        c[4] = 2;
        p.run(list, p.pack, c, p.gpu(p.pack, next), p.gpu(p.pack, 4 + p.counter), p.tensor.width, p.tensor.height);
        p.clearCounter = false;
    }
    // Cut between both frames: the same test and threshold as RIFE.
    Impl::transition(list, p.cut.Get(), p.cutState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (uint32_t mode = 0; mode < 3; ++mode) {
        if (mode == 1 && !p.haveFrame) continue;
        const std::array<uint32_t, 8> s{p.frame.width, p.frame.height, p.tensor.width, p.tensor.height, mode, next, p.haveFrame ? 1u : 0u, std::bit_cast<uint32_t>(0.07f)};
        p.shot.bind(list, reinterpret_cast<const float*>(s.data()), p.gpu(p.shot, next).ptr, p.gpu(p.shot, 2 + next * 3).ptr);
        list->Dispatch(mode == 0 ? 128 : mode == 1 ? 32 : 1, mode == 0 ? 72 : 1, 1);
        Impl::uavBarrier(list);
    }
    Impl::transition(list, p.cut.Get(), p.cutState, read);
    p.current = next;
    p.havePrevious = p.haveFrame;
    p.haveFrame = true;
    return true;
}

bool CfxfgBackend::generate(unsigned sub, unsigned of) {
    auto& p = *p_;
    const int s = p.step(sub, of);
    if (!p.ok || !p.havePrevious || s < 0) return false;
    p.generated = true;
    return p.check(p.rt.api->RunWithBinding(p.session, nullptr, p.bindings[(p.current * 2 + p.counter) * p.steps() + unsigned(s)]), "RunWithBinding");
}

bool CfxfgBackend::copyOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* output, unsigned sub, unsigned of) {
    auto& p = *p_;
    const int s = p.step(sub, of);
    if (!p.ok || !list || !output || s < 0) return false;
    auto it = std::find(p.outputs.begin(), p.outputs.end(), output);
    if (it == p.outputs.end()) {   // the owner's textures are fixed: one view each, written once
        if (p.outputs.size() >= Impl::kOutputs) { log::error("cfxfg", "too many output textures"); return false; }
        pipeline::makeUav(p.device, output, p.format, p.cpu(p.warp, UINT(12 + p.outputs.size())));
        it = p.outputs.insert(p.outputs.end(), output);
    }
    const auto textures = [&](D3D12_RESOURCE_STATES to) {
        auto state = p.textureState;
        for (auto* t : {p.flowTexture.Get(), p.auxTexture.Get(), p.resTexture.Get()}) { state = p.textureState; Impl::transition(list, t, state, to); }
        p.textureState = state;
    };
    textures(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Impl::uavBarrier(list);
    p.run(list, p.unpack, {p.tensor.width, p.tensor.height, 0, 0, 0, 0, 0, 0}, p.gpu(p.unpack, 0), p.gpu(p.unpack, 1), p.tensor.width, p.tensor.height);
    textures(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    p.run(list, p.warp, {p.frame.width, p.frame.height, std::bit_cast<uint32_t>(p.time(unsigned(s))), 0, 0, 0, 0, 0},
          p.gpu(p.warp, p.current * 6), p.gpu(p.warp, UINT(12 + (it - p.outputs.begin()))), p.frame.width, p.frame.height);
    return true;
}

void CfxfgBackend::reset() { p_->haveFrame = p_->havePrevious = p_->generated = false; p_->clearCounter = true; }
bool CfxfgBackend::hasPair() const { return p_->havePrevious; }
bool CfxfgBackend::ready() const { return p_->ok; }
void CfxfgBackend::shutdown() {
    auto& p = *p_;
    if (p.rt.api) {
        for (auto* b : p.bindings) p.rt.api->ReleaseIoBinding(b);
        for (auto* t : {&p.images[0], &p.images[1], &p.counts[0], &p.counts[1], &p.flow, &p.aux, &p.res}) p.release(*t);
        for (auto& t : p.times) p.release(t);
        if (p.session) p.rt.api->ReleaseSession(p.session);
        if (p.options) p.rt.api->ReleaseSessionOptions(p.options);
        if (p.memory) p.rt.api->ReleaseMemoryInfo(p.memory);
    }
    p = Impl{};
}
#else
struct CfxfgBackend::Impl {};
CfxfgBackend::CfxfgBackend() = default;
CfxfgBackend::~CfxfgBackend() = default;
bool CfxfgBackend::initialize(ID3D12Device*, ID3D12CommandQueue*, uint32_t, uint32_t, DXGI_FORMAT, unsigned) {
    log::error("cfxfg", "this build has no ONNX Runtime DirectML headers");
    return false;
}
bool CfxfgBackend::capture(ID3D12GraphicsCommandList*, ID3D12Resource*) { return false; }
bool CfxfgBackend::generate(unsigned, unsigned) { return false; }
bool CfxfgBackend::copyOutput(ID3D12GraphicsCommandList*, ID3D12Resource*, unsigned, unsigned) { return false; }
void CfxfgBackend::reset() {}
bool CfxfgBackend::hasPair() const { return false; }
bool CfxfgBackend::ready() const { return false; }
void CfxfgBackend::shutdown() {}
#endif
}
