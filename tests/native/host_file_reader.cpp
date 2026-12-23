// Ranges of a big file read through descriptors that stay open.
#include "host_file_reader.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
    void check(bool ok, const char *message)
    {
        if (ok) return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }

    uint8_t byteAt(uint64_t offset) { return static_cast<uint8_t>(offset * 31u + (offset >> 11)); }

    size_t openDescriptors()
    {
        size_t count = 0;
        for ([[maybe_unused]] const auto &entry : std::filesystem::directory_iterator("/proc/self/fd"))
            ++count;
        return count;
    }
}

int main()
{
    char folder[] = "/tmp/sotc-file-reader-XXXXXX";
    check(mkdtemp(folder) != nullptr, "temporary folder");
    const std::filesystem::path root = folder;
    constexpr size_t size = 300 * 1024 + 100;
    const auto write = [&](const std::filesystem::path &path) {
        std::vector<char> bytes(size);
        for (size_t i = 0; i < size; ++i) bytes[i] = static_cast<char>(byteAt(i));
        std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(size));
    };
    const auto archive = root / "archive.dat";
    write(archive);

    ps2x::HostFileReader reader;
    std::vector<uint8_t> out(16 * 2048);
    const size_t before = openDescriptors();
    for (uint64_t offset = 0; offset + out.size() <= size; offset += out.size())
    {
        check(reader.read(archive.string(), offset, out.data(), out.size()), "sequential read");
        for (size_t i = 0; i < out.size(); ++i)
            check(out[i] == byteAt(offset + i), "the bytes of the range");
    }
    check(openDescriptors() == before + 1, "one descriptor for every read");

    std::fill(out.begin(), out.end(), uint8_t{0xCC});
    check(reader.read(archive.string(), size - 100, out.data(), out.size()), "a read over the end succeeds");
    for (size_t i = 0; i < out.size(); ++i)
        check(out[i] == (i < 100 ? byteAt(size - 100 + i) : 0), "zeroes after the end");

    std::fill(out.begin(), out.end(), uint8_t{0xCC});
    check(!reader.read((root / "missing").string(), 0, out.data(), 64) && out[0] == 0 && out[63] == 0 && out[64] == 0xCC,
          "a missing file fails and clears the destination");
    check(!reader.read(root.string(), 0, out.data(), 64), "a folder is not a disc");

    for (int i = 0; i < 20; ++i)
    {
        const auto path = root / ("file" + std::to_string(i));
        write(path);
        check(reader.read(path.string(), 4096, out.data(), 2048) && out[0] == byteAt(4096), "many files");
    }
    check(openDescriptors() <= before + 8, "old descriptors are closed");

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            std::vector<uint8_t> part(2048);
            for (int i = 0; i < 500; ++i)
            {
                const uint64_t offset = static_cast<uint64_t>((i * 7 + t) % 140) * 2048;
                check(reader.read(archive.string(), offset, part.data(), part.size()) && part[5] == byteAt(offset + 5), "threads");
            }
        });
    for (auto &thread : threads) thread.join();
    std::filesystem::remove_all(root);
    std::puts("PASS: big files stay open between reads");
}
