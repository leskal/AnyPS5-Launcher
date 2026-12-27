#include "core/Kraken.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <vector>

// The format, as far as it matters here. A chunk is a list of commands, each "copy some
// literals, then repeat some earlier bytes". The literals, the commands, and the low parts of
// the distances and lengths are four byte arrays, each packed on its own (stored, Huffman,
// tANS, run lengths, or several such pieces); the rest of the distances and lengths are plain
// bits, read alternately from both ends of what is left. Every array and bit stream has to
// end exactly where its size says, which is what tells damaged data.

namespace launcher {

namespace {

using Input = std::span<const std::uint8_t>;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t ChunkSize = 0x20000;
constexpr int MaxNesting = 8;

[[noreturn]] void Damaged() { throw std::runtime_error("the package is damaged: a compressed block can't be read"); }

void Require(bool ok) {
    if (!ok) Damaged();
}

int HighBit(std::uint32_t value) { return 31 - std::countl_zero(value); }

// Bits read from the most significant one down, through the bytes forwards or backwards. Past
// the end they read as zeros, which Used() shows afterwards.
class HighBits {
public:
    explicit HighBits(Input data, bool backwards = false) : data_(data), backwards_(backwards) {}

    // The next 32 bits, without taking them.
    std::uint32_t Peek() {
        while (count_ <= 56) {
            const std::uint64_t byte = next_ < data_.size() ? data_[backwards_ ? data_.size() - 1 - next_ : next_] : 0;
            window_ |= byte << (56 - count_);
            count_ += 8;
            ++next_;
        }
        return static_cast<std::uint32_t>(window_ >> 32);
    }
    void Skip(int bits) {
        window_ = bits < 64 ? window_ << bits : 0;
        count_ -= bits;
        used_ += static_cast<std::size_t>(bits);
    }
    std::uint32_t Read(int bits) {
        if (bits == 0) return 0;
        const auto value = Peek() >> (32 - bits);
        Skip(bits);
        return value;
    }
    int LeadingZeros() { return std::countl_zero(Peek()); }

    // The bytes touched so far.
    std::size_t Used() const { return (used_ + 7) / 8; }

private:
    Input data_;
    bool backwards_;
    std::uint64_t window_ = 0;
    int count_ = 0;
    std::size_t next_ = 0, used_ = 0;
};

// The same from the least significant bit up: what the Huffman and tANS symbols use.
class LowBits {
public:
    explicit LowBits(Input data, bool backwards = false) : data_(data), backwards_(backwards) {}

    // At least 24 bits, without taking them.
    std::uint32_t Peek() {
        if (count_ < 32) Fill();
        return static_cast<std::uint32_t>(window_);
    }
    void Skip(int bits) {
        window_ >>= bits;
        count_ -= bits;
        used_ += static_cast<std::size_t>(bits);
    }
    std::uint32_t Read(int bits) {
        const auto value = Peek() & ((1u << bits) - 1);
        Skip(bits);
        return value;
    }
    std::size_t Used() const { return (used_ + 7) / 8; }

private:
    void Fill() {
        while (count_ <= 56) {
            const std::uint64_t byte = next_ < data_.size() ? data_[backwards_ ? data_.size() - 1 - next_ : next_] : 0;
            window_ |= byte << count_;
            count_ += 8;
            ++next_;
        }
    }

