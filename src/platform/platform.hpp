#pragma once
#include "process.hpp"
#include <ostream>

namespace crow::platform {
    std::string command_line(const Command &);
    int spawn(const Command &, std::ostream *sink, bool merge_stderr);
} // namespace crow::platform
