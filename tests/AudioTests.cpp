#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Atrac9.hpp"
#include "core/TrophyChime.hpp"

namespace {

void Put32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void Put16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
}

void Chunk(std::vector<std::uint8_t>& out, const char* id, const std::vector<std::uint8_t>& body) {
    out.insert(out.end(), id, id + 4);
    Put32(out, static_cast<std::uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    if (body.size() & 1) out.push_back(0);
}

struct At9Options {
    bool atrac9 = true;
    std::uint32_t factFrames = 0;  // 0: no fact chunk
    std::uint32_t factSkip = 0;
    std::uint32_t loopStart = 0, loopEnd = 0;  // loopEnd 0: no smpl chunk
};

constexpr int Superframes = 40;  // of 256 mono samples each

// An .at9 of silence: 48 kHz mono, 256-byte frames, one frame per superframe. Each frame
// is all zeros but for the scale-factor mode (bit 37 set: fixed-length scale factors,
// all zero), the smallest frame the decoder takes.
std::vector<std::uint8_t> SilentAt9(const At9Options& options = {}) {
    std::vector<std::uint8_t> format;
    Put16(format, 0xFFFE);
    Put16(format, 1);
    Put32(format, 48000);
    Put32(format, 48000 * 256 / 256);
    Put16(format, 256);
    Put16(format, 16);
    Put16(format, 34);
    Put16(format, 256);
    Put32(format, 4);
    const std::uint8_t atrac9[16] = {0xD2, 0x42, 0xE1, 0x47, 0xBA, 0x36, 0x8D, 0x4D, 0x88, 0xFC, 0x61, 0x65, 0x4F, 0x8C, 0x83, 0x6C};
    format.insert(format.end(), atrac9, atrac9 + 16);
    if (!options.atrac9) format[format.size() - 1] ^= 0xFF;
    Put32(format, 1);  // version
    // Sync byte, 48 kHz / mono, 256-byte frames, one frame per superframe.
    format.insert(format.end(), {0xFE, 0x70, 0x1F, 0xE0});
    Put32(format, 0);

    std::vector<std::uint8_t> file{'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
    Chunk(file, "fmt ", format);
    if (options.factFrames > 0) {
        std::vector<std::uint8_t> fact;
        Put32(fact, options.factFrames);
        Put32(fact, 0);
        Put32(fact, options.factSkip);
        Chunk(file, "fact", fact);
    }
    if (options.loopEnd > 0) {
        std::vector<std::uint8_t> sampler(0x3C, 0);
        sampler[0x1C] = 1;
        for (int i = 0; i < 4; ++i) {
            sampler[0x2C + i] = static_cast<std::uint8_t>(options.loopStart >> (8 * i));
            sampler[0x30 + i] = static_cast<std::uint8_t>(options.loopEnd >> (8 * i));
        }
        Chunk(file, "smpl", sampler);
    }
    std::vector<std::uint8_t> data(Superframes * 256, 0);
    for (int i = 0; i < Superframes; ++i) data[i * 256 + 4] = 0x04;
    Chunk(file, "data", data);
    const auto size = static_cast<std::uint32_t>(file.size() - 8);
    std::memcpy(file.data() + 4, &size, 4);  // little-endian hosts only, as the launcher is
    return file;
}

bool Throws(const std::vector<std::uint8_t>& file) {
    try {
        launcher::DecodeAt9(file);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

}

TEST(DecodesAt9) {
    const auto audio = launcher::DecodeAt9(SilentAt9());
    CHECK_EQ(audio.channels, 1);
    CHECK_EQ(audio.sampleRate, 48000);
    CHECK_EQ(audio.Frames(), std::uint64_t{Superframes * 256});
    CHECK_EQ(audio.loopStart, std::uint64_t{0});
    CHECK_EQ(audio.loopEnd, audio.Frames());
    for (const auto sample : audio.samples) CHECK_EQ(sample, std::int16_t{0});
}

TEST(At9LengthEncoderDelayAndLoop) {
    const auto audio = launcher::DecodeAt9(SilentAt9({.factFrames = 5000, .factSkip = 256, .loopStart = 1000, .loopEnd = 3999}));
    CHECK_EQ(audio.Frames(), std::uint64_t{5000});
    CHECK_EQ(audio.loopStart, std::uint64_t{1000});
    CHECK_EQ(audio.loopEnd, std::uint64_t{4000});
    // A loop past the end is ignored: the whole track repeats.
    const auto past = launcher::DecodeAt9(SilentAt9({.factFrames = 5000, .loopStart = 1000, .loopEnd = 9000}));
    CHECK_EQ(past.loopStart, std::uint64_t{0});
    CHECK_EQ(past.loopEnd, std::uint64_t{5000});
}

TEST(At9RefusesOtherFiles) {
    CHECK(Throws(fixture::Bytes("not audio at all")));
    CHECK(Throws(SilentAt9({.atrac9 = false})));
    auto noData = SilentAt9();
    noData.resize(noData.size() - Superframes * 256 - 8);
    CHECK(Throws(noData));
    auto damaged = SilentAt9();
    std::memset(damaged.data() + damaged.size() - Superframes * 256, 0xFF, Superframes * 256);
    CHECK(Throws(damaged));
}

TEST(TrophyChimesFollowTheStyleAndTheGrade) {
    using launcher::TrophyGrade;
    static constexpr TrophyGrade grades[] = {TrophyGrade::Bronze, TrophyGrade::Silver, TrophyGrade::Gold, TrophyGrade::Platinum};
    for (const char* style : {"classic", "glint", "medal"}) {
        std::size_t shorter = 0;
        for (const auto grade : grades) {
            const auto samples = launcher::TrophyChime(style, grade);
            CHECK_EQ(samples.size() % 2, std::size_t{0});
            float loudest = 0.0f;
            bool finite = true;
            for (const float sample : samples) {
                finite = finite && std::isfinite(sample);
                loudest = std::max(loudest, std::abs(sample));
            }
            CHECK(finite);
            CHECK(loudest > 0.1f);
            CHECK(loudest < 0.4f);
            if (std::string(style) == "classic") {
                CHECK(samples == launcher::TrophyChime("classic", TrophyGrade::Bronze));
            } else {
                CHECK(samples.size() > shorter);  // longer the higher the grade
                shorter = samples.size();
                CHECK(std::abs(samples.back()) < 0.001f);  // no click at its end
                CHECK(samples.size() < std::size_t{2 * 6 * launcher::TrophyChimeRate});  // over before its card
            }
        }
    }
    // A style this build doesn't know: the classic chime.
    CHECK(launcher::TrophyChime("disco", TrophyGrade::Gold) == launcher::TrophyChime("classic", TrophyGrade::Gold));
}
