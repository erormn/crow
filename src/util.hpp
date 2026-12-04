#pragma once
#include "error.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace crow {
    namespace fs = std::filesystem;

    std::string read_file(const fs::path &path, size_t max_bytes = 64 * 1024 * 1024);
    void write_file(const fs::path &path, const std::string &text);
    std::uintmax_t remove_tree(const fs::path &path,
                               std::function<void(std::uintmax_t, std::uintmax_t)> progress = {});
    bool valid_name(const std::string &name);
    bool is_within(const fs::path &base, const fs::path &candidate);
    void reject_control_chars(const std::string &text, const std::string &context);
    bool defines_main(const fs::path &file);
    std::string ninja_escape(const std::string &text);
    std::string ninja_dollars(const std::string &text);
    std::string resolve_cxx_for_cc(const std::string &cc, const std::string &cxx_override = "");
}
