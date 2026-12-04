#pragma once
#include <filesystem>
#include <string>

namespace crow {
    void init_project(const std::filesystem::path &dir, const std::string &name, bool lib);
}
