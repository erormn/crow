#pragma once
#include "manifest.hpp"
#include <filesystem>
#include <string>

namespace crow {

    std::string generate_doxyfile(const Manifest &m, const std::filesystem::path &output_dir);
    std::filesystem::path doc_project(const std::filesystem::path &root, bool open = false);

}