    Input data_;
    bool backwards_;
    std::uint64_t window_ = 0;
    int count_ = 0;
    std::size_t next_ = 0, used_ = 0;
};

// ---- symbol tables, shared by Huffman and tANS ----

struct SymbolRange {
    int first = 0, count = 0;
};

// How many numbers describe the ranges of symbols in use.
int ReadRangeNumbers(HighBits& bits, int symbols) {
    if (symbols == 256) return 0;
    const int most = 2 * std::min(257 - symbols, symbols);
    const int width = HighBit(static_cast<std::uint32_t>(most - 1)) + 1;
    const int shorter = (1 << width) - most;  // values that take a bit less
    const int value = static_cast<int>(bits.Peek() >> (32 - width));
    if (value / 2 >= shorter) {
        bits.Skip(width);
        return value - shorter;
    }
    bits.Skip(width - 1);
    return value / 2;
}

// count numbers in unary: the zeros before each 1.
std::vector<int> ReadUnary(HighBits& bits, int count) {
    std::vector<int> values(static_cast<std::size_t>(count));
    for (auto& value : values) {
        const int zeros = bits.LeadingZeros();
        Require(zeros < 32);
        bits.Skip(zeros + 1);
        value = zeros;
    }
    return values;
}

// The ranges of symbols in use, from the numbers after the first symbols ones.
std::vector<SymbolRange> ReadRanges(HighBits& bits, const std::vector<int>& numbers, int symbols) {
    auto next = static_cast<std::size_t>(symbols);
    const auto gap = [&] {
        const int width = numbers[next++];
        Require(width < 8);
        return static_cast<int>(bits.Read(width + 1)) + (2 << width) - 1;
    };
    std::vector<SymbolRange> ranges;
    int symbol = 0, used = 0;
    if ((numbers.size() - next) % 2 != 0) symbol = gap();
    while (next < numbers.size()) {
        const int width = numbers[next++];
        Require(width < 9);
        const int count = static_cast<int>(bits.Read(width)) + (1 << width);
        ranges.push_back({symbol, count});
        used += count;
        symbol += count + gap();
    }
    Require(used < symbols && symbol + symbols - used <= 256);
    ranges.push_back({symbol, symbols - used});
    return ranges;
}

// ---- Huffman ----

constexpr int LongestCode = 11;

struct HuffmanTable {
    int symbols = 0;
    std::uint8_t only = 0;  // the symbol when there is just one: it takes no bits
    struct Entry {
        std::uint8_t symbol, bits;
    };
    std::array<Entry, 1 << LongestCode> entries{};  // by the next 11 bits
};

using CodeLengths = std::array<std::uint8_t, 256>;  // 0: not in use

// The difference of a length from the expected one: 0, -1, 1, -2, 2...
int Signed(int value) { return (value & 1) != 0 ? -(value >> 1) - 1 : value >> 1; }

std::uint8_t CheckedLength(int length) {
    Require(length >= 1 && length <= LongestCode);
    return static_cast<std::uint8_t>(length);
}

// Runs of unused and used symbols by turns.
int ReadRunLengths(HighBits& bits, CodeLengths& lengths) {
    const auto run = [&] {
        const int zeros = bits.LeadingZeros();
        Require(zeros < 8);
        return static_cast<int>(bits.Read(2 * (zeros + 1))) - 1;
    };
    const int low = static_cast<int>(bits.Read(2));
    bool skip = bits.Read(1) == 0;
    int symbol = 0, symbols = 0, average = 32;  // in quarters
    for (;;) {
        if (skip) {
            symbol += run();
            if (symbol >= 256) break;
        }
        skip = true;
        const int count = run();
        Require(symbol + count <= 256);
        symbols += count;
        for (int i = 0; i < count; ++i) {
            const int zeros = bits.LeadingZeros();
            Require(zeros <= 20 >> low);
            const int value = static_cast<int>(bits.Read(zeros + low + 1)) + (zeros - 1) * (1 << low);
            const auto length = CheckedLength(Signed(value) + ((average + 2) >> 2));
            average = length + ((3 * average + 2) >> 2);
            lengths[static_cast<std::size_t>(symbol++)] = length;
        }
        if (symbol == 256) break;
    }
    Require(symbol == 256 && symbols >= 2);
    return symbols;
}

int ReadRangeLengths(HighBits& bits, CodeLengths& lengths) {
    const int low = static_cast<int>(bits.Read(2));
    const int symbols = static_cast<int>(bits.Read(8)) + 1;
    const int extra = ReadRangeNumbers(bits, symbols);
    const auto numbers = ReadUnary(bits, symbols + extra);
    std::vector<std::uint8_t> read;
    int sum = 30;
    for (int i = 0; i < symbols; ++i) {
        const int value = Signed(static_cast<int>((static_cast<std::uint32_t>(numbers[static_cast<std::size_t>(i)]) << low) | bits.Read(low)));
        read.push_back(CheckedLength(value + (sum >> 2) + 1));
        sum += value;
    }
    std::size_t next = 0;
    for (const auto& range : ReadRanges(bits, numbers, symbols)) {
        for (int i = 0; i < range.count; ++i) lengths[static_cast<std::size_t>(range.first + i)] = read[next++];
    }
    return symbols;
}

HuffmanTable ReadHuffmanTable(HighBits& bits) {
    HuffmanTable table;
    CodeLengths lengths{};
    if (bits.Read(1) != 0) {
        Require(bits.Read(1) == 0);
        table.symbols = ReadRangeLengths(bits, lengths);
    } else if (bits.Read(1) != 0) {
        table.symbols = ReadRunLengths(bits, lengths);
    } else {
        table.symbols = static_cast<int>(bits.Read(8));
        Require(table.symbols != 0);
        if (table.symbols > 1) {
            const int width = static_cast<int>(bits.Read(3));
            Require(width <= 4);
            for (int i = 0; i < table.symbols; ++i) {
                auto& length = lengths[bits.Read(8)];
                Require(length == 0);
                length = CheckedLength(static_cast<int>(bits.Read(width)) + 1);
            }
        }
    }
    if (table.symbols == 1) {
        if (const auto found = std::find_if(lengths.begin(), lengths.end(), [](auto length) { return length != 0; }); found != lengths.end()) {
            table.only = static_cast<std::uint8_t>(found - lengths.begin());
        } else {
            table.only = static_cast<std::uint8_t>(bits.Read(8));
        }
        return table;
    }
    // Shorter codes come first, and within a length the symbols in order. The bits of a code
    // arrive the other way round, so each place is found by its bits reversed.
    std::uint32_t place = 0;
    for (int length = 1; length <= LongestCode; ++length) {
        for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            if (lengths[symbol] != length) continue;
            const std::uint32_t span = 1u << (LongestCode - length);
            Require(place + span <= table.entries.size());
            for (std::uint32_t i = 0; i < span; ++i, ++place) {
                std::uint32_t reversed = 0;
                for (int bit = 0; bit < LongestCode; ++bit) reversed |= ((place >> bit) & 1) << (LongestCode - 1 - bit);
                table.entries[reversed] = {static_cast<std::uint8_t>(symbol), static_cast<std::uint8_t>(length)};
            }
        }
    }
    Require(place == table.entries.size());
    return table;
}

// Three streams give one symbol each by turns: one up to split, and two in the rest, from its
// end back and from its start.
void ReadHuffmanStreams(const HuffmanTable& table, Input data, std::size_t split, std::span<std::uint8_t> out) {
    Require(split <= data.size());
    const auto rest = data.subspan(split);
    LowBits streams[3] = {LowBits(data.first(split)), LowBits(rest, true), LowBits(rest)};
    const auto one = [&](LowBits& stream) {
        const auto entry = table.entries[stream.Peek() & ((1u << LongestCode) - 1)];
        stream.Skip(entry.bits);
        return entry.symbol;
    };
    std::size_t i = 0;
    for (; i + 3 <= out.size(); i += 3) {
        out[i] = one(streams[0]);
        out[i + 1] = one(streams[1]);
        out[i + 2] = one(streams[2]);
    }
    for (std::size_t s = 0; i < out.size(); ++i, ++s) out[i] = one(streams[s]);
    Require(streams[0].Used() == split && streams[1].Used() + streams[2].Used() == rest.size());
}

std::size_t Le16(Input data, std::size_t at) {
    Require(at + 2 <= data.size());
    return static_cast<std::size_t>(data[at] | (data[at + 1] << 8));
}

void ReadHuffman(Input data, bool halves, std::span<std::uint8_t> out) {
    HighBits bits(data);
    const auto table = ReadHuffmanTable(bits);
    Require(bits.Used() <= data.size());
    data = data.subspan(bits.Used());
    if (table.symbols == 1) {  // no streams; whether encoders pad here isn't known, so anything left is let through
        std::fill(out.begin(), out.end(), table.only);
        return;
    }
    if (!halves) {
        ReadHuffmanStreams(table, data.subspan(std::min<std::size_t>(2, data.size())), Le16(data, 0), out);
        return;
    }
    // Two halves, each with streams of its own.
    Require(data.size() >= 6);
    const auto half = (out.size() + 1) / 2;
    const auto split = Le16(data, 0) | (static_cast<std::size_t>(data[2]) << 16);
    data = data.subspan(3);
    Require(split >= 2 && split <= data.size());
    const auto left = data.first(split), right = data.subspan(split);
    ReadHuffmanStreams(table, left.subspan(2), Le16(left, 0), out.first(half));
    Require(right.size() >= 2);
    ReadHuffmanStreams(table, right.subspan(2), Le16(right, 0), out.subspan(half));
}

// ---- tANS ----

// The weights of the symbols; together they are the number of states.
std::array<std::uint32_t, 256> ReadWeights(HighBits& bits, int stateBits) {
    std::array<std::uint32_t, 256> weights{};
    const std::uint32_t states = 1u << stateBits;
    std::uint32_t total = 0;
    if (bits.Read(1) != 0) {
        const int low = static_cast<int>(bits.Read(3));
        const int symbols = static_cast<int>(bits.Read(8)) + 1;
        Require(symbols >= 2);
        const int extra = ReadRangeNumbers(bits, symbols);
        const auto numbers = ReadUnary(bits, symbols + extra);
        std::size_t next = 0;
        int average = 6;  // in quarters
        for (const auto& range : ReadRanges(bits, numbers, symbols)) {
            for (int i = 0; i < range.count; ++i) {
                const int width = low + numbers[next++];
                Require(width <= 15);
                int value = static_cast<int>(bits.Read(width)) + (1 << width) - (1 << low);
                const int expected = average >> 2;
                if (value <= 2 * expected) value = expected + Signed(value);
                average += std::min(2 * expected, value) - expected;
                weights[static_cast<std::size_t>(range.first + i)] = static_cast<std::uint32_t>(value + 1);
                total += static_cast<std::uint32_t>(value + 1);
            }
        }
        Require(total == states);
        return weights;
    }
    // A few symbols in the order of their weights; the last one has what is left.
    const int count = static_cast<int>(bits.Read(3)) + 1;
    const int width = static_cast<int>(bits.Read(HighBit(static_cast<std::uint32_t>(stateBits)) + 1));
    Require(width != 0 && width <= stateBits);
    std::uint32_t weight = 0;
    for (int i = 0; i < count; ++i) {
        auto& of = weights[bits.Read(8)];
        weight += bits.Read(width);
        Require(of == 0 && weight != 0);
        of = weight;
        total += weight;
    }
    auto& last = weights[bits.Read(8)];
    Require(last == 0 && total < states && states - total >= std::max(weight, 2u));
    last = states - total;
    return weights;
}

void ReadTans(Input data, std::span<std::uint8_t> out) {
    constexpr std::size_t Lanes = 5;
    Require(data.size() >= 8 && out.size() >= Lanes);
    HighBits bits(data);
    Require(bits.Read(1) == 0);
    const int stateBits = static_cast<int>(bits.Read(2)) + 8;
    const auto weights = ReadWeights(bits, stateBits);
    Require(bits.Used() < data.size());
    data = data.subspan(bits.Used());

    // Symbols of weight 1 have the last states; the others are dealt over four parts of the rest.
    struct State {
        std::uint8_t symbol, bits;
        std::uint16_t base;
    };
    const std::uint32_t states = 1u << stateBits;
    std::vector<State> table(states);
    const auto singles = static_cast<std::uint32_t>(std::count(weights.begin(), weights.end(), 1u));
    const std::uint32_t dealt = states - singles;
    std::uint32_t places[4] = {};
    for (std::uint32_t part = 1; part < 4; ++part) places[part] = places[part - 1] + dealt / 4 + (dealt % 4 >= part ? 1 : 0);
    std::uint32_t before = 0, single = dealt;
    for (std::size_t symbol = 0; symbol < weights.size(); ++symbol) {
        const auto weight = weights[symbol];
        if (weight == 0) continue;
        const auto add = [&](std::uint32_t place, std::uint32_t value) {
            const int width = stateBits - HighBit(value);
            Require(place < states);
            table[place] = {static_cast<std::uint8_t>(symbol), static_cast<std::uint8_t>(width), static_cast<std::uint16_t>((value << width) & (states - 1))};
        };
        if (weight == 1) {
            add(single++, 1);
            continue;
        }
        auto value = weight;
        for (std::uint32_t part = 0; part < 4; ++part) {
            for (auto count = (weight + ((before - part - 1) & 3)) / 4; count > 0; --count) add(places[part]++, value++);
        }
        before += weight;
    }

    LowBits forwards(data), backwards(data, true);
    std::array<std::uint32_t, Lanes> lanes{};
    for (std::size_t lane = 0; lane < Lanes; ++lane) lanes[lane] = (lane % 2 == 0 ? forwards : backwards).Read(stateBits);
    const auto coded = out.size() - Lanes;
    for (std::size_t i = 0; i < coded; ++i) {
        auto& lane = lanes[i % Lanes];
        const auto state = table[lane];
        out[i] = state.symbol;
        lane = state.base + (i / Lanes % 2 == 0 ? forwards : backwards).Read(state.bits);
    }
    // What the lanes end in are the last symbols themselves.
    for (std::size_t lane = 0; lane < Lanes; ++lane) {
        Require(lanes[lane] < 256);
        out[coded + lane] = static_cast<std::uint8_t>(lanes[lane]);
    }
    Require(forwards.Used() + backwards.Used() == data.size());
}

// ---- packed arrays ----

std::size_t ReadArray(Input data, std::size_t most, Bytes& out, int nesting);

struct ArrayHeader {
    int kind = 0;
    std::size_t header = 0, stored = 0, size = 0;
};

ArrayHeader ReadArrayHeader(Input data, std::size_t most) {
    Require(data.size() >= 2);
    ArrayHeader array;
    array.kind = (data[0] >> 4) & 7;
    const bool brief = (data[0] & 0x80) != 0;
    if (array.kind == 0) {
        if (brief) {
            array.header = 2;
            array.stored = static_cast<std::size_t>(((data[0] & 0xF) << 8) | data[1]);
        } else {
            Require(data.size() >= 3);
            array.header = 3;
            array.stored = static_cast<std::size_t>((data[0] << 16) | (data[1] << 8) | data[2]);
            Require(array.stored <= 0x3FFFF);
        }
        array.size = array.stored;
    } else if (brief) {
        Require(data.size() >= 3);
        const auto fields = static_cast<std::uint32_t>((data[0] << 16) | (data[1] << 8) | data[2]);
        array.header = 3;
        array.stored = fields & 0x3FF;
        array.size = array.stored + ((fields >> 10) & 0x3FF) + 1;
    } else {
        Require(data.size() >= 5);
        const auto fields = (static_cast<std::uint64_t>(data[0]) << 32) | (static_cast<std::uint64_t>(data[1]) << 24) | (static_cast<std::uint64_t>(data[2]) << 16) |
                            (static_cast<std::uint64_t>(data[3]) << 8) | data[4];
        array.header = 5;
        array.stored = fields & 0x3FFFF;
        array.size = ((fields >> 18) & 0x3FFFF) + 1;
        Require(array.stored < array.size);
    }
    Require(array.stored <= data.size() - array.header && array.size <= most);
    return array;
}

// Copies and runs of one byte. The commands are read from the end back, the bytes from the start.
void ReadRuns(Input data, std::span<std::uint8_t> out, int nesting) {
    Require(!data.empty());
    if (data.size() == 1) {
        std::fill(out.begin(), out.end(), data[0]);
        return;
    }
    Bytes unpacked;
    if (data[0] != 0) {  // the first part is an array itself
        const auto used = ReadArray(data, ChunkSize * 2, unpacked, nesting + 1);
        unpacked.insert(unpacked.end(), data.begin() + static_cast<std::ptrdiff_t>(used), data.end());
        data = unpacked;
    } else {
        data = data.subspan(1);
    }
    std::uint8_t repeated = 0;
    std::size_t at = 0;
    const auto apply = [&](std::size_t command, std::size_t copy, std::size_t run) {
        data = data.first(data.size() - command);
        Require(copy <= data.size() && copy + run <= out.size() - at);
        std::copy_n(data.begin(), copy, out.begin() + static_cast<std::ptrdiff_t>(at));
        data = data.subspan(copy);
        std::fill_n(out.begin() + static_cast<std::ptrdiff_t>(at + copy), run, repeated);
        at += copy + run;
    };
    while (!data.empty()) {
        const std::size_t command = data.back();
        if (command == 0 || command >= 0x30) {
            apply(1, 15 - (command & 15), command >> 4);
        } else if (command == 1) {
            Require(data.size() >= 2);
            repeated = data.front();
            data = data.subspan(1, data.size() - 2);
        } else {
            const auto wide = Le16(data, data.size() - std::min<std::size_t>(2, data.size()));
            if (command >= 0x10) apply(2, (wide - 0x1000) & 63, (wide - 0x1000) >> 6);
            else if (command >= 9) apply(2, 0, (wide - 0x8FF) * 128);
            else apply(2, (wide - 0x1FF) * 64, 0);
        }
    }
    Require(at == out.size());
}

// Arrays whose pieces are taken by turns, so that each can hold alike bytes.
std::size_t ReadInterleaved(Input data, std::span<std::uint8_t> out, int nesting) {
    Require(data.size() >= 4);
    const auto arrays = static_cast<std::size_t>(data[0] & 0x3F);
    std::size_t at = 1;
    const auto next = [&](std::size_t most) {
        Bytes bytes;
        at += ReadArray(data.subspan(at), most, bytes, nesting + 1);
        return bytes;
    };
    if (arrays == 0) {
        const auto whole = next(out.size());
        Require(whole.size() == out.size());
        std::copy(whole.begin(), whole.end(), out.begin());
        return at;
    }
    Require(arrays <= 32);
    std::vector<Bytes> sources;
    std::size_t total = 0;
    for (std::size_t i = 0; i < arrays; ++i) {
        sources.push_back(next(out.size() - total));
        total += sources.back().size();
    }
    Require(total == out.size());
    const auto fields = Le16(data, at);
    at += 2;
    const auto count = ReadArrayHeader(data.subspan(at), total + 1).size;
    Require(count >= 2);
    // Which array each piece is from (0 ends the output), and how many bits its length has.
    auto from = next(count);
    Require(from.size() == count);
    Bytes widths;
    const bool together = (fields & 0x8000) != 0;
    if (together) {
        for (auto& both : from) {
            widths.push_back(both >> 4);
            both &= 15;
        }
    } else {
        widths = next(count - 1);
        Require(widths.size() == count - 1);
    }
    const auto lengthBytes = fields & 0x3FFF;
    Require(lengthBytes <= data.size() - at);
    HighBits forwards(data.subspan(at, lengthBytes)), backwards(data.subspan(at, lengthBytes), true);
    std::vector<std::size_t> lengths;
    for (std::size_t i = 0; i < widths.size(); ++i) {
        Require(widths[i] <= 16);
        lengths.push_back((std::size_t{1} << widths[i]) | (i % 2 == 0 ? forwards : backwards).Read(widths[i]));
    }
    Require(forwards.Used() + backwards.Used() == lengthBytes);
    std::vector<std::size_t> taken(arrays);
    std::size_t written = 0;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        Require(from[i] >= 1 && from[i] <= arrays);
        const auto source = static_cast<std::size_t>(from[i] - 1);
        Require(lengths[i] <= sources[source].size() - taken[source]);
        std::copy_n(sources[source].begin() + static_cast<std::ptrdiff_t>(taken[source]), lengths[i], out.begin() + static_cast<std::ptrdiff_t>(written));
        taken[source] += lengths[i];
        written += lengths[i];
    }
    Require(from.back() == 0 && written == out.size());
    return at + lengthBytes;
}

