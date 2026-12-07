#pragma once

#include <charconv>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

namespace ps2x::achievements::detail
{
    template <typename Visitor>
    void readProgress(const char *path, Visitor visitor)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream || stream.tellg() > 512 * 1024)
            return;
        stream.seekg(0);
        std::string line;
        // Each committed row is small. Ignore a torn final append and cap
        // reads of a manually edited or otherwise unrelated file.
        for (unsigned rows = 0; rows < 4096 && std::getline(stream, line) && !stream.eof(); ++rows)
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const auto split = line.find('\t');
            if (split == std::string::npos || split == 0 || split > 64 || line.size() > 96)
                continue;
            const char *end = line.data() + line.size();
            int64_t timestamp = 0;
            const auto result = std::from_chars(line.data() + split + 1, end, timestamp);
            if (result.ec == std::errc{} && result.ptr == end && timestamp > 0)
                visitor(std::string_view(line.data(), split), timestamp);
        }
    }

    inline bool appendProgress(const char *path, std::string_view id, int64_t timestamp)
    {
        // A leading newline delimits a prior interrupted append. One append
        // holds a complete record, even when two offline sessions both earn it.
        const std::string row = "\n" + std::string(id) + '\t' + std::to_string(timestamp) + '\n';
        std::ofstream stream(path, std::ios::binary | std::ios::app);
        return static_cast<bool>(stream.write(row.data(), row.size()).flush());
    }
}
