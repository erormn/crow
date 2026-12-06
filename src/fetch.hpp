#pragma once
#include "manifest.hpp"
#include <functional>
#include <map>

namespace crow {

    struct Locked {
            std::string source, ref, resolved;
    };
    using Lock = std::map<std::string, Locked>;

    using FetchProgress = std::function<void(const std::string &)>;

    Lock load_lock(const std::filesystem::path &file);
    void save_lock(const std::filesystem::path &file, const Lock &lock);
    std::filesystem::path fetch(const Dependency &dep, Lock &lock, FetchProgress on_progress = {});
    std::string parse_fetch_progress(const std::string &line);
    bool is_cached(const Dependency &dep, const Lock &lock);

    struct FetchOutcome {
            std::filesystem::path source;
            Locked locked;
            std::string error;
    };

    std::vector<FetchOutcome> fetch_parallel(
        const std::vector<Dependency> &deps, const Lock &lock,
        std::function<void(size_t done, size_t total, const std::string &name)> on_done = {},
        size_t max_jobs = 0);
    std::string dep_source_kind(const Dependency &dep);
    std::string name_from_url(const std::string &url);
    void pick_latest(Dependency &dep);
    void update_lock(const std::filesystem::path &root, const std::string &name);

}
