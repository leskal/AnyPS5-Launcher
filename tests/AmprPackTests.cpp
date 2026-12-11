#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/AmprPack.hpp"
#include "core/Package.hpp"
#include "core/Scanner.hpp"
#include "core/Utf8.hpp"
#include "core/ZipStore.hpp"

#include "AmprFixture.hpp"

using namespace launcher;

namespace {

void Put(std::vector<std::uint8_t>& out, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void Set32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

// A small greedy LZ4 block compressor: enough to give the decoder real matches,
// overlapping ones included.
std::vector<std::uint8_t> Lz4Compress(const std::vector<std::uint8_t>& in) {
    std::vector<std::uint8_t> out;
    const auto length = [&](std::size_t value) {
        while (value >= 255) {
            out.push_back(255);
            value -= 255;
        }
        out.push_back(static_cast<std::uint8_t>(value));
    };
    std::size_t anchor = 0;
    std::size_t at = 0;
    while (at + 12 <= in.size()) {
        std::size_t best = 0, bestOffset = 0;
        for (std::size_t offset = 1; offset <= std::min<std::size_t>(at, 4096); ++offset) {
            std::size_t match = 0;
            while (at + match + 5 < in.size() && in[at + match] == in[at - offset + match]) ++match;
            if (match > best) best = match, bestOffset = offset;
        }
        if (best < 4) {
            ++at;
            continue;
        }
        const std::size_t literals = at - anchor;
        const std::size_t extra = best - 4;
        out.push_back(static_cast<std::uint8_t>((std::min<std::size_t>(literals, 15) << 4) | std::min<std::size_t>(extra, 15)));
        if (literals >= 15) length(literals - 15);
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(anchor), in.begin() + static_cast<std::ptrdiff_t>(at));
        Put(out, bestOffset, 2);
        if (extra >= 15) length(extra - 15);
        at += best;
        anchor = at;
    }
    const std::size_t literals = in.size() - anchor;
    out.push_back(static_cast<std::uint8_t>(std::min<std::size_t>(literals, 15) << 4));
    if (literals >= 15) length(literals - 15);
    out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(anchor), in.end());
    return out;
}

}

