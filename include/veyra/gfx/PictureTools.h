// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Magnifier and crosshair from CapturaFX (Antonio), drawn over the finished
// picture. They are only on screen: recordings do not have them.

#include <d3d12.h>
#include <cstdint>
#include <memory>

namespace veyra::gfx {

struct PictureToolsSettings {
    bool magnifier = false;
    float zoom = 2.5f, lensSize = 0.3f;      // lens: share of the picture's height
    bool round = true;
    bool crosshair = false;
    int shape = 0;                           // 0 cross and dot, 1 cross, 2 dot, 3 circle, 4 T
    float colour[3] = {40 / 255.0f, 1.0f, 40 / 255.0f};
    float size = 10, thickness = 2, gap = 4; // pixels at 1080p
    float opacity = 0.9f;
    bool outline = true;
    float white = 203;                       // nits of SDR white in HDR
    float offsetX = 0, offsetY = 0;          // both tools, pixels at 1080p from the centre
    bool operator==(const PictureToolsSettings&) const = default;
};

class PictureTools {
public:
    PictureTools();
    ~PictureTools();
    PictureTools(const PictureTools&) = delete;
    PictureTools& operator=(const PictureTools&) = delete;

    struct Area { float x = 0, y = 0, width = 0, height = 0; };   // the picture inside the target
    // target: RENDER_TARGET, bound as rtv. Changes heap, signature, viewport and scissor.
    // The copied area for the lens belongs to a command slot, so no draining is needed.
    void draw(ID3D12Device* device, ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
              DXGI_FORMAT format, uint32_t hdrMode, uint32_t targetWidth, uint32_t targetHeight, Area picture, const PictureToolsSettings& settings);
    // The queue must be idle.
    void shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
