#include "core/TrophyChime.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <random>

namespace launcher {

namespace {

constexpr double Rate = TrophyChimeRate;
constexpr double Turn = 6.283185307179586;

// Two channels that sounds are added to. pan: -1 (left) to 1 (right).
struct Mix {
    std::vector<float> left;
    std::vector<float> right;
    std::mt19937 random{77};

    explicit Mix(double seconds) : left(static_cast<std::size_t>(seconds * Rate)), right(left.size()) {}

    // Adds sample(i) for a number of seconds from a point in time.
    template <typename Sample>
    void Add(double start, double seconds, double pan, Sample&& sample) {
        const auto first = static_cast<std::size_t>(start * Rate);
        const auto last = std::min(left.size(), first + static_cast<std::size_t>(seconds * Rate));
        const double toLeft = 1.0 - pan * 0.6;
        const double toRight = 1.0 + pan * 0.6;
        for (std::size_t i = first; i < last; ++i) {
            const double value = sample(i - first);
            left[i] += static_cast<float>(value * toLeft);
            right[i] += static_cast<float>(value * toRight);
        }
    }

    // One dying sine. It turns a complex number instead of calling sin and exp for every sample.
    void Partial(double start, double frequency, double level, double decay, double attack, double pan) {
        if (frequency > 16000.0) return;
        const auto step = std::polar(std::exp(-decay / Rate), Turn * frequency / Rate);
        std::complex<double> state = level;
        Add(start, std::min(4.0, 8.0 / decay), pan, [&](std::size_t i) {
            const double value = state.imag() * std::min(1.0, static_cast<double>(i) / Rate * attack);
            state *= step;
            return value;
        });
    }

    void Bell(double start, double frequency, double level, double decay, double pan = 0.0) {
        Partial(start, frequency, level, decay, 300.0, pan);
        Partial(start, frequency * 2.0, level * 0.3, decay * 2.0, 300.0, pan);
        Partial(start, frequency * 3.0, level * 0.08, decay * 3.4, 300.0, pan);
    }

    // Struck metal: overtones that aren't multiples of the note, which die sooner the higher they are.
    void Metal(double start, double frequency, double level, double decay, double bright, double pan = 0.0) {
        Partial(start, frequency, level, decay, 900.0, pan);
        Partial(start, frequency * 1.006, level * 0.6, decay * 1.1, 900.0, pan);
        Partial(start, frequency * 2.76, level * 0.55 * bright, decay * 1.7, 900.0, pan);
        Partial(start, frequency * 5.4, level * 0.34 * bright, decay * 2.8, 900.0, pan);
        Partial(start, frequency * 8.93, level * 0.2 * bright, decay * 4.5, 900.0, pan);
    }

    // Noise in a band that moves from one frequency to another. shape: its loudness, 0 to 1 through it.
    template <typename Shape>
    void Noise(double start, double seconds, double level, double from, double to, Shape&& shape) {
        double low = 0.0;
        double lower = 0.0;
        Add(start, seconds, 0.0, [&](std::size_t i) {
            const double part = static_cast<double>(i) / Rate / seconds;
            const double cutoff = from * std::pow(to / from, part);
            const double white = static_cast<double>(random()) / 2147483648.0 - 1.0;
            low += (1.0 - std::exp(-Turn * cutoff / Rate)) * (white - low);
            lower += (1.0 - std::exp(-Turn * cutoff * 0.25 / Rate)) * (low - lower);
            return level * (low - lower) * shape(part);
        });
    }

