#pragma once

// The Home view's music: the selected game's sce_sys/snd0.at9, as on the console's home
// screen. It fades in a moment after a game is selected (so scrolling past games stays
// quiet), loops, and fades out when the selection changes or it should stop.

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "core/Atrac9.hpp"
#include "core/Scanner.hpp"

struct SDL_AudioStream;

namespace app {

class HomeMusic {
public:
    HomeMusic() = default;
    ~HomeMusic();

    HomeMusic(const HomeMusic&) = delete;
    HomeMusic& operator=(const HomeMusic&) = delete;

    // Call often (every tick). game: the game whose music should play now, or nullptr for
    // silence. volume: 0 to 1; 0 is silence.
    void Update(const launcher::GameEntry* game, float volume);

    // A fade is under way: the window should keep drawing until it ends.
    bool Busy() const;

private:
    using Track = std::shared_ptr<const launcher::DecodedAudio>;  // null: the game has no music

    void StartLoad();
    void Open();
    void Close();
    void Feed();

    std::string want_;  // the location of the game that should play; empty: none
    launcher::GameEntry wantGame_;
    std::uint64_t wantSince_ = 0;
    std::uint64_t lastUpdate_ = 0;

    std::string loadedKey_;  // the game loaded last, and its music
    Track loaded_;

    std::thread worker_;
    std::mutex mutex_;
    bool loading_ = false;
    std::string loadingKey_;
    std::optional<Track> finished_;  // set by the worker

    SDL_AudioStream* stream_ = nullptr;
    std::string playing_;
    Track track_;
    std::uint64_t position_ = 0;  // the next frame to queue
    float gain_ = 0.0f;
    float target_ = 0.0f;
};

}
