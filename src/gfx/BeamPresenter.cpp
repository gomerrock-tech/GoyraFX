// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/gfx/BeamPresenter.h"
#include "FilterGpu.h"
#include "veyra/RuntimePaths.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace veyra::gfx {
using namespace filters;
namespace {
constexpr UINT kSlots = 3;
using Clock = std::chrono::steady_clock;
struct Constants { float height, start, cycle, gain; int mode; float lit; };   // BeamPresent.hlsl
}
int beamVideoHz(double measured) {
    if (!(measured > 5)) return 0;
    int best = int(std::lround(measured));
    double nearest = 0.03;
    for (const int hz : {24, 25, 30, 40, 48, 50, 60, 72, 75, 90, 100, 120, 144, 165, 240})
        if (const double off = std::abs(measured - hz) / hz; off < nearest) { nearest = off; best = hz; }
    return best;
}
double beamCycle(double refreshHz, int videoHz) {
    const double refresh = std::round(refreshHz);
    if (videoHz <= 0 || refresh < videoHz * 2 - 1) return 0;
    const double cycle = refresh / videoHz;
    // An even whole number would light each pixel always with the same polarity (image retention on LCD).
    if (std::abs(cycle - std::round(cycle)) < 0.01 && int(std::round(cycle)) % 2 == 0) return std::round(cycle) + 0.001;
    return cycle;
}

struct BeamPresenter::Impl {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> chain;
    HANDLE latency = nullptr, fenceEvent = nullptr;
    UINT buffers = 0, width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::array<ComPtr<ID3D12Resource>, 4> back;
    std::array<ComPtr<ID3D12Resource>, kInputs> inputs;
    enum Kept { Previous, Older, Next, KeptCount };
    std::array<ComPtr<ID3D12Resource>, KeptCount> kept;
    std::array<ComPtr<ID3D12CommandAllocator>, kSlots> allocators;
    std::array<uint64_t, kSlots> slotFence{};
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    uint64_t fenceValue = 0;
    ComPtr<ID3D12DescriptorHeap> rtvs, srvs;
    ViewStage views;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    UINT rtvStep = 0;

    mutable std::mutex mutex;   // everything below until the thread's own state
    BeamSettings settings;
    double refreshHz = 0;
    UINT newest = kInputs - 1;
    uint64_t submitted = 0;
    std::array<Clock::time_point, 64> arrivals{};
    BeamStatus shown;
    std::atomic<bool> stop{false}, broken{false};
    std::thread worker;

    // Thread only.
    double position = 0;
    bool filled = false, nextReady = false;
    int videoHz = 0, candidate = 0;
    Clock::time_point candidateSince{};

    bool initialize();
    void run();
    bool refresh();
    void waitFence(uint64_t value) {
        if (!fence || fence->GetCompletedValue() >= value) return;
        if (SUCCEEDED(fence->SetEventOnCompletion(value, fenceEvent))) WaitForSingleObject(fenceEvent, 5000);
    }
    // Frames of the last second, when they keep coming. A pause keeps the last rate.
    void measure(Clock::time_point now) {
        size_t n = 0;
        Clock::time_point first{}, last{};
        for (; n < arrivals.size() && n < submitted; ++n) {
            const auto at = arrivals[(submitted - 1 - n) % arrivals.size()];
            if (!n) { last = at; if (now - last > std::chrono::milliseconds(250)) return; }
            else if (last - at > std::chrono::milliseconds(1000)) break;
            first = at;
        }
        if (n < 12) return;
        const int hz = beamVideoHz(double(n - 1) / std::chrono::duration<double>(last - first).count());
        if (hz == videoHz) { candidate = 0; return; }
        if (hz != candidate) { candidate = hz; candidateSince = now; }
        if (!videoHz || now - candidateSince > std::chrono::milliseconds(700)) { videoHz = hz; candidate = 0; position = 0; }
    }
};

