// SPDX-License-Identifier: GPL-3.0-only
// Pass sizes, sampler rules, names, history and feedback follow ShaderGlass by
// mausimus (https://github.com/mausimus/ShaderGlass, GPL-3.0), ported from its
// D3D11 renderer to D3D12.
#include "veyra/gfx/FilterChain.h"
#include "FilterGpu.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace veyra::gfx {
using namespace filters;

namespace {
constexpr uint32_t kMaxSize = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
constexpr uint32_t kMaxBinding = 32;
constexpr DXGI_FORMAT kColor = DXGI_FORMAT_R8G8B8A8_UNORM;

FilterLibrary::Options readOptions(Reader& r) {
    FilterLibrary::Options out;
    for (uint32_t n = r.get<uint8_t>(); n-- > 0 && r.ok();) { auto key = r.text(); auto value = r.text(); out.emplace_back(std::move(key), std::move(value)); }
    return out;
}
const std::string* option(const FilterLibrary::Options& options, std::string_view key) {
    for (const auto& o : options) if (o.first == key) return &o.second;
    return nullptr;
}
bool enabled(const FilterLibrary::Options& options, std::string_view key) {
    const auto* value = option(options, key);
    return value && (*value == "true" || *value == "1");
}
DXGI_FORMAT passFormat(const FilterLibrary::Shader& shader, const FilterLibrary::Options& options) {
    static const std::unordered_map<std::string, DXGI_FORMAT> named{
        {"R8_UNORM", DXGI_FORMAT_R8_UNORM}, {"R8G8_UNORM", DXGI_FORMAT_R8G8_UNORM}, {"R8G8B8A8_UNORM", kColor},
        {"R8G8B8A8_SRGB", DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}, {"A2B10G10R10_UNORM_PACK32", DXGI_FORMAT_R10G10B10A2_UNORM},
        {"R16_SFLOAT", DXGI_FORMAT_R16_FLOAT}, {"R16G16_SFLOAT", DXGI_FORMAT_R16G16_FLOAT}, {"R16G16B16A16_SFLOAT", DXGI_FORMAT_R16G16B16A16_FLOAT},
        {"R32_SFLOAT", DXGI_FORMAT_R32_FLOAT}, {"R32G32_SFLOAT", DXGI_FORMAT_R32G32_FLOAT}, {"R32G32B32A32_SFLOAT", DXGI_FORMAT_R32G32B32A32_FLOAT}};
    if (const auto it = named.find(shader.format); it != named.end()) return it->second;
    if (enabled(options, "float_framebuffer")) return DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (enabled(options, "srgb_framebuffer")) return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    return kColor;
}
D3D12_TEXTURE_ADDRESS_MODE addressMode(const FilterLibrary::Options& options) {
    const auto* wrap = option(options, "wrap_mode");
    if (wrap && *wrap == "clamp_to_edge") return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    if (wrap && *wrap == "repeat") return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    if (wrap && *wrap == "mirrored_repeat") return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
}
std::optional<unsigned> numbered(const std::string& name, std::string_view prefix) {
    if (name.size() <= prefix.size() || name.size() > prefix.size() + 3 || !name.starts_with(prefix)) return std::nullopt;
    unsigned value = 0;
    for (size_t i = prefix.size(); i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return std::nullopt;
        value = value * 10 + unsigned(name[i] - '0');
    }
    return value;
}
void writeSize(float* to, uint32_t width, uint32_t height) {
    to[0] = float(width); to[1] = float(height); to[2] = 1.0f / float(width); to[3] = 1.0f / float(height);
}
}

