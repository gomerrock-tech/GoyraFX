// SPDX-License-Identifier: GPL-3.0-only
// Pass sizes and conditions follow mpv's user shaders, as CapturaFX runs them.
#include "veyra/gfx/NetScaler.h"
#include "FilterGpu.h"
#include "veyra/RuntimePaths.h"
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <sstream>
#include <thread>

namespace veyra::gfx {
using namespace filters;
namespace {
constexpr uint32_t kMaxBinds = 8, kConstantSlot = 256;
constexpr double kFullScaleFour = 2.6;   // from here on CapturaFX uses its x4 network
struct Pass { std::vector<std::string> binds; std::string save, width, height, when; };
struct Network { std::string name; uint32_t first = 0; std::vector<Pass> passes; };
struct Library {
    std::vector<std::vector<uint8_t>> code;   // 0: vertex shader
    std::vector<Network> networks;
    const Network* find(std::string_view name) const {
        for (const auto& n : networks) if (n.name == name) return &n;
        return nullptr;
    }
};
bool loadLibrary(Library& out) {
    std::vector<uint8_t> file;
    if (!readFile(runtime::applicationRoot() / L"filters" / L"capturafx.bin", file) || file.size() < 12 || std::memcmp(file.data(), "GOYNET01", 8) != 0) {
        log::error("net-scaler", "filters\\capturafx.bin is missing or has another format");
        return false;
    }
    uint32_t size = 0;
    std::memcpy(&size, file.data() + 8, 4);
    if (size > file.size() - 12) return false;
    const std::vector<uint8_t> index(file.begin() + 12, file.begin() + 12 + size);
    Reader r(index);
    std::vector<uint32_t> sizes(r.count(r.get<uint32_t>()));
    for (auto& s : sizes) s = r.get<uint32_t>();
    size_t at = 12 + size_t(size);
    for (const auto s : sizes) {
        if (s > file.size() - at) return false;
        out.code.emplace_back(file.begin() + ptrdiff_t(at), file.begin() + ptrdiff_t(at + s));
        at += s;
    }
    out.networks.resize(r.count(r.get<uint32_t>()));
    for (auto& n : out.networks) {
        n.name = r.text(); n.first = r.get<uint32_t>(); n.passes.resize(r.count(r.get<uint32_t>()));
        for (auto& p : n.passes) {
            p.binds.resize(r.count(r.get<uint8_t>()));
            for (auto& b : p.binds) b = r.text();
            p.save = r.text(); p.width = r.text(); p.height = r.text(); p.when = r.text();
            if (!r.ok() || p.binds.size() > kMaxBinds) return false;
        }
        if (!r.ok() || n.first + n.passes.size() > out.code.size()) return false;
    }
    return r.ok() && !out.code.empty();
}
struct Size { uint32_t width = 1, height = 1; };
// Reverse Polish expressions of mpv: "HOOKED.w 2 *", "OUTPUT.w MAIN.w / 1.2 >".
double evaluate(const std::string& expression, const std::map<std::string, Size>& sizes) {
    std::vector<double> stack;
    std::istringstream in(expression);
    for (std::string token; in >> token;) {
        if (token.size() == 1 && std::string_view("+-*/><=").find(token[0]) != std::string_view::npos) {
            if (stack.size() < 2) return 0;
            const double b = stack.back(); stack.pop_back();
            double& a = stack.back();
            switch (token[0]) {
            case '+': a += b; break;
            case '-': a -= b; break;
            case '*': a *= b; break;
            case '/': a = b != 0 ? a / b : 0; break;
            case '>': a = a > b; break;
            case '<': a = a < b; break;
            default: a = a == b; break;
            }
        } else if (token == "!") {
            if (stack.empty()) return 0;
            stack.back() = stack.back() == 0;
        } else if (const size_t dot = token.rfind('.'); dot != std::string::npos && !std::isdigit(static_cast<unsigned char>(token[0]))) {
            const auto it = sizes.find(token.substr(0, dot));
            stack.push_back(it == sizes.end() ? 0 : token[dot + 1] == 'w' ? it->second.width : it->second.height);
        } else stack.push_back(std::atof(token.c_str()));
    }
    return stack.empty() ? 0 : stack.back();
}
// One draw of the plan. Picture 0 is the network's input.
struct Step {
    uint32_t shader = 0;
    std::vector<uint32_t> inputs;
    uint32_t output = 0;
};
}

struct NetScaler::Prepared {
    Library library;
    std::vector<const Network*> networks;                 // cfxsr: x2, x4
    std::vector<ComPtr<ID3D12PipelineState>> pipelines;   // by shader
    ComPtr<ID3D12RootSignature> root, convertRoot;
    ComPtr<ID3D12PipelineState> convert;
    bool create(ID3D12Device* device, const std::string& id, const std::atomic<bool>& cancel);
};
bool NetScaler::Prepared::create(ID3D12Device* device, const std::string& id, const std::atomic<bool>& cancel) {
    if (!loadLibrary(library)) return false;
    for (const auto* name : id == "cfxsr" ? std::vector<const char*>{"cfxsr_x2", "cfxsr_x4"} : std::vector<const char*>{id.c_str()}) {
        networks.push_back(library.find(name));
        if (!networks.back()) return false;
    }
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxBinds, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
    std::array<D3D12_STATIC_SAMPLER_DESC, kMaxBinds> samplers;
    for (UINT i = 0; i < kMaxBinds; ++i) samplers[i] = linearClamp(i);
    if (!rootSignature(device, {2, params, kMaxBinds, samplers.data(), D3D12_ROOT_SIGNATURE_FLAG_NONE}, root)) return false;
    pipelines.resize(library.code.size());
    for (const auto* n : networks) for (uint32_t i = 0; i < n->passes.size(); ++i) {
        if (cancel) return false;
        auto& pipeline = pipelines[n->first + i];
        pipeline = trianglePipeline(device, root.Get(), library.code[0], library.code[n->first + i], kFormat);
        if (!pipeline) { log::error("net-scaler", std::format("{} pass {} failed", n->name, i)); return false; }
    }
    const D3D12_DESCRIPTOR_RANGE pair{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    params[0] = {}; params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = 10;
    params[1].DescriptorTable = {1, &pair};
    std::vector<uint8_t> vertex, pixel;
    if (!readFile(runtime::shaderDirectory() / L"FilterInput_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"FilterInput_ps.dxil", pixel) ||
        !rootSignature(device, {2, params, 1, samplers.data(), D3D12_ROOT_SIGNATURE_FLAG_NONE}, convertRoot)) return false;
    convert = trianglePipeline(device, convertRoot.Get(), vertex, pixel, kFormat);
    return convert != nullptr;
}

struct NetScaler::Impl {
    ComPtr<ID3D12Device> device;
    std::string id;
    std::atomic<FilterState> state{FilterState::Off};
    std::thread worker;
    std::atomic<bool> cancel{false}, finished{false};
    std::unique_ptr<Prepared> pending, active;
    bool clearRequested = false;

    NetExtent extent;
    bool sized = false;
    uint32_t slots = 0;
    std::vector<Step> steps;
    std::vector<uint32_t> physical;                 // picture -> texture (the input has none unless it is converted)
    std::vector<ComPtr<ID3D12Resource>> textures;
    Size output;
    uint32_t inputTexture = UINT32_MAX, finalTexture = UINT32_MAX;   // scRGB only
    ComPtr<ID3D12DescriptorHeap> srvs, rtvs;
    ComPtr<ID3D12Resource> constants;
    ViewStage views;
    UINT srvStep = 0, rtvStep = 0;

    void stopWorker() { cancel = true; if (worker.joinable()) worker.join(); cancel = false; finished = false; pending.reset(); }
    void clearSized() {
        steps.clear(); physical.clear(); textures.clear(); srvs.Reset(); rtvs.Reset(); constants.Reset(); views.reset();
        inputTexture = finalTexture = UINT32_MAX; sized = false;
    }
    uint32_t perSlot() const { return uint32_t(steps.size()) * kMaxBinds + 4; }
    bool plan(const NetExtent& e, uint32_t commandSlots);
    bool allocate(const std::vector<Size>& sizes);
    void drawConvert(ID3D12GraphicsCommandList* list, UINT at, ID3D12Resource* from, DXGI_FORMAT format, Size size, uint32_t to, int mode);
};

bool NetScaler::Impl::plan(const NetExtent& e, uint32_t commandSlots) {
    clearSized();
    extent = e; slots = std::max(commandSlots, 1u);
    const double ratio = std::min(double(e.viewWidth) / e.sourceWidth, double(e.viewHeight) / e.sourceHeight);
    sized = true;
    if (ratio <= 1.05) return true;
    const Network& network = *active->networks[active->networks.size() > 1 && ratio >= kFullScaleFour ? 1 : 0];
    std::vector<Size> sizes{{e.sourceWidth, e.sourceHeight}};
    std::map<std::string, uint32_t> named{{"MAIN", 0}};
    for (uint32_t i = 0; i < network.passes.size(); ++i) {
        const auto& pass = network.passes[i];
        std::map<std::string, Size> known;
        for (const auto& [name, picture] : named) known[name] = sizes[picture];
        known["HOOKED"] = known["MAIN"];
        known["NATIVE"] = sizes[0]; known["OUTPUT"] = {e.viewWidth, e.viewHeight};
        if (!pass.when.empty() && evaluate(pass.when, known) == 0) continue;
        const auto length = [&](const std::string& expression, uint32_t same) {
            return expression.empty() ? same : uint32_t(std::clamp(std::lround(evaluate(expression, known)), 1L, long(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)));
        };
        Step step{network.first + i, {}, uint32_t(sizes.size())};
        for (const auto& bind : pass.binds) {
            const auto it = named.find(bind == "HOOKED" ? "MAIN" : bind);
            step.inputs.push_back(it == named.end() ? UINT32_MAX : it->second);
        }
        const auto main = known["MAIN"];
        sizes.push_back({length(pass.width, main.width), length(pass.height, main.height)});
        named[pass.save.empty() || pass.save == "HOOKED" ? "MAIN" : pass.save] = step.output;
        steps.push_back(std::move(step));
    }
    if (steps.empty()) return true;
    output = sizes[named["MAIN"]];
    if (steps.back().output != named["MAIN"]) return false;
    log::info("net-scaler", std::format("{}: {}x{} -> {}x{} for {}x{}, {} passes", network.name, e.sourceWidth, e.sourceHeight,
        output.width, output.height, e.viewWidth, e.viewHeight, steps.size()));
    return allocate(sizes);
}
bool NetScaler::Impl::allocate(const std::vector<Size>& sizes) {
    // Textures are shared between pictures whose uses do not overlap.
    std::vector<uint32_t> lastUse(sizes.size(), 0);
    for (uint32_t i = 0; i < steps.size(); ++i) for (const auto in : steps[i].inputs) if (in != UINT32_MAX) lastUse[in] = i;
    lastUse[steps.back().output] = UINT32_MAX;
    struct Slot { Size size; uint32_t busyUntil; };
    std::vector<Slot> pool;
    physical.assign(sizes.size(), UINT32_MAX);
    const auto take = [&](Size size, uint32_t from, uint32_t until) {
        for (uint32_t k = 0; k < pool.size(); ++k)
            if (pool[k].size.width == size.width && pool[k].size.height == size.height && pool[k].busyUntil < from) { pool[k].busyUntil = until; return k; }
        pool.push_back({size, until});
        return uint32_t(pool.size() - 1);
    };
    for (uint32_t i = 0; i < steps.size(); ++i) physical[steps[i].output] = take(sizes[steps[i].output], i, std::max(lastUse[steps[i].output], i));
    if (extent.hdrMode == 1) {
        inputTexture = uint32_t(pool.size()); pool.push_back({sizes[0], 0});
        finalTexture = uint32_t(pool.size()); pool.push_back({output, 0});
    }
    srvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    rtvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, slots * perSlot(), D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvs))) || !views.initialize(device.Get(), 64)) return false;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, UINT(pool.size()), D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs)))) return false;
    for (uint32_t k = 0; k < pool.size(); ++k) {
        textures.push_back(texture(device.Get(), pool[k].size.width, pool[k].size.height, kFormat, true, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
        if (!textures.back()) return false;
        device->CreateRenderTargetView(textures.back().Get(), nullptr, {rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(k) * rtvStep});
    }
    constants = uploadBuffer(device.Get(), uint64_t(steps.size()) * kConstantSlot);
    uint8_t* memory = nullptr;
    if (!constants || FAILED(constants->Map(0, nullptr, reinterpret_cast<void**>(&memory)))) return false;
    const auto cpu = srvs->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < steps.size(); ++i) {
        float values[4 * (kMaxBinds + 1)]{};
        const auto size = [&](uint32_t at, Size s) { values[at * 4] = float(s.width); values[at * 4 + 1] = float(s.height); };
        size(0, sizes[steps[i].output]);
        for (uint32_t k = 0; k < kMaxBinds; ++k) {
            const uint32_t picture = k < steps[i].inputs.size() ? steps[i].inputs[k] : UINT32_MAX;
            if (picture != UINT32_MAX) size(k + 1, sizes[picture]);
            const uint32_t from = picture == UINT32_MAX ? UINT32_MAX : picture ? physical[picture] : inputTexture;
            for (uint32_t s = 0; s < slots; ++s)
                views.srv(from == UINT32_MAX ? nullptr : textures[from].Get(), kFormat, {cpu.ptr + SIZE_T(s * perSlot() + i * kMaxBinds + k) * srvStep});
        }
        std::memcpy(memory + size_t(i) * kConstantSlot, values, sizeof(values));
    }
    constants->Unmap(0, nullptr);
    return true;
}

