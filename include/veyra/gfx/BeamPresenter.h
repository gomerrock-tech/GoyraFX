// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// CRT beam simulation and black frame insertion, from CapturaFX (Antonio).
// Both need a new picture at every refresh of the monitor, whatever the rate of
// the video. PresentSink hands its swap chain to this class: the owner keeps
// drawing finished frames, now into textures of ours, and a thread here shows
// them with VSync.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <cstdint>
#include <memory>

namespace veyra::gfx {

struct BeamSettings {
    int mode = 0;          // 0 off, 1 CRT beam, 2 black frames
    float gain = 0.7f;     // beam: share of the brightness kept; more brightness, longer light
    int litRefreshes = 1;  // black frames: refreshes with picture per frame
    bool operator==(const BeamSettings&) const = default;
};
struct BeamStatus {
    bool running = false;
    int mode = 0;          // the one really shown: HDR turns the beam into black frames
    int videoHz = 0;       // 0: still measuring
    double refreshHz = 0;
    bool tooSlow = false;  // the monitor has less than two refreshes per frame: shown as it is
};
// Common rate nearest to the measured one, or the measured one rounded.
int beamVideoHz(double measured);
// Refreshes per cycle, 0 when the monitor is too slow for the video.
double beamCycle(double refreshHz, int videoHz);

class BeamPresenter {
public:
    static constexpr UINT kInputs = 3;
    BeamPresenter();
    ~BeamPresenter();   // stops the thread and waits for its work
    BeamPresenter(const BeamPresenter&) = delete;
    BeamPresenter& operator=(const BeamPresenter&) = delete;

    // The swap chain must not be used by anyone else until this object is gone.
    bool start(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain3* chain, HANDLE latency, double refreshHz, const BeamSettings& settings);
    void configure(const BeamSettings& settings, double refreshHz);
    // Stand in for the back buffers: same size and format, COMMON state.
    ID3D12Resource* input(UINT index) const;
    UINT nextInput() const;
    // The owner's list that draws nextInput() is already on the queue.
    void submit();
    bool failed() const;
    BeamStatus status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
