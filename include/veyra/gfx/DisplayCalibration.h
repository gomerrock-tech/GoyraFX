// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Guided HDR calibration of the monitor, from CapturaFX (Antonio). While a step is
// open it replaces the picture with that step's test picture; afterwards it
// applies the result to the whole window. HDR output only; never recorded.

#include <d3d12.h>
#include <cstdint>
#include <memory>

namespace veyra::gfx {

struct DisplayCalibrationSettings {
    bool enabled = false;
    int step = -1;               // guided calibration: -1 closed, 0 peak, 1 white, 2 white point, 3 saturation
    float peak = 0;              // nits, 0: no limit
    float white = 203;           // nits
    float temperature = 6500;    // K
    float tint = 0;              // -20..20
    float saturation = 1;
    bool operator==(const DisplayCalibrationSettings&) const = default;
    bool active() const { return step >= 0 || (enabled && (peak > 0 || temperature != 6500 || tint != 0 || saturation != 1)); }
};

class DisplayCalibration {
public:
    DisplayCalibration();
    ~DisplayCalibration();
    DisplayCalibration(const DisplayCalibration&) = delete;
    DisplayCalibration& operator=(const DisplayCalibration&) = delete;

    // Before a list is open; drain the queue before commit().
    bool needsCommit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format) const;
    void commit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t commandSlots);
    // target: RENDER_TARGET bound as rtv, of commit()'s size and format. The picture is at x,y,w,h.
    void draw(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
              float x, float y, float width, float height, const DisplayCalibrationSettings& settings);
    // Gains in BT.2020 that move D65 to this temperature, the largest 1.
    static void whiteGains(double temperature, double tint, float out[3]);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