namespace amprfixture {

void WritePack(const std::filesystem::path& app0, const fixture::Tree& files, const PackOptions& options) {
    constexpr int Shift = 14;
    constexpr std::size_t Block = std::size_t{1} << Shift;
    constexpr std::size_t PayloadBegin = 4096;
    const std::vector<std::uint8_t> buildId(16, 0x5A);
    std::vector<std::uint8_t> fileRecords, chunkRecords, strings, payload;
    std::vector<std::uint32_t> crcs;
    std::uint32_t chunkCount = 0;
    const auto addString = [&](const std::string& text) {
        const auto offset = static_cast<std::uint32_t>(strings.size());
        strings.insert(strings.end(), text.begin(), text.end());
        strings.push_back(0);
        return offset;
    };
    const auto packName = std::string("ampr_assets-000.pak");
    const auto packNameAt = addString(packName);
    for (const auto& [path, bytes] : files) {
        const bool loose = std::find(options.loose.begin(), options.loose.end(), path) != options.loose.end();
        const auto name = "/app0/" + path;
        const auto nameAt = addString(name);
        const auto chunks = loose ? 0u : static_cast<std::uint32_t>((bytes.size() + Block - 1) / Block);
        Put(fileRecords, 1, 8);  // path hash: not read by the launcher
        Put(fileRecords, bytes.size(), 8);
        Put(fileRecords, 0, 8);
        Put(fileRecords, loose ? 0 : chunkCount, 4);
        Put(fileRecords, chunks, 4);
        Put(fileRecords, nameAt, 4);
        Put(fileRecords, name.size(), 4);
        Put(fileRecords, loose ? 0 : 1, 4);
        Put(fileRecords, loose ? 0 : Shift, 1);
        Put(fileRecords, 0, 1);
        Put(fileRecords, 0, 2);
        for (std::uint32_t index = 0; index < chunks; ++index) {
            const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(index * Block);
            const std::vector<std::uint8_t> raw(begin, begin + static_cast<std::ptrdiff_t>(std::min(Block, bytes.size() - index * Block)));
            auto stored = Lz4Compress(raw);
            const bool compressed = stored.size() < raw.size();
            if (!compressed) stored = raw;
            while (payload.size() % 64) payload.push_back(0);
            Put(chunkRecords, PayloadBegin + payload.size(), 6);
            Put(chunkRecords, 0, 2);  // pack 0
            Put(chunkRecords, (stored.size() - 1) | (compressed ? 1u << 20 : 0u), 4);
            payload.insert(payload.end(), stored.begin(), stored.end());
            crcs.push_back(Crc32(0, raw));
            ++chunkCount;
        }
    }
    while (payload.size() % 4096) payload.push_back(0);

    std::vector<std::uint8_t> packRecords;
    Put(packRecords, payload.size(), 8);
    Put(packRecords, PayloadBegin + payload.size(), 8);
    Put(packRecords, packNameAt, 4);
    Put(packRecords, packName.size(), 4);
    Put(packRecords, 3, 4);
    Put(packRecords, 4096, 4);

    std::vector<std::uint8_t> body;
    body.insert(body.end(), fileRecords.begin(), fileRecords.end());
    body.insert(body.end(), chunkRecords.begin(), chunkRecords.end());
    body.insert(body.end(), packRecords.begin(), packRecords.end());
    body.insert(body.end(), strings.begin(), strings.end());
    const std::uint64_t fileCount = files.size();
    std::vector<std::uint8_t> index;
    index.insert(index.end(), {'A', 'M', 'P', 'R', 'P', 'A', 'K', '4'});
    Put(index, 4, 4);
    Put(index, 128, 4);
    Put(index, 0, 4);
    Put(index, 0x01020304, 4);
    index.insert(index.end(), buildId.begin(), buildId.end());
    Put(index, fileCount, 8);
    Put(index, chunkCount, 8);
    Put(index, 1, 4);
    Put(index, 48, 4);
    Put(index, 12, 4);
    Put(index, 32, 4);
    const std::uint64_t filesAt = 128, chunksAt = filesAt + fileRecords.size(), packsAt = chunksAt + chunkRecords.size(), stringsAt = packsAt + packRecords.size();
    Put(index, filesAt, 8);
    Put(index, chunksAt, 8);
    Put(index, packsAt, 8);
    Put(index, stringsAt, 8);
    Put(index, strings.size(), 8);
    Put(index, Crc32(0, body), 4);
    Put(index, 0, 4);
    Put(index, 0, 8);
    Set32(index, 116, Crc32(0, index));
    index.insert(index.end(), body.begin(), body.end());

    std::vector<std::uint8_t> volume;
    volume.insert(volume.end(), {'A', 'M', 'P', 'R', 'D', 'A', 'T', '3'});
    Put(volume, 3, 4);
    Put(volume, 64, 4);
    Put(volume, 0, 4);
    Put(volume, 3, 4);
    volume.insert(volume.end(), buildId.begin(), buildId.end());
    Put(volume, PayloadBegin, 8);
    Put(volume, payload.size(), 8);
    Put(volume, 0, 4);
    Put(volume, 0, 4);
    Set32(volume, 56, Crc32(0, volume));
    volume.resize(PayloadBegin, 0);
    volume.insert(volume.end(), payload.begin(), payload.end());

    fixture::Tree out{{AmprIndexName, index}, {packName, volume}};
    if (options.crcFile) {
        std::vector<std::uint8_t> crcPayload;
        for (const auto crc : crcs) Put(crcPayload, crc, 4);
        std::vector<std::uint8_t> crcFile;
        crcFile.insert(crcFile.end(), {'A', 'M', 'P', 'R', 'C', 'R', 'C', '1'});
        Put(crcFile, 1, 4);
        Put(crcFile, 48, 4);
        crcFile.insert(crcFile.end(), buildId.begin(), buildId.end());
        Put(crcFile, crcs.size(), 8);
        Put(crcFile, Crc32(0, crcPayload), 4);
        Put(crcFile, 0, 4);
        Set32(crcFile, 44, Crc32(0, crcFile));
        crcFile.insert(crcFile.end(), crcPayload.begin(), crcPayload.end());
        out[std::string(AmprIndexName) + ".crc"] = crcFile;
    }
    fixture::WriteFolder(app0, out);
}

fixture::Tree Assets() {
    std::vector<std::uint8_t> text;
    for (int line = 0; text.size() < 40000; ++line) {
        const auto row = "asset " + std::to_string(line % 97) + " aaaaaaaaaaaaaaaaaaaaaaa level data\n";
        text.insert(text.end(), row.begin(), row.end());
    }
    std::vector<std::uint8_t> noise(20000);
    std::uint32_t seed = 12345;
    for (auto& byte : noise) byte = static_cast<std::uint8_t>((seed = seed * 1103515245u + 12345u) >> 24);
    return {
        {"Media/sharedassets0.assets", text},
        {"Media/StreamingAssets/Μουσική.bank", noise},
        {"Media/empty.resS", {}},
    };
}

}