// Unpacks one array to the end of out and returns the bytes it took.
std::size_t ReadArray(Input data, std::size_t most, Bytes& out, int nesting) {
    Require(nesting <= MaxNesting);
    const auto array = ReadArrayHeader(data, most);
    const auto stored = data.subspan(array.header, array.stored);
    const auto start = out.size();
    out.resize(start + array.size);
    const std::span<std::uint8_t> target(out.data() + start, array.size);
    switch (array.kind) {
    case 0:
        std::copy(stored.begin(), stored.end(), target.begin());
        break;
    case 1:
        ReadTans(stored, target);
        break;
    case 2:
    case 4:
        ReadHuffman(stored, array.kind == 4, target);
        break;
    case 3:
        ReadRuns(stored, target, nesting);
        break;
    case 5:
        Require(!stored.empty());
        if ((stored[0] & 0x80) != 0) {
            Require(ReadInterleaved(stored, target, nesting) == stored.size());
        } else {  // several arrays one after another
            Bytes joined;
            std::size_t at = 1;
            for (int left = stored[0]; left > 0; --left) at += ReadArray(stored.subspan(at), array.size - joined.size(), joined, nesting + 1);
            Require(at == stored.size() && joined.size() == array.size);
            std::copy(joined.begin(), joined.end(), target.begin());
        }
        break;
    default:
        Damaged();
    }
    return array.header + array.stored;
}