// --- library -----------------------------------------------------------------
fs::path FilterLibrary::file() { return runtime::applicationRoot() / L"filters" / L"shaderglass.bin"; }
const FilterLibrary& FilterLibrary::instance() {
    static const FilterLibrary library = [] { FilterLibrary l; if (!l.load(file())) l = {}; return l; }();
    return library;
}
bool FilterLibrary::load(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { log::info("filter", "no filter library in this package"); return false; }
    char magic[8]{};
    uint32_t sizes[2]{};
    in.read(magic, 8); in.read(reinterpret_cast<char*>(sizes), 8);
    if (!in || std::memcmp(magic, "GOYSHD01", 8) != 0 || sizes[0] > (64u << 20) || sizes[1] > 65536) { log::error("filter", "filter library has another format"); return false; }
    std::vector<uint8_t> table(size_t(sizes[1]) * 12), index(sizes[0]);
    in.read(reinterpret_cast<char*>(table.data()), std::streamsize(table.size()));
    in.read(reinterpret_cast<char*>(index.data()), std::streamsize(index.size()));
    if (!in) { log::error("filter", "filter library is incomplete"); return false; }
    const uint64_t base = 16 + table.size() + index.size();
    for (size_t i = 0; i < sizes[1]; ++i) {
        uint64_t offset = 0; uint32_t size = 0;
        std::memcpy(&offset, table.data() + i * 12, 8); std::memcpy(&size, table.data() + i * 12 + 8, 4);
        blobs_.emplace_back(base + offset, size);
    }
    path_ = path;
    Reader r(index);
    shaders_.resize(r.count(r.get<uint32_t>()));
    for (auto& s : shaders_) {
        s.name = r.text(); s.vertex = r.get<uint32_t>(); s.pixel = r.get<uint32_t>(); s.format = r.text();
        s.params.resize(r.count(r.get<uint16_t>()));
        for (auto& p : s.params) {
            p.name = r.text(); p.buffer = r.get<int8_t>(); p.offset = r.get<uint16_t>(); p.size = r.get<uint16_t>();
            p.min = r.get<float>(); p.max = r.get<float>(); p.value = r.get<float>(); p.step = r.get<float>(); p.description = r.text();
        }
        s.samplers.resize(r.count(r.get<uint8_t>()));
        for (auto& t : s.samplers) { t.name = r.text(); t.binding = r.get<uint8_t>(); }
        if (!r.ok() || s.vertex >= blobs_.size() || s.pixel >= blobs_.size()) { log::error("filter", "filter library is damaged (shaders)"); return false; }
    }
    images_.resize(r.count(r.get<uint32_t>()));
    for (auto& i : images_) i = r.get<uint32_t>();
    filters_.resize(r.count(r.get<uint32_t>()));
    for (auto& f : filters_) {
        f.name = r.text(); f.category = r.text();
        for (auto* group : {&f.passes, &f.images}) {
            group->resize(r.count(r.get<uint16_t>()));
            for (auto& u : *group) { u.target = r.get<uint32_t>(); u.options = readOptions(r); }
        }
        f.overrides.resize(r.count(r.get<uint16_t>()));
        for (auto& o : f.overrides) { o.first = r.text(); o.second = r.get<float>(); }
        bool valid = r.ok() && !f.passes.empty();
        for (const auto& u : f.passes) valid = valid && u.target < shaders_.size();
        for (const auto& u : f.images) valid = valid && u.target < images_.size() && images_[u.target] < blobs_.size();
        if (!valid) { log::error("filter", "filter library is damaged (filters)"); return false; }
    }
    log::info("filter", std::format("ShaderGlass library: {} filters, {} shaders", filters_.size(), shaders_.size()));
    return true;
}
const FilterLibrary::Filter* FilterLibrary::find(const std::string& id) const {
    for (const auto& f : filters_) if (id.size() == f.category.size() + 1 + f.name.size() && id.starts_with(f.category) && id.ends_with(f.name)) return &f;
    return nullptr;
}
std::vector<FilterLibrary::Param> FilterLibrary::parameters(const Filter& filter) const {
    std::vector<Param> out;
    for (const auto& use : filter.passes) for (const auto& p : shaders_[use.target].params) {
        if (p.size != 4 || !(p.min < p.max) || std::any_of(out.begin(), out.end(), [&](const Param& o) { return o.name == p.name; })) continue;
        out.push_back(p);
        for (const auto& o : filter.overrides) if (o.first == p.name) { out.back().value = o.second; break; }
    }
    return out;
}
bool FilterLibrary::read(uint32_t blob, std::vector<uint8_t>& out) const {
    if (blob >= blobs_.size()) return false;
    std::ifstream in(path_, std::ios::binary);
    out.resize(blobs_[blob].second);
    in.seekg(std::streamoff(blobs_[blob].first));
    return bool(in.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size())));
}
bool FilterLibrary::wantsLowResolution(const std::string& category) {
    static constexpr std::string_view full[]{"anti-aliasing", "blurs", "cel", "deblur", "denoisers", "film", "interpolation", "linear", "misc",
        "motion-interpolation", "motionblur", "reshade", "sharpen", "stereoscopic-3d", "stock", "warp", "downsample", "deinterlacing", "gpu", "anamorphic", "auto-box"};
    const auto root = std::string_view(category).substr(0, category.find('/'));
    return std::find(std::begin(full), std::end(full), root) == std::end(full);
}

// --- chain -------------------------------------------------------------------
// Where a texture of a pass comes from.
struct Binding {
    enum Kind { Empty, Original, Output, Feedback, Image } kind = Empty;
    uint32_t index = 0;      // frames back, pass, or image
    uint32_t slot = 0;       // t register
};
struct FilterChain::Prepared {
    struct Pass {
        const FilterLibrary::Shader* shader = nullptr;
        const FilterLibrary::Options* options = nullptr;
        ComPtr<ID3D12RootSignature> root;
        ComPtr<ID3D12PipelineState> pipeline;
        DXGI_FORMAT format = kColor;
        std::vector<Binding> bindings;
        uint32_t slots = 0;                           // SRVs in the table
        std::array<std::vector<uint8_t>, 2> constants; // b0, b1
        std::array<uint32_t, 2> constantOffset{};      // in the slot's upload range
        uint32_t frameModulo = 0;
    };
    struct Image { std::string name; uint32_t width = 1, height = 1; ComPtr<ID3D12Resource> texture, upload; D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{}; };
    std::string id;
    const FilterLibrary::Filter* filter = nullptr;
    std::vector<Pass> passes;
    std::vector<Image> images;
    std::vector<bool> feedback;       // passes whose previous output is read
    uint32_t history = 0;             // older originals kept
    uint32_t constantBytes = 0, descriptors = 0;
    ComPtr<ID3D12RootSignature> inputRoot;
    ComPtr<ID3D12PipelineState> inputPipeline, outputPipeline;
    DXGI_FORMAT inputFormat = kColor;
    ComPtr<ID3D12Resource> vertices;
    bool imagesReady = false;
    std::unordered_map<std::string, uint32_t> aliases;

    bool create(ID3D12Device* device, const FilterLibrary::Filter& selected, DXGI_FORMAT target, bool hdr, const std::atomic<bool>& cancel);
    void setParameters(const std::vector<std::pair<std::string, float>>& values);
    Binding resolve(const std::string& name, uint32_t pass) const;
    bool loadImage(ID3D12Device* device, IWICImagingFactory* factory, const FilterLibrary::Use& use, Image& out);
};

