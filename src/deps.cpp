#include "deps.hpp"
#include "build.hpp"
#include "deps_internal.hpp"
#include "fetch.hpp"
#include "pkgconfig.hpp"
#include "platform/platform.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <iostream>
#include <sstream>

namespace crow {

    namespace {

        fs::path build_root(const fs::path &source, const std::string &name)
        {
            if (fs::exists(source / "CMakeLists.txt"))
                return "";
            for (const fs::path &dir :
                 {fs::path("build") / "cmake", fs::path(name), fs::path("cmake"), fs::path("build"),
                  fs::path("lib"), fs::path("src")})
                if (fs::exists(source / dir / "CMakeLists.txt"))
                    return dir;
            if (fs::exists(source / "meson.build"))
                return "";
            for (const fs::path &dir : {fs::path("build") / "meson", fs::path(name)})
                if (fs::exists(source / dir / "meson.build"))
                    return dir;
            return "";
        }

        std::string detect(const fs::path &src, const Dependency &dep)
        {
            if (!dep.build_system.empty())
                return dep.build_system;
            if (fs::exists(src / "CMakeLists.txt"))
                return "cmake";
            if (fs::exists(src / "meson.build"))
                return "meson";
            if (fs::exists(src / "configure") || fs::exists(src / "configure.ac"))
                return "autotools";
            if (fs::exists(src / "Makefile") || fs::exists(src / "GNUmakefile") ||
                fs::exists(src / "makefile") || fs::exists(src / "BSDmakefile"))
                return "make";
            if (!deps_detail::collect_c_sources(src).empty())
                return "sources";
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(src, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (deps_detail::is_header(it->path()))
                    return "none";
            }
            throw Error("dependency '" + dep.name +
                        "': no CMakeLists.txt, meson.build, configure, Makefile or headers found");
        }

        void collect(const Dependency &dep, const fs::path &prefix, bool headers_only,
                     DepsResult &out)
        {
            auto add_unique_str = [](std::vector<std::string> &list, const std::string &item) {
                if (std::find(list.begin(), list.end(), item) == list.end())
                    list.push_back(item);
            };
            auto add_unique_path = [](std::vector<fs::path> &list, const fs::path &item) {
                if (std::find(list.begin(), list.end(), item) == list.end())
                    list.push_back(item);
            };

            std::vector<fs::path> includes;
            if (dep.include_dirs.empty()) {
                fs::path inc = prefix / "include";
                add_unique_path(includes, inc);
                if (fs::is_directory(inc / dep.name))
                    add_unique_path(includes, inc / dep.name);
                if (fs::is_directory(inc)) {
                    bool has_direct_headers = false;
                    std::vector<fs::path> subdirs;
                    for (const auto &entry : fs::directory_iterator(inc)) {
                        if (entry.is_regular_file() && deps_detail::is_header(entry.path()))
                            has_direct_headers = true;
                        else if (entry.is_directory() && deps_detail::has_headers(entry.path()))
                            subdirs.push_back(entry.path());
                    }
                    if (!has_direct_headers) {
                        std::sort(subdirs.begin(), subdirs.end());
                        for (const auto &sub : subdirs)
                            add_unique_path(includes, sub);
                    }
                }
            }
            for (const auto &dir : dep.include_dirs)
                add_unique_path(includes, prefix / dir);

            std::vector<std::string> meta_defines;
            std::vector<std::string> meta_sys;
            std::vector<std::string> meta_order;
            if (fs::exists(prefix / ".crow-meta")) {
                std::istringstream lines(read_file(prefix / ".crow-meta"));
                for (std::string line; std::getline(lines, line);) {
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    if (line.rfind("D:", 0) == 0)
                        meta_defines.push_back(line.substr(2));
                    else if (line.rfind("S:", 0) == 0)
                        meta_sys.push_back(line.substr(2));
                    else if (line.rfind("L:", 0) == 0)
                        meta_order.push_back(line.substr(2));
                }
            }

            std::vector<fs::path> found;
            std::vector<std::string> system;
            if (dep.libs.empty() && !headers_only) {
                std::error_code ec;
                for (const char *dir : {"lib", "lib64"}) {
                    if (!fs::is_directory(prefix / dir, ec))
                        continue;
                    for (fs::recursive_directory_iterator
                             it(prefix / dir, fs::directory_options::skip_permission_denied, ec),
                         end;
                         it != end; it.increment(ec)) {
                        if (ec) {
                            ec.clear();
                            continue;
                        }
                        if (it->is_directory(ec)) {
                            std::string name = it->path().filename().string();
                            if (name == "pkgconfig" || name == "cmake")
                                it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file(ec) && deps_detail::is_static_lib_file(it->path()))
                            found.push_back(it->path());
                    }
                }
                std::sort(found.begin(), found.end(), [&](const fs::path &a, const fs::path &b) {
                    auto ia =
                        std::find(meta_order.begin(), meta_order.end(), a.filename().string());
                    auto ib =
                        std::find(meta_order.begin(), meta_order.end(), b.filename().string());
                    if (ia != ib)
                        return ia < ib;
                    return a < b;
                });
                if (found.empty())
                    throw Error("dependency '" + dep.name +
                                "': no static libraries installed (DLL import libraries are "
                                "skipped); set 'libs' in crow.toml");
            }
            for (const auto &name : dep.libs) {
                bool matched = false;
                for (const std::string &file :
                     {name + ".lib", "lib" + name + ".a", "lib" + name + ".lib"}) {
                    if (fs::exists(prefix / "lib" / file)) {
                        found.push_back(prefix / "lib" / file);
                        matched = true;
                        break;
                    }
                }
                if (!matched)
                    system.push_back("-l" + name);
            }

            PkgConfig pc = read_pkgconfig(prefix);
            if (dep.include_dirs.empty())
                for (const auto &dir : pc.include_dirs)
                    add_unique_path(includes, dir);
            if (dep.libs.empty())
                for (const auto &name : pc.libs)
                    if (platform::is_system_library(name))
                        add_unique_str(system, "-l" + name);
            for (const auto &name : meta_sys)
                add_unique_str(system, "-l" + name);

            for (const auto &def : pc.defines)
                add_unique_str(out.defines, def);
            for (const auto &def : meta_defines)
                add_unique_str(out.defines, def);

            out.include_dirs.insert(out.include_dirs.end(), includes.begin(), includes.end());
            out.libraries.insert(out.libraries.begin(), found.begin(), found.end());
            out.link_args.insert(out.link_args.begin(), system.begin(), system.end());
        }

    }