bool BeamPresenter::Impl::initialize() {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (FAILED(chain->GetDesc1(&desc)) || desc.BufferCount > back.size()) return false;
    buffers = desc.BufferCount; width = desc.Width; height = desc.Height; format = desc.Format;
    constexpr auto rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    for (auto& t : inputs) if (!(t = texture(device.Get(), width, height, format, true, D3D12_RESOURCE_STATE_COMMON))) return false;
    for (auto& t : kept) if (!(t = texture(device.Get(), width, height, format, false, rest))) return false;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, buffers, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs)))) return false;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, KeptCount, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvs))) || !views.initialize(device.Get(), KeptCount)) return false;
    rtvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const UINT srvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT i = 0; i < buffers; ++i) {
        if (FAILED(chain->GetBuffer(i, IID_PPV_ARGS(&back[i])))) return false;
        device->CreateRenderTargetView(back[i].Get(), nullptr, {rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * rtvStep});
    }
    for (UINT i = 0; i < KeptCount; ++i) views.srv(kept[i].Get(), format, {srvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * srvStep});
    for (auto& a : allocators) if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list))) || FAILED(list->Close()) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) || !(fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return false;
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, KeptCount, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = sizeof(Constants) / 4;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
    std::vector<uint8_t> vertex, pixel;
    if (!readFile(runtime::shaderDirectory() / L"BeamPresent_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"BeamPresent_ps.dxil", pixel) ||
        !rootSignature(device.Get(), {2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE}, root)) return false;
    pipeline = trianglePipeline(device.Get(), root.Get(), vertex, pixel, format);
    return pipeline != nullptr;
}

bool BeamPresenter::Impl::refresh() {
    const UINT slot = UINT(fenceValue % kSlots);
    waitFence(slotFence[slot]);
    if (FAILED(allocators[slot]->Reset()) || FAILED(list->Reset(allocators[slot].Get(), pipeline.Get()))) return false;
    const UINT index = chain->GetCurrentBackBufferIndex();
    if (index >= buffers) return false;
    constexpr auto rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    {
        // Held until the list is on the queue, so the owner cannot get back to the input it copies.
        std::lock_guard lock(mutex);
        measure(Clock::now());
        auto now = settings;
        if (format != DXGI_FORMAT_R8G8B8A8_UNORM && now.mode == 1) now.mode = 2;
        double cycle = beamCycle(refreshHz, videoHz);
        const bool plain = cycle <= 0 || !submitted;
        shown = {true, plain ? 0 : now.mode, videoHz, refreshHz, videoHz > 0 && cycle <= 0};
        if (plain) { cycle = 1; now.mode = 0; }

        const auto copy = [&](ID3D12Resource* from, D3D12_RESOURCE_STATES state, ID3D12Resource* to) {
            D3D12_RESOURCE_BARRIER b[2] = {transition(from, state, D3D12_RESOURCE_STATE_COPY_SOURCE), transition(to, rest, D3D12_RESOURCE_STATE_COPY_DEST)};
            list->ResourceBarrier(2, b);
            list->CopyResource(to, from);
            for (auto& i : b) std::swap(i.Transition.StateBefore, i.Transition.StateAfter);
            list->ResourceBarrier(2, b);
        };
        auto* latest = inputs[newest].Get();
        if (!filled || position >= cycle - 1e-6) {
            // A cycle begins: the last picture becomes the older one and the newest comes in.
            if (filled) copy(kept[Previous].Get(), rest, kept[Older].Get()); else copy(latest, D3D12_RESOURCE_STATE_COMMON, kept[Older].Get());
            if (filled && nextReady) copy(kept[Next].Get(), rest, kept[Previous].Get()); else copy(latest, D3D12_RESOURCE_STATE_COMMON, kept[Previous].Get());
            position = filled ? std::max(0.0, std::fmod(position - cycle, cycle)) : 0.0;
            filled = true; nextReady = false;
        }
        if (!plain && position + 1.0 > cycle + 1e-6 && !nextReady) {
            // This refresh runs past the end of the cycle: the beam is back at the top with the newest picture.
            copy(latest, D3D12_RESOURCE_STATE_COMMON, kept[Next].Get());
            nextReady = true;
        }
        auto b = transition(back[index].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->ResourceBarrier(1, &b);
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv{rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(index) * rtvStep};
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        setArea(list.Get(), 0, 0, float(width), float(height), width, height);
        const Constants c{float(height), float(position), float(cycle), now.gain, now.mode, float(std::max(now.litRefreshes, 1))};
        ID3D12DescriptorHeap* heaps[] = {srvs.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(root.Get());
        list->SetGraphicsRoot32BitConstants(0, sizeof(Constants) / 4, &c, 0);
        list->SetGraphicsRootDescriptorTable(1, srvs->GetGPUDescriptorHandleForHeapStart());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        slotFence[slot] = ++fenceValue;
        if (FAILED(queue->Signal(fence.Get(), fenceValue))) return false;
        position += 1.0;
    }
    const HRESULT hr = chain->Present(1, 0);
    if (FAILED(hr)) { log::error("beam", std::format("Present hr=0x{:X}", unsigned(hr))); return false; }
    if (hr == DXGI_STATUS_OCCLUDED) Sleep(8);
    return true;
}
void BeamPresenter::Impl::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    int before = -1;
    while (!stop) {
        if (latency) WaitForSingleObject(latency, 100);
        if (stop) break;
        if (!refresh()) { broken = true; break; }
        BeamStatus s;
        { std::lock_guard lock(mutex); s = shown; }
        if (const int now = s.mode * 10000 + s.videoHz; now != before) {
            before = now;
            log::info("beam", std::format("mode={} video={}Hz refresh={:.2f}Hz tooSlow={}", s.mode, s.videoHz, s.refreshHz, s.tooSlow));
        }
    }
}

BeamPresenter::BeamPresenter() : p_(std::make_unique<Impl>()) {}
BeamPresenter::~BeamPresenter() {
    auto& p = *p_;
    p.stop = true;
    if (p.worker.joinable()) p.worker.join();
    p.waitFence(p.fenceValue);
    if (p.fenceEvent) CloseHandle(p.fenceEvent);
}
bool BeamPresenter::start(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain3* chain, HANDLE latency, double refreshHz, const BeamSettings& settings) {
    auto& p = *p_;
    p.device = device; p.queue = queue; p.chain = chain; p.latency = latency; p.refreshHz = refreshHz; p.settings = settings;
    if (!p.initialize()) { log::error("beam", "cannot start"); return false; }
    // One spare refresh, so a busy GPU does not leave a dark one.
    if (latency) (void)chain->SetMaximumFrameLatency(2);
    p.worker = std::thread([&p] { p.run(); });
    return true;
}
void BeamPresenter::configure(const BeamSettings& settings, double refreshHz) {
    std::lock_guard lock(p_->mutex);
    if (p_->settings.mode != settings.mode) p_->filled = false;
    p_->settings = settings;
    if (refreshHz >= 1) p_->refreshHz = refreshHz;
}
ID3D12Resource* BeamPresenter::input(UINT index) const { return index < kInputs ? p_->inputs[index].Get() : nullptr; }
UINT BeamPresenter::nextInput() const { std::lock_guard lock(p_->mutex); return (p_->newest + 1) % kInputs; }
void BeamPresenter::submit() {
    std::lock_guard lock(p_->mutex);
    p_->newest = (p_->newest + 1) % kInputs;
    p_->arrivals[p_->submitted++ % p_->arrivals.size()] = Clock::now();
}
bool BeamPresenter::failed() const { return p_->broken; }
BeamStatus BeamPresenter::status() const { std::lock_guard lock(p_->mutex); return p_->shown; }
}
