#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace crow {

    using CMakeCache = std::map<std::string, std::string>;

    CMakeCache read_cmake_cache(const std::filesystem::path &file);
    std::vector<std::string> optional_switches(const CMakeCache &cache,
                                               const std::set<std::string> &keep);
    std::vector<std::string> missing_package_switches(const std::string &output,
                                                      const CMakeCache &cache,
                                                      const std::set<std::string> &keep);
    std::vector<std::string> wrap_compiler(std::vector<std::string> args);
    int compiler_wrapper_main(int argc, char **argv);
    std::vector<std::string> recipe_args(const std::string &name);

}
