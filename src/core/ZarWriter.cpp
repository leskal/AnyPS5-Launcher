#include "core/ZarWriter.hpp"

#include <algorithm>
#include <array>
#include <queue>
#include <span>
#include <stdexcept>
#include <utility>

#include <zarchive/zarchivecommon.h>
#include <zstd.h>

#include "core/Utf8.hpp"

namespace launcher {

namespace {

constexpr std::size_t BlockSize = _ZARCHIVE::COMPRESSED_BLOCK_SIZE;
constexpr std::size_t BlocksPerRecord = _ZARCHIVE::ENTRIES_PER_OFFSETRECORD;
constexpr std::size_t BatchSize = 16 * BlockSize;
constexpr int Level = 6;  // ZArchive's own

std::string Key(std::string_view name) {
    std::string key(name);
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return key;
}

std::vector<std::string_view> Parts(std::string_view path) {
    std::vector<std::string_view> parts;
    while (!path.empty()) {
        const auto end = path.find_first_of("/\\");
        if (end != 0) parts.push_back(path.substr(0, end));
        path.remove_prefix(end == std::string_view::npos ? path.size() : end + 1);
    }
    return parts;
}

}

ZarWriter::ZarWriter(const std::filesystem::path& file, unsigned threads) : file_(file), stream_(file, std::ios::binary | std::ios::trunc) {
    if (!stream_) throw std::runtime_error("cannot write " + ToUtf8(file_));
    if (threads == 0) {
        const auto cores = std::thread::hardware_concurrency();
        threads = std::clamp(cores > 1 ? cores - 1 : 1u, 1u, 16u);
    }
    limit_ = threads * 2 + 2;
    pending_.reserve(BatchSize);
    try {
        for (unsigned i = 0; i < threads; ++i) threads_.emplace_back([this] { Compress(); });
        threads_.emplace_back([this] { WriteBatches(); });
    } catch (...) {
        StopThreads();
        throw;
    }
}

ZarWriter::~ZarWriter() { StopThreads(); }

std::unique_ptr<ZarWriter::Node> ZarWriter::NewNode(std::string_view name, bool isFile) {
    auto node = std::make_unique<Node>();
    node->isFile = isFile;
    if (const auto found = nameIndexes_.find(name); found != nameIndexes_.end()) {
        node->nameIndex = found->second;
    } else {
        node->nameIndex = static_cast<std::uint32_t>(names_.size());
        names_.emplace_back(name);
        nameIndexes_.emplace(name, node->nameIndex);
    }
    return node;
}

bool ZarWriter::MakeDir(std::string_view path) {
    auto* folder = &root_;
    for (const auto part : Parts(path)) {
        auto& child = folder->children[Key(part)];
        if (!child) child = NewNode(part, false);
        if (child->isFile) return false;
        folder = child.get();
    }
    return true;
}

bool ZarWriter::StartFile(std::string_view path) {
    current_ = nullptr;
    auto parts = Parts(path);
    if (parts.empty()) return false;
    const auto name = parts.back();
    parts.pop_back();
    auto* folder = &root_;
    for (const auto part : parts) {
        const auto found = folder->children.find(Key(part));
        if (found == folder->children.end() || found->second->isFile) return false;
        folder = found->second.get();
    }
    auto& child = folder->children[Key(name)];
    if (child) return false;
    child = NewNode(name, true);
    child->offset = appended_;
    current_ = child.get();
    return true;
}

void ZarWriter::Append(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (current_ != nullptr) current_->size += size;
    appended_ += size;
    while (size > 0) {
        const auto amount = std::min(size, BatchSize - pending_.size());
        pending_.insert(pending_.end(), bytes, bytes + amount);
        bytes += amount;
        size -= amount;
        if (pending_.size() == BatchSize) Submit();
    }
}

void ZarWriter::Submit() {
    auto batch = std::make_shared<Batch>();
    batch->data = std::exchange(pending_, {});
    pending_.reserve(BatchSize);
    {
        std::unique_lock lock(mutex_);
        room_.wait(lock, [this] { return failure_ || toWrite_.size() < limit_; });
        if (failure_) std::rethrow_exception(failure_);
        toWrite_.push_back(batch);
        toCompress_.push_back(std::move(batch));
    }
    work_.notify_one();
}

void ZarWriter::Compress() {
    try {
        const std::unique_ptr<ZSTD_CCtx, decltype([](ZSTD_CCtx* context) { ZSTD_freeCCtx(context); })> context(ZSTD_createCCtx());
        if (!context) throw std::runtime_error("cannot start the compression");
        const auto bound = ZSTD_compressBound(BlockSize);
        while (true) {
            std::shared_ptr<Batch> batch;
            {
                std::unique_lock lock(mutex_);
                work_.wait(lock, [this] { return stop_ || !toCompress_.empty(); });
                if (stop_) return;
                batch = std::move(toCompress_.front());
                toCompress_.pop_front();
            }
            std::size_t used = 0;
            for (std::size_t at = 0; at < batch->data.size(); at += BlockSize) {
                batch->packed.resize(used + bound);
                auto size = ZSTD_compressCCtx(context.get(), batch->packed.data() + used, bound, batch->data.data() + at, BlockSize, Level);
                if (ZSTD_isError(size) || size >= BlockSize) {
                    // Doesn't get smaller: stored as it is.
                    size = BlockSize;
                    std::copy_n(batch->data.data() + at, BlockSize, batch->packed.data() + used);
                }
                batch->sizes.push_back(static_cast<std::uint32_t>(size));
                used += size;
            }
            batch->packed.resize(used);
            {
                std::lock_guard lock(mutex_);
                batch->ready = true;
            }
            ready_.notify_one();
        }
    } catch (...) {
        Fail(std::current_exception());
    }
}

void ZarWriter::WriteBatches() {
    try {
        std::uint64_t blocks = 0;
        while (true) {
            std::shared_ptr<Batch> batch;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return stop_ || (!toWrite_.empty() && toWrite_.front()->ready); });
                if (stop_) return;
                batch = toWrite_.front();
            }
            auto offset = written_;
            for (const auto size : batch->sizes) {
                if (blocks++ % BlocksPerRecord == 0) records_.push_back({offset, {}});
                records_.back().sizes.push_back(static_cast<std::uint16_t>(size - 1));
                offset += size;
            }
            Write(batch->packed.data(), batch->packed.size());
            {
                // Only now: Finish goes on once none is left.
                std::lock_guard lock(mutex_);
                toWrite_.pop_front();
            }
            room_.notify_all();
        }
    } catch (...) {
        Fail(std::current_exception());
    }
}

