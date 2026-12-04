#pragma once
#include "error.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace crow {
    namespace fs = std::filesystem;

    std::string read_file(const fs::path &path);
    void write_file(const fs::path &path, const std::string &text);
    std::uintmax_t remove_tree(const fs::path &path,
                               std::function<void(std::uintmax_t, std::uintmax_t)> progress = {});
    bool valid_name(const std::string &name);
}
