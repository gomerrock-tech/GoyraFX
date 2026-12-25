// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Picture filters from ShaderGlass (mausimus, GPL-3.0): the RetroArch shader
// collection (CRT, scanlines, xBR, xBRZ, VHS, LCD, sharpening...) with the
// Direct3D bytecode ShaderGlass ships. The passes run on the presentation list,
// after frame generation, and the last one draws straight into the window.
// Pass sizes, sampler rules, aliases, history and feedback follow ShaderGlass.
// The library file is made by tools/goyrafx/pack-shaderglass.py.

#include <d3d12.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace veyra::gfx {

class FilterLibrary {
public:
    struct Param {
        std::string name;
        int buffer = 0;          // 0: b0, -1: b1 (push constants)
        uint32_t offset = 0, size = 0;
        float value = 0;
        // Adjustable when min < max.
        float min = 0, max = 0, step = 0;
        std::string description;
    };
    struct Sampler { std::string name; uint32_t binding = 0; };
    using Options = std::vector<std::pair<std::string, std::string>>;
    struct Shader {
        std::string name, format;
        uint32_t vertex = 0, pixel = 0;     // blob indices
        std::vector<Param> params;
        std::vector<Sampler> samplers;
    };
    struct Use { uint32_t target = 0; Options options; };
    struct Filter {
        std::string name, category;
        std::vector<Use> passes, images;    // shaders / image blobs
        std::vector<std::pair<std::string, float>> overrides;
        std::string id() const { return category + "/" + name; }
    };

    // Loads the index once; empty when the file is missing or damaged.
    static const FilterLibrary& instance();
    static std::filesystem::path file();

    const std::vector<Filter>& filters() const { return filters_; }
    const Filter* find(const std::string& id) const;
    const Shader& shader(uint32_t index) const { return shaders_[index]; }
    uint32_t image(uint32_t index) const { return images_[index]; }
    // What the user can adjust, once per name, with the filter's own values.
    std::vector<Param> parameters(const Filter& filter) const;
    bool read(uint32_t blob, std::vector<uint8_t>& out) const;
    // Filters that simulate old, low-resolution pictures want few input lines.
    static bool wantsLowResolution(const std::string& category);

private:
    bool load(const std::filesystem::path& path);
    std::vector<Shader> shaders_;
    std::vector<uint32_t> images_;
    std::vector<Filter> filters_;
    std::vector<std::pair<uint64_t, uint32_t>> blobs_;
    std::filesystem::path path_;
};

struct FilterSelection {
    std::string id;              // empty: no filter
    // Lines of the picture the filter reads: 0 automatic, 1 all of them.
    uint32_t lines = 0;
    std::vector<std::pair<std::string, float>> params;   // changed by the user
    bool operator==(const FilterSelection&) const = default;
};

enum class FilterState { Off, Loading, Active, Failed, Unsupported };

class FilterChain {
public:
    FilterChain();
    ~FilterChain();
    FilterChain(const FilterChain&) = delete;
    FilterChain& operator=(const FilterChain&) = delete;

    // Starts loading in the background when the selection changes. The filter in
    // use keeps running until the new one is ready. True when it changed.
    // hdrMode of the target: 0 SDR, 1 scRGB, 2 HDR10. The filters only know SDR:
    // with HDR they work on an SDR copy and the brightness is put back at the end.
    bool select(ID3D12Device* device, const FilterSelection& selection, DXGI_FORMAT target, uint32_t hdrMode);

    // Call before a command list is opened. True when resources in use have to be
    // replaced: drain the queue, then call commit().
    bool needsCommit(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t viewWidth, uint32_t viewHeight) const;
    bool commit(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t viewWidth, uint32_t viewHeight, uint32_t commandSlots);

    bool ready() const;
    FilterState state() const;

    // source: PIXEL_SHADER_RESOURCE. target: RENDER_TARGET; x/y/width/height is
    // where the picture goes and may lie partly outside. Leaves its own heap, root
    // signature, viewport and render target bound. With HDR the source is what the
    // target already shows there. keep: capture() follows in the same list.
    bool render(ID3D12GraphicsCommandList* list, uint32_t commandSlot, ID3D12Resource* source, DXGI_FORMAT sourceFormat,
                ID3D12Resource* target, D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t targetWidth, uint32_t targetHeight,
                float x, float y, uint32_t width, uint32_t height, bool keep = false);
    // The filtered picture at another size, for recordings: the target's format, in
    // COMMON. Needs createCapture() while no list uses the previous one.
    void setWhite(float nits);   // SDR white in HDR
    bool needsCapture(uint32_t width, uint32_t height) const;
    bool createCapture(uint32_t width, uint32_t height);
    ID3D12Resource* capture(ID3D12GraphicsCommandList* list, uint32_t commandSlot);
    // The queue must be idle.
    void shutdown();

private:
    struct Prepared;
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace veyra::gfx
