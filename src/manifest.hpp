#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace crow {

    struct Dependency {
            std::string name, git, tag, rev, url, sha256, path, build_system, preset,
                install_component, generator;
            std::vector<std::string> configure_args, build_args, libs, include_dirs;
    };

    struct BuildConfig {
            std::string cc, linker_script, output, toolchain_file, target_triple, cross_file,
                native_file;
            std::vector<std::string> sources, include_dirs, defines, libs, cflags, ldflags, command,
                pre_build, post_build;
    };

    struct ProfileConfig {
            std::string opt_level;
            int debug = -1;
            bool lto = false;
            std::vector<std::string> cflags, ldflags;
    };

    struct Manifest {
            std::string name, type = "bin", c_standard = "c17";
            BuildConfig build;
            ProfileConfig debug_profile, release_profile;
            std::vector<Dependency> deps;
    };

    Manifest load_manifest(const std::filesystem::path &file);
    void add_dependency(const std::filesystem::path &file, const Dependency &dep);
    void remove_dependency(const std::filesystem::path &file, const std::string &name);

}
