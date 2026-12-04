#pragma once
#include <stdexcept>

namespace crow {
    struct Error : std::runtime_error {
            using runtime_error::runtime_error;
    };
} // namespace crow
