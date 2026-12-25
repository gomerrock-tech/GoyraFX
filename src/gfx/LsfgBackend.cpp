// SPDX-License-Identifier: GPL-3.0-only
// Pass order, bindings and constants follow lsfg-vk by PancakeTAS
// (commit 218820e, 2026-04-25, GPL-3.0-or-later); see LsfgBackend.h.
#include "veyra/gfx/LsfgBackend.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include <windows.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace veyra::gfx {
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {
struct ShaderSpec { uint16_t id; uint8_t srv, uav, samplers; bool constants, white; };
// Indices into the shader table; the performance set lives 23 resources later.
enum Shader : unsigned {
    kMipmaps, kGenerate,
    kGamma0, kDeltaMask, kGamma1, kGamma2, kGamma3, kGamma4,
    kDelta1, kDelta2, kDelta3, kDelta4,
    kAlpha0, kAlpha1, kAlpha2, kAlpha3,
    kDelta6, kDelta7, kDelta8, kDelta9,
    kBeta0, kBeta1, kBeta2, kBeta3, kBeta4, kShaderCount
};
constexpr unsigned kPerformanceOffset = 23;
// white: sampler s0 has a white border instead of a black one.
constexpr std::array<ShaderSpec, kShaderCount> kQuality{{
    {255, 1, 7, 1, true, false}, {256, 5, 1, 2, true, false},
    {257, 9, 3, 2, true, true}, {258, 10, 2, 2, true, true},
    {259, 3, 4, 1, false, false}, {260, 4, 4, 1, false, false}, {261, 4, 4, 1, false, false}, {262, 6, 1, 2, true, false},
    {263, 3, 4, 1, false, false}, {264, 4, 4, 1, false, false}, {265, 4, 4, 1, false, false}, {266, 6, 1, 2, true, false},
    {267, 1, 2, 1, false, false}, {268, 2, 2, 1, false, false}, {269, 2, 4, 1, false, false}, {270, 4, 4, 1, false, false},
    {271, 2, 2, 1, false, false}, {272, 2, 2, 1, false, false}, {273, 2, 2, 1, false, false}, {274, 3, 1, 2, true, false},
    {275, 12, 2, 1, false, true}, {276, 2, 2, 1, false, false}, {277, 2, 2, 1, false, false}, {278, 2, 2, 1, false, false}, {279, 2, 6, 1, true, false},
}};
constexpr std::array<ShaderSpec, kShaderCount> kPerformance{{
    {255, 1, 7, 1, true, false}, {256, 5, 1, 2, true, false},
    {257, 5, 3, 2, true, true}, {258, 6, 1, 2, true, true},
    {259, 3, 2, 1, false, false}, {260, 2, 2, 1, false, false}, {261, 2, 2, 1, false, false}, {262, 4, 1, 2, true, false},
    {263, 3, 2, 1, false, false}, {264, 2, 2, 1, false, false}, {265, 2, 2, 1, false, false}, {266, 4, 1, 2, true, false},
    {267, 1, 1, 1, false, false}, {268, 1, 1, 1, false, false}, {269, 1, 2, 1, false, false}, {270, 2, 2, 1, false, false},
    {271, 1, 1, 1, false, false}, {272, 1, 1, 1, false, false}, {273, 1, 1, 1, false, false}, {274, 2, 1, 2, true, false},
    {275, 6, 2, 1, false, true}, {276, 2, 2, 1, false, false}, {277, 2, 2, 1, false, false}, {278, 2, 2, 1, false, false}, {279, 2, 6, 1, true, false},
}};
constexpr unsigned resourceId(const ShaderSpec& s, bool performance) {
    return s.id + (performance && s.id > 256 ? kPerformanceOffset : 0u);
}

// Matches the constant buffer b0 of the LSFG 3 shaders.
struct Constants {
    uint32_t inputOffset[2];
    uint32_t firstIter, firstIterS;
    uint32_t advancedColorKind, hdrSupport;
    float resolutionInvScale, timestamp, uiThreshold;
    uint32_t pad[3];
};
constexpr uint64_t kConstantStride = 256;
constexpr unsigned kMaxOutputs = 16;

// Declared bindings of a DXBC compute shader, read from its SHEX chunk.
struct Layout { unsigned srv = 0, uav = 0, samplers = 0, constants = 0; bool contiguous = true, ok = false; };
Layout readLayout(const uint8_t* data, size_t size) {
    Layout out;
    auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= size) std::memcpy(&v, data + at, 4); return v; };
    if (size < 32 || std::memcmp(data, "DXBC", 4) != 0) return out;
    const uint32_t chunks = u32(28);
    if (chunks > 32) return out;
    for (uint32_t c = 0; c < chunks; ++c) {
        const size_t at = u32(32 + size_t(c) * 4);
        if (at + 8 > size || std::memcmp(data + at, "SHEX", 4) != 0) continue;
        const size_t words = u32(at + 4) / 4, base = at + 8;
        if (words < 2 || base + words * 4 > size || u32(base) != 0x00050050u) return out; // cs_5_0
        for (size_t i = 2; i < words;) {
            const uint32_t token = u32(base + i * 4), op = token & 0x7FFu;
            const uint32_t reg = u32(base + (i + 2) * 4);
            size_t length = op == 53 ? u32(base + (i + 1) * 4) : (token >> 24) & 0x7Fu;
            if (op == 88) { out.contiguous &= reg == out.srv; ++out.srv; }
            else if (op == 90) { out.contiguous &= reg == out.samplers; ++out.samplers; }
            else if (op == 89) { out.contiguous &= reg == out.constants; ++out.constants; }
            else if (op == 156) { out.contiguous &= reg == out.uav; ++out.uav; }
            else if (op == 157 || op == 158 || op == 161 || op == 162) out.contiguous = false;
            i += std::max<size_t>(length, 1);
        }
        out.ok = true;
        return out;
    }
    return out;
}

