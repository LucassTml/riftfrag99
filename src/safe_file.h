#pragma once

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace rf {

// Replaces a small text file (saves, server list) in one step: the new content is written next to it first,
// so a crash or full disk halfway through leaves the old file intact instead of an empty one.
inline bool writeFileSafely(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << content;
        out.close();
        if (!out) {
            std::remove(tmp.c_str());
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) std::remove(tmp.c_str());
    return !ec;
}

} // namespace rf
