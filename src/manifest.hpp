#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace crow {

    struct Dependency {
            std::string name, git, svn, hg, tag, rev, url, sha256, path, build_system, preset,
                install_component, generator, pkg_config;
            std::vector<std::string> configure_args, build_args, build_command, libs, include_dirs,
                depends_on;
            bool optional = false, enabled = true, system = false;
    };

    struct BuildConfig {
            std::string cc, cxx, linker_script, output, toolchain_file, target_triple, cross_file,
                native_file;
            std::vector<std::string> sources, include_dirs, defines, libs, cflags, cxxflags,
                ldflags, command, pre_build, post_build;
    };

    struct BinTarget {
            std::string name, path;
            std::vector<std::string> sources, include_dirs, defines, libs, cflags, cxxflags,
                ldflags;
    };

    struct ProfileConfig {
            std::string opt_level;
            int debug = -1;
            bool lto = false;
            std::vector<std::string> cflags, ldflags;
    };

    struct Manifest {
            std::string name, type = "bin", c_standard = "c17", cpp_standard = "c++17";
            BuildConfig build;
            ProfileConfig debug_profile, release_profile;
            std::vector<Dependency> deps;
            std::vector<BinTarget> bins;
            std::map<std::string, std::vector<std::string>> features;
            std::map<std::string, BuildConfig> feature_builds;
            std::vector<std::string> active_features;
    };

    Manifest load_manifest(const std::filesystem::path &file);
    Manifest resolve_features(const Manifest &manifest, const std::vector<std::string> &requested,
                              bool no_default_features = false, bool all_features = false);
    void add_dependency(const std::filesystem::path &file, const Dependency &dep);
    void remove_dependency(const std::filesystem::path &file, const std::string &name);
    void set_dependency_fields(const std::filesystem::path &file, const std::string &name,
                               const std::map<std::string, std::string> &updates);

}