// The library is mapped as data: none of its code runs.
class Library {
public:
    explicit Library(const fs::path& path)
        : module_(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {}
    ~Library() { if (module_) FreeLibrary(module_); }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    explicit operator bool() const { return module_ != nullptr; }
    D3D12_SHADER_BYTECODE shader(unsigned id) const {
        const HRSRC found = FindResourceW(module_, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
        const HGLOBAL loaded = found ? LoadResource(module_, found) : nullptr;
        const void* bytes = loaded ? LockResource(loaded) : nullptr;
        return {bytes, bytes ? SizeofResource(module_, found) : 0u};
    }
    bool complete(std::string& why) const {
        for (const bool performance : {false, true})
            for (const auto& s : performance ? kPerformance : kQuality) {
                const unsigned id = resourceId(s, performance);
                const auto code = shader(id);
                const auto l = code.pShaderBytecode ? readLayout(static_cast<const uint8_t*>(code.pShaderBytecode), code.BytecodeLength) : Layout{};
                if (!l.ok || !l.contiguous || l.srv != s.srv || l.uav != s.uav || l.samplers != s.samplers || l.constants != (s.constants ? 1u : 0u)) {
                    why = std::format("shader {} is missing or has another layout (t={} u={} s={} b={})", id, l.srv, l.uav, l.samplers, l.constants);
                    return false;
                }
            }
        return true;
    }
private:
    HMODULE module_ = nullptr;
};

std::wstring wide(const std::string& utf8) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
    std::wstring out(size_t(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), out.data(), n);
    return out;
}
std::wstring registryString(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t text[1024]{};
    DWORD bytes = sizeof(text);
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, text, &bytes) != ERROR_SUCCESS) return {};
    return text;
}
bool isFile(const fs::path& path) { std::error_code ec; return !path.empty() && fs::is_regular_file(path, ec); }

// "path" entries of steamapps/libraryfolders.vdf (backslashes are doubled there).
std::vector<fs::path> steamLibraries(const fs::path& steam) {
    std::vector<fs::path> out{steam};
    std::ifstream file(steam / L"steamapps" / L"libraryfolders.vdf", std::ios::binary);
    std::string line;
    while (out.size() < 64 && std::getline(file, line)) {
        const auto key = line.find("\"path\"");
        if (key == std::string::npos) continue;
        const auto open = line.find('"', key + 6);
        const auto close = open == std::string::npos ? open : line.find('"', open + 1);
        if (close == std::string::npos) continue;
        std::string value;
        for (size_t i = open + 1; i < close; ++i) {
            if (line[i] == '\\' && i + 1 < close && line[i + 1] == '\\') ++i;
            value.push_back(line[i]);
        }
        out.emplace_back(wide(value));
    }
    return out;
}
constexpr uint32_t groups(uint32_t size, uint32_t group) { return (size + group - 1) / group; }
}

