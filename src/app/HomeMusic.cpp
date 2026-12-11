#include "app/HomeMusic.hpp"

#include <algorithm>
#include <exception>

#include <SDL3/SDL.h>

#include "core/Utf8.hpp"

namespace app {

using namespace launcher;

namespace {

constexpr std::uint64_t SettleMs = 600;          // a selection this old starts its music
constexpr float FadeSeconds = 0.6f;              // silence to full volume, or back
constexpr std::uint64_t MaxFileSize = 32u << 20;  // snd0.at9 is short; anything bigger is ignored
constexpr int QueuedSeconds = 2;                 // audio kept ahead of the device

}

HomeMusic::~HomeMusic() {
    if (worker_.joinable()) worker_.join();
    Close();
}

void HomeMusic::Update(const GameEntry* game, float volume) {
    const std::uint64_t now = SDL_GetTicks();
    const float elapsed = lastUpdate_ == 0 ? 0.0f : static_cast<float>(now - lastUpdate_) / 1000.0f;
    lastUpdate_ = now;
    volume = std::clamp(volume, 0.0f, 1.0f);

    std::string want = game != nullptr && volume > 0.0f ? ToUtf8(game->location) : std::string();
    if (want != want_) {
        want_ = std::move(want);
        wantSince_ = now;
        if (game != nullptr) wantGame_ = *game;
    }

    {
        std::lock_guard lock(mutex_);
        if (finished_) {
            loadedKey_ = loadingKey_;
            loaded_ = std::move(*finished_);
            finished_.reset();
            loading_ = false;
        }
    }
    if (!loading_ && worker_.joinable()) worker_.join();

    const bool current = stream_ != nullptr && !want_.empty() && playing_ == want_;
    target_ = current ? volume : 0.0f;
    if (stream_ != nullptr) {
        const float step = elapsed / FadeSeconds;
        gain_ = gain_ < target_ ? std::min(target_, gain_ + step) : std::max(target_, gain_ - step);
        SDL_SetAudioStreamGain(stream_, gain_);
        if (!current && gain_ <= 0.0f) Close();
    }
    if (stream_ == nullptr && !want_.empty()) {
        if (loadedKey_ == want_) {
            if (loaded_) Open();
        } else if (!loading_ && now - wantSince_ >= SettleMs) {
            StartLoad();
        }
    }
    if (stream_ != nullptr) Feed();
}

bool HomeMusic::Busy() const {
    return stream_ != nullptr && gain_ != target_;
}

void HomeMusic::StartLoad() {
    if (worker_.joinable()) worker_.join();
    loading_ = true;
    loadingKey_ = want_;
    worker_ = std::thread([this, game = wantGame_] {
        Track track;
        try {
            const auto package = OpenGamePackage(game);
            if (auto bytes = package->ReadAll("sce_sys/snd0.at9", MaxFileSize)) track = std::make_shared<const DecodedAudio>(DecodeAt9(*bytes));
        } catch (const std::exception&) {
            // No music, or none we can play: the game stays quiet.
        }
        {
            std::lock_guard lock(mutex_);
            finished_ = std::move(track);
        }
        SDL_Event wake{};
        wake.type = SDL_EVENT_USER;
        SDL_PushEvent(&wake);
    });
}

void HomeMusic::Open() {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, loaded_->channels, loaded_->sampleRate};
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        loaded_.reset();
        return;
    }
    stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (stream_ == nullptr) {
        loaded_.reset();  // no audio device: don't try again for this game
        return;
    }
    track_ = loaded_;
    playing_ = want_;
    position_ = 0;
    gain_ = 0.0f;
    SDL_SetAudioStreamGain(stream_, 0.0f);
    Feed();
    SDL_ResumeAudioStreamDevice(stream_);
}

void HomeMusic::Close() {
    if (stream_ != nullptr) SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
    track_.reset();
    playing_.clear();
    gain_ = 0.0f;
}

void HomeMusic::Feed() {
    const auto& audio = *track_;
    const int frameBytes = audio.channels * static_cast<int>(sizeof(std::int16_t));
    const int ahead = audio.sampleRate * frameBytes * QueuedSeconds;
    // Up to the loop's end, then from its start again, for as long as it plays.
    while (SDL_GetAudioStreamQueued(stream_) < ahead) {
        if (position_ >= audio.loopEnd) position_ = audio.loopStart;
        const auto frames = std::min<std::uint64_t>(audio.loopEnd - position_, static_cast<std::uint64_t>(audio.sampleRate));
        const auto* from = audio.samples.data() + position_ * static_cast<std::uint64_t>(audio.channels);
        if (!SDL_PutAudioStreamData(stream_, from, static_cast<int>(frames) * frameBytes)) break;
        position_ += frames;
    }
}

}
