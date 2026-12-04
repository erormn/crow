#pragma once
#include "error.hpp"
#include <filesystem>
#include <string>

namespace crow {
    namespace fs = std::filesystem;

    std::string read_file(const fs::path &path);
    void write_file(const fs::path &path, const std::string &text);
    void remove_tree(const fs::path &path);
    bool valid_name(const std::string &name);
}
