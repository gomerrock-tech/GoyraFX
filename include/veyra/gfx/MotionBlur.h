// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Motion blur of CapturaFX (Antonio) on the presentation list: its own optical
// flow, at up to 480 pixels wide, between the last two real frames shown, and an
// average along that motion.

#include <d3d12.h>
#include <cstdint>
#include <memory>

namespace veyra::gfx {

class MotionBlur {
public:
    MotionBlur();
    ~MotionBlur();
    MotionBlur(const MotionBlur&) = delete;
    MotionBlur& operator=(const MotionBlur&) = delete;

    // As in FilterChain: call before a list is open; drain the queue before commit().
    bool needsCommit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format) const;
    void commit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t commandSlots);
    bool ready() const;
    // source: PIXEL_SHADER_RESOURCE. frameId: the same one means the same picture. strength 0..1 of
    // the motion between frames. Returns the source or a texture of its size and format in
    // PIXEL_SHADER_RESOURCE. Changes heap, signature, viewport and targets.
    ID3D12Resource* render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, uint64_t frameId, float strength);
    // Describes the blurred picture for another heap.
    void describe(D3D12_CPU_DESCRIPTOR_HANDLE to);
    void reset();      // the next frame has no previous one
    void shutdown();   // the queue must be idle

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