Binding FilterChain::Prepared::resolve(const std::string& name, uint32_t pass) const {
    const uint32_t last = uint32_t(passes.size()) - 1;
    const auto output = [&](uint32_t index) -> Binding {
        // A pass that has not run yet in this frame still holds the previous one.
        if (index >= last && index != pass) return {};
        return index < pass ? Binding{Binding::Output, index} : Binding{Binding::Feedback, index};
    };
    if (name == "Source") return pass ? Binding{Binding::Output, pass - 1} : Binding{Binding::Original, 0};
    for (uint32_t i = 0; i < images.size(); ++i) if (images[i].name == name) return {Binding::Image, i};
    if (name == "Original") return {Binding::Original, 0};
    if (const auto n = numbered(name, "OriginalHistory")) return {Binding::Original, std::min(*n, 99u)};
    if (const auto n = numbered(name, "PassOutput")) return output(*n);
    if (const auto n = numbered(name, "PassFeedback")) return *n <= last ? Binding{Binding::Feedback, *n} : Binding{};
    if (const auto it = aliases.find(name); it != aliases.end()) return output(it->second);
    if (name.ends_with("Feedback"))
        if (const auto it = aliases.find(name.substr(0, name.size() - 8)); it != aliases.end()) return {Binding::Feedback, it->second};
    return {};
}

bool FilterChain::Prepared::loadImage(ID3D12Device* device, IWICImagingFactory* factory, const FilterLibrary::Use& use, Image& out) {
    const auto& library = FilterLibrary::instance();
    std::vector<uint8_t> file;
    ComPtr<IWICStream> stream; ComPtr<IWICBitmapDecoder> decoder; ComPtr<IWICBitmapFrameDecode> frame; ComPtr<IWICFormatConverter> converter;
    if (!library.read(library.image(use.target), file) || FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(file.data(), DWORD(file.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->GetSize(&out.width, &out.height)) || !out.width || !out.height || out.width > kMaxSize || out.height > kMaxSize) return false;
    out.texture = texture(device, out.width, out.height, kColor, false, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!out.texture) return false;
    const auto desc = out.texture->GetDesc();
    uint64_t bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &out.footprint, nullptr, nullptr, &bytes);
    out.upload = uploadBuffer(device, bytes);
    uint8_t* mapped = nullptr;
    if (!out.upload || FAILED(out.upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
    const UINT pitch = out.footprint.Footprint.RowPitch;
    const HRESULT hr = converter->CopyPixels(nullptr, pitch, UINT(uint64_t(pitch) * (out.height - 1) + uint64_t(out.width) * 4), mapped);
    out.upload->Unmap(0, nullptr);
    return SUCCEEDED(hr);
}

void FilterChain::Prepared::setParameters(const std::vector<std::pair<std::string, float>>& values) {
    for (auto& pass : passes) for (const auto& p : pass.shader->params) {
        if (p.size != 4) continue;
        float value = p.value;
        for (const auto& o : filter->overrides) if (o.first == p.name) { value = o.second; break; }
        if (p.min < p.max) for (const auto& v : values) if (v.first == p.name) { value = std::clamp(v.second, p.min, p.max); break; }
        std::memcpy(pass.constants[p.buffer == 0 ? 0 : 1].data() + p.offset, &value, 4);
    }
}

bool FilterChain::Prepared::create(ID3D12Device* device, const FilterLibrary::Filter& selected, DXGI_FORMAT target, bool hdr, const std::atomic<bool>& cancel) {
    const auto& library = FilterLibrary::instance();
    filter = &selected; id = selected.id();
    // An SDR picture inside HDR keeps two more bits.
    if (hdr) inputFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
    // Quad of ShaderGlass: position in 0..1 (placed by MVP), then the texture coordinate.
    static constexpr float quad[] = {0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 0, 1, 1, 0};
    vertices = uploadBuffer(device, sizeof(quad));
    void* mapped = nullptr;
    if (!vertices || FAILED(vertices->Map(0, nullptr, &mapped))) return false;
    std::memcpy(mapped, quad, sizeof(quad)); vertices->Unmap(0, nullptr);

    if (!selected.images.empty()) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool loaded = true;
        {
            ComPtr<IWICImagingFactory> factory;
            loaded = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
            for (const auto& use : selected.images) {
                if (!loaded || cancel) break;
                Image image;
                if (const auto* name = option(use.options, "name")) image.name = *name;
                loaded = loadImage(device, factory.Get(), use, image);
                if (!loaded) log::error("filter", std::format("{}: image {} cannot be read", id, image.name));
                images.push_back(std::move(image));
            }
        }
        if (SUCCEEDED(com)) CoUninitialize();
        if (!loaded) return false;
    }

    passes.resize(selected.passes.size());
    feedback.assign(passes.size(), false);
    for (uint32_t i = 0; i < passes.size(); ++i) {
        auto& pass = passes[i];
        pass.shader = &library.shader(selected.passes[i].target);
        pass.options = &selected.passes[i].options;
        pass.format = i + 1 == passes.size() ? (hdr ? inputFormat : target) : passFormat(*pass.shader, *pass.options);
        if (const auto* alias = option(*pass.options, "alias"); alias && !alias->empty()) aliases.try_emplace(*alias, i);
        for (const char* key : {"frame_count_mod", "framecount_mod"})
            if (const auto* value = option(*pass.options, key)) pass.frameModulo = uint32_t(std::max(0.0, std::atof(value->c_str())));
        for (const auto& p : pass.shader->params) {
            auto& bytes = pass.constants[p.buffer == 0 ? 0 : 1];
            if (bytes.size() < size_t(p.offset) + p.size) bytes.resize(size_t(p.offset) + p.size);
        }
        for (unsigned b = 0; b < 2; ++b) {
            pass.constantOffset[b] = constantBytes;
            constantBytes += (uint32_t(pass.constants[b].size()) + 255u) & ~255u;
        }
    }
    setParameters({});
    std::vector<uint8_t> vertex, pixel;
    for (uint32_t i = 0; i < passes.size(); ++i) {
        if (cancel) return false;
        auto& pass = passes[i];
        std::vector<D3D12_STATIC_SAMPLER_DESC> samplers;
        for (const auto& s : pass.shader->samplers) {
            if (s.binding >= kMaxBinding) return false;
            auto b = resolve(s.name, i);
            b.slot = s.binding;
            pass.slots = std::max(pass.slots, s.binding + 1);
            if (b.kind == Binding::Feedback) feedback[b.index] = true;
            if (b.kind == Binding::Original) history = std::max(history, b.index);
            if (b.kind == Binding::Empty) log::info("filter", std::format("{}: pass {} has no picture for {}", id, i, s.name));
            pass.bindings.push_back(b);
            const auto& options = b.kind == Binding::Image ? selected.images[b.index].options : *pass.options;
            D3D12_STATIC_SAMPLER_DESC d{};
            d.Filter = enabled(options, b.kind == Binding::Image ? "linear" : "filter_linear") ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
            d.AddressU = d.AddressV = d.AddressW = addressMode(options);
            d.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
            d.MaxLOD = D3D12_FLOAT32_MAX;
            d.ShaderRegister = s.binding;
            samplers.push_back(d);
        }
        descriptors += pass.slots;
        D3D12_ROOT_PARAMETER params[3]{};
        for (UINT b = 0; b < 2; ++b) { params[b].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[b].Descriptor.ShaderRegister = b; }
        const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, pass.slots, 0, 0, 0};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1, &range};
        if (!rootSignature(device, {pass.slots ? 3u : 2u, params, UINT(samplers.size()), samplers.data(), D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT}, pass.root) ||
            !library.read(pass.shader->vertex, vertex) || !library.read(pass.shader->pixel, pixel)) {
            log::error("filter", std::format("{}: pass {} ({}) cannot be loaded", id, i, pass.shader->name));
            return false;
        }
        static constexpr D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = pass.root.Get();
        pd.VS = {vertex.data(), vertex.size()}; pd.PS = {pixel.data(), pixel.size()};
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.InputLayout = {layout, 2};
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1; pd.RTVFormats[0] = pass.format; pd.SampleDesc.Count = 1;
        if (const HRESULT hr = device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pass.pipeline)); FAILED(hr)) {
            log::error("filter", std::format("{}: pass {} ({}) pipeline 0x{:08X}", id, i, pass.shader->name, unsigned(hr)));
            return false;
        }
    }
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants.Num32BitValues = 10;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = {1, &range};
    const auto linear = linearClamp();
    if (!readFile(runtime::shaderDirectory() / L"FilterInput_vs.dxil", vertex) || !readFile(runtime::shaderDirectory() / L"FilterInput_ps.dxil", pixel) ||
        !rootSignature(device, {2, params, 1, &linear, D3D12_ROOT_SIGNATURE_FLAG_NONE}, inputRoot)) return false;
    inputPipeline = trianglePipeline(device, inputRoot.Get(), vertex, pixel, inputFormat);
    outputPipeline = trianglePipeline(device, inputRoot.Get(), vertex, pixel, target);
    return inputPipeline && outputPipeline;
}

