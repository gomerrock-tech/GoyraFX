// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "veyra/pipeline/GpuPassUtils.h"
#include <atomic>

namespace veyra::pipeline {
// Capture card correction from CapturaFX: block edges, colour detail, banding.
// Runs on the source picture before every other effect, so frame generation and
// upscaling see the corrected one. Textures exist only while it is in use, and a
// change applies to the next frame without rebuilding the graph.
struct CaptureFixSettings {
    unsigned chroma = 0;   // 0 off, 1 4:2:0 signal, 2 4:2:2 signal
    unsigned deband = 0;   // 0 off, 1 soft, 2 normal, 3 strong
    bool deblock = false;
    bool any() const { return chroma || deband || deblock; }
};
class CaptureFixPass {
public:
    static void configure(CaptureFixSettings settings) { packed().store(settings.chroma | settings.deband << 4 | (settings.deblock ? 256u : 0u)); }
    static CaptureFixSettings settings() { const auto v = packed().load(); return {v & 15u, v >> 4 & 15u, (v & 256u) != 0}; }

    // source: RGBA16F linear SDR with UAV access; left in NON_PIXEL_SHADER_RESOURCE.
    void run(ID3D12Device* device, DescriptorStager& stager, ID3D12GraphicsCommandList* list, StateTracker& tracker, ID3D12Resource* source, uint32_t width, uint32_t height);
    void close();

private:
    static std::atomic<unsigned>& packed();
    bool prepare(ID3D12Device* device, DescriptorStager& stager, ID3D12Resource* source, uint32_t width, uint32_t height);
    ComputePass pass_;
    ComPtr<ID3D12Resource> work_[2], stat_[2];
    ID3D12Resource* source_ = nullptr;
    bool failed_ = false;
};
}