NetScaler::NetScaler() : p_(std::make_unique<Impl>()) {}
NetScaler::~NetScaler() { p_->stopWorker(); }
bool NetScaler::known(const std::string& id) { return id == "cfxsr" || id == "anime4k_rapida" || id == "anime4k_normal" || id == "anime4k_alta"; }

void NetScaler::select(ID3D12Device* device, const std::string& id) {
    auto& p = *p_;
    if (p.id == id && (p.device.Get() == device || id.empty())) return;
    p.stopWorker();
    if (p.device.Get() != device) { p.clearSized(); p.active.reset(); }
    p.device = device; p.id = id;
    p.clearRequested = p.active != nullptr && !known(id);
    if (!known(id)) { p.state = id.empty() ? FilterState::Off : FilterState::Failed; return; }
    p.state = FilterState::Loading;
    p.worker = std::thread([&p, id, held = ComPtr<ID3D12Device>(device)] {
        auto prepared = std::make_unique<Prepared>();
        const bool ok = prepared->create(held.Get(), id, p.cancel);
        if (p.cancel) return;
        if (ok) { p.pending = std::move(prepared); log::info("net-scaler", id + " loaded"); }
        else p.state = FilterState::Failed;
        p.finished = true;
    });
}
void NetScaler::describe(ID3D12Resource* result, D3D12_CPU_DESCRIPTOR_HANDLE to) { p_->views.srv(result, kFormat, to); }
NetExtent NetScaler::canonical(NetExtent e) {
    if (!e.sourceWidth || !e.sourceHeight) return e;
    const double ratio = std::min(double(e.viewWidth) / e.sourceWidth, double(e.viewHeight) / e.sourceHeight);
    const uint32_t scale = ratio <= 1.05 ? 1 : ratio < kFullScaleFour ? 2 : 4;
    e.viewWidth = e.sourceWidth * scale; e.viewHeight = e.sourceHeight * scale;
    return e;
}
bool NetScaler::needsCommit(const NetExtent& e) const {
    const auto& p = *p_;
    if (p.finished || p.clearRequested) return true;
    return p.active && e.sourceWidth && e.sourceHeight && e.viewWidth && e.viewHeight && (!p.sized || p.extent != e);
}
void NetScaler::commit(const NetExtent& e, uint32_t commandSlots) {
    auto& p = *p_;
    if (p.clearRequested) { p.clearSized(); p.active.reset(); p.clearRequested = false; }
    if (p.finished) {
        if (p.worker.joinable()) p.worker.join();
        p.finished = false;
        p.clearSized();
        p.active = std::move(p.pending);
    }
    if (!p.active || !e.sourceWidth || !e.sourceHeight || !e.viewWidth || !e.viewHeight || (p.sized && p.extent == e)) return;
    if (!p.plan(e, commandSlots)) {
        log::error("net-scaler", std::format("{}: no memory for {}x{}", p.id, e.sourceWidth, e.sourceHeight));
        p.clearSized(); p.active.reset(); p.state = FilterState::Failed;
        return;
    }
    p.state = FilterState::Active;
}
bool NetScaler::ready() const { return p_->active && p_->sized && !p_->steps.empty() && !p_->clearRequested; }
bool NetScaler::idle() const { return p_->active && p_->sized && p_->steps.empty(); }
FilterState NetScaler::state() const { return p_->state; }
uint32_t NetScaler::outputWidth() const { return p_->output.width; }
uint32_t NetScaler::outputHeight() const { return p_->output.height; }