struct FilterChain::Impl {
    struct Extent {
        uint32_t sourceWidth = 0, sourceHeight = 0, viewWidth = 0, viewHeight = 0, lines = 0;
        bool operator==(const Extent&) const = default;
    };
    struct Target { std::array<ComPtr<ID3D12Resource>, 2> texture; uint32_t width = 1, height = 1; UINT rtv = 0; };

    ComPtr<ID3D12Device> device;
    FilterSelection selection;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t hdrMode = 0;
    float white = 203;
    bool newParameters = false;
    std::atomic<FilterState> state{FilterState::Off};

    // Background preparation.
    std::thread worker;
    std::atomic<bool> cancel{false}, finished{false};
    std::unique_ptr<Prepared> pending;
    bool clearRequested = false;

    // In use by the presentation queue.
    std::unique_ptr<Prepared> active;
    Extent extent;
    uint32_t slots = 0;
    std::vector<Target> targets;                       // every pass; the last one only for its feedback
    std::vector<ComPtr<ID3D12Resource>> originals;     // ring: current and older inputs
    uint32_t originalWidth = 1, originalHeight = 1, originalRtv = 0;
    ComPtr<ID3D12Resource> hdrPicture;                 // HDR: what the window showed before the filter
    ComPtr<ID3D12Resource> captured;
    uint32_t captureWidth = 0, captureHeight = 0;
    ViewStage views;
    ComPtr<ID3D12DescriptorHeap> srvs, rtvs, captureRtv;
    ComPtr<ID3D12Resource> constants;
    uint8_t* constantMemory = nullptr;
    UINT srvStep = 0, rtvStep = 0;
    uint64_t frame = 0;
    bool sized = false;
    std::chrono::steady_clock::time_point started;

