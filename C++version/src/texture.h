#pragma once

#include <d3d11.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace dfe {

class GpuTexture {
public:
    GpuTexture() = default;
    ~GpuTexture() { release(); }

    GpuTexture(const GpuTexture&) = delete;
    GpuTexture& operator=(const GpuTexture&) = delete;
    GpuTexture(GpuTexture&& other) noexcept;
    GpuTexture& operator=(GpuTexture&& other) noexcept;

    void release();

    bool upload_rgba(ID3D11Device* device, ID3D11DeviceContext* ctx, const uint8_t* rgba, int w, int h);
    bool load_from_memory(ID3D11Device* device, ID3D11DeviceContext* ctx, const uint8_t* bytes, size_t size);
    bool load_from_file(ID3D11Device* device, ID3D11DeviceContext* ctx, const std::filesystem::path& path);

    ID3D11ShaderResourceView* srv() const { return srv_; }
    uint64_t imgui_id() const { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(srv_)); }
    int width() const { return width_; }
    int height() const { return height_; }
    bool valid() const { return srv_ != nullptr; }

private:
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* srv_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

struct CachedThumb {
    GpuTexture texture;
    int64_t mtime = 0;
    bool attempted = false;
};

class ThumbnailCache {
public:
    void set_device(ID3D11Device* device, ID3D11DeviceContext* ctx) {
        device_ = device;
        ctx_ = ctx;
    }

    // Returns texture pointer if snapshot file exists and loads cleanly
    GpuTexture* get_or_load(const std::string& key, const std::filesystem::path& path, int64_t file_mtime);
    void invalidate(const std::string& key);
    void clear();

private:
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    std::map<std::string, CachedThumb> entries_;
};

} // namespace dfe
