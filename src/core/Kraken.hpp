#pragma once

#include <cstdint>
#include <span>

// Kraken (Oodle) blocks as a PS5 package's game image stores them: without Oodle's own
// headers. A block is one or two chunks of 128 KiB; the package's layout file gives their
// kinds (flags) and the stored size of the first.

namespace launcher {

inline constexpr std::uint32_t KrakenFirstDelta = 0x01;    // chunk 1: literals are differences
inline constexpr std::uint32_t KrakenFirstLz = 0x02;       // chunk 1: has matches, not only literals
inline constexpr std::uint32_t KrakenSecondDelta = 0x10;   // the same of chunk 2
inline constexpr std::uint32_t KrakenSecondLz = 0x20;
inline constexpr std::uint32_t KrakenSecondRestart = 0x40;  // chunk 2 starts with 8 plain bytes of its own

// Decodes stored into out, exactly its size. Throws std::runtime_error when the data is
// damaged or uses a kind of coding that isn't supported.
void DecodeKrakenBlock(std::span<const std::uint8_t> stored, std::uint32_t flags, std::uint32_t firstChunk, std::span<std::uint8_t> out);

}
