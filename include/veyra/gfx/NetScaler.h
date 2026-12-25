// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Upscaling networks from CapturaFX (Antonio): its own CapturaFX Super
// Resolution (x2 and x4) and Anime4K (bloc97, MIT), as chains of pixel shaders.
// They run on the presentation list before the picture is drawn, so every
// presented frame, generated ones included, goes through them.
// The file is made by tools/goyrafx/pack-networks.py.

#include "veyra/gfx/FilterChain.h"
#include <d3d12.h>
#include <cstdint>
#include <memory>
#include <string>

namespace veyra::gfx {

// How the picture is encoded: 0 SDR, 1 scRGB (linear), 2 HDR10 (PQ).
struct NetExtent {
    uint32_t sourceWidth = 0, sourceHeight = 0, viewWidth = 0, viewHeight = 0, hdrMode = 0;
    bool operator==(const NetExtent&) const = default;
};

class NetScaler {
public:
    static constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    NetScaler();
    ~NetScaler();
    NetScaler(const NetScaler&) = delete;
    NetScaler& operator=(const NetScaler&) = delete;

    static bool known(const std::string& id);   // "cfxsr", "anime4k_rapida", "anime4k_normal", "anime4k_alta"
    // Loads in the background when the network changes. Empty: none.
    void select(ID3D12Device* device, const std::string& id);
    // As in FilterChain: call before a list is open; drain the queue before commit().
    bool needsCommit(const NetExtent& extent) const;
    void commit(const NetExtent& extent, uint32_t commandSlots);
    // Only the ratio between both sizes matters, in three steps, so zooming the
    // view does not rebuild the network all the time.
    static NetExtent canonical(NetExtent extent);
    // Active and with something to do at this size.
    bool ready() const;
    // The network only enlarges: Idle when the picture already fills the window.
    bool idle() const;
    FilterState state() const;
    uint32_t outputWidth() const;
    uint32_t outputHeight() const;
    // source: PIXEL_SHADER_RESOURCE. Returns the enlarged picture, in the same
    // state and encoding, valid for this list. Changes heap, signature and targets.
    ID3D12Resource* render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, DXGI_FORMAT sourceFormat);
    // Describes the last result for another heap.
    void describe(ID3D12Resource* result, D3D12_CPU_DESCRIPTOR_HANDLE to);
    // The queue must be idle.
    void shutdown();

private:
    struct Prepared;
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