void NetScaler::Impl::drawConvert(ID3D12GraphicsCommandList* list, UINT at, ID3D12Resource* from, DXGI_FORMAT format, Size size, uint32_t to, int mode) {
    const auto cpu = srvs->GetCPUDescriptorHandleForHeapStart();
    views.srv(from, format, {cpu.ptr + SIZE_T(at) * srvStep});
    views.srv(nullptr, format, {cpu.ptr + SIZE_T(at + 1) * srvStep});
    auto b = transition(textures[to].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ResourceBarrier(1, &b);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv{rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(to) * rtvStep};
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    setArea(list, 0, 0, float(size.width), float(size.height), size.width, size.height);
    struct { float sizes[4]; int mode; float rest[5]; } values{{float(size.width), float(size.height), float(size.width), float(size.height)}, mode, {}};
    list->SetGraphicsRootSignature(active->convertRoot.Get()); list->SetPipelineState(active->convert.Get());
    list->SetGraphicsRoot32BitConstants(0, 10, &values, 0);
    list->SetGraphicsRootDescriptorTable(1, {srvs->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(at) * srvStep});
    list->DrawInstanced(3, 1, 0, 0);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
}

ID3D12Resource* NetScaler::render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, DXGI_FORMAT sourceFormat) {
    auto& p = *p_;
    if (!ready() || commandSlot >= p.slots) return nullptr;
    ID3D12DescriptorHeap* heaps[] = {p.srvs.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT base = commandSlot * p.perSlot(), extra = base + uint32_t(p.steps.size()) * kMaxBinds;
    const auto cpu = p.srvs->GetCPUDescriptorHandleForHeapStart();
    const auto gpu = p.srvs->GetGPUDescriptorHandleForHeapStart();
    const bool linear = p.inputTexture != UINT32_MAX;
    if (linear) p.drawConvert(list, extra, source, sourceFormat, {p.extent.sourceWidth, p.extent.sourceHeight}, p.inputTexture, 3);
    list->SetGraphicsRootSignature(p.active->root.Get());
    ID3D12Resource* result = nullptr;
    for (uint32_t i = 0; i < p.steps.size(); ++i) {
        const auto& step = p.steps[i];
        if (!linear) for (uint32_t k = 0; k < step.inputs.size(); ++k)
            if (step.inputs[k] == 0) p.views.srv(source, sourceFormat, {cpu.ptr + SIZE_T(base + i * kMaxBinds + k) * p.srvStep});
        const uint32_t to = p.physical[step.output];
        result = p.textures[to].Get();
        auto b = transition(result, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->ResourceBarrier(1, &b);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv{p.rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(to) * p.rtvStep};
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const auto desc = result->GetDesc();
        setArea(list, 0, 0, float(desc.Width), float(desc.Height), uint32_t(desc.Width), desc.Height);
        list->SetPipelineState(p.active->pipelines[step.shader].Get());
        list->SetGraphicsRootConstantBufferView(0, p.constants->GetGPUVirtualAddress() + uint64_t(i) * kConstantSlot);
        list->SetGraphicsRootDescriptorTable(1, {gpu.ptr + uint64_t(base + i * kMaxBinds) * p.srvStep});
        list->DrawInstanced(3, 1, 0, 0);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
    }
    if (linear) {
        p.drawConvert(list, extra + 2, result, kFormat, p.output, p.finalTexture, 4);
        result = p.textures[p.finalTexture].Get();
    }
    return result;
}
void NetScaler::shutdown() {
    auto& p = *p_;
    p.stopWorker(); p.clearSized(); p.active.reset(); p.clearRequested = false;
    p.id.clear(); p.device.Reset(); p.state = FilterState::Off;
}
}
