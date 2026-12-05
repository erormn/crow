#pragma once
#include "process.hpp"
#include <cstdint>
#include <functional>
#include <ostream>
#include <vector>

namespace crow::platform {
    std::string command_line(const Command &);
    std::string default_compiler();
    std::string default_cxx_compiler();
    std::vector<std::string> default_cxx_flags();
    std::string archiver();
    std::string resource_compiler();
    std::string exe_suffix();
    std::string library_suffix();
    std::string shared_library_suffix();
    std::string os_name();
    bool is_terminal();
    void enable_ansi();
    int terminal_width();
    std::string environment_variable(const char *name);
    std::string ranlib();
    std::string linker();
    std::string nm();
    std::filesystem::path self_path();
    void replace_self(const std::filesystem::path &new_binary);
    std::vector<std::string> cmake_toolchain(const std::string &cc_override);
    std::map<std::string, std::string> meson_environment(const std::string &cc_override);
    std::vector<std::string> meson_setup_args();
    std::vector<std::string> default_link_libs();
    bool is_system_library(const std::string &name);
    bool is_import_library(const std::filesystem::path &library);
    std::string process_id();
    std::filesystem::path cache_dir();
    std::string sha256(const std::filesystem::path &file);
    std::string unix_tool(const std::string &name);
    std::map<std::string, std::string> unix_environment();
    void set_environment(const char *name, const std::string &value);
    std::uintmax_t remove_tree(const std::filesystem::path &path,
                               std::function<void(std::uintmax_t, std::uintmax_t)> progress = {});
    void open_path(const std::filesystem::path &path);
    int spawn(const Command &, std::ostream *sink, bool merge_stderr);
}
