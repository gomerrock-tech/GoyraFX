// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/gfx/MotionBlur.h"
#include "FilterGpu.h"
#include "veyra/RuntimePaths.h"
#include <array>
#include <cmath>
#include <initializer_list>

namespace veyra::gfx {
using namespace filters;
namespace {
constexpr uint32_t kFlowWidth = 480, kSmallest = 24, kPatch = 8, kStride = 3, kIterations = 8, kSmoothing = 5, kViews = 5;
constexpr auto kRest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
enum Stage : int { Luma, Down, Pack, Patches, Densify, Refine, Blur, StageCount };
struct Constants {   // MotionBlur.hlsl
    float width, height, coarseWidth, coarseHeight;
    float inputWidth, inputHeight; int patch, stride;
    int iterations, hasInit, uv, stage;
    float alpha, sigma, epsilon; int linearLight;
    float flowWidth, flowHeight, blur, unused;
};
struct Target { ComPtr<ID3D12Resource> texture; uint32_t width = 0, height = 0; UINT rtv = 0; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; };
}
struct MotionBlur::Impl {
    ComPtr<ID3D12Device> device;
    uint32_t width = 0, height = 0, slots = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool ok = false;
    ComPtr<ID3D12RootSignature> root;
    std::array<ComPtr<ID3D12PipelineState>, StageCount> pipelines;
    struct Level { std::array<Target, 2> luma, dense; Target reference, patches; };
    std::vector<Level> levels;
    Target forward, backward, output;   // flow A->B, B->A in uv; the blurred picture
    ComPtr<ID3D12DescriptorHeap> srvs, rtvs;
    ViewStage views;
    UINT srvStep = 0, rtvStep = 0, rtvCount = 0, draws = 0, drawsPerSlot = 0;
    unsigned current = 1;
    uint64_t lastFrame = 0;
    bool haveFrame = false, haveFlow = false, blurred = false;
    float lastStrength = -1;

