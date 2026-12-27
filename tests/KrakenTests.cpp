#include <string>

#include "Framework.hpp"
#include "KrakenFixture.hpp"

#include "core/Kraken.hpp"

namespace {

namespace kraken = fixture::kraken;
using kraken::Bytes;
using kraken::Lengths;

std::uint32_t Random(std::uint32_t& state) { return (state = state * 1664525u + 1013904223u) >> 8; }

// Words out of a small list, with runs and a few odd bytes: something to compress.
Bytes Sample(std::size_t size, std::uint32_t seed) {
    Bytes data;
    while (data.size() < size) {
        const auto pick = Random(seed) % 40;
        if (pick == 0) data.insert(data.end(), 20 + Random(seed) % 900, static_cast<std::uint8_t>(pick));
        else if (pick == 1) data.push_back(static_cast<std::uint8_t>(Random(seed)));
        else for (const char c : "word" + std::to_string(pick * pick * 977) + ' ') data.push_back(static_cast<std::uint8_t>(c));
    }
    data.resize(size);
    return data;
}

// At most count different bytes, the first by far the most common.
Bytes Few(std::size_t size, std::uint32_t count, std::uint32_t seed) {
    Bytes data(size);
    for (auto& byte : data) byte = static_cast<std::uint8_t>(40 + (Random(seed) % 4 == 0 ? Random(seed) % count : 0));
    return data;
}

Bytes Decode(const Bytes& stored, std::size_t size, std::uint32_t flags = 0, std::uint32_t firstChunk = 0) {
    Bytes out(size);
    launcher::DecodeKrakenBlock(stored, flags, firstChunk, out);
    return out;
}

}

TEST(KrakenArraysAreRead) {
    for (const std::size_t size : {1000, 5001, 100000}) {
        for (const std::uint32_t count : {1, 2, 7, 60}) {
            const auto data = Few(size, count, 7);
            for (const auto form : {Lengths::Listed, Lengths::Runs}) {
                CHECK(Decode(kraken::Huffman(data, form, false), size) == data);
                CHECK(Decode(kraken::Huffman(data, form, true), size) == data);
            }
            if (count <= 7) CHECK(Decode(kraken::Tans(data), size) == data);
            CHECK(Decode(kraken::Several(data, false), size) == data);
            CHECK(Decode(kraken::Several(data, true), size) == data);
        }
        Bytes runs(size, 3);
        for (std::size_t i = 0; i < size / 9; ++i) runs[i + size / 2] = static_cast<std::uint8_t>(i);
        CHECK(Decode(kraken::Runs(runs), size) == runs);
    }
}

TEST(KrakenBlocksAreRead) {
    for (const std::size_t size : {600, 0x20000, 0x20001 + 500, 0x40000}) {
        const auto data = Sample(size, 11);
        for (const bool differences : {false, true}) {
            for (const int multiple : {0, 1, 3, 100}) {
                for (const bool restart : {false, true}) {
                    const auto block = kraken::Compress(data, {differences, multiple, true, true}, {!differences, multiple, multiple != 3, restart});
                    CHECK(block.stored.size() < size);
                    CHECK(Decode(block.stored, size, block.flags, block.firstChunk) == data);
                }
            }
        }
    }
    // Chunks as large as their contents are stored plainly.
    const auto plain = Sample(0x21000, 5);
    CHECK(Decode(plain, plain.size(), 0x22, 0x20000) == plain);
}

// Damage is an error or other bytes, never a crash or a read out of bounds.
TEST(DamagedKrakenBlocksNeverCrash) {
    const std::size_t size = 3000;
    const auto data = Sample(size, 3), few = Few(size, 7, 9);
    const auto block = kraken::Compress(data), scaled = kraken::Compress(data, {true, 5, true, true});
    const std::pair<Bytes, std::uint32_t> good[] = {
        {block.stored, block.flags}, {scaled.stored, scaled.flags}, {kraken::Huffman(few, Lengths::Listed, true), 0}, {kraken::Huffman(few, Lengths::Runs, false), 0},
        {kraken::Tans(few), 0},      {kraken::Runs(few), 0},        {kraken::Several(few, false), 0},                 {kraken::Several(few, true), 0},
    };
    std::uint32_t random = 99;
    for (int round = 0; round < 4000; ++round) {
        auto [stored, flags] = good[static_cast<std::size_t>(round) % std::size(good)];
        for (auto edits = Random(random) % 3 + 1; edits > 0; --edits) {
            const auto near = Random(random) % 2 == 0 ? std::min<std::size_t>(stored.size(), 40) : stored.size();
            stored[Random(random) % near] = static_cast<std::uint8_t>(Random(random));
        }
        if (Random(random) % 8 == 0) stored.resize(Random(random) % stored.size());
        try {
            Decode(stored, size, flags);
        } catch (const std::runtime_error&) {
        }
    }
    CHECK_THROWS(Decode({}, size, 2));
    auto cut = block.stored;
    cut.pop_back();
    CHECK_THROWS(Decode(cut, size, block.flags));
}

// 32 bytes in pieces whose length has five bits, in a bit stream of no bytes.
TEST(AKrakenArrayWithMissingLengthBitsIsRefused) {
    const Bytes stored{0x50, 0x00, 0x7C, 0x00, 0x10, 0x81, 0xB0, 0x78, 0x01, 0x41, 0x00, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05};
    CHECK_THROWS(Decode(stored, 32));
}
