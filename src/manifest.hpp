#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace crow {

    struct Dependency {
            std::string name, git, tag, rev, url, sha256, build_system;
            std::vector<std::string> configure_args, build_args, libs, include_dirs;
    };

    struct BuildConfig {
            std::string cc, linker_script, output;
            std::vector<std::string> sources, cflags, ldflags, command, post_build;
    };

    struct Manifest {
            std::string name, type = "bin", c_standard = "c17";
            BuildConfig build;
            std::vector<Dependency> deps;
    };

    Manifest load_manifest(const std::filesystem::path &file);
    void add_dependency(const std::filesystem::path &file, const Dependency &dep);
    void remove_dependency(const std::filesystem::path &file, const std::string &name);

}
