#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/PkgCrypto.hpp"

namespace launcher {

// Writes a .zar as ZArchive's own writer does, byte for byte, but compresses on several
// CPU cores: Append collects 1 MiB batches, the worker threads compress their 64 KiB
// blocks, and one more thread hashes and writes the batches in their order. What is
// waiting is bounded, so Append waits when the disk or the CPU can't keep up.
class ZarWriter {
public:
    // threads: how many compress; 0 picks one less than the CPU has.
    explicit ZarWriter(const std::filesystem::path& file, unsigned threads = 0);
    // Without Finish the file is left unfinished and closed: the caller deletes it.
    ~ZarWriter();
    ZarWriter(const ZarWriter&) = delete;
    ZarWriter& operator=(const ZarWriter&) = delete;

    // Paths use "/"; names are compared without case (a-z), as in ZArchive. False when a
    // file is in the way.
    bool MakeDir(std::string_view path);
    // Starts a file that Append adds to. False when its folder doesn't exist or the name is taken.
    bool StartFile(std::string_view path);
    // Append and Finish throw when the file can't be written.
    void Append(const void* data, std::size_t size);
    void Finish();

private:
    struct Node {
        bool isFile = false;
        std::uint32_t nameIndex = 0;
        std::uint64_t offset = 0;  // of a file, in the unpacked data
        std::uint64_t size = 0;
        std::map<std::string, std::unique_ptr<Node>> children;  // by lower-case name, so in the order the reader searches
    };

    struct Batch {
        std::vector<std::uint8_t> data;    // whole blocks, unpacked
        std::vector<std::uint8_t> packed;
        std::vector<std::uint32_t> sizes;  // of each block in packed
        bool ready = false;
    };

    struct OffsetRecord {
        std::uint64_t base = 0;
        std::vector<std::uint16_t> sizes;  // less one, as stored
    };

    std::unique_ptr<Node> NewNode(std::string_view name, bool isFile);
    void Submit();
    void Compress();
    void WriteBatches();
    void Fail(std::exception_ptr failure);
    void StopThreads();
    void Write(const void* data, std::size_t size);
    void WriteTables();

    std::filesystem::path file_;
    std::ofstream stream_;
    Sha256Stream sha_;
    std::uint64_t written_ = 0;
    std::vector<OffsetRecord> records_;

    Node root_;
    Node* current_ = nullptr;
    std::vector<std::string> names_;
    std::map<std::string, std::uint32_t, std::less<>> nameIndexes_;
    std::uint64_t appended_ = 0;

    std::vector<std::uint8_t> pending_;
    std::mutex mutex_;
    std::condition_variable work_;   // a batch to compress
    std::condition_variable ready_;  // a batch compressed
    std::condition_variable room_;   // a batch written
    std::deque<std::shared_ptr<Batch>> toCompress_;
    std::deque<std::shared_ptr<Batch>> toWrite_;  // in the file's order
    std::size_t limit_ = 0;
    std::exception_ptr failure_;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

}