fs::path LsfgBackend::findLibrary() {
    {
        std::ifstream file(runtime::localDataDirectory() / L"lossless-scaling.txt", std::ios::binary);
        std::string line;
        if (std::getline(file, line)) {
            if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '"')) line.pop_back();
            while (!line.empty() && (line.front() == ' ' || line.front() == '"')) line.erase(0, 1);
            fs::path chosen(wide(line));
            if (chosen.is_absolute()) {
                std::error_code ec;
                if (fs::is_directory(chosen, ec)) chosen /= L"Lossless.dll";
                if (isFile(chosen)) return chosen;
            }
        }
    }
    std::vector<fs::path> roots;
    for (const auto& text : {registryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"),
                             registryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath")})
        if (!text.empty()) roots.emplace_back(text);
    for (const auto& root : roots)
        for (const auto& library : steamLibraries(root)) {
            auto path = (library / L"steamapps" / L"common" / L"Lossless Scaling" / L"Lossless.dll").lexically_normal();
            path.make_preferred();
            if (isFile(path)) return path;
        }
    return {};
}

bool LsfgBackend::runtimeInstalled() {
    // Polled by the UI: the file is only read again when it changes.
    static std::mutex mutex;
    static fs::path checked;
    static fs::file_time_type stamp{};
    static bool valid = false;
    std::lock_guard lock(mutex);
    const auto path = findLibrary();
    if (path.empty()) { checked.clear(); return false; }
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (path == checked && !ec && time == stamp) return valid;
    checked = path; stamp = time; valid = false;
    const Library library(path);
    std::string why = "the file cannot be opened";
    valid = library && library.complete(why);
    if (valid) log::info("lsfg", std::format("Lossless Scaling found at {}", runtime::pathUtf8(path)));
    else log::warn("lsfg", std::format("{} is not usable: {}", runtime::pathUtf8(path), why));
    return valid;
}

float LsfgBackend::automaticFlowScale(uint32_t height) {
    return height <= 1200 ? 1.0f : height <= 1600 ? 0.75f : 0.5f;
}
uint64_t LsfgBackend::estimatedVramBytes(uint32_t width, uint32_t height) {
    const double scale = automaticFlowScale(height), pixels = double(width) * height;
    return uint64_t(pixels * scale * scale * 26.0 + pixels * 8.0) + (16ull << 20);
}

struct LsfgBackend::Impl {
    struct Image {
        ComPtr<ID3D12Resource> resource;
        uint32_t width = 0, height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    using Images = std::vector<Image*>;
    enum class Cb { None, Shared, Subframe };
    struct Pass { unsigned shader = 0; Images in, out; Cb cb = Cb::None; uint32_t x = 1, y = 1; UINT table = 0; };
    struct Pipeline { ComPtr<ID3D12RootSignature> root; ComPtr<ID3D12PipelineState> state; };

    ID3D12Device* device = nullptr;
    uint32_t width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    unsigned multiplier = 2;
    const std::array<ShaderSpec, kShaderCount>* specs = &kQuality;
    std::array<Pipeline, kShaderCount> pipelines;
    std::vector<std::unique_ptr<Image>> images;
    ComPtr<ID3D12DescriptorHeap> heap, staging;
    UINT increment = 0, used = 0, capacity = 0;
    ComPtr<ID3D12Resource> constants;
    std::array<Image*, 2> history{};
    // Analysis of a frame, by position in the 2- and 3-frame feature histories.
    std::array<Pass, 2> mipmaps;
    std::vector<Pass> alpha;                                  // same for every frame
    std::array<std::vector<Pass>, 7> features;                // per level, per history slot
    std::array<Pass, 3> beta0;
    std::vector<Pass> beta;
    struct Step { std::vector<Pass> byHistory; std::vector<Pass> fixed; };
    std::vector<Step> synthesis;                              // coarse to fine
    std::array<Pass, 2> generate;                             // SRV table only
    std::unordered_map<ID3D12Resource*, UINT> outputs;
    UINT outputBase = 0;
    uint64_t frame = 0;          // index of the next capture
    bool haveFrame = false, havePrevious = false, blackCleared = false, ok = false;
    Image* black = nullptr;
    UINT blackUav = 0;

    Image* image(uint32_t w, uint32_t h, DXGI_FORMAT f = DXGI_FORMAT_R8G8B8A8_UNORM, bool writable = true) {
        auto img = std::make_unique<Image>();
        img->width = std::max(w, 1u); img->height = std::max(h, 1u); img->format = f;
        const D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = img->width; rd.Height = img->height;
        rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = f; rd.SampleDesc.Count = 1;
        rd.Flags = writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&img->resource)))) {
            log::error("lsfg", std::format("texture {}x{} format {} failed", img->width, img->height, int(f)));
            return nullptr;
        }
        images.push_back(std::move(img));
        return images.back().get();
    }
    Images set(size_t count, uint32_t w, uint32_t h, DXGI_FORMAT f = DXGI_FORMAT_R8G8B8A8_UNORM) {
        Images out(count);
        for (auto& i : out) i = image(w, h, f);
        return out;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(ID3D12DescriptorHeap* h, UINT slot) const {
        return {h->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(slot) * increment};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(UINT slot) const {
        return {heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(slot) * increment};
    }
    // Views are written to a CPU heap and copied, as elsewhere in this renderer.
    void srv(const Image& i, UINT slot) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = i.format; d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(i.resource.Get(), &d, cpu(staging.Get(), slot));
        device->CopyDescriptorsSimple(1, cpu(heap.Get(), slot), cpu(staging.Get(), slot), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    void uav(ID3D12Resource* r, DXGI_FORMAT f, UINT slot) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = f; d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(r, nullptr, &d, cpu(staging.Get(), slot));
        device->CopyDescriptorsSimple(1, cpu(heap.Get(), slot), cpu(staging.Get(), slot), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    UINT reserve(size_t count) { const UINT at = used; used += UINT(count); return at; }
    bool bindPass(Pass& p, unsigned shader, Images in, Images out, Cb cb, uint32_t x, uint32_t y) {
        const auto& spec = (*specs)[shader];
        const bool generatePass = shader == kGenerate;
        if (in.size() != spec.srv || (!generatePass && out.size() != spec.uav) || (cb != Cb::None) != spec.constants) {
            log::error("lsfg", std::format("pass {} built with {} inputs and {} outputs", spec.id, in.size(), out.size()));
            return false;
        }
        for (const auto* i : in) if (!i) return false;
        for (const auto* i : out) if (!i) return false;
        p.shader = shader; p.in = std::move(in); p.out = std::move(out); p.cb = cb; p.x = std::max(x, 1u); p.y = std::max(y, 1u);
        p.table = reserve(p.in.size() + p.out.size());
        if (used > capacity) { log::error("lsfg", "descriptor heap too small"); return false; }
        UINT slot = p.table;
        for (const auto* i : p.in) srv(*i, slot++);
        for (const auto* i : p.out) uav(i->resource.Get(), i->format, slot++);
        return true;
    }
    bool createPipelines(const Library& library, bool performance) {
        for (unsigned s = 0; s < kShaderCount; ++s) {
            const auto& spec = (*specs)[s];
            const auto code = library.shader(resourceId(spec, performance));
            D3D12_DESCRIPTOR_RANGE ranges[2]{};
            ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, spec.srv, 0, 0, 0};
            ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, spec.uav, 0, 0, 0};
            D3D12_ROOT_PARAMETER params[3]{};
            for (int k = 0; k < 2; ++k) {
                params[k].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[k].DescriptorTable = {1, &ranges[k]};
            }
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            D3D12_STATIC_SAMPLER_DESC samplers[2]{};
            for (UINT k = 0; k < 2; ++k) {
                auto& d = samplers[k];
                d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
                d.AddressU = d.AddressV = d.AddressW = k ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_BORDER;
                d.BorderColor = !k && spec.white ? D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE : D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
                d.MaxLOD = D3D12_FLOAT32_MAX;
                d.ShaderRegister = k;
            }
            const D3D12_ROOT_SIGNATURE_DESC rs{spec.constants ? 3u : 2u, params, spec.samplers, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE};
            ComPtr<ID3DBlob> blob, errors;
            if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
                FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&pipelines[s].root)))) {
                log::error("lsfg", std::format("root signature of shader {} failed", spec.id));
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = pipelines[s].root.Get(); pd.CS = code;
            const HRESULT hr = device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pipelines[s].state));
            if (FAILED(hr)) {
                log::error("lsfg", std::format("pipeline of shader {} failed 0x{:08X}", resourceId(spec, performance), unsigned(hr)));
                return false;
            }
        }
        return true;
    }
    bool createConstants(float flowScale) {
        const uint64_t bytes = kConstantStride * (1 + slotCount());
        const D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        const D3D12_RESOURCE_DESC rd{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                     D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&constants)))) return false;
        uint8_t* mapped = nullptr;
        if (FAILED(constants->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
        std::memset(mapped, 0, size_t(bytes));
        Constants c{};
        c.resolutionInvScale = 1.0f / flowScale; c.timestamp = 0.5f; c.uiThreshold = 0.5f;
        std::memcpy(mapped, &c, sizeof(c));
        for (unsigned of = 2; of <= multiplier; ++of)
            for (unsigned sub = 1; sub < of; ++sub) {
                c.timestamp = float(sub) / float(of);
                std::memcpy(mapped + kConstantStride * constantIndex(sub, of), &c, sizeof(c));
            }
        constants->Unmap(0, nullptr);
        return true;
    }
    // Entry 0 is shared by the analysis; then every sub/of up to the multiplier.
    unsigned slotCount() const { return multiplier * (multiplier - 1) / 2; }
    static unsigned constantIndex(unsigned sub, unsigned of) { return 1 + (of - 2) * (of - 1) / 2 + sub - 1; }

    static bool to(std::vector<D3D12_RESOURCE_BARRIER>& barriers, Image& i, D3D12_RESOURCE_STATES state) {
        D3D12_RESOURCE_BARRIER b{};
        if (i.state == state) {
            if (state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) return false;
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = i.resource.Get();
        } else {
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = {i.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, i.state, state};
            i.state = state;
        }
        barriers.push_back(b);
        return true;
    }
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    void prepare(ID3D12GraphicsCommandList* list, const Pass& p) {
        barriers.clear();
        for (auto* i : p.in) to(barriers, *i, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        for (auto* i : p.out) to(barriers, *i, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!barriers.empty()) list->ResourceBarrier(UINT(barriers.size()), barriers.data());
        list->SetComputeRootSignature(pipelines[p.shader].root.Get());
        list->SetPipelineState(pipelines[p.shader].state.Get());
        list->SetComputeRootDescriptorTable(0, gpu(p.table));
    }
    void run(ID3D12GraphicsCommandList* list, const Pass& p, unsigned constant = 0) {
        prepare(list, p);
        list->SetComputeRootDescriptorTable(1, gpu(p.table + UINT(p.in.size())));
        if (p.cb != Cb::None)
            list->SetComputeRootConstantBufferView(2, constants->GetGPUVirtualAddress() + kConstantStride * (p.cb == Cb::Subframe ? constant : 0u));
        list->Dispatch(p.x, p.y, 1);
    }
    void begin(ID3D12GraphicsCommandList* list) {
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
    }
    bool build(float flowScale);
};

namespace {
template <class T> std::vector<T*> joined(std::initializer_list<std::vector<T*>> parts) {
    std::vector<T*> out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
}

bool LsfgBackend::Impl::build(float flowScale) {
    const size_t m = specs == &kPerformance ? 1 : 2;
    const auto rgba16 = DXGI_FORMAT_R16G16B16A16_FLOAT, r8 = DXGI_FORMAT_R8_UNORM;
    const uint32_t fw = std::max(uint32_t(float(width) * flowScale), 64u), fh = std::max(uint32_t(float(height) * flowScale), 64u);
    for (auto& h : history) if (!(h = image(width, height, format, false))) return false;
    if (!(black = image(4, 4))) return false;
    blackUav = reserve(1);
    uav(black->resource.Get(), black->format, blackUav);

    // Luminance pyramid.
    Images mips(7);
    for (uint32_t i = 0; i < 7; ++i) mips[i] = image(fw >> i, fh >> i, r8);
    for (size_t i = 0; i < 2; ++i)
        if (!bindPass(mipmaps[i], kMipmaps, {history[i]}, mips, Cb::Shared, groups(fw, 64), groups(fh, 64))) return false;

    // Features of each level, kept for two frames (three at the finest one).
    std::array<std::vector<Images>, 7> feature;
    for (size_t level = 0; level < 7; ++level) {
        if (!mips[level]) return false;
        const uint32_t hw = (mips[level]->width + 1) / 2, hh = (mips[level]->height + 1) / 2, qw = (hw + 1) / 2, qh = (hh + 1) / 2;
        const auto a = set(m, hw, hh), b = set(m, hw, hh), c = set(2 * m, qw, qh);
        alpha.resize(alpha.size() + 3);
        if (!bindPass(alpha[level * 3], kAlpha0, {mips[level]}, a, Cb::None, groups(hw, 8), groups(hh, 8)) ||
            !bindPass(alpha[level * 3 + 1], kAlpha1, a, b, Cb::None, groups(hw, 8), groups(hh, 8)) ||
            !bindPass(alpha[level * 3 + 2], kAlpha2, b, c, Cb::None, groups(qw, 8), groups(qh, 8))) return false;
        const size_t history_ = level == 0 ? 3 : 2;
        features[level].resize(history_);
        for (size_t t = 0; t < history_; ++t) {
            feature[level].push_back(set(2 * m, qw, qh));
            if (!bindPass(features[level][t], kAlpha3, c, feature[level][t], Cb::None, groups(qw, 8), groups(qh, 8))) return false;
        }
    }
    // Change mask over three frames.
    const uint32_t bw = feature[0][0][0]->width, bh = feature[0][0][0]->height;
    const auto change = set(2, bw, bh);
    for (size_t i = 0; i < 3; ++i)
        if (!bindPass(beta0[i], kBeta0, joined<Image>({feature[0][(i + 1) % 3], feature[0][(i + 2) % 3], feature[0][i]}), change, Cb::None, groups(bw, 8), groups(bh, 8))) return false;
    const auto b0 = set(2, bw, bh), b1 = set(2, bw, bh);
    Images masks(6);
    for (uint32_t i = 0; i < 6; ++i) masks[i] = image(bw >> i, bh >> i, r8);
    beta.resize(4);
    if (!bindPass(beta[0], kBeta1, change, b0, Cb::None, groups(bw, 8), groups(bh, 8)) ||
        !bindPass(beta[1], kBeta2, b0, b1, Cb::None, groups(bw, 8), groups(bh, 8)) ||
        !bindPass(beta[2], kBeta3, b1, b0, Cb::None, groups(bw, 8), groups(bh, 8)) ||
        !bindPass(beta[3], kBeta4, b0, masks, Cb::Shared, groups(bw, 32), groups(bh, 32))) return false;

    // Motion, coarse to fine; the three finest levels also refine it (delta).
    Image *flow = black, *refined = black, *occlusion = black;
    for (size_t j = 0; j < 7; ++j) {
        const auto& f = feature[6 - j];
        const size_t n = f.size();
        const uint32_t w = f[0][0]->width, h = f[0][0]->height, x = groups(w, 8), y = groups(h, 8);
        Image* const previousFlow = flow;
        Image* const mask = masks[j == 0 ? 5 : 6 - j];
        auto& step = synthesis.emplace_back();
        const auto seed = set(3, w, h), t0 = set(2 * m, w, h), t1 = set(2 * m, w, h);
        step.byHistory.resize(n);
        for (size_t i = 0; i < n; ++i)
            if (!bindPass(step.byHistory[i], kGamma0, joined<Image>({f[(i + n - 1) % n], f[i], {previousFlow}}), seed, Cb::Subframe, x, y)) return false;
        step.fixed.resize(4);
        if (!(flow = image(w, h, rgba16)) ||
            !bindPass(step.fixed[0], kGamma1, seed, t0, Cb::None, x, y) || !bindPass(step.fixed[1], kGamma2, t0, t1, Cb::None, x, y) ||
            !bindPass(step.fixed[2], kGamma3, t1, t0, Cb::None, x, y) ||
            !bindPass(step.fixed[3], kGamma4, joined<Image>({t0, {previousFlow, mask}}), {flow}, Cb::Subframe, x, y)) return false;
        if (j < 4) continue;
        // Two history passes per slot: refinement seed, then occlusion seed.
        auto& fine = synthesis.emplace_back();
        const auto seedA = set(3, w, h), seedB = set(m, w, h), d0 = set(2 * m, w, h), d1 = set(2 * m, w, h);
        const Images half0(d0.begin(), d0.begin() + ptrdiff_t(m)), half1(d1.begin(), d1.begin() + ptrdiff_t(m));
        Image *const oldRefined = refined, *const oldOcclusion = occlusion;
        fine.byHistory.resize(2 * n);
        for (size_t i = 0; i < n; ++i)
            if (!bindPass(fine.byHistory[i], kGamma0, joined<Image>({f[(i + n - 1) % n], f[i], {oldRefined}}), seedA, Cb::Subframe, x, y) ||
                !bindPass(fine.byHistory[n + i], kDeltaMask, joined<Image>({f[(i + n - 1) % n], f[i], {previousFlow, oldRefined}}), seedB, Cb::Subframe, x, y)) return false;
        fine.fixed.resize(8);
        if (!(refined = image(w, h, rgba16)) || !(occlusion = image(w, h, rgba16)) ||
            !bindPass(fine.fixed[0], kDelta1, seedA, d0, Cb::None, x, y) || !bindPass(fine.fixed[1], kDelta2, d0, d1, Cb::None, x, y) ||
            !bindPass(fine.fixed[2], kDelta3, d1, d0, Cb::None, x, y) ||
            !bindPass(fine.fixed[3], kDelta4, joined<Image>({d0, {oldRefined, mask}}), {refined}, Cb::Subframe, x, y) ||
            !bindPass(fine.fixed[4], kDelta6, seedB, half0, Cb::None, x, y) || !bindPass(fine.fixed[5], kDelta7, half0, half1, Cb::None, x, y) ||
            !bindPass(fine.fixed[6], kDelta8, half1, half0, Cb::None, x, y) ||
            !bindPass(fine.fixed[7], kDelta9, joined<Image>({half0, {oldOcclusion}}), {occlusion}, Cb::Subframe, x, y)) return false;
    }
    // generate[i]: the frame just captured is history[i].
    for (size_t i = 0; i < 2; ++i)
        if (!bindPass(generate[i], kGenerate, {history[1 - i], history[i], flow, refined, occlusion}, {}, Cb::Subframe, groups(width, 16), groups(height, 16))) return false;
    outputBase = reserve(kMaxOutputs);
    return used <= capacity;
}

LsfgBackend::LsfgBackend() : p_(std::make_unique<Impl>()) {}
LsfgBackend::~LsfgBackend() = default;

bool LsfgBackend::initialize(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, unsigned multiplier, Options options) {
    shutdown();
    auto& p = *p_;
    if (!device || width < 64 || height < 64) return false;
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM) { log::error("lsfg", std::format("SDR colour only (format {})", int(format))); return false; }
    if (multiplier < 2 || multiplier > kMaxMultiplier) { log::error("lsfg", std::format("multiplier {} not supported", multiplier)); return false; }
    const auto path = findLibrary();
    const Library library(path);
    std::string why = "Lossless Scaling is not installed";
    if (path.empty() || !library || !library.complete(why)) { log::error("lsfg", "not available: " + why); return false; }
    const float scale = options.flowScale > 0 ? std::clamp(options.flowScale, 0.25f, 1.0f) : automaticFlowScale(height);
    p.device = device; p.width = width; p.height = height; p.format = format; p.multiplier = multiplier;
    p.specs = options.performance ? &kPerformance : &kQuality;
    p.increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    p.capacity = 1536;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, p.capacity, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.heap)))) return false;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&p.staging)))) return false;
    if (!p.createPipelines(library, options.performance) || !p.createConstants(scale) || !p.build(scale)) {
        log::error("lsfg", "initialization failed");
        return false;
    }
    p.ok = true;
    log::info("lsfg", std::format("ready {}x{} {}X flowScale={:.2f} set={} descriptors={} textures={}", width, height, multiplier, scale,
        options.performance ? "performance" : "quality", p.used, p.images.size()));
    return true;
}

