#pragma once
#include <filesystem>

namespace crow {
    void build_project(const std::filesystem::path &root, bool release, bool verbose = false);
}