    void stopWorker() {
        cancel = true;
        if (worker.joinable()) worker.join();
        cancel = false; finished = false; pending.reset();
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT index) const { return {rtvs->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(index) * rtvStep}; }
    uint32_t inputLines(const Extent& e) const {
        if (selection.lines == 1) return e.sourceHeight;
        if (selection.lines) return std::min(selection.lines, e.sourceHeight);
        if (!active || !FilterLibrary::wantsLowResolution(active->filter->category)) return e.sourceHeight;
        if (e.sourceHeight <= 288 || uint64_t(e.sourceHeight) * 3 <= e.viewHeight) return e.sourceHeight;   // already a small picture
        // Scanlines and masks need about four output lines for each input line.
        return std::clamp(e.viewHeight / 4, std::min(120u, e.sourceHeight), e.sourceHeight);
    }
    void clearSized() {
        targets.clear(); originals.clear(); hdrPicture.Reset(); captured.Reset(); captureRtv.Reset(); captureWidth = captureHeight = 0; views.reset(); srvs.Reset(); rtvs.Reset(); constants.Reset(); constantMemory = nullptr; sized = false;
    }
    bool resize(const Extent& e, uint32_t commandSlots);
    void fillSizes(const Extent& e);
    // inputRoot and one of its pipelines bound; two descriptors from `at`.
    void convert(ID3D12GraphicsCommandList* list, UINT at, ID3D12Resource* from, DXGI_FORMAT fromFormat, uint32_t fromWidth, uint32_t fromHeight,
                 float width, float height, int mode, float x = 0, float y = 0) {
        const auto cpu = srvs->GetCPUDescriptorHandleForHeapStart();
        views.srv(from, fromFormat, {cpu.ptr + SIZE_T(at) * srvStep});
        views.srv(mode >= 5 ? hdrPicture.Get() : nullptr, format, {cpu.ptr + SIZE_T(at + 1) * srvStep});
        struct { float sizes[4]; int mode; float whiteNits, peak, unused, corner[2]; } values{
            {float(fromWidth), float(fromHeight), width, height}, mode, white, 2000.0f, 0, {x, y}};
        list->SetGraphicsRoot32BitConstants(0, 10, &values, 0);
        list->SetGraphicsRootDescriptorTable(1, {srvs->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(at) * srvStep});
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
    }
    uint32_t perSlot() const { return active->descriptors + 6; }   // input, output and capture take two each
};

bool FilterChain::Impl::resize(const Extent& e, uint32_t commandSlots) {
    clearSized();
    extent = e; slots = std::max(commandSlots, 1u); frame = 0; started = std::chrono::steady_clock::now();
    auto& f = *active;
    originalHeight = std::clamp(inputLines(e), 1u, kMaxSize);
    originalWidth = std::clamp(uint32_t(std::lround(double(e.sourceWidth) * originalHeight / e.sourceHeight)), 1u, kMaxSize);
    srvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    rtvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, slots * perSlot(), D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvs))) || !views.initialize(device.Get(), 64)) return false;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, UINT(f.passes.size()) * 2 + f.history + 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs)))) return false;
    constants = uploadBuffer(device.Get(), std::max<uint64_t>(256, uint64_t(f.constantBytes) * slots));
    if (!constants || FAILED(constants->Map(0, nullptr, reinterpret_cast<void**>(&constantMemory)))) return false;

    constexpr auto rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    UINT next = 0;
    originalRtv = next;
    for (uint32_t i = 0; i <= f.history; ++i) {
        originals.push_back(texture(device.Get(), originalWidth, originalHeight, f.inputFormat, true, rest));
        if (!originals.back()) return false;
        device->CreateRenderTargetView(originals.back().Get(), nullptr, rtv(next++));
    }
    targets.resize(f.passes.size());
    uint32_t sourceWidth = originalWidth, sourceHeight = originalHeight;
    for (size_t i = 0; i < f.passes.size(); ++i) {
        const auto& pass = f.passes[i];
        auto& t = targets[i];
        const bool last = i + 1 == f.passes.size();
        const auto axis = [&](const char* suffix, uint32_t source, uint32_t view) -> uint32_t {
            const auto* type = option(*pass.options, "scale_type");
            if (!type) type = option(*pass.options, std::string("scale_type_") + suffix);
            const auto* scale = option(*pass.options, "scale");
            if (!scale) scale = option(*pass.options, std::string("scale_") + suffix);
            const double factor = scale ? std::atof(scale->c_str()) : 1.0;
            const double size = type && *type == "viewport" ? view * factor : type && *type == "absolute" ? factor : source * factor;
            return uint32_t(std::clamp(size, 1.0, double(kMaxSize)));
        };
        t.width = last ? e.viewWidth : axis("x", sourceWidth, e.viewWidth);
        t.height = last ? e.viewHeight : axis("y", sourceHeight, e.viewHeight);
        t.rtv = next; next += 2;
        for (unsigned k = 0; k < (f.feedback[i] ? 2u : 1u); ++k) {
            t.texture[k] = texture(device.Get(), t.width, t.height, pass.format, true, rest);
            if (!t.texture[k]) return false;
            device->CreateRenderTargetView(t.texture[k].Get(), nullptr, rtv(t.rtv + k));
        }
        sourceWidth = t.width; sourceHeight = t.height;
    }
    if (hdrMode) {
        hdrPicture = texture(device.Get(), e.viewWidth, e.viewHeight, format, false, rest);
        if (!hdrPicture) return false;
    }
    fillSizes(e);
    sized = true;
    log::info("filter", std::format("{}: {} passes, input {}x{} of {}x{}, output {}x{}, history {}", f.id, f.passes.size(), originalWidth, originalHeight,
        e.sourceWidth, e.sourceHeight, e.viewWidth, e.viewHeight, f.history));
    return true;
}

