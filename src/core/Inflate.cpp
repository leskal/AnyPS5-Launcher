#include "core/Inflate.hpp"

#include <array>
#include <cstring>
#include <stdexcept>

namespace launcher {

namespace {

constexpr int FastBits = 10;
constexpr int MaxBits = 15;

struct BadData : std::runtime_error {
    BadData() : std::runtime_error("damaged compressed data") {}
};

class Bits {
public:
    explicit Bits(std::span<const std::uint8_t> input) : data_(input) {}

    // Makes sure at least 25 bits are buffered when the input has them.
    void Refill() {
        while (count_ <= 56) {
            if (at_ < data_.size()) {
                buffer_ |= static_cast<std::uint64_t>(data_[at_++]) << count_;
            } else {
                if (padding_ > 8) break;  // well past the end: bad data
                ++padding_;
            }
            count_ += 8;
        }
    }

    std::uint32_t Peek(int bits) const { return static_cast<std::uint32_t>(buffer_ & ((1ull << bits) - 1)); }

    void Drop(int bits) {
        if (bits > count_) throw BadData();
        buffer_ >>= bits;
        count_ -= bits;
    }

    std::uint32_t Take(int bits) {
        if (bits == 0) return 0;
        if (count_ < bits) Refill();
        const auto value = Peek(bits);
        Drop(bits);
        return value;
    }

    // Stored blocks start on a byte.
    void AlignToByte() { Drop(count_ % 8); }

    bool PastEnd() const { return padding_ > 0 && count_ < 8 * static_cast<int>(padding_); }

    std::uint64_t buffer_ = 0;
    int count_ = 0;

private:
    std::span<const std::uint8_t> data_;
    std::size_t at_ = 0;
    unsigned padding_ = 0;
};

struct Huffman {
    std::array<std::uint16_t, 1 << FastBits> fast{};  // symbol | length << 9; length 0: a longer code
    std::array<std::uint16_t, MaxBits + 1> count{};
    std::array<std::uint16_t, 320> symbols{};

    void Build(const std::uint8_t* lengths, int n) {
        count.fill(0);
        fast.fill(0);
        for (int i = 0; i < n; ++i) ++count[lengths[i]];
        count[0] = 0;
        int left = 1;
        for (int len = 1; len <= MaxBits; ++len) {
            left = (left << 1) - count[len];
            if (left < 0) throw BadData();  // over-subscribed
        }
        std::array<std::uint16_t, MaxBits + 2> offsets{};
        for (int len = 1; len < MaxBits; ++len) offsets[len + 1] = static_cast<std::uint16_t>(offsets[len] + count[len]);
        for (int i = 0; i < n; ++i) {
            if (lengths[i] != 0) symbols[offsets[lengths[i]]++] = static_cast<std::uint16_t>(i);
        }
        // Canonical codes, entered bit-reversed in the fast table.
        std::array<std::uint32_t, MaxBits + 2> next{};
        std::uint32_t code = 0;
        for (int len = 1; len <= MaxBits; ++len) {
            next[len] = code;
            code = (code + count[len]) << 1;
        }
        for (int i = 0; i < n; ++i) {
            const int len = lengths[i];
            if (len == 0) continue;
            const std::uint32_t value = next[len]++;
            if (len > FastBits) continue;
            std::uint32_t reversed = 0;
            for (int b = 0; b < len; ++b) reversed |= ((value >> b) & 1u) << (len - 1 - b);
            for (std::uint32_t at = reversed; at < (1u << FastBits); at += 1u << len) {
                fast[at] = static_cast<std::uint16_t>(i | (len << 9));
            }
        }
    }

    int Decode(Bits& bits) const {
        if (bits.count_ < MaxBits) bits.Refill();
        const auto entry = fast[bits.Peek(FastBits)];
        if (entry != 0) {
            bits.Drop(entry >> 9);
            return entry & 0x1ff;
        }
        // A longer code: one bit at a time, the canonical way.
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MaxBits; ++len) {
            code |= static_cast<int>(bits.Take(1));
            const int n = count[len];
            if (code - n < first) return symbols[static_cast<std::size_t>(index + (code - first))];
            index += n;
            first += n;
            first <<= 1;
            code <<= 1;
        }
        throw BadData();
    }
};

constexpr std::uint16_t LengthBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::uint8_t LengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::uint16_t DistanceBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::uint8_t DistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

}

