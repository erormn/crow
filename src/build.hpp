#pragma once
#include <filesystem>

namespace crow {
    std::filesystem::path build_project(const std::filesystem::path &root, bool release,
                                        bool verbose = false);
}