    void Thump(double start, double level, double frequency) {
        double phase = 0.0;
        Add(start, 0.5, 0.0, [&](std::size_t i) {
            const double t = static_cast<double>(i) / Rate;
            phase += Turn * (frequency + 75.0 * std::exp(-t * 28.0)) / Rate;
            return level * std::min(1.0, t * 500.0) * std::exp(-t * 11.0) * std::sin(phase);
        });
    }
};

// A small room: four echoes side by side, then two that smear them.
std::vector<float> Room(const std::vector<float>& input, std::size_t spread) {
    std::vector<float> output(input.size());
    for (const std::size_t length : {1557, 1617, 1491, 1422}) {
        std::vector<float> line(length + spread);
        std::size_t at = 0;
        float damped = 0.0f;
        for (std::size_t i = 0; i < input.size(); ++i) {
            const float delayed = line[at];
            damped = delayed * 0.75f + damped * 0.25f;
            line[at] = input[i] * 0.25f + damped * 0.82f;
            output[i] += delayed;
            at = (at + 1) % line.size();
        }
    }
    for (const std::size_t length : {556, 441}) {
        std::vector<float> line(length + spread);
        std::size_t at = 0;
        for (auto& sample : output) {
            const float delayed = line[at];
            const float value = sample + delayed * 0.5f;
            line[at] = value;
            sample = delayed - value * 0.5f;
            at = (at + 1) % line.size();
        }
    }
    return output;
}

// Adds the room, sets the loudest point to peak and joins the channels.
std::vector<float> Finish(const Mix& mix, float wet, float peak) {
    const auto roomLeft = Room(mix.left, 0);
    const auto roomRight = Room(mix.right, 23);
    std::vector<float> samples(mix.left.size() * 2);
    float loudest = 1e-6f;
    for (std::size_t i = 0; i < mix.left.size(); ++i) {
        samples[i * 2] = mix.left[i] + wet * roomLeft[i];
        samples[i * 2 + 1] = mix.right[i] + wet * roomRight[i];
        loudest = std::max({loudest, std::abs(samples[i * 2]), std::abs(samples[i * 2 + 1])});
    }
    const float fade = static_cast<float>(0.15 * Rate);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] *= peak / loudest * std::min(1.0f, static_cast<float>(mix.left.size() - 1 - i / 2) / fade);
    }
    return samples;
}

int Rank(TrophyGrade grade) {
    switch (grade) {
    case TrophyGrade::Bronze: return 0;
    case TrophyGrade::Silver: return 1;
    case TrophyGrade::Gold: return 2;
    case TrophyGrade::Platinum: return 3;
    }
    return 0;
}

// A short plain chime, without a room around it, in the same voice for every grade: two
// notes for bronze, a quick three for silver, four that bounce up for gold, and for
// platinum a run into a chord that rings on.
std::vector<float> Classic(int rank) {
    struct Note {
        float start;
        float frequency;
        float level;
        float decay;
    };
    static constexpr std::array<double, 4> seconds{0.75, 0.9, 1.1, 2.0};
    static const std::array<std::vector<Note>, 4> notes{{
        {{0.0f, 987.77f, 0.10f, 6.0f}, {0.12f, 1318.5f, 0.10f, 6.0f}},
        {{0.0f, 1174.66f, 0.10f, 7.0f}, {0.09f, 1479.98f, 0.10f, 7.0f}, {0.18f, 1760.0f, 0.10f, 5.5f}},
        {{0.0f, 783.99f, 0.10f, 6.0f}, {0.10f, 1174.66f, 0.10f, 6.0f}, {0.20f, 987.77f, 0.10f, 6.0f}, {0.32f, 1567.98f, 0.11f, 4.5f}},
        {{0.0f, 1046.5f, 0.09f, 7.0f}, {0.08f, 1318.51f, 0.09f, 7.0f}, {0.16f, 1567.98f, 0.09f, 7.0f},
         {0.32f, 523.25f, 0.06f, 2.4f}, {0.32f, 1046.5f, 0.05f, 2.4f}, {0.32f, 1318.51f, 0.05f, 2.4f}, {0.32f, 1567.98f, 0.05f, 2.4f}, {0.32f, 2093.0f, 0.07f, 2.8f}},
    }};
    const auto at = static_cast<std::size_t>(rank);
    const auto rate = static_cast<float>(Rate);
    std::vector<float> samples(static_cast<std::size_t>(Rate * seconds[at]) * 2);
    const std::size_t frames = samples.size() / 2;
    for (const auto& note : notes[at]) {
        const auto first = static_cast<std::size_t>(note.start * rate);
        for (std::size_t i = first; i < frames; ++i) {
            const float t = static_cast<float>(i - first) / rate;
            const float envelope = std::min(1.0f, t * 200.0f) * std::exp(-t * note.decay);
            const float value = note.level * envelope * (std::sin(6.2831853f * note.frequency * t) + 0.3f * std::sin(6.2831853f * note.frequency * 2.0f * t));
            samples[i * 2] += value;
            samples[i * 2 + 1] += value;
        }
    }
    // What is left of the notes fades out, so the end doesn't click.
    const auto fade = static_cast<std::size_t>(Rate * 0.1);
    for (std::size_t i = frames - fade; i < frames; ++i) {
        const float left = static_cast<float>(frames - 1 - i) / static_cast<float>(fade);
        samples[i * 2] *= left;
        samples[i * 2 + 1] *= left;
    }
    return samples;
}

// The loudest point of each grade's sound, bronze to platinum.
constexpr std::array<float, 4> Peaks{0.22f, 0.26f, 0.30f, 0.36f};