// ---- matches ----

struct Commands {
    Bytes literals, commands;
    std::vector<std::uint32_t> distances, lengths;
};

// A distance: its low part is in the array, the rest in the bits.
std::uint32_t ReadDistance(HighBits& bits, std::uint32_t packed) {
    if (packed < 0xF0) {
        const int width = static_cast<int>(packed >> 4) + 4;
        return (((1u << width) | bits.Read(width)) << 4) + (packed & 15) - 248;
    }
    const int width = static_cast<int>(packed) - 0xF0 + 4;
    const auto high = (1u << width) | bits.Read(width);
    return 8322816 + (high << 12) + bits.Read(12);
}

// A length too long for its byte.
std::uint32_t ReadLongLength(HighBits& bits) {
    const int zeros = bits.LeadingZeros();
    Require(zeros <= 12);
    bits.Skip(zeros);
    return bits.Read(zeros + 7) - 64;
}

Commands ReadCommands(Input data, std::size_t size) {
    Commands list;
    // A first byte 10xxxxxx says that the long lengths have a part of their own at the end.
    std::size_t at = 0, ownPart = 0;
    bool own = false;
    Require(!data.empty());
    if ((data[0] & 0xC0) == 0x80) {
        own = true;
        ownPart = data[at++] & 0x3F;
        if (ownPart > 0x1F) {
            Require(at < data.size());
            ownPart += static_cast<std::size_t>(data[at++]) * 0x20;
        }
        Require(ownPart <= data.size() - at);
    }
    const auto lengthPart = data.last(ownPart);
    data = data.first(data.size() - ownPart);
    const auto next = [&](std::size_t most) {
        Bytes bytes;
        at += ReadArray(data.subspan(at), most, bytes, 0);
        return bytes;
    };
    list.literals = next(size);
    list.commands = next(size);
    // Distances come packed as above, or as a multiple and what to add to it.
    Require(at < data.size());
    std::uint32_t multiple = 0;
    if ((data[at] & 0x80) != 0) multiple = data[at++] - 127u;
    const auto packed = next(list.commands.size());
    Bytes added;
    if (multiple > 1) {
        added = next(packed.size());
        Require(added.size() == packed.size());
    }
    const auto shortLengths = next(size / 4);

    HighBits forwards(data.subspan(at)), backwards(data.subspan(at), true);
    const auto wanted = static_cast<std::size_t>(std::count(shortLengths.begin(), shortLengths.end(), 255));
    if (!own) {
        const int zeros = backwards.LeadingZeros();
        Require(zeros <= 18);
        backwards.Skip(zeros);
        Require(backwards.Read(zeros + 1) - 1 == wanted);
    }
    for (std::size_t i = 0; i < packed.size(); ++i) {
        auto& bits = i % 2 == 0 ? forwards : backwards;
        if (multiple == 0) {
            list.distances.push_back(ReadDistance(bits, packed[i]));
            continue;
        }
        const int width = packed[i] >> 3;
        Require(width <= 26);
        const auto distance = (((8u + (packed[i] & 7)) << width) | bits.Read(width)) - 8;
        list.distances.push_back(multiple == 1 ? distance : distance * multiple + added[i]);
    }
    HighBits ownForwards(lengthPart), ownBackwards(lengthPart, true);
    std::vector<std::uint32_t> longLengths;
    for (std::size_t i = 0; i < wanted; ++i) {
        longLengths.push_back(ReadLongLength(own ? (i % 2 == 0 ? ownForwards : ownBackwards) : (i % 2 == 0 ? forwards : backwards)));
    }
    Require(forwards.Used() + backwards.Used() == data.size() - at && ownForwards.Used() + ownBackwards.Used() == ownPart);
    std::size_t taken = 0;
    for (const auto length : shortLengths) list.lengths.push_back(length == 255 ? 255 + longLengths[taken++] : length);
    return list;
}