std::size_t InflateRaw(std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
    Bits bits(input);
    bits.Refill();
    std::size_t out = 0;
    Huffman literals, distances;
    bool last = false;
    while (!last) {
        last = bits.Take(1) != 0;
        const auto type = bits.Take(2);
        if (type == 0) {
            bits.AlignToByte();
            const auto length = bits.Take(16);
            const auto inverse = bits.Take(16);
            if ((length ^ 0xffff) != inverse) throw BadData();
            if (out + length > output.size()) throw std::runtime_error("decompressed data larger than expected");
            for (std::uint32_t i = 0; i < length; ++i) output[out++] = static_cast<std::uint8_t>(bits.Take(8));
            continue;
        }
        if (type == 3) throw BadData();
        std::array<std::uint8_t, 320> lengths{};
        if (type == 1) {
            for (int i = 0; i < 144; ++i) lengths[static_cast<std::size_t>(i)] = 8;
            for (int i = 144; i < 256; ++i) lengths[static_cast<std::size_t>(i)] = 9;
            for (int i = 256; i < 280; ++i) lengths[static_cast<std::size_t>(i)] = 7;
            for (int i = 280; i < 288; ++i) lengths[static_cast<std::size_t>(i)] = 8;
            literals.Build(lengths.data(), 288);
            std::array<std::uint8_t, 30> fixedDistances{};
            fixedDistances.fill(5);
            distances.Build(fixedDistances.data(), 30);
        } else {
            const int nlen = static_cast<int>(bits.Take(5)) + 257;
            const int ndist = static_cast<int>(bits.Take(5)) + 1;
            const int ncode = static_cast<int>(bits.Take(4)) + 4;
            if (nlen > 286 || ndist > 30) throw BadData();
            static constexpr std::uint8_t Order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            std::array<std::uint8_t, 19> codeLengths{};
            for (int i = 0; i < ncode; ++i) codeLengths[Order[i]] = static_cast<std::uint8_t>(bits.Take(3));
            Huffman codes;
            codes.Build(codeLengths.data(), 19);
            int at = 0;
            while (at < nlen + ndist) {
                const int symbol = codes.Decode(bits);
                if (symbol < 16) {
                    lengths[static_cast<std::size_t>(at++)] = static_cast<std::uint8_t>(symbol);
                    continue;
                }
                int repeat = 0;
                std::uint8_t value = 0;
                if (symbol == 16) {
                    if (at == 0) throw BadData();
                    value = lengths[static_cast<std::size_t>(at - 1)];
                    repeat = 3 + static_cast<int>(bits.Take(2));
                } else if (symbol == 17) {
                    repeat = 3 + static_cast<int>(bits.Take(3));
                } else {
                    repeat = 11 + static_cast<int>(bits.Take(7));
                }
                if (at + repeat > nlen + ndist) throw BadData();
                while (repeat-- > 0) lengths[static_cast<std::size_t>(at++)] = value;
            }
            if (lengths[256] == 0) throw BadData();  // no end-of-block code
            literals.Build(lengths.data(), nlen);
            distances.Build(lengths.data() + nlen, ndist);
        }
        for (;;) {
            const int symbol = literals.Decode(bits);
            if (symbol < 256) {
                if (out >= output.size()) throw std::runtime_error("decompressed data larger than expected");
                output[out++] = static_cast<std::uint8_t>(symbol);
                continue;
            }
            if (symbol == 256) break;
            const int lengthCode = symbol - 257;
            if (lengthCode >= 29) throw BadData();
            const std::size_t length = LengthBase[lengthCode] + bits.Take(LengthExtra[lengthCode]);
            const int distanceCode = distances.Decode(bits);
            if (distanceCode >= 30) throw BadData();
            const std::size_t distance = DistanceBase[distanceCode] + bits.Take(DistanceExtra[distanceCode]);
            if (distance > out) throw BadData();
            if (out + length > output.size()) throw std::runtime_error("decompressed data larger than expected");
            std::uint8_t* to = output.data() + out;
            const std::uint8_t* from = to - distance;
            if (distance >= length) {
                std::memcpy(to, from, length);
            } else {
                for (std::size_t i = 0; i < length; ++i) to[i] = from[i];
            }
            out += length;
        }
        if (bits.PastEnd()) throw BadData();
    }
    return out;
}

}
