#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

// A small Kraken compressor for the tests: enough to make every kind of block the decoder
// reads, with no care for the size.

namespace fixture::kraken {

using Bytes = std::vector<std::uint8_t>;

inline void Append(Bytes& to, const Bytes& from) { to.insert(to.end(), from.begin(), from.end()); }

// Bits from the most significant one down.
class HighBits {
public:
    void Put(std::uint32_t value, int bits) {
        for (int i = bits - 1; i >= 0; --i, ++used_) {
            if (used_ % 8 == 0) bytes.push_back(0);
            bytes.back() = static_cast<std::uint8_t>(bytes.back() | (((value >> i) & 1) << (7 - used_ % 8)));
        }
    }
    Bytes bytes;

private:
    std::size_t used_ = 0;
};

// Bits from the least significant one up.
class LowBits {
public:
    void Put(std::uint32_t value, int bits) {
        for (int i = 0; i < bits; ++i, ++used_) {
            if (used_ % 8 == 0) bytes.push_back(0);
            bytes.back() = static_cast<std::uint8_t>(bytes.back() | (((value >> i) & 1) << (used_ % 8)));
        }
    }
    Bytes bytes;

private:
    std::size_t used_ = 0;
};

// One stream forwards and one backwards, meeting in the middle.
inline Bytes Join(const Bytes& forwards, const Bytes& backwards) {
    Bytes joined = forwards;
    joined.insert(joined.end(), backwards.rbegin(), backwards.rend());
    return joined;
}

inline Bytes Packed(int kind, std::size_t size, const Bytes& stored) {
    const auto fields = (static_cast<std::uint64_t>(kind) << 36) | (static_cast<std::uint64_t>(size - 1) << 18) | stored.size();
    Bytes out;
    for (int shift = 32; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(fields >> shift));
    Append(out, stored);
    return out;
}

inline Bytes Plain(const Bytes& data) {
    Bytes out{static_cast<std::uint8_t>(data.size() >> 16), static_cast<std::uint8_t>(data.size() >> 8), static_cast<std::uint8_t>(data.size())};
    Append(out, data);
    return out;
}

enum class Lengths { Listed, Runs };

// Code lengths of at most 11 bits that use up every code: halves of the symbols by turns, the common ones first.
inline std::array<int, 256> CodeLengths(const Bytes& data) {
    std::array<std::size_t, 256> counts{};
    for (const auto byte : data) ++counts[byte];
    std::vector<std::size_t> symbols;
    for (std::size_t i = 0; i < 256; ++i) {
        if (counts[i] != 0) symbols.push_back(i);
    }
    std::stable_sort(symbols.begin(), symbols.end(), [&](auto a, auto b) { return counts[a] > counts[b]; });
    std::array<int, 256> lengths{};
    // Each of the first few takes half of what is left; the others share the rest evenly.
    std::size_t next = 0;
    int depth = 0;
    while (symbols.size() - next > 1 && depth < 3 && symbols.size() < 200) {
        lengths[symbols[next++]] = ++depth;
    }
    const auto left = symbols.size() - next;
    const int width = std::bit_width(left) - 1;
    const auto longer = 2 * (left - (std::size_t{1} << width));
    for (std::size_t i = 0; i < left; ++i) lengths[symbols[next + i]] = std::max(1, depth + width + (i >= left - longer ? 1 : 0));
    return lengths;
}

// Three streams, or twice three.
inline Bytes Huffman(const Bytes& data, Lengths form, bool halves) {
    const auto lengths = CodeLengths(data);
    const auto symbols = static_cast<int>(std::count_if(lengths.begin(), lengths.end(), [](int length) { return length != 0; }));
    HighBits table;
    const auto rice = [&](int value, int low) {
        table.Put(0, value >> low);
        table.Put(1, 1);
        table.Put(static_cast<std::uint32_t>(value & ((1 << low) - 1)), low);
    };
    if (symbols == 1) {
        table.Put(0, 2);
        table.Put(1, 8);
        table.Put(data[0], 8);
        return Packed(halves ? 4 : 2, data.size(), table.bytes);
    }
    if (form == Lengths::Listed) {
        table.Put(0, 2);
        table.Put(static_cast<std::uint32_t>(symbols), 8);
        table.Put(4, 3);
        for (std::size_t i = 0; i < 256; ++i) {
            if (lengths[i] == 0) continue;
            table.Put(static_cast<std::uint32_t>(i), 8);
            table.Put(static_cast<std::uint32_t>(lengths[i] - 1), 4);
        }
    } else {
        constexpr int Low = 1;
        table.Put(1, 2);
        table.Put(Low, 2);
        table.Put(lengths[0] != 0 ? 1 : 0, 1);
        const auto run = [&](std::size_t count) {
            const auto value = static_cast<std::uint32_t>(count + 1);
            table.Put(value, 2 * (std::bit_width(value) - 1));
        };
        int average = 32;
        for (std::size_t i = 0; i < 256;) {
            const bool used = lengths[i] != 0;
            auto end = i;
            while (end < 256 && (lengths[end] != 0) == used) ++end;
            run(end - i);
            for (; i < end; ++i) {
                if (!used) continue;
                const int off = lengths[i] - ((average + 2) >> 2);
                rice(off < 0 ? -off * 2 - 1 : off * 2, Low);
                average = lengths[i] + ((3 * average + 2) >> 2);
            }
        }
    }
    std::array<std::uint32_t, 256> codes{};
    std::uint32_t code = 0;
    for (int length = 1; length <= 11; ++length, code <<= 1) {
        for (std::size_t i = 0; i < 256; ++i) {
            if (lengths[i] != length) continue;
            for (int bit = 0; bit < length; ++bit) codes[i] |= ((code >> bit) & 1) << (length - 1 - bit);
            ++code;
        }
    }
    const auto streams = [&](std::size_t from, std::size_t to) {
        LowBits out[3];
        for (auto i = from; i < to; ++i) out[(i - from) % 3].Put(codes[data[i]], lengths[data[i]]);
        const auto split = out[0].bytes.size();
        Bytes joined{static_cast<std::uint8_t>(split), static_cast<std::uint8_t>(split >> 8)};
        Append(joined, out[0].bytes);
        Append(joined, Join(out[2].bytes, out[1].bytes));
        return joined;
    };
    auto stored = table.bytes;
    if (!halves) {
        Append(stored, streams(0, data.size()));
    } else {
        const auto half = (data.size() + 1) / 2;
        const auto left = streams(0, half);
        for (int shift = 0; shift < 24; shift += 8) stored.push_back(static_cast<std::uint8_t>(left.size() >> shift));
        Append(stored, left);
        Append(stored, streams(half, data.size()));
    }
    return Packed(halves ? 4 : 2, data.size(), stored);
}

// Huffman where it helps; an array can't be stored larger than it is.
inline Bytes Smaller(const Bytes& data) {
    if (data.empty()) return Plain(data);
    const auto packed = Huffman(data, Lengths::Runs, false);
    return packed.size() - 5 < data.size() ? packed : Plain(data);
}

// tANS with 256 states for data of at most 8 different bytes.
inline Bytes Tans(const Bytes& data) {
    constexpr int StateBits = 8;
    std::map<std::uint8_t, std::uint32_t> weights;  // first how often each byte comes
    for (auto i = data.begin(); i != data.end() - 5; ++i) ++weights[*i];
    if (weights.size() < 2) weights[static_cast<std::uint8_t>(data[0] + 1)] = 0;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> order;  // the rarest first
    for (const auto& [symbol, count] : weights) order.emplace_back(count, symbol);
    std::sort(order.begin(), order.end());
    std::uint32_t weight = 0, left = 256;
    HighBits table;
    table.Put(0, 1);              // reserved
    table.Put(StateBits - 8, 2);
    table.Put(0, 1);              // a short list
    table.Put(static_cast<std::uint32_t>(weights.size() - 2), 3);
    table.Put(4, 4);
    for (std::size_t i = 0; i + 1 < order.size(); ++i) {
        const auto more = i == 0 ? 1 : 2 * static_cast<std::uint32_t>(i + 1);
        weight += more;
        table.Put(order[i].second, 8);
        table.Put(more, 4);
        weights[order[i].second] = weight;
        left -= weight;
    }
    weights[order.back().second] = left;
    table.Put(order.back().second, 8);

    struct State {
        std::uint8_t symbol;
        int bits;
        std::uint32_t base;
    };
    std::vector<State> states(256);
    const auto singles = static_cast<std::uint32_t>(std::count_if(weights.begin(), weights.end(), [](const auto& item) { return item.second == 1; }));
    // The places of the symbols go round the four quarters, one place each.
    const auto dealt = 256 - singles;
    std::vector<std::vector<std::uint8_t>> quarters(4);
    std::uint32_t turn = 0, single = dealt;
    std::map<std::uint8_t, std::uint32_t> value = weights;
    for (const auto& [symbol, of] : weights) {
        if (of == 1) {
            states[single++].symbol = symbol;
            continue;
        }
        for (std::uint32_t i = 0; i < of; ++i) quarters[turn++ % 4].push_back(symbol);
    }
    std::uint32_t place = 0;
    for (const auto& quarter : quarters) {
        for (const auto symbol : quarter) states[place++].symbol = symbol;
    }
    for (auto& state : states) {
        const auto x = value[state.symbol]++;
        state.bits = StateBits + 1 - std::bit_width(x);
        state.base = (x << state.bits) & 255;
    }

    // Backwards from the last five bytes, which are the states the lanes end in.
    const auto coded = data.size() - 5;
    std::array<std::uint32_t, 5> lanes{};
    for (std::size_t i = 0; i < 5; ++i) lanes[i] = data[coded + i];
    std::vector<std::pair<std::uint32_t, int>> bits(coded);
    for (auto i = coded; i-- > 0;) {
        auto& lane = lanes[i % 5];
        for (std::uint32_t s = 0; s < 256; ++s) {
            const auto& state = states[s];
            if (state.symbol != data[i] || lane < state.base || lane >= state.base + (1u << state.bits)) continue;
            bits[i] = {lane - state.base, state.bits};
            lane = s;
            break;
        }
    }
    LowBits ways[2];
    for (std::size_t i = 0; i < 5; ++i) ways[i % 2].Put(lanes[i], StateBits);
    for (std::size_t i = 0; i < coded; ++i) ways[i / 5 % 2].Put(bits[i].first, bits[i].second);
    auto stored = table.bytes;
    Append(stored, Join(ways[0].bytes, ways[1].bytes));
    return Packed(1, data.size(), stored);
}

// Runs of one byte, and copies of the rest.
inline Bytes Runs(const Bytes& data) {
    Bytes bytes, commands;  // the commands are read from the end
    int repeated = 0;
    const auto wide = [&](std::size_t value) {
        commands.push_back(static_cast<std::uint8_t>(value >> 8));
        commands.push_back(static_cast<std::uint8_t>(value));
    };
    for (std::size_t i = 0; i < data.size();) {
        auto start = i;
        const auto run = [&](std::size_t at) {
            std::size_t count = 0;
            while (at + count < data.size() && data[at + count] == data[at]) ++count;
            return count;
        };
        while (i < data.size() && run(i) < 8) ++i;
        for (auto left = i - start; left > 0;) {
            const auto count = left >= 64 ? std::min<std::size_t>(left / 64, 0x700) * 64 : left;
            wide(left >= 64 ? 0x1FF + count / 64 : 0x1000 + count);
            bytes.insert(bytes.end(), data.begin() + static_cast<std::ptrdiff_t>(start), data.begin() + static_cast<std::ptrdiff_t>(start + count));
            start += count;
            left -= count;
        }
        if (i == data.size()) break;
        if (data[i] != repeated) {
            repeated = data[i];
            commands.push_back(1);
            bytes.push_back(data[i]);
        }
        for (auto left = run(i); left > 0;) {
            std::size_t count = 0;
            if (left >= 128) {
                count = std::min<std::size_t>(left / 128, 0x700) * 128;
                wide(0x8FF + count / 128);
            } else if (left >= 3 && left <= 15) {
                count = left;
                commands.push_back(static_cast<std::uint8_t>((count << 4) | 15));
            } else {
                count = left;
                wide(0x1000 + (count << 6));
            }
            i += count;
            left -= count;
        }
    }
    Bytes stored{0};
    Append(stored, bytes);
    stored.insert(stored.end(), commands.rbegin(), commands.rend());
    return Packed(3, data.size(), stored);
}

// Two arrays one after another, or three whose pieces are taken by turns.
inline Bytes Several(const Bytes& data, bool turns) {
    if (!turns) {
        const auto middle = data.begin() + static_cast<std::ptrdiff_t>(data.size() / 2);
        Bytes stored{2};
        Append(stored, Plain(Bytes(data.begin(), middle)));
        Append(stored, Huffman(Bytes(middle, data.end()), Lengths::Listed, false));
        return Packed(5, data.size(), stored);
    }
    std::array<Bytes, 3> arrays;
    Bytes from, widths;
    HighBits ways[2];
    std::size_t at = 0;
    for (std::size_t i = 0; at < data.size(); ++i) {
        const auto count = std::min<std::size_t>(data.size() - at, 1 + i * 37 % 400);
        auto& array = arrays[i % 3];
        array.insert(array.end(), data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + count));
        from.push_back(static_cast<std::uint8_t>(1 + i % 3));
        const int width = std::bit_width(count) - 1;
        widths.push_back(static_cast<std::uint8_t>(width));
        ways[i % 2].Put(static_cast<std::uint32_t>(count - (std::size_t{1} << width)), width);
        at += count;
    }
    from.push_back(0);
    Bytes stored{0x80 | 3};
    for (const auto& array : arrays) Append(stored, Smaller(array));
    const auto lengths = Join(ways[0].bytes, ways[1].bytes);
    stored.push_back(static_cast<std::uint8_t>(lengths.size()));
    stored.push_back(static_cast<std::uint8_t>(lengths.size() >> 8));
    Append(stored, Plain(from));
    Append(stored, Plain(widths));
    Append(stored, lengths);
    return Packed(5, data.size(), stored);
}

