#pragma once
#include <filesystem>
#include <fstream>
#include <string>

namespace nx {

inline std::string read_custom_path(const std::string& data_root, const char* key) {
    std::ifstream f(std::filesystem::path(data_root) / "paths.txt");
    if (!f) return {};
    std::string prefix = std::string(key) + "=";
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(prefix, 0) == 0) {
            std::string val = line.substr(prefix.size());
            std::error_code ec;
            if (!val.empty() && std::filesystem::is_directory(std::filesystem::u8path(val), ec)) return val;
        }
    }
    return {};
}

}  // namespace nx