    DepsResult build_deps(const fs::path &root, const Manifest &manifest, bool release,
                          bool verbose)
    {
        DepsResult result;
        Lock old = load_lock(root / "crow.lock");
        Lock lock;
        for (const auto &dep : manifest.deps)
            if (old.count(dep.name))
                lock[dep.name] = old[dep.name];

        std::string env_cc = platform::environment_variable("CC");
        std::string cc = !manifest.build.cc.empty()
                             ? manifest.build.cc
                             : (env_cc.empty() ? platform::default_compiler() : env_cc);
        fs::path deps = fs::absolute(root) / "target" / (release ? "release" : "debug") / "deps";
        std::vector<fs::path> earlier;
        std::string toolchain_file;
        if (!manifest.build.toolchain_file.empty()) {
            fs::path tc = fs::path(manifest.build.toolchain_file);
            toolchain_file = (tc.is_absolute() ? tc : fs::absolute(root) / tc).generic_string();
        }
        std::string chain = cc + " toolchain 5";
        std::vector<const Dependency *> active_deps;
        for (const auto &dep : manifest.deps) {
            if (dep.enabled)
                active_deps.push_back(&dep);
        }

        std::vector<size_t> fetch_indices;
        std::vector<Dependency> to_fetch;
        for (size_t i = 0; i < active_deps.size(); ++i) {
            if (active_deps[i]->path.empty() && !is_cached(*active_deps[i], lock)) {
                fetch_indices.push_back(i);
                to_fetch.push_back(*active_deps[i]);
            }
        }

        std::map<size_t, fs::path> prefetched;
        if (to_fetch.size() >= 2) {
            bool tty = platform::is_terminal();
            bool color = tty && platform::environment_variable("NO_COLOR").empty();
            auto fetch_start = std::chrono::steady_clock::now();
            TaskView fetch_view(std::cout,
                                "[fetch] " + std::to_string(to_fetch.size()) + " dependencies",
                                tty && !verbose, color, platform::terminal_width());
            fetch_view.line("Fetching " + std::to_string(to_fetch.size()) + " dependencies...");
            auto outcomes = fetch_parallel(
                to_fetch, lock, [&](size_t done, size_t total, const std::string &dep_name) {
                    fetch_view.replace("Fetched " + std::to_string(done) + "/" +
                                       std::to_string(total) + " (" + dep_name + ")");
                });
            std::string first_error;
            bool any_ok = false;
            for (size_t i = 0; i < to_fetch.size(); ++i) {
                if (outcomes[i].error.empty()) {
                    prefetched[fetch_indices[i]] = outcomes[i].source;
                    lock[to_fetch[i].name] = outcomes[i].locked;
                    any_ok = true;
                } else if (first_error.empty()) {
                    first_error = outcomes[i].error;
                }
            }
            if (any_ok)
                save_lock(root / "crow.lock", lock);
            if (!first_error.empty()) {
                fetch_view.summary({failed_line(fetch_start)});
                fetch_view.finish(false);
                throw Error(first_error);
            }
            std::string timed = done_line(fetch_start);
            fetch_view.collapse("[fetch] " + std::to_string(to_fetch.size()) + " dependencies",
                                "(" + timed.substr(timed.find("in ")));
        }

        int index = 0;
        for (size_t dep_i = 0; dep_i < active_deps.size(); ++dep_i) {
            const Dependency &dep = *active_deps[dep_i];
            ++index;
            bool tty = platform::is_terminal();
            bool color = tty && platform::environment_variable("NO_COLOR").empty();
            TaskView prep(std::cout,
                          "[" + std::to_string(index) + "/" + std::to_string(active_deps.size()) +
                              "] " + dep.name,
                          tty && !verbose, color, platform::terminal_width());
            fs::path source;
            std::string resolved_id;
            if (!dep.path.empty()) {
                fs::path p(dep.path);
                source = p.is_absolute() ? p : (fs::absolute(root) / p);
                source = source.lexically_normal();
                if (!fs::is_directory(source)) {
                    prep.clear();
                    throw Error("dependency '" + dep.name +
                                "': path not found: " + source.string());
                }
                resolved_id = deps_detail::path_fingerprint(source);
            } else if (auto it = prefetched.find(dep_i); it != prefetched.end()) {
                source = it->second;
                resolved_id = lock[dep.name].resolved;
            } else {
                try {
                    prep.line("Fetching...");
                    source = fetch(dep, lock);
                } catch (...) {
                    prep.clear();
                    throw;
                }
                save_lock(root / "crow.lock", lock);
                resolved_id = lock[dep.name].resolved;
            }
            fs::path inside = build_root(source, dep.name);
            std::string system =
                (!dep.path.empty() && dep.build_system.empty() && fs::exists(source / "crow.toml"))
                    ? std::string("crow")
                    : detect(source / inside, dep);

            chain += "\n" + dep.name + " " + resolved_id + " " + system;
            for (const auto *list : {&dep.configure_args, &dep.build_args}) {
                chain += " |";
                for (const auto &arg : *list)
                    chain += " " + arg;
            }

            fs::path prefix = deps / dep.name;
            fs::path stamp = deps / (dep.name + ".stamp");
            if (fs::exists(stamp) && read_file(stamp) == chain) {
                prep.clear();
                ++result.up_to_date;
            } else {
                ++result.rebuilt;
                fs::path work = deps / (dep.name + ".src");
                fs::remove(stamp);
                remove_tree(prefix);
                remove_tree(work);
                fs::create_directories(deps);
                if (system == "none") {
                    prep.clear();
                    auto began = std::chrono::steady_clock::now();
                    deps_detail::install_headers(source, prefix);
                    std::string timed = done_line(began);
                    std::string version =
                        !dep.tag.empty()
                            ? dep.tag
                            : (dep.rev.empty() ? lock[dep.name].resolved : dep.rev).substr(0, 10);
                    TaskView view(std::cout, "", false, color, platform::terminal_width());
                    view.collapse("[" + std::to_string(index) + "/" +
                                      std::to_string(active_deps.size()) + "] " + dep.name + " " +
                                      version,
                                  "(" + timed.substr(timed.find("in ")));
                } else if (system == "crow") {
                    prep.clear();
                    auto began = std::chrono::steady_clock::now();
                    fs::path built = build_project(source, release, verbose);
                    fs::create_directories(prefix / "lib");
                    fs::copy_file(built, prefix / "lib" / built.filename(),
                                  fs::copy_options::overwrite_existing);
                    deps_detail::install_headers(source, prefix);
                    std::string timed = done_line(began);
                    TaskView view(std::cout, "", false, color, platform::terminal_width());
                    view.collapse("[" + std::to_string(index) + "/" +
                                      std::to_string(active_deps.size()) + "] " + dep.name +
                                      " path",
                                  "(" + timed.substr(timed.find("in ")));
                } else {
                    prep.replace("Copying source...");
                    deps_detail::copy_source_tree(source, work);
                    prep.clear();
                    deps_detail::Steps steps("[build " + std::to_string(index) + "/" +
                                                 std::to_string(active_deps.size()) + "] " +
                                                 dep.name + " (" + system + ")",
                                             deps / (dep.name + ".log"), verbose);
                    try {
                        deps_detail::build_one(dep, system, work / inside, prefix, earlier, cc,
                                               toolchain_file, manifest.build, release, steps);
                    } catch (const Error &) {
                        if (system != "make" || !dep.build_system.empty() ||
                            !(steps.said("No rule to make target") && steps.said("install")))
                            throw;
                        remove_tree(prefix);
                        deps_detail::install_headers(source, prefix);
                        if (!fs::exists(prefix / "include"))
                            throw;
                        write_file(prefix / ".headers-only", "");
                    }
                    std::string version = !dep.tag.empty() ? " " + dep.tag
                                          : !dep.rev.empty()
                                              ? " " + dep.rev.substr(0, 10)
                                              : " " + lock[dep.name].resolved.substr(0, 10);
                    steps.done("[" + std::to_string(index) + "/" +
                               std::to_string(active_deps.size()) + "] " + dep.name + version);
                }
                write_file(stamp, chain);
                if (system != "none")
                    remove_tree(work);
            }
            collect(dep, prefix, system == "none" || fs::exists(prefix / ".headers-only"), result);
            earlier.push_back(prefix);
        }

        if (!manifest.deps.empty() || !old.empty())
            save_lock(root / "crow.lock", lock);
        return result;
    }

}