void ZarWriter::Fail(std::exception_ptr failure) {
    {
        std::lock_guard lock(mutex_);
        if (!failure_) failure_ = std::move(failure);
    }
    room_.notify_all();
}

void ZarWriter::StopThreads() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    ready_.notify_all();
    for (auto& thread : threads_) thread.join();
    threads_.clear();
}

void ZarWriter::Write(const void* data, std::size_t size) {
    stream_.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!stream_) throw std::runtime_error("cannot write " + ToUtf8(file_));
    sha_.Update(std::span(static_cast<const std::uint8_t*>(data), size));
    written_ += size;
}

void ZarWriter::Finish() {
    current_ = nullptr;
    if (!pending_.empty()) {
        pending_.resize((pending_.size() + BlockSize - 1) / BlockSize * BlockSize);  // the last block is filled up with zeros
        Submit();
    }
    {
        std::unique_lock lock(mutex_);
        room_.wait(lock, [this] { return failure_ || toWrite_.empty(); });
        if (failure_) std::rethrow_exception(failure_);
    }
    StopThreads();
    WriteTables();
    stream_.close();
    if (!stream_) throw std::runtime_error("cannot finish writing " + ToUtf8(file_));
}

// What follows the blocks: where each one is, the names, the folders and files, and the
// footer with the SHA-256 of everything before it (and of itself with that left zero).
void ZarWriter::WriteTables() {
    _ZARCHIVE::Footer footer{};
    footer.sectionCompressedData = {0, written_};
    constexpr std::array<std::uint8_t, 8> zeros{};
    if (written_ % 8 != 0) Write(zeros.data(), 8 - written_ % 8);

    footer.sectionOffsetRecords.offset = written_;
    std::vector<_ZARCHIVE::CompressionOffsetRecord> records;
    records.reserve(records_.size());
    for (const auto& record : records_) {
        _ZARCHIVE::CompressionOffsetRecord stored{};
        stored.baseOffset = record.base;
        std::copy(record.sizes.begin(), record.sizes.end(), stored.size);
        _ZARCHIVE::CompressionOffsetRecord::Serialize(&stored, 1, &records.emplace_back());
    }
    Write(records.data(), records.size() * sizeof(records[0]));
    footer.sectionOffsetRecords.size = written_ - footer.sectionOffsetRecords.offset;

    footer.sectionNames.offset = written_;
    std::vector<std::uint32_t> nameOffsets;
    std::string table;
    for (const auto& full : names_) {
        nameOffsets.push_back(static_cast<std::uint32_t>(table.size()));
        const auto name = std::string_view(full).substr(0, 0x7FFF);
        // The length: 7 bits, or 15 in two bytes with the first one's top bit set.
        if (name.size() >= 0x80) {
            table += static_cast<char>((name.size() & 0x7F) | 0x80);
            table += static_cast<char>(name.size() >> 7);
        } else {
            table += static_cast<char>(name.size());
        }
        table += name;
    }
    Write(table.data(), table.size());
    footer.sectionNames.size = written_ - footer.sectionNames.offset;

    // Level by level, each folder's entries side by side.
    footer.sectionFileTree.offset = written_;
    std::vector<_ZARCHIVE::FileDirectoryEntry> entries;
    std::queue<Node*> nodes;
    nodes.push(&root_);
    std::uint32_t next = 1;  // the root is entry 0
    while (!nodes.empty()) {
        const auto* node = nodes.front();
        nodes.pop();
        _ZARCHIVE::FileDirectoryEntry entry{};
        entry.SetTypeAndNameOffset(node->isFile, node == &root_ ? 0x7FFFFFFF : nameOffsets[node->nameIndex]);
        if (node->isFile) {
            entry.SetFileOffset(node->offset);
            entry.SetFileSize(node->size);
        } else {
            entry.directoryRecord.nodeStartIndex = next;
            entry.directoryRecord.count = static_cast<std::uint32_t>(node->children.size());
            next += entry.directoryRecord.count;
        }
        _ZARCHIVE::FileDirectoryEntry::Serialize(&entry, 1, &entries.emplace_back());
        for (const auto& [key, child] : node->children) nodes.push(child.get());
    }
    Write(entries.data(), entries.size() * sizeof(entries[0]));
    footer.sectionFileTree.size = written_ - footer.sectionFileTree.offset;

    footer.sectionMetaDirectory = {written_, 0};
    footer.sectionMetaData = {written_, 0};
    footer.magic = _ZARCHIVE::Footer::kMagic;
    footer.version = _ZARCHIVE::Footer::kVersion1;
    footer.totalSize = written_ + sizeof(footer);
    _ZARCHIVE::Footer stored{};
    _ZARCHIVE::Footer::Serialize(&footer, &stored);
    sha_.Update(std::span(reinterpret_cast<const std::uint8_t*>(&stored), sizeof(stored)));
    const auto digest = sha_.Finish();
    std::copy(digest.begin(), digest.end(), footer.integrityHash);
    _ZARCHIVE::Footer::Serialize(&footer, &stored);
    stream_.write(reinterpret_cast<const char*>(&stored), sizeof(stored));
    if (!stream_) throw std::runtime_error("cannot write " + ToUtf8(file_));
}

}
