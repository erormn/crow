#pragma once
#include <filesystem>
#include <string>

namespace crow {
    std::filesystem::path build_project(const std::filesystem::path &root, bool release,
                                        bool verbose = false);
    int test_project(const std::filesystem::path &root, bool release, bool verbose = false,
                     const std::string &filter = "");
}