namespace {

using amprfixture::Assets;
using amprfixture::WritePack;

std::vector<std::uint8_t> ReadFile(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

}

TEST(Lz4BlocksDecodeAndDamageIsCaught) {
    std::vector<std::uint8_t> data;
    for (int index = 0; index < 3000; ++index) data.push_back(static_cast<std::uint8_t>("abcabcabd"[index % 9]));
    data.insert(data.end(), 300, 'z');  // a long run: offset 1, overlapping
    const auto block = Lz4Compress(data);
    CHECK(block.size() < data.size() / 4);
    CHECK(DecodeLz4Block(block, data.size()) == data);
    CHECK_THROWS(DecodeLz4Block(block, data.size() + 1));
    CHECK_THROWS(DecodeLz4Block(block, data.size() - 1));
    auto cut = block;
    cut.resize(cut.size() / 2);
    CHECK_THROWS(DecodeLz4Block(cut, data.size()));
    // By hand: "a", then 4 more copied from 1 back (overlapping), then no literals.
    const std::vector<std::uint8_t> tiny{0x10, 'a', 0x01, 0x00, 0x00};
    CHECK(DecodeLz4Block(tiny, 5) == fixture::Bytes("aaaaa"));
    const std::vector<std::uint8_t> before{0x10, 'a', 0x02, 0x00, 0x00};  // 2 back, before the start
    CHECK_THROWS(DecodeLz4Block(before, 5));
}

TEST(PackedFilesAreFoundAndRestoredExactly) {
    fixture::TempDir temp;
    const auto app0 = temp.Path() / "app0";
    auto assets = Assets();
    assets["Media/loose.txt"] = fixture::Bytes("stays in app0");
    WritePack(app0, assets, {.loose = {"Media/loose.txt"}});
    fixture::WriteFolder(app0, {{"Media/loose.txt", fixture::Bytes("stays in app0")}});

    FolderPackage package(app0);
    const auto summary = ReadAmprPackSummary(package);
    CHECK(summary.has_value());
    CHECK_EQ(summary->files, 3);
    CHECK_EQ(summary->bytes, std::uint64_t{assets["Media/sharedassets0.assets"].size() + 20000});
    CHECK(summary->problem.empty());

    const auto pack = ReadAmprPack(package);
    CHECK_EQ(pack.files.size(), std::size_t{3});
    CHECK(!pack.chunkCrcs.empty());
    const auto missing = MissingAmprFiles(pack, package, app0);
    CHECK_EQ(missing.size(), std::size_t{3});
    JobControl control;
    const auto restored = RestoreAmprFiles(pack, missing, package, app0, control);
    CHECK_EQ(restored.files, 3);
    CHECK_EQ(control.Done(), restored.bytes);
    for (const auto& [path, bytes] : assets) CHECK(ReadFile(app0 / FromUtf8(path)) == bytes);
    CHECK(MissingAmprFiles(pack, package, app0).empty());
    CHECK(!std::filesystem::exists(app0 / "Media" / "sharedassets0.assets.ampr-partial"));

    // Without the .crc file (it's optional) the files are still restored.
    std::filesystem::remove(app0 / "ampr_assets.index.crc");
    std::filesystem::remove(app0 / "Media" / "sharedassets0.assets");
    const auto again = ReadAmprPack(package);
    CHECK(again.chunkCrcs.empty());
    CHECK_EQ(MissingAmprFiles(again, package, app0).size(), std::size_t{1});
    RestoreAmprFiles(again, MissingAmprFiles(again, package, app0), package, app0, control);
    CHECK(ReadFile(app0 / "Media" / "sharedassets0.assets") == assets["Media/sharedassets0.assets"]);

    FolderPackage plain(temp.Path());
    CHECK(!ReadAmprPackSummary(plain).has_value());
}

TEST(DamagedPacksAreRefusedAndLeaveNothingBehind) {
    fixture::TempDir temp;
    const auto app0 = temp.Path() / "app0";
    const auto assets = Assets();
    WritePack(app0, assets);
    FolderPackage package(app0);

    // A changed byte in the data: the .crc file catches it, and what was written goes again.
    auto volume = ReadFile(app0 / "ampr_assets-000.pak");
    volume[volume.size() - 5000] ^= 0x40;
    fixture::WriteFolder(app0, {{"ampr_assets-000.pak", volume}});
    const auto pack = ReadAmprPack(package);
    JobControl control;
    CHECK_THROWS(RestoreAmprFiles(pack, MissingAmprFiles(pack, package, app0), package, app0, control));
    CHECK(!std::filesystem::exists(app0 / "Media"));

    // A damaged index, a missing or short volume: refused before anything is written.
    auto index = ReadFile(app0 / AmprIndexName);
    auto broken = index;
    broken[200] ^= 1;
    fixture::WriteFolder(app0, {{AmprIndexName, broken}});
    CHECK_THROWS(ReadAmprPack(package));
    const auto summary = ReadAmprPackSummary(package);  // the header alone is fine
    CHECK(summary && summary->problem.empty());
    broken = index;
    broken[20] ^= 1;
    fixture::WriteFolder(app0, {{AmprIndexName, broken}});
    CHECK(!ReadAmprPackSummary(package)->problem.empty());
    fixture::WriteFolder(app0, {{AmprIndexName, index}});
    volume.resize(volume.size() - 4096);
    fixture::WriteFolder(app0, {{"ampr_assets-000.pak", volume}});
    CHECK_THROWS(ReadAmprPack(package));
    std::filesystem::remove(app0 / "ampr_assets-000.pak");
    CHECK_THROWS(ReadAmprPack(package));
}

TEST(TheScanTellsOfARepackedDump) {
    fixture::TempDir temp;
    const auto folder = temp.Path() / "games" / "Unity";
    fixture::WriteFolder(folder, fixture::Game("PPSA00700", "Unity game"));
    WritePack(folder, Assets());
    fixture::TempDir cache;
    const ScanOptions options{.roots = {temp.Path() / "games"}, .cacheFolder = cache.Path(), .cacheTag = "test"};
    const auto first = Scan(options);
    CHECK_EQ(first.games.size(), std::size_t{1});
    CHECK(first.games[0].amprPack.has_value());
    CHECK_EQ(first.games[0].amprPack->files, 3);
    const auto cached = Scan(options);
    CHECK_EQ(cached.fromCache, std::size_t{1});
    CHECK(cached.games[0].amprPack == first.games[0].amprPack);
    // Taking the index away is seen, cache or not.
    std::filesystem::remove(folder / AmprIndexName);
    CHECK(!Scan(options).games[0].amprPack.has_value());
}
