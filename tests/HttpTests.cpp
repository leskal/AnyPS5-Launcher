#ifndef _WIN32

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "Fixtures.hpp"
#include "Framework.hpp"

#include "core/Http.hpp"
#include "core/Job.hpp"

namespace {

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

// A curl of our own first in PATH: a shell script that notes its arguments in "args"
// beside it and then does what the test says. Descriptor 3 takes the headers.
class FakeCurl {
public:
    explicit FakeCurl(const std::string& script) : path_(std::getenv("PATH")) {
        const auto curl = temp.Path() / "curl";
        std::ofstream(curl) << "#!/bin/sh\nprintf '%s\\n' \"$@\" > '" << (temp.Path() / "args").string() << "'\n" << script << "\n";
        std::filesystem::permissions(curl, std::filesystem::perms::owner_all);
        ::setenv("PATH", (temp.Path().string() + ":" + path_).c_str(), 1);
    }
    ~FakeCurl() { ::setenv("PATH", path_.c_str(), 1); }

    fixture::TempDir temp;

private:
    std::string path_;
};

std::string ErrorOf(const std::string& url) {
    try {
        launcher::HttpGetText(url);
    } catch (const std::exception& failure) {
        return failure.what();
    }
    return "no error";
}

const std::string Url = "https://example.com/it's a file";

}

TEST(CurlDownloadsWithProgress) {
    FakeCurl curl("printf 'HTTP/2 302\\r\\nContent-Length: 999\\r\\n\\r\\nHTTP/2 200\\r\\ncontent-length: 10\\r\\n\\r\\n' >&3; printf 'hello'; sleep 0.3; printf 'world'");
    const auto file = curl.temp.Path() / "out" / "file.bin";
    launcher::JobControl control;
    launcher::HttpDownload(Url, file, control);
    CHECK_EQ(ReadText(file), std::string("helloworld"));
    CHECK_EQ(control.Total(), std::uint64_t{10});  // the file's, not the redirect's
    CHECK_EQ(control.Done(), std::uint64_t{10});
    CHECK(!std::filesystem::exists(curl.temp.Path() / "out" / "file.bin.partial"));
    CHECK(ReadText(curl.temp.Path() / "args").ends_with("--\n" + Url + "\n"));
    // A total the job already has stays.
    launcher::JobControl counted;
    counted.SetTotal(50);
    launcher::HttpDownload(Url, file, counted);
    CHECK_EQ(counted.Total(), std::uint64_t{50});
}

TEST(CurlErrorsAreReadable) {
    {
        FakeCurl curl("printf 'HTTP/2 404\\r\\n\\r\\n' >&3; echo 'curl: (22) The requested URL returned error: 404' >&2; exit 22");
        CHECK_EQ(ErrorOf(Url), "HTTP 404 for " + Url + " (not found)");
    }
    {
        FakeCurl curl("echo 'curl: (6) Could not resolve host: example.com' >&2; exit 6");
        CHECK_EQ(ErrorOf(Url), "download of " + Url + " failed: Could not resolve host: example.com");
    }
    {
        FakeCurl curl("printf 'HTTP/2 200\\r\\ncontent-length: 10\\r\\n\\r\\n' >&3; printf 'half'; exit 18");
        const auto file = curl.temp.Path() / "file.bin";
        launcher::JobControl control;
        CHECK_THROWS(launcher::HttpDownload(Url, file, control));
        CHECK(!std::filesystem::exists(file));
        CHECK(!std::filesystem::exists(curl.temp.Path() / "file.bin.partial"));
        CHECK_EQ(ErrorOf(Url), "download of " + Url + " failed: curl exit code 18");
    }
    {
        FakeCurl curl("");
        ::setenv("PATH", (curl.temp.Path() / "nothing").c_str(), 1);
        CHECK(ErrorOf(Url).find("need curl") != std::string::npos);
    }
    CHECK_EQ(ErrorOf("http://example.com/"), std::string("only https downloads are allowed: http://example.com/"));
}

TEST(CurlIsStoppedByCancel) {
    FakeCurl curl("printf 'HTTP/2 200\\r\\ncontent-length: 10\\r\\n\\r\\n' >&3; printf 'half'; exec sleep 30");
    const auto file = curl.temp.Path() / "file.bin";
    launcher::JobControl control;
    std::thread cancel([&] {
        for (int i = 0; i < 100 && control.Done() < 4; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        control.Cancel();
    });
    const auto start = std::chrono::steady_clock::now();
    bool cancelled = false;
    try {
        launcher::HttpDownload(Url, file, control);
    } catch (const launcher::Cancelled&) {
        cancelled = true;
    }
    cancel.join();
    CHECK(cancelled);
    CHECK_EQ(control.Done(), std::uint64_t{4});
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(!std::filesystem::exists(file));
    CHECK(!std::filesystem::exists(curl.temp.Path() / "file.bin.partial"));
}

TEST(CurlPostsTheBodyAsItIs) {
    FakeCurl curl("printf 'HTTP/1.1 200 OK\\r\\n\\r\\n' >&3; printf 'answer'");
    CHECK_EQ(launcher::HttpPostText(Url, "@a=1&b='2'", "text/plain"), std::string("answer"));
    const auto args = ReadText(curl.temp.Path() / "args");
    CHECK(args.find("Content-Type: text/plain\n") != std::string::npos);
    CHECK(args.find("--data-raw\n@a=1&b='2'\n") != std::string::npos);
}

#endif
