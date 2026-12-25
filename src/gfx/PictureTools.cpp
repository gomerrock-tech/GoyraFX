// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/gfx/PictureTools.h"
#include "FilterGpu.h"
#include "veyra/RuntimePaths.h"
#include <array>
#include <cmath>

namespace veyra::gfx {
using namespace filters;
namespace {
constexpr uint32_t kSlots = 4;
struct Constants {
    float origin[2]; float side; int mode;
    float copySize[2]; float centre[2];
    float zoom; int shape; int output; float white;
    float colour[3]; float opacity;
    float size, thickness, gap, outline;
};
}
struct PictureTools::Impl {
    ComPtr<ID3D12Device> device;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool failed = false;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> srvs;
    ViewStage views;
    struct Copy { ComPtr<ID3D12Resource> texture; uint32_t side = 0; };
    std::array<Copy, kSlots> copies;
    UINT step = 0;

    bool prepare(ID3D12Device* wanted, DXGI_FORMAT target) {
        if (device.Get() == wanted && format == target) return !failed;
        *this = {};
        device = wanted; format = target; failed = true;
        const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = sizeof(Constants) / 4;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
        const auto sampler = linearClamp();
        std::vector<uint8_t> vertex, pixel;
        const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (!readFile(runtime::shaderDirectory() / L"PictureTools_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"PictureTools_ps.dxil", pixel) ||
            !rootSignature(wanted, {2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE}, root) ||
            FAILED(wanted->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvs))) || !views.initialize(wanted, 16)) { log::error("picture-tools", "unavailable"); return false; }
        step = wanted->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        pipeline = trianglePipeline(wanted, root.Get(), vertex, pixel, target, true);
        failed = !pipeline;
        const auto cpu = srvs->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t i = 0; i < kSlots; ++i) views.srv(nullptr, target, {cpu.ptr + SIZE_T(i) * step});
        return !failed;
    }
};
PictureTools::PictureTools() : p_(std::make_unique<Impl>()) {}
PictureTools::~PictureTools() = default;
void PictureTools::shutdown() { *p_ = {}; }

void PictureTools::draw(ID3D12Device* device, ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                        DXGI_FORMAT format, uint32_t hdrMode, uint32_t targetWidth, uint32_t targetHeight, Area picture, const PictureToolsSettings& s) {
    auto& p = *p_;
    if ((!s.magnifier && !s.crosshair) || commandSlot >= kSlots || picture.width < 16 || picture.height < 16 || !p.prepare(device, format)) return;
    // Zoomed pictures are larger than the window: both tools stay in its centre.
    const float left = std::max(picture.x, 0.0f), top = std::max(picture.y, 0.0f);
    const float right = std::min(picture.x + picture.width, float(targetWidth)), bottom = std::min(picture.y + picture.height, float(targetHeight));
    const float unit = float(targetHeight) / 1080.0f;
    const float cx = (left + right) * 0.5f + s.offsetX * unit, cy = (top + bottom) * 0.5f + s.offsetY * unit;
    Constants c{};
    c.output = int(hdrMode); c.white = s.white;
    ID3D12DescriptorHeap* heaps[] = {p.srvs.Get()};
    const auto submit = [&] {
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(p.root.Get()); list->SetPipelineState(p.pipeline.Get());
        list->SetGraphicsRoot32BitConstants(0, sizeof(Constants) / 4, &c, 0);
        list->SetGraphicsRootDescriptorTable(1, {p.srvs->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(commandSlot) * p.step});
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const D3D12_VIEWPORT viewport{0, 0, float(targetWidth), float(targetHeight), 0, 1};
        const D3D12_RECT scissor{LONG(std::max(c.origin[0], 0.0f)), LONG(std::max(c.origin[1], 0.0f)),
            LONG(std::clamp(c.origin[0] + c.side, 0.0f, float(targetWidth))), LONG(std::clamp(c.origin[1] + c.side, 0.0f, float(targetHeight)))};
        list->RSSetViewports(1, &viewport); list->RSSetScissorRects(1, &scissor);
        if (scissor.right > scissor.left && scissor.bottom > scissor.top) list->DrawInstanced(3, 1, 0, 0);
    };
    if (s.magnifier) {
        const int lens = std::max(16, int(std::clamp(s.lensSize, 0.05f, 1.0f) * (bottom - top))) | 1;
        const float zoom = std::max(1.0f, s.zoom);
        const int need = int(std::ceil(float(lens) / zoom)) + 8;
        const int x0 = std::max(0, int(std::floor(cx - float(need) * 0.5f))), y0 = std::max(0, int(std::floor(cy - float(need) * 0.5f)));
        const int x1 = std::min(int(targetWidth), x0 + need), y1 = std::min(int(targetHeight), y0 + need);
        auto& copy = p.copies[commandSlot];
        if (copy.side < uint32_t(need)) {   // this slot's previous list has finished
            copy.texture = texture(device, uint32_t(need), uint32_t(need), format, false, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            copy.side = copy.texture ? uint32_t(need) : 0;
            if (copy.texture) p.views.srv(copy.texture.Get(), format, {p.srvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(commandSlot) * p.step});
        }
        if (copy.texture && x1 - x0 >= 4 && y1 - y0 >= 4) {
            D3D12_RESOURCE_BARRIER b[2] = {transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
                                           transition(copy.texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
            list->ResourceBarrier(2, b);
            const D3D12_TEXTURE_COPY_LOCATION to{copy.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, from{target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            const D3D12_BOX box{UINT(x0), UINT(y0), 0, UINT(x1), UINT(y1), 1};
            list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
            for (auto& i : b) std::swap(i.Transition.StateBefore, i.Transition.StateAfter);
            list->ResourceBarrier(2, b);
            c.mode = 0; c.side = float(lens); c.zoom = zoom; c.shape = s.round ? 1 : 0;
            c.origin[0] = std::round(cx - float(lens) * 0.5f); c.origin[1] = std::round(cy - float(lens) * 0.5f);
            c.copySize[0] = float(x1 - x0); c.copySize[1] = float(y1 - y0);
            c.centre[0] = cx - float(x0); c.centre[1] = cy - float(y0);
            submit();
        }
    }
    if (s.crosshair) {
        const float scale = std::max(0.5f, unit);
        c.mode = 1; c.shape = s.shape;
        c.size = std::max(1.0f, s.size) * scale; c.thickness = std::max(1.0f, s.thickness) * scale; c.gap = std::max(0.0f, s.gap) * scale;
        c.outline = s.outline ? scale : 0.0f; c.opacity = std::clamp(s.opacity, 0.1f, 1.0f);
        std::copy(std::begin(s.colour), std::end(s.colour), c.colour);
        const float reach = std::ceil(c.size + c.gap + c.thickness + c.outline + 2.0f);
        c.side = reach * 2.0f;
        c.origin[0] = cx - reach; c.origin[1] = cy - reach;   // keeps the exact centre
        submit();
    }
}
}
