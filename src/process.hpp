#pragma once
#include "error.hpp"
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace crow {
    namespace fs = std::filesystem;

    struct Command {
            std::vector<std::string> argv;
            fs::path cwd;
            std::map<std::string, std::string> env;
    };

    int run(const Command &, const fs::path &log);
    int run_piped(const Command &, const std::function<void(const std::string &)> &on_output);
    std::string capture(const Command &);
    void run_checked(const Command &, const fs::path &log, const std::string &what);
}