bool LsfgBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* color) {
    auto& p = *p_;
    if (!p.ok || !list || !color) return false;
    const size_t now = size_t(p.frame % 2);
    p.barriers.clear();
    Impl::to(p.barriers, *p.history[now], D3D12_RESOURCE_STATE_COPY_DEST);
    if (!p.barriers.empty()) list->ResourceBarrier(UINT(p.barriers.size()), p.barriers.data());
    list->CopyResource(p.history[now]->resource.Get(), color);
    p.begin(list);
    if (!p.blackCleared) {
        p.barriers.clear();
        Impl::to(p.barriers, *p.black, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(UINT(p.barriers.size()), p.barriers.data());
        const float zero[4]{};
        list->ClearUnorderedAccessViewFloat(p.gpu(p.blackUav), p.cpu(p.staging.Get(), p.blackUav), p.black->resource.Get(), zero, 0, nullptr);
        p.blackCleared = true;
    }
    p.run(list, p.mipmaps[now]);
    for (size_t i = 7; i-- > 0;) {
        for (size_t k = 0; k < 3; ++k) p.run(list, p.alpha[i * 3 + k]);
        // The first frame after a reset fills the whole history, so no older
        // picture takes part in the next pair.
        if (!p.haveFrame) for (const auto& pass : p.features[i]) p.run(list, pass);
        else p.run(list, p.features[i][size_t(p.frame % p.features[i].size())]);
    }
    p.run(list, p.beta0[size_t(p.frame % 3)]);
    for (const auto& pass : p.beta) p.run(list, pass);
    ++p.frame;
    p.havePrevious = p.haveFrame;
    p.haveFrame = true;
    return true;
}

bool LsfgBackend::render(ID3D12GraphicsCommandList* list, ID3D12Resource* output, unsigned sub, unsigned of) {
    auto& p = *p_;
    if (!p.ok || !list || !output || !p.havePrevious || of < 2 || of > p.multiplier || sub < 1 || sub >= of) return false;
    auto it = p.outputs.find(output);
    if (it == p.outputs.end()) {
        // Owner textures live as long as the backend; each view is written once.
        if (p.outputs.size() >= kMaxOutputs) { log::error("lsfg", "too many output textures"); return false; }
        it = p.outputs.emplace(output, p.outputBase + UINT(p.outputs.size())).first;
        p.uav(output, p.format, it->second);
    }
    const uint64_t frame = p.frame - 1;
    const unsigned constant = Impl::constantIndex(sub, of);
    p.begin(list);
    size_t step = 0;
    for (size_t j = 0; j < 7; ++j) {
        const auto& gamma = p.synthesis[step++];
        p.run(list, gamma.byHistory[size_t(frame % gamma.byHistory.size())], constant);
        for (const auto& pass : gamma.fixed) p.run(list, pass, constant);
        if (j < 4) continue;
        const auto& delta = p.synthesis[step++];
        const size_t n = delta.byHistory.size() / 2, slot = size_t(frame % n);
        p.run(list, delta.byHistory[slot], constant);
        p.run(list, delta.byHistory[n + slot], constant);
        for (const auto& pass : delta.fixed) p.run(list, pass, constant);
    }
    const auto& last = p.generate[size_t(frame % 2)];
    p.prepare(list, last);
    list->SetComputeRootDescriptorTable(1, p.gpu(it->second));
    list->SetComputeRootConstantBufferView(2, p.constants->GetGPUVirtualAddress() + kConstantStride * constant);
    list->Dispatch(last.x, last.y, 1);
    return true;
}

void LsfgBackend::reset() { p_->haveFrame = p_->havePrevious = false; }
bool LsfgBackend::hasPair() const { return p_->havePrevious; }
bool LsfgBackend::ready() const { return p_->ok; }
void LsfgBackend::shutdown() { p_ = std::make_unique<Impl>(); }
}
