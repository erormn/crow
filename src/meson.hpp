#pragma once
#include <set>
#include <string>
#include <vector>

namespace crow {

    std::vector<std::string> meson_disable_args(const std::string &introspect_json,
                                                const std::set<std::string> &keep);

}
