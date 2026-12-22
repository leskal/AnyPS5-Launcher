#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <vector>

struct SDL_Renderer;
struct SDL_Texture;

namespace launcher {

// A decoded picture, four bytes a pixel; no pixels when it couldn't be decoded.
struct Picture {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

// Decodes a PNG and, with a side, halves it (each step averaging 2x2 pixels) until it is at
// most twice side pixels wide. Touches no renderer, so any thread can do it.
Picture DecodePicture(const std::uint8_t* png, std::size_t size, int side);

class IconCache {
public:
    explicit IconCache(SDL_Renderer* renderer);
    ~IconCache();

    IconCache(const IconCache&) = delete;
    IconCache& operator=(const IconCache&) = delete;

    SDL_Texture* Get(const std::filesystem::path& key, const std::vector<std::uint8_t>& png);
    // A PNG halved (each step averaging 2x2 pixels) until it is at most twice side
    // pixels wide, so a big picture drawn small stays smooth.
    SDL_Texture* GetSmall(const std::filesystem::path& key, const std::uint8_t* png, std::size_t size, int side);
    // A picture decoded beforehand, in place of what the key had.
    SDL_Texture* Put(const std::filesystem::path& key, const Picture& picture);
    void Clear();
    // Frees one texture (a big picture no longer shown).
    void Forget(const std::filesystem::path& key);

private:
    SDL_Renderer* renderer_;
    std::map<std::filesystem::path, SDL_Texture*> textures_;
};

}
