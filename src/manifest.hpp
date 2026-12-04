#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace crow {

    struct Dependency {
            std::string name, git, tag, rev, url, sha256, build_system;
            std::vector<std::string> configure_args, build_args, libs, include_dirs;
    };

    struct Manifest {
            std::string name, type = "bin", c_standard = "c17";
            std::vector<Dependency> deps;
    };

    Manifest load_manifest(const std::filesystem::path &file);
    void add_dependency(const std::filesystem::path &file, const Dependency &dep);
    void remove_dependency(const std::filesystem::path &file, const std::string &name);

}
