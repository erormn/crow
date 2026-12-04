#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace crow {

    using CMakeCache = std::map<std::string, std::string>;

    struct CMakeFileApi {
            std::vector<std::filesystem::path> artifacts;
            std::vector<std::string> defines;
            std::vector<std::string> system_libs;
            std::vector<std::string> lib_order;
    };

    CMakeCache read_cmake_cache(const std::filesystem::path &file);
    std::vector<std::string> optional_switches(const CMakeCache &cache,
                                               const std::set<std::string> &keep);
    std::vector<std::string> disable_extra_switches(const CMakeCache &cache,
                                                    const std::set<std::string> &keep);
    std::vector<std::string> missing_package_switches(const std::string &output,
                                                      const CMakeCache &cache,
                                                      const std::set<std::string> &keep);
    std::vector<std::pair<std::string, std::string>>
    static_switches(const CMakeCache &cache, const std::set<std::string> &keep);
    std::vector<std::pair<std::string, std::string>>
    string_static_switches(const std::filesystem::path &cache_file,
                           const std::set<std::string> &keep);
    std::vector<std::string> read_cmake_preset_args(const std::filesystem::path &source,
                                                    const std::string &preset_name);
    void write_cmake_api_query(const std::filesystem::path &build_dir);
    CMakeFileApi read_cmake_file_api(const std::filesystem::path &build_dir);
    std::vector<std::string> wrap_compiler(std::vector<std::string> args);
    int compiler_wrapper_main(int argc, char **argv);
    std::vector<std::string> recipe_args(const std::string &name);

}
