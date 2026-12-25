// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "veyra/gfx/OnnxFgBackend.h"
#include <filesystem>
#include <memory>

namespace veyra::gfx {
// CapturaFX Frame Generation, the frame generation network of CapturaFX
// (Antonio). It finds the motion at up to 1152 pixels wide; the blend runs on
// the GPU at full resolution. The cfxfg folder next to the application holds the
// model and an ONNX Runtime + DirectML, used unless RIFE brings its own. It is not
// inside runtime: that folder belongs to the official Veyra package.
class CfxfgBackend final : public OnnxFgBackend {
public:
    static constexpr unsigned kMaxMultiplier = 4;
    CfxfgBackend();
    ~CfxfgBackend() override;
    CfxfgBackend(const CfxfgBackend&) = delete;
    CfxfgBackend& operator=(const CfxfgBackend&) = delete;
    static std::filesystem::path modelFile();
    static bool runtimeInstalled();
    static uint64_t estimatedVramBytes(uint32_t width, uint32_t height);
    bool initialize(ID3D12Device*, ID3D12CommandQueue*, uint32_t width, uint32_t height, DXGI_FORMAT, unsigned multiplier) override;
    bool capture(ID3D12GraphicsCommandList*, ID3D12Resource* color) override;
    bool generate(unsigned sub, unsigned of) override;
    bool copyOutput(ID3D12GraphicsCommandList*, ID3D12Resource* output, unsigned sub, unsigned of) override;
    void reset() override;
    bool hasPair() const override;
    bool ready() const override;
    void shutdown();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
}
