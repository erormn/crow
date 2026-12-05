#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace crow {

    struct BuildOptions {
            bool release = false;
            bool verbose = false;
            std::string bin;
            std::vector<std::string> features;
            bool no_default_features = false;
            bool all_features = false;
            unsigned int jobs = 0;
    };

    std::filesystem::path build_project(const std::filesystem::path &root,
                                        const BuildOptions &options);
    std::filesystem::path build_project(const std::filesystem::path &root, bool release,
                                        bool verbose = false);
    void check_project(const std::filesystem::path &root, const BuildOptions &options);
    void check_project(const std::filesystem::path &root, bool release, bool verbose = false);
    std::string dependency_tree(const std::filesystem::path &root);
    int test_project(const std::filesystem::path &root, const BuildOptions &options,
                     const std::string &filter = "");
    int test_project(const std::filesystem::path &root, bool release, bool verbose = false,
                     const std::string &filter = "");
    std::vector<std::string> list_bins(const std::filesystem::path &root,
                                       const BuildOptions &options = {});
}