// Bells that climb: two for bronze (the classic chime's) up to eight for platinum.
std::vector<float> Glint(int rank) {
    static constexpr std::array<double, 4> seconds{1.6, 1.9, 2.4, 3.4};
    static constexpr std::array<double, 4> steps{0.12, 0.11, 0.095, 0.085};
    static const std::array<std::vector<double>, 4> notes{{
        {987.77, 1318.51},
        {987.77, 1318.51, 1661.22},
        {659.25, 987.77, 1318.51, 1661.22, 1975.53},
        {659.25, 830.61, 987.77, 1318.51, 1661.22, 1975.53, 2637.02, 3322.44},
    }};
    const auto at = static_cast<std::size_t>(rank);
    Mix mix(seconds[at]);
    const auto& climb = notes[at];
    for (std::size_t i = 0; i < climb.size(); ++i) {
        const bool last = i + 1 == climb.size();
        const double pan = (static_cast<double>(i) / static_cast<double>(climb.size() - 1) - 0.5) * 0.9;
        mix.Bell(0.05 + static_cast<double>(i) * steps[at], climb[i], climb[i] > 2000.0 ? 0.18 : 0.3, last ? 3.0 : 5.5 - 0.5 * rank, pan);
    }
    if (rank == 2) mix.Bell(0.05, 329.63, 0.18, 2.4);
    if (rank == 3) {
        double pan = -0.45;
        for (const double frequency : {329.63, 493.88, 659.25, 830.61}) {
            mix.Bell(0.05 + 8 * steps[at], frequency, 0.2, 1.7, pan);
            pan += 0.3;
        }
    }
    return Finish(mix, 0.2f, Peaks[at]);
}

// The medal falls and strikes: a dull clunk, a clean ring, a bright one that bounces, a gong.
std::vector<float> Medal(int rank) {
    static constexpr std::array<double, 4> seconds{1.7, 2.1, 2.5, 4.0};
    const auto at = static_cast<std::size_t>(rank);
    const double lands = MedalLands;
    Mix mix(seconds[at]);
    mix.Noise(0.02, lands - 0.02, 0.35 + 0.1 * rank, 300.0, 5000.0, [](double part) { return part * part * std::min(1.0, (1.0 - part) * 12.0); });
    switch (rank) {
    case 0:
        mix.Metal(lands, 392.0, 0.55, 9.0, 0.7);
        mix.Metal(lands + 0.2, 415.0, 0.16, 12.0, 0.6);
        mix.Thump(lands, 0.5, 55.0);
        break;
    case 1:
        mix.Metal(lands, 880.0, 0.5, 4.2, 0.6);
        mix.Metal(lands + 0.22, 880.0, 0.16, 5.5, 0.5, 0.3);
        mix.Thump(lands, 0.35, 70.0);
        break;
    case 2:
        mix.Metal(lands, 1174.66, 0.5, 3.2, 0.55, -0.2);
        mix.Metal(lands + 0.22, 1174.66, 0.275, 3.6, 0.55, 0.0);
        mix.Metal(lands + 0.36, 1480.0, 0.151, 4.0, 0.55, 0.2);
        mix.Metal(lands + 0.45, 1760.0, 0.083, 4.4, 0.55, 0.4);
        mix.Bell(lands, 587.33, 0.25, 2.6);
        mix.Thump(lands, 0.45, 65.0);
        break;
    default: {
        mix.Metal(lands, 146.83, 0.6, 1.15, 0.5);
        mix.Metal(lands, 220.5, 0.3, 1.4, 0.4, 0.4);
        mix.Thump(lands, 0.8, 45.0);
        mix.Noise(lands, 1.8, 0.16, 9000.0, 3500.0, [](double part) { return std::exp(-part * 4.0); });
        double start = lands + 0.28;
        double pan = -0.6;
        for (const double frequency : {1174.66, 1480.0, 1760.0, 2349.32, 2960.0, 3520.0}) {
            mix.Bell(start, frequency, 0.13, 2.6, pan);
            start += 0.11;
            pan = -pan;
        }
    }
    }
    return Finish(mix, 0.18f + 0.05f * static_cast<float>(rank), Peaks[at]);
}

}  // namespace

std::vector<float> TrophyChime(std::string_view style, TrophyGrade grade) {
    if (style == "glint") return Glint(Rank(grade));
    if (style == "medal") return Medal(Rank(grade));
    return Classic(Rank(grade));
}

}  // namespace launcher
