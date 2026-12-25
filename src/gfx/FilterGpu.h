// SPDX-License-Identifier: GPL-3.0-only
// Small D3D12 and file helpers shared by the presentation filters.
#pragma once
#include "veyra/Log.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace veyra::gfx::filters {
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& data) : data_(data) {}
    template <class T> T get() {
        T value{};
        if (at_ + sizeof(T) > data_.size()) { ok_ = false; return value; }
        std::memcpy(&value, data_.data() + at_, sizeof(T));
        at_ += sizeof(T);
        return value;
    }
    std::string text() {
        const size_t size = get<uint16_t>();
        if (at_ + size > data_.size()) { ok_ = false; return {}; }
        std::string value(reinterpret_cast<const char*>(data_.data()) + at_, size);
        at_ += size;
        return value;
    }
    // Every element takes at least one byte, so a damaged count cannot allocate much.
    uint32_t count(uint32_t value) { if (value > data_.size() - std::min(at_, data_.size())) { ok_ = false; return 0; } return value; }
    bool ok() const { return ok_; }
private:
    const std::vector<uint8_t>& data_;
    size_t at_ = 0;
    bool ok_ = true;
};

inline D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}
inline ComPtr<ID3D12Resource> uploadBuffer(ID3D12Device* device, uint64_t bytes) {
    const D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    const D3D12_RESOURCE_DESC rd{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                 D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    ComPtr<ID3D12Resource> out;
    device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&out));
    return out;
}
inline ComPtr<ID3D12Resource> texture(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, bool target, D3D12_RESOURCE_STATES state) {
    const D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = width; rd.Height = height;
    rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = format; rd.SampleDesc.Count = 1;
    if (target) rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> out;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&out))))
        log::error("filter", std::format("texture {}x{} format {} failed", width, height, int(format)));
    return out;
}
inline bool rootSignature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>& out) {
    ComPtr<ID3DBlob> blob, errors;
    return SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
        SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)));
}
inline bool readFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    out.resize(size_t(file.tellg()));
    file.seekg(0);
    return bool(file.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size())));
}
// SRVs are created outside the shader-visible heap and copied: written straight
// into it they break flip-model presentation on some NVIDIA drivers (see
// DescriptorStager in GpuPassUtils.h).
class ViewStage {
public:
    bool initialize(ID3D12Device* device, UINT count) {
        const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, count, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        device_ = device; count_ = count; next_ = 0;
        step_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        heap_.Reset();
        return SUCCEEDED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)));
    }
    void srv(ID3D12Resource* resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE to) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = format; d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Texture2D.MipLevels = 1;
        const D3D12_CPU_DESCRIPTOR_HANDLE at{heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(next_++ % count_) * step_};
        device_->CreateShaderResourceView(resource, &d, at);
        device_->CopyDescriptorsSimple(1, to, at, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    void reset() { heap_.Reset(); device_ = nullptr; }
private:
    ID3D12Device* device_ = nullptr;
    ComPtr<ID3D12DescriptorHeap> heap_;
    UINT count_ = 1, next_ = 0, step_ = 0;
};
inline void setArea(ID3D12GraphicsCommandList* list, float x, float y, float w, float h, uint32_t limitW, uint32_t limitH) {
    const D3D12_VIEWPORT viewport{x, y, w, h, 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(limitW), LONG(limitH)};
    list->RSSetViewports(1, &viewport); list->RSSetScissorRects(1, &scissor);
}
// Full-screen triangle, one target, no blending.
inline ComPtr<ID3D12PipelineState> trianglePipeline(ID3D12Device* device, ID3D12RootSignature* root, const std::vector<uint8_t>& vs,
                                                    const std::vector<uint8_t>& ps, DXGI_FORMAT format, bool premultiplied = false) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root;
    pd.VS = {vs.data(), vs.size()}; pd.PS = {ps.data(), ps.size()};
    auto& blend = pd.BlendState.RenderTarget[0];
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (premultiplied) {
        blend.BlendEnable = TRUE;
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1; pd.RTVFormats[0] = format; pd.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> out;
    if (const HRESULT hr = device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out)); FAILED(hr))
        log::error("filter", std::format("pipeline 0x{:08X} format {}", unsigned(hr), int(format)));
    return out;
}
inline D3D12_STATIC_SAMPLER_DESC linearClamp(UINT index = 0) {
    D3D12_STATIC_SAMPLER_DESC d{};
    d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    d.MaxLOD = D3D12_FLOAT32_MAX; d.ShaderRegister = index;
    return d;
}
}
