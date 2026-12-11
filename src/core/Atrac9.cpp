#include "core/Atrac9.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include <libatrac9.h>

namespace launcher {

namespace {

std::uint32_t U32(std::span<const std::uint8_t> bytes, std::size_t at) {
    return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8 | static_cast<std::uint32_t>(bytes[at + 2]) << 16 |
           static_cast<std::uint32_t>(bytes[at + 3]) << 24;
}

std::uint16_t U16(std::span<const std::uint8_t> bytes, std::size_t at) {
    return static_cast<std::uint16_t>(bytes[at] | bytes[at + 1] << 8);
}

// KSDATAFORMAT_SUBTYPE_ATRAC9: {47E142D2-36BA-4D8D-88FC-61654F8C836C}, as stored.
constexpr std::uint8_t Atrac9Guid[16] = {0xD2, 0x42, 0xE1, 0x47, 0xBA, 0x36, 0x8D, 0x4D, 0x88, 0xFC, 0x61, 0x65, 0x4F, 0x8C, 0x83, 0x6C};

struct Chunks {
    std::span<const std::uint8_t> format, fact, data, sampler;
};

Chunks ReadChunks(std::span<const std::uint8_t> file) {
    if (file.size() < 12 || std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVE", 4) != 0) throw std::runtime_error("not a RIFF WAVE file");
    Chunks chunks;
    for (std::size_t at = 12; at + 8 <= file.size();) {
        const auto size = U32(file, at + 4);
        const auto body = at + 8;
        if (size > file.size() - body) {
            // A cut-off data chunk still plays as far as it goes.
            if (std::memcmp(file.data() + at, "data", 4) == 0) chunks.data = file.subspan(body);
            break;
        }
        const auto chunk = file.subspan(body, size);
        if (std::memcmp(file.data() + at, "fmt ", 4) == 0) chunks.format = chunk;
        else if (std::memcmp(file.data() + at, "fact", 4) == 0) chunks.fact = chunk;
        else if (std::memcmp(file.data() + at, "data", 4) == 0) chunks.data = chunk;
        else if (std::memcmp(file.data() + at, "smpl", 4) == 0) chunks.sampler = chunk;
        at = body + size + (size & 1);
    }
    return chunks;
}

struct HandleRelease {
    void operator()(void* handle) const { Atrac9ReleaseHandle(handle); }
};

}

DecodedAudio DecodeAt9(std::span<const std::uint8_t> file, int maxSeconds) {
    const auto chunks = ReadChunks(file);
    // fmt: WAVE_FORMAT_EXTENSIBLE (0xFFFE), the subformat GUID at 0x18, then the ATRAC9
    // version at 0x28 and its 4 bytes of configuration at 0x2C.
    if (chunks.format.size() < 0x30 || U16(chunks.format, 0) != 0xFFFE) throw std::runtime_error("not a WAVE_FORMAT_EXTENSIBLE file");
    if (std::memcmp(chunks.format.data() + 0x18, Atrac9Guid, sizeof Atrac9Guid) != 0) throw std::runtime_error("not ATRAC9 audio");
    if (chunks.data.empty()) throw std::runtime_error("no audio data");
    unsigned char config[ATRAC9_CONFIG_DATA_SIZE];
    std::memcpy(config, chunks.format.data() + 0x2C, sizeof config);

    const std::unique_ptr<void, HandleRelease> handle(Atrac9GetHandle());
    if (!handle) throw std::runtime_error("out of memory");
    if (Atrac9InitDecoder(handle.get(), config) != 0) throw std::runtime_error("unsupported ATRAC9 configuration");
    Atrac9CodecInfo info{};
    if (Atrac9GetCodecInfo(handle.get(), &info) != 0 || info.channels <= 0 || info.samplingRate <= 0 || info.frameSamples <= 0 || info.superframeSize <= 0 ||
        info.framesInSuperframe <= 0) {
        throw std::runtime_error("unsupported ATRAC9 configuration");
    }

    DecodedAudio audio;
    audio.channels = info.channels;
    audio.sampleRate = info.samplingRate;
    // fact: the length in frames, then (ATRAC9) the encoder's delay at 0x08, which is
    // dropped from the start.
    std::uint64_t total = 0;
    std::uint64_t skip = 0;
    if (chunks.fact.size() >= 4) total = U32(chunks.fact, 0);
    if (chunks.fact.size() >= 12) skip = U32(chunks.fact, 8);
    const std::uint64_t cap = static_cast<std::uint64_t>(std::max(1, maxSeconds)) * static_cast<std::uint64_t>(info.samplingRate);
    if (total == 0 || total > cap) total = cap;

    const auto frameValues = static_cast<std::size_t>(info.frameSamples) * static_cast<std::size_t>(info.channels);
    std::vector<short> frame(frameValues);
    audio.samples.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(total + skip, cap + skip)) * static_cast<std::size_t>(info.channels));
    std::uint64_t decoded = 0;  // frames, including the skipped ones
    const auto superframes = chunks.data.size() / static_cast<std::size_t>(info.superframeSize);
    for (std::size_t index = 0; index < superframes && decoded < total + skip; ++index) {
        const unsigned char* at = chunks.data.data() + index * static_cast<std::size_t>(info.superframeSize);
        for (int part = 0; part < info.framesInSuperframe; ++part) {
            int used = 0;
            if (Atrac9Decode(handle.get(), at, frame.data(), &used) != 0 || used <= 0) {
                if (audio.samples.empty()) throw std::runtime_error("damaged ATRAC9 audio");
                index = superframes;  // keep what decoded so far
                break;
            }
            at += used;
            for (int sample = 0; sample < info.frameSamples; ++sample, ++decoded) {
                if (decoded < skip) continue;
                if (decoded >= total + skip) break;
                const auto* values = frame.data() + static_cast<std::size_t>(sample) * static_cast<std::size_t>(info.channels);
                audio.samples.insert(audio.samples.end(), values, values + info.channels);
            }
        }
    }
    if (audio.Frames() == 0) throw std::runtime_error("no audio data");

    audio.loopStart = 0;
    audio.loopEnd = audio.Frames();
    // smpl: the number of loops at 0x1C, the first loop's start and end at 0x2C and 0x30
    // (the end is the last frame played, inclusive).
    if (chunks.sampler.size() >= 0x3C && U32(chunks.sampler, 0x1C) > 0) {
        const std::uint64_t start = U32(chunks.sampler, 0x2C);
        const std::uint64_t end = static_cast<std::uint64_t>(U32(chunks.sampler, 0x30)) + 1;
        if (start < end && end <= audio.Frames()) {
            audio.loopStart = start;
            audio.loopEnd = end;
        }
    }
    return audio;
}

}
