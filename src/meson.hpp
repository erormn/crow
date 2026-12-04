#pragma once
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace crow {

    std::vector<std::string> meson_disable_args(const std::string &introspect_json,
                                                const std::set<std::string> &keep);
    std::vector<std::filesystem::path> meson_static_artifacts(const std::string &targets_json);
    std::vector<std::string> meson_missing_dep_args(const std::string &setup_output,
                                                    const std::filesystem::path &source,
                                                    const std::set<std::string> &keep);

}
