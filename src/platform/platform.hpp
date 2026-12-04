#pragma once
#include "process.hpp"
#include <ostream>

namespace crow::platform {
    std::string command_line(const Command &);
    std::string default_compiler();
    std::string archiver();
    std::string exe_suffix();
    std::string library_suffix();
    bool is_terminal();
    int terminal_width();
    std::string environment_variable(const char *name);
    std::string ranlib();
    bool is_import_library(const std::filesystem::path &library);
    std::string process_id();
    std::filesystem::path cache_dir();
    std::string sha256(const std::filesystem::path &file);
    std::string unix_tool(const std::string &name);
    std::map<std::string, std::string> unix_environment();
    void set_environment(const char *name, const std::string &value);
    int spawn(const Command &, std::ostream *sink, bool merge_stderr);
}
