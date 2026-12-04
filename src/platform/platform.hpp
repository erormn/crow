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
    int spawn(const Command &, std::ostream *sink, bool merge_stderr);
}