// Values that only change with the size: RetroArch's built-in uniforms.
void FilterChain::Impl::fillSizes(const Extent& e) {
    auto& f = *active;
    for (uint32_t i = 0; i < f.passes.size(); ++i) {
        auto& pass = f.passes[i];
        for (const auto& p : pass.shader->params) {
            auto* to = pass.constants[p.buffer == 0 ? 0 : 1].data() + p.offset;
            if (p.size == 64 && p.name == "MVP") {
                static constexpr float mvp[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, -1, -1, 0, 1};
                std::memcpy(to, mvp, 64);
            } else if (p.size == 16) {
                uint32_t w = 0, h = 0;
                const auto passSize = [&](uint32_t index) { if (index < targets.size()) { w = targets[index].width; h = targets[index].height; } };
                if (p.name == "SourceSize") { w = i ? targets[i - 1].width : originalWidth; h = i ? targets[i - 1].height : originalHeight; }
                else if (p.name == "OutputSize") passSize(i);
                else if (p.name == "FinalViewportSize") { w = e.viewWidth; h = e.viewHeight; }
                else if (p.name == "OriginalSize" || p.name == "OriginalFeedbackSize" || numbered(p.name, "OriginalHistorySize")) { w = originalWidth; h = originalHeight; }
                else if (const auto n = numbered(p.name, "PassOutputSize")) passSize(*n);
                else if (const auto m = numbered(p.name, "PassFeedbackSize")) passSize(*m);
                else if (p.name.ends_with("Size")) {
                    auto name = p.name.substr(0, p.name.size() - 4);
                    for (const auto& image : f.images) if (image.name == name) { w = image.width; h = image.height; }
                    if (!w && !f.aliases.contains(name) && name.ends_with("Feedback")) name.resize(name.size() - 8);
                    if (const auto it = f.aliases.find(name); !w && it != f.aliases.end()) passSize(it->second);
                }
                if (w && h) { float size[4]; writeSize(size, w, h); std::memcpy(to, size, 16); }
            } else if (p.size == 4) {
                const auto integer = [&](int32_t v) { std::memcpy(to, &v, 4); };
                const auto real = [&](float v) { std::memcpy(to, &v, 4); };
                if (p.name == "FrameDirection" || p.name == "CurrentSubFrame" || p.name == "TotalSubFrames") integer(1);
                else if (p.name == "FrameTimeDelta") integer(16667);
                else if (p.name == "OriginalFPS") real(60.0f);
                else if (p.name == "OriginalAspect" || p.name == "OriginalAspectRotated") real(float(e.sourceWidth) / float(e.sourceHeight));
            }
        }
    }
}

FilterChain::FilterChain() : p_(std::make_unique<Impl>()) {}
FilterChain::~FilterChain() { p_->stopWorker(); }

bool FilterChain::select(ID3D12Device* device, const FilterSelection& selection, DXGI_FORMAT target, uint32_t hdrMode) {
    auto& p = *p_;
    if (p.device.Get() == device && p.selection == selection && p.format == target && p.hdrMode == hdrMode) return false;
    const bool same = p.device.Get() == device && p.format == target && p.hdrMode == hdrMode && p.selection.id == selection.id;
    p.selection = selection;
    p.newParameters = true;
    if (same) return true;                   // lines: commit() resizes; parameters: render() applies them
    p.stopWorker();
    // Another device or format: the old objects cannot be used any more.
    if (p.device.Get() != device || p.format != target || p.hdrMode != hdrMode) { p.clearRequested = false; p.clearSized(); p.active.reset(); }
    p.device = device; p.format = target; p.hdrMode = hdrMode;
    if (selection.id.empty()) { p.clearRequested = p.active != nullptr; p.state = FilterState::Off; return true; }
    p.clearRequested = false;
    const auto* filter = FilterLibrary::instance().find(selection.id);
    if (!filter) {
        log::warn("filter", "unknown filter " + selection.id);
        p.clearRequested = p.active != nullptr; p.state = FilterState::Failed;
        return true;
    }
    p.state = FilterState::Loading;
    p.worker = std::thread([&p, filter, target, hdrMode, held = ComPtr<ID3D12Device>(device)] {
        const auto begin = std::chrono::steady_clock::now();
        auto prepared = std::make_unique<Prepared>();
        const bool ok = prepared->create(held.Get(), *filter, target, hdrMode != 0, p.cancel);
        if (p.cancel) return;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        if (ok) { p.pending = std::move(prepared); log::info("filter", std::format("{} loaded in {:.0f} ms", filter->id(), ms)); }
        else p.state = FilterState::Failed;
        p.finished = true;
    });
    return true;
}

bool FilterChain::needsCommit(uint32_t sw, uint32_t sh, uint32_t vw, uint32_t vh) const {
    const auto& p = *p_;
    if (p.finished || p.clearRequested) return true;
    return p.active && sw && sh && vw && vh && vw <= kMaxSize && vh <= kMaxSize && (!p.sized || p.extent != Impl::Extent{sw, sh, vw, vh, p.selection.lines});
}
bool FilterChain::commit(uint32_t sw, uint32_t sh, uint32_t vw, uint32_t vh, uint32_t commandSlots) {
    auto& p = *p_;
    if (p.clearRequested) { p.clearSized(); p.active.reset(); p.clearRequested = false; }
    if (p.finished) {
        if (p.worker.joinable()) p.worker.join();
        p.finished = false;
        p.clearSized();
        p.active = std::move(p.pending);   // empty after a failure
        p.newParameters = true;
    }
    if (!p.active || !sw || !sh || !vw || !vh || vw > kMaxSize || vh > kMaxSize) return false;
    const Impl::Extent wanted{sw, sh, vw, vh, p.selection.lines};
    if (p.sized && p.extent == wanted) return true;
    if (!p.resize(wanted, commandSlots)) {
        log::error("filter", std::format("{}: not enough memory for {}x{}", p.active->id, vw, vh));
        p.clearSized(); p.active.reset(); p.state = FilterState::Failed;
        return false;
    }
    p.state = FilterState::Active;
    return true;
}
bool FilterChain::ready() const { return p_->active && p_->sized && !p_->clearRequested; }
FilterState FilterChain::state() const { return p_->state; }

