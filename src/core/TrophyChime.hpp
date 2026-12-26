#pragma once

#include <string_view>
#include <vector>

#include "core/Trophies.hpp"

namespace launcher {

// The sound of a trophy card, made in code: interleaved stereo at TrophyChimeRate.
// style is the setting trophyStyle: "classic" is a short plain
// chime, "glint" has more bells the higher the grade, "medal" strikes each grade's own
// metal. Each grade sounds different in all three.
inline constexpr int TrophyChimeRate = 48000;

// When the medal lands, in seconds after the card starts; its picture and its sound share it.
inline constexpr float MedalLands = 0.5f;

std::vector<float> TrophyChime(std::string_view style, TrophyGrade grade);

}  // namespace launcher
