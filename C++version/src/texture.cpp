#include "texture.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <cstring>
#include <fstream>
#include <vector>

namespace dfe {

GpuTexture::GpuTexture(GpuTexture&& other) noexcept
    : tex_(other.tex_), srv_(other.srv_), width_(other.width_), height_(other.height_) {
    other.tex_ = nullptr;
    other.srv_ = nullptr;
    other.width_ = 0;
    other.height_ = 0;
}

GpuTexture& GpuTexture::operator=(GpuTexture&& other) noexcept {
    if (this != &other) {
        release();
        tex_ = other.tex_;
        srv_ = other.srv_;
        width_ = other.width_;
        height_ = other.height_;
        other.tex_ = nullptr;
        other.srv_ = nullptr;
        other.width_ = 0;
        other.height_ = 0;
    }
    return *this;
}

void GpuTexture::release() {
    if (srv_) { srv_->Release(); srv_ = nullptr; }
    if (tex_) { tex_->Release(); tex_ = nullptr; }
    width_ = 0;
    height_ = 0;
}

bool GpuTexture::upload_rgba(ID3D11Device* device, ID3D11DeviceContext* ctx, const uint8_t* rgba, int w, int h) {
    if (!device || !ctx || !rgba || w <= 0 || h <= 0) return false;

    if (!tex_ || width_ != w || height_ != h) {
        release();

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        D3D11_SUBRESOURCE_DATA init_data{};
        init_data.pSysMem = rgba;
        init_data.SysMemPitch = static_cast<UINT>(w * 4);

        if (FAILED(device->CreateTexture2D(&desc, &init_data, &tex_))) {
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = desc.Format;
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MipLevels = 1;

        if (FAILED(device->CreateShaderResourceView(tex_, &srv_desc, &srv_))) {
            release();
            return false;
        }
        width_ = w;
        height_ = h;
        return true;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(tex_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    const size_t row_bytes = static_cast<size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
        std::memcpy(static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                    rgba + static_cast<size_t>(y) * row_bytes,
                    row_bytes);
    }
    ctx->Unmap(tex_, 0);
    return true;
}

bool GpuTexture::load_from_memory(ID3D11Device* device, ID3D11DeviceContext* ctx, const uint8_t* bytes, size_t size) {
    if (!bytes || size < 16) return false;
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &comp, 4);
    if (!pixels) return false;
    bool ok = upload_rgba(device, ctx, pixels, w, h);
    stbi_image_free(pixels);
    return ok;
}

bool GpuTexture::load_from_file(ID3D11Device* device, ID3D11DeviceContext* ctx, const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    auto sz = f.tellg();
    if (sz <= 256 || sz > 20 * 1024 * 1024) return false;
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(data.data()), sz)) return false;
    return load_from_memory(device, ctx, data.data(), data.size());
}

GpuTexture* ThumbnailCache::get_or_load(const std::string& key,
                                        const std::filesystem::path& path,
                                        int64_t file_mtime) {
    if (!device_ || !ctx_) return nullptr;
    auto& entry = entries_[key];
    if (entry.attempted && entry.mtime == file_mtime) {
        return entry.texture.valid() ? &entry.texture : nullptr;
    }
    entry.attempted = true;
    entry.mtime = file_mtime;
    if (!entry.texture.load_from_file(device_, ctx_, path)) {
        entry.texture.release();
        return nullptr;
    }
    return &entry.texture;
}

void ThumbnailCache::invalidate(const std::string& key) {
    entries_.erase(key);
}

void ThumbnailCache::clear() {
    entries_.clear();
}

} // namespace dfe