bool FilterChain::render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, DXGI_FORMAT sourceFormat,
                         ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t targetWidth, uint32_t targetHeight,
                         float x, float y, uint32_t width, uint32_t height, bool keep) {
    auto& p = *p_;
    if (!ready() || commandSlot >= p.slots || width != p.extent.viewWidth || height != p.extent.viewHeight) return false;
    auto& f = *p.active;
    constexpr auto rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    const auto flush = [&] { if (!barriers.empty()) list->ResourceBarrier(UINT(barriers.size()), barriers.data()); barriers.clear(); };
    // Another filter may still be loading with its own parameters.
    if (p.newParameters && f.id == p.selection.id) { f.setParameters(p.selection.params); p.fillSizes(p.extent); p.newParameters = false; }
    if (!f.imagesReady) {
        for (auto& image : f.images) {
            D3D12_TEXTURE_COPY_LOCATION to{image.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, from{image.upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
            from.PlacedFootprint = image.footprint;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            barriers.push_back(transition(image.texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, rest));
        }
        flush();
        f.imagesReady = true;
    }
    ID3D12DescriptorHeap* heaps[] = {p.srvs.Get()};
    list->SetDescriptorHeaps(1, heaps);
    const auto cpu = p.srvs->GetCPUDescriptorHandleForHeapStart();
    const auto gpu = p.srvs->GetGPUDescriptorHandleForHeapStart();
    UINT slot = commandSlot * p.perSlot();
    const auto view = [&](ID3D12Resource* resource, DXGI_FORMAT format, UINT at) {
        p.views.srv(resource, format, {cpu.ptr + SIZE_T(at) * p.srvStep});
    };
    // The visible part of the picture, copied from what the target shows now.
    const auto copyShown = [&](ID3D12Resource* to) {
        const LONG left = LONG(std::lround(x)), top = LONG(std::lround(y));
        const LONG x0 = std::max(left, 0L), y0 = std::max(top, 0L);
        const LONG x1 = std::min(left + LONG(width), LONG(targetWidth)), y1 = std::min(top + LONG(height), LONG(targetHeight));
        if (x1 <= x0 || y1 <= y0) return;
        barriers.push_back(transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE));
        barriers.push_back(transition(to, rest, D3D12_RESOURCE_STATE_COPY_DEST)); flush();
        const D3D12_TEXTURE_COPY_LOCATION dst{to, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}}, src{target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        const D3D12_BOX box{UINT(x0), UINT(y0), 0, UINT(x1), UINT(y1), 1};
        list->CopyTextureRegion(&dst, UINT(x0 - left), UINT(y0 - top), 0, &src, &box);
        barriers.push_back(transition(target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET));
        barriers.push_back(transition(to, D3D12_RESOURCE_STATE_COPY_DEST, rest)); flush();
    };

    // Input of the chain.
    const uint32_t ring = uint32_t(p.originals.size()), current = uint32_t(p.frame % ring);
    auto* original = p.originals[current].Get();
    uint32_t readWidth = p.extent.sourceWidth, readHeight = p.extent.sourceHeight;
    if (p.hdrMode) {
        copyShown(p.hdrPicture.Get());
        source = p.hdrPicture.Get(); sourceFormat = p.format; readWidth = width; readHeight = height;
    }
    barriers.push_back(transition(original, rest, D3D12_RESOURCE_STATE_RENDER_TARGET)); flush();
    auto to = p.rtv(p.originalRtv + current);
    list->OMSetRenderTargets(1, &to, FALSE, nullptr);
    setArea(list, 0, 0, float(p.originalWidth), float(p.originalHeight), p.originalWidth, p.originalHeight);
    list->SetGraphicsRootSignature(f.inputRoot.Get()); list->SetPipelineState(f.inputPipeline.Get());
    p.convert(list, slot, source, sourceFormat, readWidth, readHeight, float(p.originalWidth), float(p.originalHeight), p.hdrMode == 2 ? 1 : p.hdrMode ? 2 : 0);
    barriers.push_back(transition(original, D3D12_RESOURCE_STATE_RENDER_TARGET, rest)); flush();
    slot += 6;

    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const D3D12_VERTEX_BUFFER_VIEW quad{f.vertices->GetGPUVirtualAddress(), 96, 24};
    list->IASetVertexBuffers(0, 1, &quad);
    // The library's animations are written for 60 frames per second.
    const auto clock = uint32_t(std::chrono::duration<double>(std::chrono::steady_clock::now() - p.started).count() * 60.0);
    const unsigned now = unsigned(p.frame & 1);
    // The last pass draws straight into the window unless somebody reads its result.
    const bool composed = p.hdrMode || keep || f.feedback.back();
    for (uint32_t i = 0; i < f.passes.size(); ++i) {
        auto& pass = f.passes[i];
        auto& out = p.targets[i];
        const bool last = i + 1 == f.passes.size();
        for (UINT k = 0; k < pass.slots; ++k) view(nullptr, kColor, slot + k);
        for (const auto& b : pass.bindings) {
            ID3D12Resource* resource = nullptr;
            DXGI_FORMAT format = kColor;
            switch (b.kind) {
            case Binding::Original: resource = p.originals[(current + ring - std::min(b.index, ring - 1)) % ring].Get(); format = f.inputFormat; break;
            case Binding::Output: resource = p.targets[b.index].texture[f.feedback[b.index] ? now : 0].Get(); format = f.passes[b.index].format; break;
            case Binding::Feedback:
                resource = p.targets[b.index].texture[1 - now].Get(); format = f.passes[b.index].format; break;
            case Binding::Image: resource = f.images[b.index].texture.Get(); break;
            case Binding::Empty: break;
            }
            if (resource) view(resource, format, slot + b.slot);
        }
        for (const auto& c : pass.shader->params)
            if (c.size == 4 && c.name == "FrameCount") {
                const uint32_t value = pass.frameModulo ? clock % pass.frameModulo : clock;
                std::memcpy(pass.constants[c.buffer == 0 ? 0 : 1].data() + c.offset, &value, 4);
            }
        list->SetGraphicsRootSignature(pass.root.Get()); list->SetPipelineState(pass.pipeline.Get());
        for (UINT b = 0; b < 2; ++b) {
            if (pass.constants[b].empty()) continue;
            const uint64_t at = uint64_t(commandSlot) * f.constantBytes + pass.constantOffset[b];
            std::memcpy(p.constantMemory + at, pass.constants[b].data(), pass.constants[b].size());
            list->SetGraphicsRootConstantBufferView(b, p.constants->GetGPUVirtualAddress() + at);
        }
        if (pass.slots) list->SetGraphicsRootDescriptorTable(2, {gpu.ptr + uint64_t(slot) * p.srvStep});
        slot += pass.slots;
        ID3D12Resource* written = nullptr;
        if (last && !composed) {
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            setArea(list, x, y, float(width), float(height), targetWidth, targetHeight);
        } else {
            const unsigned k = f.feedback[i] ? now : 0;
            written = out.texture[k].Get();
            barriers.push_back(transition(written, rest, D3D12_RESOURCE_STATE_RENDER_TARGET)); flush();
            to = p.rtv(out.rtv + k);
            list->OMSetRenderTargets(1, &to, FALSE, nullptr);
            setArea(list, 0, 0, float(out.width), float(out.height), out.width, out.height);
        }
        list->DrawInstanced(4, 1, 0, 0);
        if (written) { barriers.push_back(transition(written, D3D12_RESOURCE_STATE_RENDER_TARGET, rest)); flush(); }
    }
    if (composed) {
        list->SetGraphicsRootSignature(f.inputRoot.Get()); list->SetPipelineState(f.outputPipeline.Get());
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        setArea(list, x, y, float(width), float(height), targetWidth, targetHeight);
        p.convert(list, commandSlot * p.perSlot() + 2, p.targets.back().texture[f.feedback.back() ? now : 0].Get(), f.passes.back().format,
                  width, height, float(width), float(height), p.hdrMode == 2 ? 5 : p.hdrMode ? 6 : 0, x, y);
    }
    ++p.frame;
    return true;
}

void FilterChain::setWhite(float nits) { p_->white = nits; }
bool FilterChain::needsCapture(uint32_t width, uint32_t height) const { return p_->captureWidth != width || p_->captureHeight != height; }
bool FilterChain::createCapture(uint32_t width, uint32_t height) {
    auto& p = *p_;
    p.captured.Reset(); p.captureRtv.Reset(); p.captureWidth = p.captureHeight = 0;
    if (!ready() || !width || !height) return false;
    const D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    auto created = texture(p.device.Get(), width, height, p.format, true, D3D12_RESOURCE_STATE_COMMON);
    if (!created || FAILED(p.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.captureRtv)))) return false;
    p.device->CreateRenderTargetView(created.Get(), nullptr, p.captureRtv->GetCPUDescriptorHandleForHeapStart());
    p.captured = std::move(created); p.captureWidth = width; p.captureHeight = height;
    return true;
}
ID3D12Resource* FilterChain::capture(ID3D12GraphicsCommandList* list, uint32_t commandSlot) {
    auto& p = *p_;
    if (!ready() || !p.captured || !p.frame) return nullptr;
    auto& f = *p.active;
    auto b = transition(p.captured.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ResourceBarrier(1, &b);
    const auto rtv = p.captureRtv->GetCPUDescriptorHandleForHeapStart();
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    setArea(list, 0, 0, float(p.captureWidth), float(p.captureHeight), p.captureWidth, p.captureHeight);
    ID3D12DescriptorHeap* heaps[] = {p.srvs.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(f.inputRoot.Get()); list->SetPipelineState(f.outputPipeline.Get());
    p.convert(list, commandSlot * p.perSlot() + 4, p.targets.back().texture[f.feedback.back() ? unsigned((p.frame - 1) & 1) : 0].Get(), f.passes.back().format,
              p.extent.viewWidth, p.extent.viewHeight, float(p.captureWidth), float(p.captureHeight), p.hdrMode == 2 ? 5 : p.hdrMode ? 6 : 0);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    return p.captured.Get();
}

void FilterChain::shutdown() {
    auto& p = *p_;
    p.stopWorker();
    p.clearSized(); p.active.reset(); p.clearRequested = false;
    p.selection = {}; p.device.Reset(); p.format = DXGI_FORMAT_UNKNOWN; p.hdrMode = 0; p.state = FilterState::Off;
}
}