// Runs the commands from out[at] to out[end]. Everything before at is there to be repeated.
void RunCommands(const Commands& list, bool differences, std::span<std::uint8_t> out, std::size_t at, std::size_t end) {
    std::size_t literal = 0, distance = 0, length = 0;
    std::array<std::size_t, 3> recent{8, 8, 8};
    auto* const base = out.data();
    const auto copyLiterals = [&](std::size_t count) {
        Require(count <= list.literals.size() - literal && count <= end - at);
        if (differences) {
            Require(count == 0 || recent[0] <= at);
            for (std::size_t i = 0; i < count; ++i) base[at + i] = static_cast<std::uint8_t>(list.literals[literal + i] + base[at + i - recent[0]]);
        } else if (count != 0) {
            std::memcpy(base + at, list.literals.data() + literal, count);
        }
        literal += count;
        at += count;
    };
    const auto nextLength = [&] {
        Require(length < list.lengths.size());
        return static_cast<std::size_t>(list.lengths[length++]) + 3;
    };
    for (const auto command : list.commands) {
        const std::size_t literals = command & 3;
        copyLiterals(literals == 3 ? nextLength() : literals);
        // Which distance: one of the last three, or a new one. It becomes the latest.
        const auto which = static_cast<std::size_t>(command >> 6);
        std::size_t back = 0;
        if (which == 3) {
            Require(distance < list.distances.size());
            back = list.distances[distance++];
        } else {
            back = recent[which];
        }
        for (auto i = std::min<std::size_t>(which, 2); i > 0; --i) recent[i] = recent[i - 1];
        recent[0] = back;
        std::size_t count = (command >> 2) & 15;
        count = count == 15 ? nextLength() + 14 : count + 2;
        Require(back != 0 && back <= at && count <= end - at);
        if (back >= count) {
            std::memcpy(base + at, base + at - back, count);
        } else {
            for (std::size_t i = 0; i < count; ++i) base[at + i] = base[at + i - back];
        }
        at += count;
    }
    copyLiterals(end - at);
    Require(literal == list.literals.size() && distance == list.distances.size() && length == list.lengths.size());
}

