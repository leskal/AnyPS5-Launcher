#include "app/IconCache.hpp"

#include <limits>

#include <SDL3/SDL.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include <stb_image.h>

namespace launcher {

IconCache::IconCache(SDL_Renderer* renderer) : renderer_(renderer) {}

IconCache::~IconCache() { Clear(); }

SDL_Texture* IconCache::Get(const std::filesystem::path& key, const std::vector<std::uint8_t>& png) {
    if (const auto found = textures_.find(key); found != textures_.end()) return found->second;
    SDL_Texture* texture = nullptr;
    if (!png.empty() && png.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        int width = 0;
        int height = 0;
        int channels = 0;
        if (auto* pixels = stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &width, &height, &channels, 4)) {
            texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
            if (texture != nullptr) {
                SDL_UpdateTexture(texture, nullptr, pixels, width * 4);
                SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
            }
            stbi_image_free(pixels);
        }
    }
    textures_.emplace(key, texture);
    return texture;
}

SDL_Texture* IconCache::GetSmall(const std::filesystem::path& key, const std::uint8_t* png, std::size_t size, int side) {
    if (const auto found = textures_.find(key); found != textures_.end()) return found->second;
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    int channels = 0;
    if (size <= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        if (auto* pixels = stbi_load_from_memory(png, static_cast<int>(size), &width, &height, &channels, 4)) {
            std::vector<std::uint8_t> image(pixels, pixels + static_cast<std::size_t>(width) * height * 4);
            stbi_image_free(pixels);
            while (width >= 2 && height >= 2 && width > side * 2 && width % 2 == 0 && height % 2 == 0) {
                const int half = width / 2;
                const int halfHeight = height / 2;
                std::vector<std::uint8_t> next(static_cast<std::size_t>(half) * halfHeight * 4);
                for (int y = 0; y < halfHeight; ++y) {
                    for (int x = 0; x < half; ++x) {
                        // Colours weighted by their alpha, so see-through pixels don't darken the edge.
                        unsigned alpha = 0;
                        unsigned color[3] = {0, 0, 0};
                        for (int dy = 0; dy < 2; ++dy) {
                            for (int dx = 0; dx < 2; ++dx) {
                                const auto* p = &image[(static_cast<std::size_t>(y * 2 + dy) * width + (x * 2 + dx)) * 4];
                                alpha += p[3];
                                for (int c = 0; c < 3; ++c) color[c] += p[c] * p[3];
                            }
                        }
                        auto* out = &next[(static_cast<std::size_t>(y) * half + x) * 4];
                        for (int c = 0; c < 3; ++c) out[c] = static_cast<std::uint8_t>(alpha == 0 ? 0 : color[c] / alpha);
                        out[3] = static_cast<std::uint8_t>(alpha / 4);
                    }
                }
                image = std::move(next);
                width = half;
                height = halfHeight;
            }
            texture = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
            if (texture != nullptr) {
                SDL_UpdateTexture(texture, nullptr, image.data(), width * 4);
                SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
                SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            }
        }
    }
    textures_.emplace(key, texture);
    return texture;
}

void IconCache::Forget(const std::filesystem::path& key) {
    if (const auto found = textures_.find(key); found != textures_.end()) {
        if (found->second != nullptr) SDL_DestroyTexture(found->second);
        textures_.erase(found);
    }
}

void IconCache::Clear() {
    for (auto& [key, texture] : textures_) {
        if (texture != nullptr) SDL_DestroyTexture(texture);
    }
    textures_.clear();
}

}
