#pragma once

#if defined(__linux__)
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace ps2x
{
    // Reads ranges of a few big files that stay open. The game streams from
    // one archive in pieces of a few sectors: opening it for each piece costs
    // a path walk, a stream buffer and, above all, the kernel's read-ahead,
    // which belongs to the descriptor and starts over with every new one.
    class HostFileReader
    {
    public:
        HostFileReader() = default;
        HostFileReader(const HostFileReader &) = delete;
        HostFileReader &operator=(const HostFileReader &) = delete;
        ~HostFileReader()
        {
            for (const auto &file : files_)
                ::close(file.second);
        }

        // Past the end of the file the destination is zeroed. False when the
        // file does not open or the storage reports an error.
        bool read(const std::string &path, uint64_t offset, uint8_t *dst, size_t bytes)
        {
            const std::lock_guard lock(mutex_);
            // A second try with a new descriptor: removable storage that went
            // away and came back leaves the old one dead.
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                const int fd = descriptor(path);
                if (fd < 0)
                    break;
                if (readAll(fd, offset, dst, bytes))
                    return true;
                forget(path);
            }
            std::memset(dst, 0, bytes);
            return false;
        }

    private:
        static constexpr size_t kMostFiles = 8;

        static bool readAll(int fd, uint64_t offset, uint8_t *dst, size_t bytes)
        {
            size_t done = 0;
            while (done < bytes)
            {
                const ssize_t got = ::pread64(fd, dst + done, bytes - done, static_cast<off64_t>(offset + done));
                if (got < 0 && errno == EINTR)
                    continue;
                if (got < 0)
                    return false;
                if (got == 0)
                    break;
                done += static_cast<size_t>(got);
            }
            std::memset(dst + done, 0, bytes - done);
            return true;
        }

        int descriptor(const std::string &path)
        {
            for (const auto &file : files_)
                if (file.first == path)
                    return file.second;
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0)
                return -1;
            ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL); // a wider read-ahead window
            if (files_.size() >= kMostFiles)
            {
                ::close(files_.front().second);
                files_.erase(files_.begin());
            }
            files_.emplace_back(path, fd);
            return fd;
        }

        void forget(const std::string &path)
        {
            for (auto file = files_.begin(); file != files_.end(); ++file)
                if (file->first == path)
                {
                    ::close(file->second);
                    files_.erase(file);
                    return;
                }
        }

        std::mutex mutex_;
        std::vector<std::pair<std::string, int>> files_;
    };
}
#endif
