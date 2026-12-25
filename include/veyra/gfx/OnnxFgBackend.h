// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <cstdint>

namespace veyra::gfx {
// Frame generation networks that ONNX Runtime + DirectML run on the graph's own
// queue: RIFE and CapturaFX Frame Generation.
//
// Per real frame: capture() records the preparation, the owner submits that
// list, then for each subframe generate() queues the network on the same queue
// (no CPU wait) and copyOutput() records the result into the owner's texture.
class OnnxFgBackend {
public:
    virtual ~OnnxFgBackend() = default;
    // SDR colour only (R8G8B8A8_UNORM).
    virtual bool initialize(ID3D12Device*, ID3D12CommandQueue*, uint32_t width, uint32_t height, DXGI_FORMAT, unsigned multiplier) = 0;
    // `color` is in COPY_SOURCE; the list runs on the queue given to initialize().
    virtual bool capture(ID3D12GraphicsCommandList*, ID3D12Resource* color) = 0;
    // Subframe `sub` of `of` (time sub/of) between the previous and this frame.
    // `of` is the multiplier, or 2 for a pair the owner reduced to 2X.
    virtual bool generate(unsigned sub, unsigned of) = 0;
    // `output`: UNORDERED_ACCESS, format of initialize().
    virtual bool copyOutput(ID3D12GraphicsCommandList*, ID3D12Resource* output, unsigned sub, unsigned of) = 0;
    // Drops the previous frame: the next capture starts a new pair.
    virtual void reset() = 0;
    // A previous frame exists, so generate() has a real pair.
    virtual bool hasPair() const = 0;
    virtual bool ready() const = 0;
};
}