    bool make(Target& t, uint32_t w, uint32_t h, DXGI_FORMAT f) {
        t.texture = texture(device.Get(), w, h, f, true, kRest);
        t.width = w; t.height = h; t.format = f; t.rtv = rtvCount++;
        if (!t.texture) return false;
        device->CreateRenderTargetView(t.texture.Get(), nullptr, {rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(t.rtv) * rtvStep});
        return true;
    }
    void draw(ID3D12GraphicsCommandList* list, uint32_t slot, Constants c, Stage stage, Target& to, std::initializer_list<const Target*> inputs, ID3D12Resource* source = nullptr) {
        c.stage = stage;
        const UINT at = (slot * drawsPerSlot + draws++) * kViews;
        const auto cpu = srvs->GetCPUDescriptorHandleForHeapStart();
        UINT i = 0;
        for (const auto* in : inputs) {
            if (!in && i == 0 && source) views.srv(source, format, {cpu.ptr + SIZE_T(at) * srvStep});
            else views.srv(in ? in->texture.Get() : nullptr, in ? in->format : DXGI_FORMAT_R32_FLOAT, {cpu.ptr + SIZE_T(at + i) * srvStep});
            ++i;
        }
        for (; i < kViews; ++i) views.srv(nullptr, DXGI_FORMAT_R32_FLOAT, {cpu.ptr + SIZE_T(at + i) * srvStep});
        auto b = transition(to.texture.Get(), kRest, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->ResourceBarrier(1, &b);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv{rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(to.rtv) * rtvStep};
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        setArea(list, 0, 0, float(to.width), float(to.height), to.width, to.height);
        list->SetPipelineState(pipelines[stage].Get());
        list->SetGraphicsRoot32BitConstants(0, sizeof(Constants) / 4, &c, 0);
        list->SetGraphicsRootDescriptorTable(1, {srvs->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(at) * srvStep});
        list->DrawInstanced(3, 1, 0, 0);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
    }
    Constants constants() const {
        Constants c{};
        c.patch = kPatch; c.stride = kStride; c.iterations = kIterations;
        c.alpha = 64; c.sigma = 10; c.epsilon = 2;
        c.linearLight = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1 : 0;
        return c;
    }
    void pyramid(ID3D12GraphicsCommandList* list, uint32_t slot, ID3D12Resource* source) {
        for (size_t i = 0; i < levels.size(); ++i) {
            auto c = constants();
            auto& to = levels[i].luma[current];
            c.width = float(to.width); c.height = float(to.height);
            c.inputWidth = float(i ? levels[i - 1].luma[current].width : width); c.inputHeight = float(i ? levels[i - 1].luma[current].height : height);
            if (i) draw(list, slot, c, Down, to, {&levels[i - 1].luma[current]});
            else draw(list, slot, c, Luma, to, {nullptr}, source);
        }
    }
    void flow(ID3D12GraphicsCommandList* list, uint32_t slot, unsigned from, unsigned to, Target& out) {
        const Target* init = nullptr;
        for (size_t i = levels.size(); i-- > 0;) {
            auto& l = levels[i];
            auto c = constants();
            c.width = float(l.reference.width); c.height = float(l.reference.height);
            c.coarseWidth = init ? float(init->width) : 1.0f; c.coarseHeight = init ? float(init->height) : 1.0f;
            c.hasInit = init ? 1 : 0;
            draw(list, slot, c, Pack, l.reference, {&l.luma[from]});
            draw(list, slot, c, Patches, l.patches, {nullptr, &l.reference, &l.luma[to], init});
            draw(list, slot, c, Densify, l.dense[0], {nullptr, &l.reference, &l.luma[to], init, &l.patches});
            unsigned now = 0;
            for (uint32_t k = 0; k < kSmoothing; ++k) {
                const bool last = i == 0 && k + 1 == kSmoothing;
                c.uv = last ? 1 : 0;
                draw(list, slot, c, Refine, last ? out : l.dense[1 - now], {&l.dense[now], &l.reference, &l.luma[to]});
                if (!last) now = 1 - now;
            }
            init = &l.dense[now];
        }
    }
};

MotionBlur::MotionBlur() : p_(std::make_unique<Impl>()) {}
MotionBlur::~MotionBlur() = default;
void MotionBlur::shutdown() { *p_ = {}; }
void MotionBlur::describe(D3D12_CPU_DESCRIPTOR_HANDLE to) { p_->views.srv(p_->output.texture.Get(), p_->format, to); }
void MotionBlur::reset() { p_->haveFrame = p_->haveFlow = false; }
bool MotionBlur::ready() const { return p_->ok; }
bool MotionBlur::needsCommit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format) const {
    const auto& p = *p_;
    return p.device.Get() != device || p.width != width || p.height != height || p.format != format;
}
void MotionBlur::commit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t commandSlots) {
    *p_ = {};
    auto& p = *p_;
    p.device = device; p.width = width; p.height = height; p.format = format; p.slots = std::max(commandSlots, 1u);
    if (width < 64 || height < 64) return;
    p.srvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    p.rtvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 64, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.rtvs)))) return;
    uint32_t w = std::min(kFlowWidth, width), h = std::max(kPatch, uint32_t(std::lround(double(height) * w / width)));
    const uint32_t flowWidth = w, flowHeight = h;
    for (;;) {
        auto& l = p.levels.emplace_back();
        const auto patches = [](uint32_t n) { return (n - kPatch + kStride - 1) / kStride + 1; };
        for (auto& t : l.luma) if (!p.make(t, w, h, DXGI_FORMAT_R32_FLOAT)) return;
        for (auto& t : l.dense) if (!p.make(t, w, h, DXGI_FORMAT_R32G32_FLOAT)) return;
        if (!p.make(l.reference, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT) || !p.make(l.patches, patches(w), patches(h), DXGI_FORMAT_R32G32B32A32_FLOAT)) return;
        if (w / 2 < kSmallest || (h + 1) / 2 < kPatch) break;
        w = (w + 1) / 2; h = (h + 1) / 2;
    }
    if (!p.make(p.forward, flowWidth, flowHeight, DXGI_FORMAT_R32G32_FLOAT) || !p.make(p.backward, flowWidth, flowHeight, DXGI_FORMAT_R32G32_FLOAT) ||
        !p.make(p.output, width, height, format)) return;
    // Luma per level, then both flows and the blur.
    p.drawsPerSlot = UINT(p.levels.size()) * (1 + 2 * (3 + kSmoothing)) + 1;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, p.slots * p.drawsPerSlot * kViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.srvs))) || !p.views.initialize(device, 64)) return;
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kViews, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = sizeof(Constants) / 4;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
    const auto sampler = linearClamp();
    std::vector<uint8_t> vertex, pixel;
    if (!readFile(runtime::shaderDirectory() / L"MotionBlur_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"MotionBlur_ps.dxil", pixel) ||
        !rootSignature(device, {2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE}, p.root)) { log::error("motion-blur", "shader unavailable"); return; }
    constexpr DXGI_FORMAT formats[StageCount] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                                 DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_UNKNOWN};
    for (int s = 0; s < StageCount; ++s)
        if (!(p.pipelines[s] = trianglePipeline(device, p.root.Get(), vertex, pixel, s == Blur ? format : formats[s]))) return;
    p.ok = true;
    log::info("motion-blur", std::format("ready {}x{} flow {}x{} levels {}", width, height, flowWidth, flowHeight, p.levels.size()));
}
ID3D12Resource* MotionBlur::render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, uint64_t frameId, float strength) {
    auto& p = *p_;
    if (!p.ok || commandSlot >= p.slots || strength <= 0) return source;
    const bool fresh = !p.haveFrame || frameId != p.lastFrame;
    if (!fresh && !p.haveFlow) return source;
    if (!fresh && strength == p.lastStrength) return p.output.texture.Get();
    ID3D12DescriptorHeap* heaps[] = {p.srvs.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(p.root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    p.draws = 0;
    if (fresh) {
        p.current = 1 - p.current;
        p.pyramid(list, commandSlot, source);
        p.haveFlow = p.haveFrame && frameId > p.lastFrame;
        if (p.haveFlow) {
            p.flow(list, commandSlot, 1 - p.current, p.current, p.forward);
            p.flow(list, commandSlot, p.current, 1 - p.current, p.backward);
        }
        p.lastFrame = frameId; p.haveFrame = true;
        if (!p.haveFlow) return source;
    }
    auto c = p.constants();
    c.inputWidth = float(p.width); c.inputHeight = float(p.height);
    c.flowWidth = float(p.forward.width); c.flowHeight = float(p.forward.height);
    c.blur = std::min(strength, 1.0f);
    p.draw(list, commandSlot, c, Blur, p.output, {nullptr, &p.forward, &p.backward}, source);
    p.lastStrength = strength;
    return p.output.texture.Get();
}
}
