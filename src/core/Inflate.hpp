#pragma once

#include <cstdint>
#include <span>

namespace launcher {

// Decodes raw DEFLATE data (RFC 1951, no zlib or gzip header) into output, which must
// hold the whole result. Returns the decoded size; throws on bad data or a full output.
std::size_t InflateRaw(std::span<const std::uint8_t> input, std::span<std::uint8_t> output);

}
