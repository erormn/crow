#pragma once
#include <string>

namespace crow {

    std::string release_asset_name(const std::string &os_name);
    std::string find_checksum_for_asset(const std::string &sums_text, const std::string &asset);
    void self_update(const std::string &current_version, bool force = false);

}