struct Options {
    bool differences = false;  // literals as the difference from the bytes at the last distance
    int multiple = 0;          // distances as a multiple of this and a rest; 0: the plain way
    bool huffman = true;
    bool restart = true;
};

// The part of data from start to end; earlier bytes may be repeated.
inline Bytes Chunk(const Bytes& data, std::size_t start, std::size_t end, const Options& options) {
    Bytes out, literals, commands, distances, rests, lengths;
    std::vector<std::pair<std::uint32_t, int>> bits;  // the distances'
    std::vector<std::uint32_t> longLengths;
    std::size_t at = start;
    if (options.restart) {
        out.assign(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + 8));
        at += 8;
    }
    std::array<std::size_t, 3> recent{8, 8, 8};
    std::unordered_map<std::uint32_t, std::size_t> seen;
    const auto key = [&](std::size_t i) { return static_cast<std::uint32_t>(data[i] | (data[i + 1] << 8) | (data[i + 2] << 16) | (std::uint32_t{data[i + 3]} << 24)); };
    const std::size_t history = options.restart ? start : 0;
    for (auto i = history; i < at; ++i) seen[key(i)] = i;
    const auto length = [&](std::size_t value) {  // at least 3
        if (value - 3 < 255) {
            lengths.push_back(static_cast<std::uint8_t>(value - 3));
        } else {
            lengths.push_back(255);
            longLengths.push_back(static_cast<std::uint32_t>(value - 3 - 255));
        }
    };
    const auto literal = [&](std::size_t from, std::size_t to) {
        for (auto i = from; i < to; ++i) literals.push_back(static_cast<std::uint8_t>(data[i] - (options.differences ? data[i - recent[0]] : 0)));
    };
    std::size_t from = at;
    while (at + 4 <= end) {
        const auto found = seen.find(key(at));
        const std::size_t back = found == seen.end() ? 0 : at - found->second;
        seen[key(at)] = at;
        if (back < 8) {
            ++at;
            continue;
        }
        std::size_t count = 4;
        while (at + count < end && data[at + count] == data[at + count - back]) ++count;
        literal(from, at);
        const auto run = at - from;
        std::size_t which = 3;
        for (std::size_t i = 3; i-- > 0;) {
            if (recent[i] == back) which = i;
        }
        commands.push_back(static_cast<std::uint8_t>(std::min<std::size_t>(run, 3) | (std::min<std::size_t>(count - 2, 15) << 2) | (which << 6)));
        if (run >= 3) length(run);
        if (count - 2 >= 15) length(count - 14);
        if (which == 3) {
            if (options.multiple == 0) {
                const auto value = back + 248;
                const auto high = static_cast<std::uint32_t>(value >> 4);
                const int width = std::bit_width(high) - 1;
                distances.push_back(static_cast<std::uint8_t>(((width - 4) << 4) | static_cast<int>(value & 15)));
                bits.emplace_back(high - (1u << width), width);
            } else {
                const auto multiple = static_cast<std::size_t>(options.multiple);
                const auto value = static_cast<std::uint32_t>(back / multiple + 8);
                const int width = std::bit_width(value) - 4;
                distances.push_back(static_cast<std::uint8_t>((width << 3) | static_cast<int>((value >> width) - 8)));
                bits.emplace_back(value & ((1u << width) - 1), width);
                rests.push_back(static_cast<std::uint8_t>(back % multiple));
            }
        }
        for (auto i = std::min<std::size_t>(which, 2); i > 0; --i) recent[i] = recent[i - 1];
        recent[0] = back;
        for (auto i = at + 1; i < at + count && i + 4 <= data.size(); i += 5) seen[key(i)] = i;
        at += count;
        from = at;
    }
    literal(from, end);
    const auto array = [&](const Bytes& bytes) { Append(out, options.huffman ? Smaller(bytes) : Plain(bytes)); };
    array(literals);
    array(commands);
    if (options.multiple != 0) out.push_back(static_cast<std::uint8_t>(127 + options.multiple));
    array(distances);
    if (options.multiple > 1) array(rests);
    array(lengths);
    // How many long lengths there are comes first from the back, before that way's distances.
    HighBits ways[2];
    const auto many = static_cast<std::uint32_t>(longLengths.size() + 1);
    ways[1].Put(many, 2 * std::bit_width(many) - 1);
    for (std::size_t i = 0; i < bits.size(); ++i) ways[i % 2].Put(bits[i].first, bits[i].second);
    for (std::size_t i = 0; i < longLengths.size(); ++i) ways[i % 2].Put(longLengths[i] + 64, 2 * std::bit_width(longLengths[i] + 64) - 7);
    Append(out, Join(ways[0].bytes, ways[1].bytes));
    return out;
}


struct Block {
    Bytes stored;
    std::uint32_t flags = 0, firstChunk = 0;  // as DecodeKrakenBlock takes them
};

// One or two chunks of 128 KiB. Without second.restart the second repeats bytes of the first.
inline Block Compress(const Bytes& data, const Options& first = {}, const Options& second = {}) {
    constexpr std::size_t ChunkSize = 0x20000;
    Block block;
    block.stored = Chunk(data, 0, std::min(data.size(), ChunkSize), first);
    block.firstChunk = static_cast<std::uint32_t>(block.stored.size());
    block.flags = 0x02 | (first.differences ? 0x01 : 0);
    if (data.size() > ChunkSize) {
        Append(block.stored, Chunk(data, ChunkSize, data.size(), second));
        block.flags |= 0x20 | (second.differences ? 0x10 : 0) | (second.restart ? 0x40 : 0);
    }
    return block;
}

}
