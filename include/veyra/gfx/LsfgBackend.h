// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <d3d12.h>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace veyra::gfx {
// LSFG 3 frame generation for Direct3D 12. The compute shaders are read at run
// time from the Lossless.dll of the user's own Lossless Scaling installation;
// GoyraFX neither ships, copies nor modifies them. The order of the passes and
// their bindings follow lsfg-vk by PancakeTAS (commit 218820e, 2026-04-25,
// GPL-3.0-or-later), rewritten here for D3D12. Not affiliated with THS.
//
// Per real frame: capture() records a copy of the colour frame and the shared
// analysis passes; for each subframe render() records the motion and synthesis
// passes into the owner's texture. Everything is recorded in the caller's
// lists, so the queue order alone orders the work.
class LsfgBackend {
public:
    struct Options {
        float flowScale = 0.0f;   // 0.25..1 of the frame size; 0 picks one from the height
        bool performance = false; // LSFG "performance" shader set
    };
    LsfgBackend();
    ~LsfgBackend();
    LsfgBackend(const LsfgBackend&) = delete;
    LsfgBackend& operator=(const LsfgBackend&) = delete;

    // Lossless.dll of the Steam installation, or the path in
    // runtime_local/lossless-scaling.txt. Empty when not found.
    static std::filesystem::path findLibrary();
    // The library exists and holds the LSFG 3 shaders with the expected layout.
    static bool runtimeInstalled();
    static constexpr unsigned kMaxMultiplier = 6;
    static float automaticFlowScale(uint32_t height);
    static uint64_t estimatedVramBytes(uint32_t width, uint32_t height);

    // SDR colour only (R8G8B8A8_UNORM); multiplier 2..kMaxMultiplier.
    bool initialize(ID3D12Device*, uint32_t width, uint32_t height, DXGI_FORMAT, unsigned multiplier, Options);
    bool initialize(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, unsigned multiplier) {
        return initialize(device, width, height, format, multiplier, Options{});
    }
    // `color` is in COPY_SOURCE.
    bool capture(ID3D12GraphicsCommandList*, ID3D12Resource* color);
    // Subframe `sub` of `of` (time sub/of) between the previous and this frame,
    // written to `output` (UNORDERED_ACCESS, same format and size as the input).
    bool render(ID3D12GraphicsCommandList*, ID3D12Resource* output, unsigned sub, unsigned of);
    void reset();
    bool hasPair() const;
    bool ready() const;
    void shutdown();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
}
