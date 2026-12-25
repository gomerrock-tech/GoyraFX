// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/gfx/DisplayCalibration.h"
#include "FilterGpu.h"
#include "veyra/RuntimePaths.h"

namespace veyra::gfx {
using namespace filters;
namespace {
struct Constants {   // DisplayCalibration.hlsl
    float origin[2], size[2];
    float gain[3], saturation;
    float peak, sourcePeak, white; int step;
    int scRgb;
};
}
struct DisplayCalibration::Impl {
    ComPtr<ID3D12Device> device;
    uint32_t width = 0, height = 0, slots = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D12Resource> copy;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> srv;
    ViewStage views;
};
DisplayCalibration::DisplayCalibration() : p_(std::make_unique<Impl>()) {}
DisplayCalibration::~DisplayCalibration() = default;
bool DisplayCalibration::needsCommit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format) const {
    return p_->device.Get() != device || p_->width != width || p_->height != height || p_->format != format;
}
void DisplayCalibration::commit(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, uint32_t commandSlots) {
    *p_ = {};
    auto& p = *p_;
    p.device = device; p.width = width; p.height = height; p.format = format; p.slots = commandSlots;
    p.copy = texture(device, width, height, format, false, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = sizeof(Constants) / 4;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
    std::vector<uint8_t> vertex, pixel;
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (!p.copy || !readFile(runtime::shaderDirectory() / L"DisplayCalibration_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"DisplayCalibration_ps.dxil", pixel) ||
        !rootSignature(device, {2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE}, p.root) ||
        FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.srv))) || !p.views.initialize(device, 1)) { log::error("hdr-calibration", "unavailable"); return; }
    p.views.srv(p.copy.Get(), format, p.srv->GetCPUDescriptorHandleForHeapStart());
    p.pipeline = trianglePipeline(device, p.root.Get(), vertex, pixel, format);
}
void DisplayCalibration::whiteGains(double temperature, double tint, float out[3]) {
    // CIE daylight locus; tint moves y.
    const auto rgb = [](double t, double shift, double to[3]) {
        t = std::clamp(t, 4000.0, 25000.0);
        const double x = t <= 7000 ? -4.6070e9 / (t * t * t) + 2.9678e6 / (t * t) + 0.09911e3 / t + 0.244063
                                   : -2.0064e9 / (t * t * t) + 1.9018e6 / (t * t) + 0.24748e3 / t + 0.237040;
        const double y = -3.0 * x * x + 2.870 * x - 0.275 - shift;
        const double xyz[3] = {x / y, 1.0, (1.0 - x - y) / y};
        static constexpr double m[3][3] = {{1.7166512, -0.3556708, -0.2533663}, {-0.6666844, 1.6164812, 0.0157685}, {0.0176399, -0.0427706, 0.9421031}};
        for (int i = 0; i < 3; ++i) to[i] = m[i][0] * xyz[0] + m[i][1] * xyz[1] + m[i][2] * xyz[2];
    };
    double wanted[3], neutral[3], gain[3], most = 0;
    rgb(temperature, tint * 0.001, wanted);
    rgb(6500, 0, neutral);
    for (int i = 0; i < 3; ++i) { gain[i] = std::max(1e-3, wanted[i] / neutral[i]); most = std::max(most, gain[i]); }
    for (int i = 0; i < 3; ++i) out[i] = float(gain[i] / most);
}
void DisplayCalibration::draw(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                              float x, float y, float width, float height, const DisplayCalibrationSettings& s) {
    auto& p = *p_;
    if (!p.pipeline || commandSlot >= p.slots || !s.active()) return;
    if (s.step < 0) {
        D3D12_RESOURCE_BARRIER b[2] = {transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
                                       transition(p.copy.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
        list->ResourceBarrier(2, b);
        list->CopyResource(p.copy.Get(), target);
        for (auto& i : b) std::swap(i.Transition.StateBefore, i.Transition.StateAfter);
        list->ResourceBarrier(2, b);
    }
    Constants c{};
    c.origin[0] = x; c.origin[1] = y; c.size[0] = std::max(width, 1.0f); c.size[1] = std::max(height, 1.0f);
    whiteGains(s.temperature, s.tint, c.gain);
    c.saturation = s.saturation; c.peak = s.peak; c.white = s.white; c.step = s.step;
    c.sourcePeak = s.step < 0 ? 1000.0f : 0.0f;   // usual mastering peak, as in CapturaFX
    c.scRgb = p.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1 : 0;
    ID3D12DescriptorHeap* heaps[] = {p.srv.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(p.root.Get()); list->SetPipelineState(p.pipeline.Get());
    list->SetGraphicsRoot32BitConstants(0, sizeof(Constants) / 4, &c, 0);
    list->SetGraphicsRootDescriptorTable(1, p.srv->GetGPUDescriptorHandleForHeapStart());
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    setArea(list, 0, 0, float(p.width), float(p.height), p.width, p.height);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}
}