void ReadChunk(Input data, bool matches, bool differences, bool restart, std::span<std::uint8_t> out, std::size_t at, std::size_t end) {
    if (data.size() == end - at) {  // stored
        std::copy(data.begin(), data.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
        return;
    }
    if (!matches) {
        Bytes bytes;
        Require(ReadArray(data, end - at, bytes, 0) == data.size() && bytes.size() == end - at);
        std::copy(bytes.begin(), bytes.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
        return;
    }
    constexpr std::size_t Plain = 8;  // bytes to start from
    if (restart) {
        Require(data.size() > Plain && end - at >= Plain);
        std::copy_n(data.begin(), Plain, out.begin() + static_cast<std::ptrdiff_t>(at));
        data = data.subspan(Plain);
        at += Plain;
    }
    // No package with a separate part for the long lengths has been seen, so how it is read is
    // an assumption. A wrong one can't pass the checks, but it isn't damage either.
    const bool ownPart = !data.empty() && (data[0] & 0xC0) == 0x80;
    try {
        RunCommands(ReadCommands(data, end - at), differences, out, at, end);
    } catch (const std::runtime_error&) {
        if (ownPart) throw std::runtime_error("the package is compressed in a way that isn't supported yet, or it is damaged");
        throw;
    }
}

}

void DecodeKrakenBlock(std::span<const std::uint8_t> stored, std::uint32_t flags, std::uint32_t firstChunk, std::span<std::uint8_t> out) {
    if (out.empty()) {
        Require(stored.empty());
        return;
    }
    const auto first = std::min(out.size(), ChunkSize);
    const bool one = out.size() <= ChunkSize || firstChunk == 0 || firstChunk >= stored.size();
    // A larger block without a second chunk is one chunk all the same.
    ReadChunk(one ? stored : stored.first(firstChunk), (flags & KrakenFirstLz) != 0, (flags & KrakenFirstDelta) != 0, true, out, 0, one ? out.size() : first);
    if (one) return;
    ReadChunk(stored.subspan(firstChunk), (flags & KrakenSecondLz) != 0, (flags & KrakenSecondDelta) != 0, (flags & KrakenSecondRestart) != 0, out, first, out.size());
}

}
