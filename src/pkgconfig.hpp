#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace crow {

    struct PkgConfig {
            std::vector<std::filesystem::path> include_dirs;
            std::vector<std::string> libs;
    };

    PkgConfig read_pkgconfig(const std::filesystem::path &prefix);

}
