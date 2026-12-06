#pragma once
#include "manifest.hpp"

namespace crow {

    struct DepsResult {
            std::vector<std::filesystem::path> include_dirs;
            std::vector<std::filesystem::path> libraries;
            std::vector<std::string> link_args;
            std::vector<std::string> defines;
            int up_to_date = 0;
            int rebuilt = 0;
            int global_cached = 0;
            int dep_warnings = 0;
    };

    DepsResult build_deps(const std::filesystem::path &root, const Manifest &manifest, bool release,
                          bool verbose, unsigned int jobs = 0);

}
