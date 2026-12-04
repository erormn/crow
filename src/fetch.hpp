#pragma once
#include "manifest.hpp"
#include <map>

namespace crow {

    struct Locked {
            std::string source, ref, resolved;
    };
    using Lock = std::map<std::string, Locked>;

    Lock load_lock(const std::filesystem::path &file);
    void save_lock(const std::filesystem::path &file, const Lock &lock);
    std::filesystem::path fetch(const Dependency &dep, Lock &lock);
    std::string name_from_url(const std::string &url);
    void pick_latest(Dependency &dep);
    void update_lock(const std::filesystem::path &root, const std::string &name);

}
