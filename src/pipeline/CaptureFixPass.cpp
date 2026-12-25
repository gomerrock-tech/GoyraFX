// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/pipeline/CaptureFixPass.h"
#include <algorithm>
#include <bit>

namespace veyra::pipeline {
namespace {
// One descriptor set (3 SRV + 2 UAV) per input/output pair.
enum Set : UINT { FromSource, AtoB, BtoA, AtoStat, BtoStat, AtoSource, BtoSource, SetCount };
constexpr UINT kSetSize = 5;
constexpr auto kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
}
std::atomic<unsigned>& CaptureFixPass::packed() { static std::atomic<unsigned> value{0}; return value; }

bool CaptureFixPass::prepare(ID3D12Device* device, DescriptorStager& stager, ID3D12Resource* source, uint32_t width, uint32_t height) {
    if (source_ == source) return !failed_;
    close();
    source_ = source;
    std::vector<uint8_t> shader;
    for (auto& t : work_) t = makeTexture(device, width, height, kFormat, true);
    for (auto& t : stat_) t = makeTexture(device, (width + 1) / 2, (height + 1) / 2, kFormat, true);
    failed_ = !work_[0] || !work_[1] || !stat_[0] || !stat_[1] || !pass_.loadShader("CaptureFix.dxil", shader) ||
        !pass_.create(device, shader, SetCount * kSetSize, 3, 2, 8, 0, true);
    if (failed_) { veyra::log::error("capture-fix", "GPU pass unavailable"); return false; }
    ID3D12Resource *a = work_[0].Get(), *b = work_[1].Get();
    const auto bind = [&](UINT set, ID3D12Resource* in, ID3D12Resource* out, ID3D12Resource* out2) {
        const UINT at = set * kSetSize;
        ID3D12Resource* reads[3] = {in, out2 ? nullptr : stat_[0].Get(), out2 ? nullptr : stat_[1].Get()};
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = kFormat; view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; view.Texture2D.MipLevels = 1;
        for (UINT i = 0; i < 3; ++i) stager.stageSrv(reads[i], &view, pass_.heap.Get(), at + i);
        makeUav(device, out, kFormat, cpuHandleOf(pass_, at + 3));
        makeUav(device, out2, kFormat, cpuHandleOf(pass_, at + 4));   // null view when unused
    };
    bind(FromSource, source, a, nullptr); bind(AtoB, a, b, nullptr); bind(BtoA, b, a, nullptr);
    bind(AtoStat, a, stat_[0].Get(), stat_[1].Get()); bind(BtoStat, b, stat_[0].Get(), stat_[1].Get());
    bind(AtoSource, a, source, nullptr); bind(BtoSource, b, source, nullptr);
    veyra::log::info("capture-fix", std::format("ready {}x{}", width, height));
    return true;
}

void CaptureFixPass::run(ID3D12Device* device, DescriptorStager& stager, ID3D12GraphicsCommandList* list, StateTracker& tracker, ID3D12Resource* source, uint32_t width, uint32_t height) {
    const auto wanted = settings();
    if (!wanted.any() || !prepare(device, stager, source, width, height)) return;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    static constexpr float bands[4][2] = {{0, 0}, {0.006f, 16}, {0.010f, 20}, {0.016f, 28}};   // threshold, radius at 1080p
    const float* band = bands[std::min(wanted.deband, 3u)];
    const float scale = std::max(0.5f, float(height) / 1080.0f);
    unsigned now = 0;   // work texture that holds the picture
    const auto dispatch = [&](int stage, UINT set, ID3D12Resource* in, ID3D12Resource* out, ID3D12Resource* out2) {
        tracker.queueTransition(list, in, read);
        if (!out2) for (auto& s : stat_) tracker.queueTransition(list, s.Get(), read);
        tracker.queueUavAccess(list, out);
        if (out2) tracker.queueUavAccess(list, out2);
        tracker.flushBarriers(list);
        const float constants[8] = {std::bit_cast<float>(int(width)), std::bit_cast<float>(int(height)), std::bit_cast<float>(stage),
            std::bit_cast<float>(int(wanted.chroma)), band[0], band[1] * scale, 0, 0};
        pass_.bind(list, constants, gpuHandleOf(pass_, set * kSetSize).ptr, gpuHandleOf(pass_, set * kSetSize + 3).ptr);
        const uint32_t w = out2 ? (width + 1) / 2 : width, h = out2 ? (height + 1) / 2 : height;
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    const auto step = [&](int stage) { dispatch(stage, now ? BtoA : AtoB, work_[now].Get(), work_[1 - now].Get(), nullptr); now = 1 - now; };
    dispatch(0, FromSource, source, work_[0].Get(), nullptr);
    if (wanted.deblock) step(1);
    if (wanted.chroma) {
        step(2);
        dispatch(3, now ? BtoStat : AtoStat, work_[now].Get(), stat_[0].Get(), stat_[1].Get());
        step(4);
    }
    if (wanted.deband) step(5);
    dispatch(6, now ? BtoSource : AtoSource, work_[now].Get(), source, nullptr);
    tracker.transition(list, source, read);
}
void CaptureFixPass::close() { pass_ = {}; for (auto& t : work_) t.Reset(); for (auto& t : stat_) t.Reset(); source_ = nullptr; failed_ = false; }
}
