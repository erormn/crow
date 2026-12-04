#include "fetch.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <toml++/toml.hpp>

namespace crow {

    Lock load_lock(const fs::path &file)
    {
        Lock lock;
        if (!fs::exists(file))
            return lock;
        try {
            toml::table root = toml::parse(read_file(file));
            for (const auto &[key, node] : root) {
                const toml::table *t = node.as_table();
                if (!t)
                    continue;
                lock[std::string(key.str())] = {(*t)["source"].value_or(std::string()),
                                                (*t)["ref"].value_or(std::string()),
                                                (*t)["resolved"].value_or(std::string())};
            }
        } catch (const toml::parse_error &e) {
            throw Error(file.string() + ": " + std::string(e.description()));
        }
        return lock;
    }

    void save_lock(const fs::path &file, const Lock &lock)
    {
        toml::table root;
        for (const auto &[name, entry] : lock)
            root.insert(name, toml::table{{"source", entry.source},
                                          {"ref", entry.ref},
                                          {"resolved", entry.resolved}});
        std::ostringstream out;
        out << root << '\n';
        write_file(file, out.str());
    }

    fs::path fetch(const Dependency &dep, Lock &lock)
    {
        bool is_git = !dep.git.empty();
        std::string source = is_git ? dep.git : dep.url;
        std::string ref = is_git ? (dep.tag.empty() ? dep.rev : dep.tag) : dep.sha256;
        if (source.rfind('-', 0) == 0 || ref.rfind('-', 0) == 0)
            throw Error("dependency '" + dep.name + "': source and ref cannot start with '-'");

        std::string wanted;
        auto entry = lock.find(dep.name);
        if (entry != lock.end() && entry->second.source == source && entry->second.ref == ref)
            wanted = entry->second.resolved;
        if (!is_git) {
            wanted = dep.sha256;
            std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
        }
        for (unsigned char c : wanted)
            if (!std::isxdigit(c))
                throw Error("dependency '" + dep.name + "': invalid commit or hash");

        fs::path cache = platform::cache_dir();
        fs::create_directories(cache);
        if (!wanted.empty() && fs::exists(cache / (dep.name + "-" + wanted))) {
            lock[dep.name] = {source, ref, wanted};
            return cache / (dep.name + "-" + wanted);
        }

        fs::path partial = cache / (dep.name + ".partial");
        fs::path archive = cache / (dep.name + ".download");
        fs::path log = cache / (dep.name + ".log");
        remove_tree(partial);
        fs::remove(archive);
        fs::remove(log);
        std::string what = "fetching " + dep.name;
        std::string resolved = wanted;
        try {
            if (is_git) {
                run_checked({{"git", "clone", "--quiet", "-c", "core.autocrlf=false", source,
                              partial.string()},
                             {},
                             {}},
                            log, what);
                std::string target = !wanted.empty()   ? wanted
                                     : dep.tag.empty() ? dep.rev
                                                       : "refs/tags/" + dep.tag;
                resolved =
                    capture({{"git", "rev-parse", "--verify", target + "^{commit}"}, partial, {}});
                resolved.erase(resolved.find_last_not_of(" \r\n") + 1);
                run_checked({{"git", "checkout", "--quiet", "--detach", resolved}, partial, {}},
                            log, what);
                remove_tree(partial / ".git");
            } else {
                run_checked({{"curl", "-fsSL", "-o", archive.string(), source}, {}, {}}, log, what);
                std::string actual = platform::sha256(archive);
                if (actual != wanted)
                    throw Error(what + " failed: sha256 is " + actual + ", expected " + wanted);
                fs::create_directories(partial);
                run_checked({{"tar", "-xf", archive.string(), "--strip-components=1"}, partial, {}},
                            log, what);
                fs::remove(archive);
            }
        } catch (...) {
            remove_tree(partial);
            fs::remove(archive);
            throw;
        }

        fs::path done = cache / (dep.name + "-" + resolved);
        if (fs::exists(done))
            remove_tree(partial);
        else
            fs::rename(partial, done);
        fs::remove(log);
        lock[dep.name] = {source, ref, resolved};
        return done;
    }

    void update_lock(const fs::path &root, const std::string &name)
    {
        Manifest m = load_manifest(root / "crow.toml");
        Lock lock = load_lock(root / "crow.lock");
        bool found = name.empty();
        for (const auto &dep : m.deps) {
            if (!name.empty() && dep.name != name)
                continue;
            found = true;
            lock.erase(dep.name);
            fetch(dep, lock);
        }
        if (!found)
            throw Error("no dependency named '" + name + "'");
        save_lock(root / "crow.lock", lock);
    }

}
