#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace launcher {

// A game's sce_sys/snd0.at9 (the music its tile plays on the console's home screen),
// decoded to 16-bit PCM.
struct DecodedAudio {
    int channels = 0;
    int sampleRate = 0;
    std::vector<std::int16_t> samples;  // interleaved
    // The part that repeats, in frames (one sample per channel): from the file's smpl
    // loop when it has one, else the whole track.
    std::uint64_t loopStart = 0;
    std::uint64_t loopEnd = 0;

    std::uint64_t Frames() const { return channels > 0 ? samples.size() / static_cast<std::size_t>(channels) : 0; }
};

// Decodes an .at9 file: RIFF WAVE, WAVE_FORMAT_EXTENSIBLE with the ATRAC9 subformat.
// Throws std::runtime_error when it isn't one or can't be decoded. maxSeconds caps the
// length kept (a long track is cut, not refused).
DecodedAudio DecodeAt9(std::span<const std::uint8_t> file, int maxSeconds = 300);

}
