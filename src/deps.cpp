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
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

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
            if (!dep.build_command.empty())
                return "custom";
            if (fs::exists(src / "CMakeLists.txt"))
                return "cmake";
            if (fs::exists(src / "meson.build"))
                return "meson";
            if (fs::exists(src / "Configure")) {
                std::string head = read_file(src / "Configure").substr(0, 128);
                if (head.find("perl") != std::string::npos)
                    return "perl-configure";
            }
            if ((fs::exists(src / "bootstrap.sh") || fs::exists(src / "bootstrap.bat")) &&
                (fs::exists(src / "Jamroot") || fs::exists(src / "Jamroot.jam") ||
                 fs::exists(src / "boost-build.jam")))
                return "b2";
            if (fs::exists(src / "xmake.lua"))
                return "xmake";
            if (fs::exists(src / "MODULE.bazel") || fs::exists(src / "WORKSPACE") ||
                fs::exists(src / "WORKSPACE.bazel"))
                return "bazel";
            if (fs::exists(src / "SConstruct"))
                return "scons";
            if (fs::exists(src / "premake5.lua") || fs::exists(src / "premake4.lua"))
                return "premake";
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

        void resolve_system_dep(const Dependency &dep, DepsResult &out)
        {
            auto add_unique_str = [](std::vector<std::string> &list, const std::string &item) {
                if (std::find(list.begin(), list.end(), item) == list.end())
                    list.push_back(item);
            };
            auto add_unique_path = [](std::vector<fs::path> &list, const fs::path &item) {
                if (std::find(list.begin(), list.end(), item) == list.end())
                    list.push_back(item);
            };

            std::string pkg = dep.pkg_config.empty() ? dep.name : dep.pkg_config;
            std::string cflags_out, libs_out;
            int c_code = run_piped({{"pkg-config", "--cflags", pkg}, {}, {}},
                                   [&](const std::string &chunk) { cflags_out += chunk; });
            int l_code = run_piped({{"pkg-config", "--libs", pkg}, {}, {}},
                                   [&](const std::string &chunk) { libs_out += chunk; });
            if (c_code == 0 && l_code == 0) {
                std::istringstream cs(cflags_out);
                for (std::string tok; cs >> tok;) {
                    if (tok.rfind("-I", 0) == 0 && tok.size() > 2)
                        add_unique_path(out.include_dirs, fs::path(tok.substr(2)));
                    else if (tok.rfind("-D", 0) == 0 && tok.size() > 2)
                        add_unique_str(out.defines, tok.substr(2));
                }
                std::istringstream ls(libs_out);
                for (std::string tok; ls >> tok;)
                    add_unique_str(out.link_args, tok);
            } else if (dep.libs.empty() && dep.include_dirs.empty()) {
                throw Error("system dependency '" + dep.name +
                            "' not found via pkg-config (install it or specify 'libs')");
            }

            for (const auto &inc : dep.include_dirs)
                add_unique_path(out.include_dirs, fs::path(inc));
            for (const auto &lib : dep.libs)
                add_unique_str(out.link_args, lib.rfind("-", 0) == 0 ? lib : "-l" + lib);
        }

        std::string cache_key_hash(const std::string &key)
        {
            std::uint64_t h1 = 14695981039346656037ULL;
            std::uint64_t h2 = 1099511628211ULL;
            for (unsigned char c : key) {
                h1 ^= c;
                h1 *= 1099511628211ULL;
                h2 ^= static_cast<std::uint64_t>(c) + 0x9e3779b97f4a7c15ULL;
                h2 *= 14695981039346656037ULL;
            }
            char buf[33];
            std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(h1),
                          static_cast<unsigned long long>(h2));
            return std::string(buf);
        }

        void copy_tree_filtered(const fs::path &src, const fs::path &dst,
                                const std::string &skip_name)
        {
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(src, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->path().filename() == skip_name)
                    continue;
                fs::path rel = it->path().lexically_relative(src);
                if (it->is_directory(ec)) {
                    fs::create_directories(dst / rel, ec);
                    continue;
                }
                if (it->is_regular_file(ec)) {
                    fs::create_directories((dst / rel).parent_path(), ec);
                    fs::copy_file(it->path(), dst / rel, fs::copy_options::overwrite_existing, ec);
                }
            }
        }

        void rewrite_pkgconfig_prefix(const fs::path &prefix)
        {
            std::string pstr = prefix.generic_string();
            for (const char *sub : {"lib/pkgconfig", "share/pkgconfig"}) {
                std::error_code ec;
                if (!fs::is_directory(prefix / sub, ec))
                    continue;
                for (const auto &entry : fs::directory_iterator(prefix / sub, ec)) {
                    if (entry.path().extension() != ".pc")
                        continue;
                    std::istringstream in(read_file(entry.path()));
                    std::string line, out;
                    bool changed = false;
                    while (std::getline(in, line)) {
                        if (line.rfind("prefix=", 0) == 0) {
                            out += "prefix=" + pstr + "\n";
                            changed = true;
                        } else {
                            out += line + "\n";
                        }
                    }
                    if (changed)
                        write_file(entry.path(), out);
                }
            }
        }

        fs::path global_build_cache_dir(const Dependency &dep, const std::string &stamp_text,
                                        const std::string &cc, const std::string &toolchain_file,
                                        const BuildConfig &build_cfg, bool release)
        {
            if (!dep.path.empty() || platform::environment_variable("CROW_NO_BUILD_CACHE") == "1")
                return {};
            std::string full = platform::os_name() + "\n" + (release ? "release" : "debug") + "\n" +
                               cc + "\n" + toolchain_file + "\n" + build_cfg.target_triple + "\n" +
                               build_cfg.cross_file + "\n" + build_cfg.native_file + "\n" +
                               dep.preset + "\n" + dep.install_component + "\n" + dep.generator +
                               "\n" + stamp_text;
            return platform::cache_dir() / "builds" / (dep.name + "-" + cache_key_hash(full));
        }

        bool restore_from_global_cache(const fs::path &cache_dir, const fs::path &prefix)
        {
            std::error_code ec;
            if (cache_dir.empty() || !fs::exists(cache_dir / ".crow-cached", ec))
                return false;
            remove_tree(prefix);
            fs::create_directories(prefix, ec);
            copy_tree_filtered(cache_dir, prefix, ".crow-cached");
            rewrite_pkgconfig_prefix(prefix);
            return true;
        }

        void save_to_global_cache(const fs::path &cache_dir, const fs::path &prefix)
        {
            std::error_code ec;
            if (cache_dir.empty() || fs::exists(cache_dir / ".crow-cached", ec))
                return;
            fs::create_directories(cache_dir.parent_path(), ec);
            std::ostringstream tid;
            tid << std::this_thread::get_id();
            fs::path tmp = cache_dir.parent_path() / (cache_dir.filename().string() + ".tmp-" +
                                                      platform::process_id() + "-" + tid.str());
            remove_tree(tmp);
            fs::create_directories(tmp, ec);
            copy_tree_filtered(prefix, tmp, "");
            write_file(tmp / ".crow-cached", "1\n");
            fs::rename(tmp, cache_dir, ec);
            if (ec)
                remove_tree(tmp);
        }

    }

    DepsResult build_deps(const fs::path &root, const Manifest &manifest, bool release,
                          bool verbose, unsigned int jobs)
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
            if (!dep.enabled)
                continue;
            if (dep.system)
                resolve_system_dep(dep, result);
            else
                active_deps.push_back(&dep);
        }

        if (active_deps.size() >= 2 && !verbose) {
            size_t n = active_deps.size();
            std::map<std::string, size_t> name_to_idx;
            for (size_t i = 0; i < n; ++i)
                name_to_idx[active_deps[i]->name] = i;

            std::vector<std::vector<size_t>> parent_indices(n);
            for (size_t i = 0; i < n; ++i) {
                for (const auto &p : active_deps[i]->depends_on) {
                    if (auto it = name_to_idx.find(p); it != name_to_idx.end())
                        parent_indices[i].push_back(it->second);
                }
            }

            enum class State {
                FetchPending,
                Fetching,
                FetchDone,
                Building,
                Done,
                NeedsRetry,
                Failed
            };
            struct DepWork {
                    State state = State::FetchPending;
                    fs::path source;
                    std::string resolved_id;
                    std::string system;
                    fs::path prefix;
                    fs::path work;
                    std::string error;
                    std::string error_output;
                    size_t ui_id = static_cast<size_t>(-1);
                    bool lock_updated = false;
                    Locked locked;
            };

            std::vector<DepWork> items(n);
            for (size_t i = 0; i < n; ++i) {
                const Dependency &dep = *active_deps[i];
                items[i].prefix = deps / dep.name;
                items[i].work = deps / (dep.name + ".src");
                if (!dep.path.empty()) {
                    fs::path p(dep.path);
                    fs::path source = p.is_absolute() ? p : (fs::absolute(root) / p);
                    source = source.lexically_normal();
                    if (!fs::is_directory(source))
                        throw Error("dependency '" + dep.name +
                                    "': path not found: " + source.string());
                    items[i].source = source;
                    items[i].resolved_id = deps_detail::path_fingerprint(source);
                    items[i].state = State::FetchDone;
                } else if (is_cached(dep, lock)) {
                    Lock local_lock = lock;
                    items[i].source = fetch(dep, local_lock);
                    items[i].locked = local_lock[dep.name];
                    items[i].resolved_id = items[i].locked.resolved;
                    items[i].state = State::FetchDone;
                } else {
                    items[i].state = State::FetchPending;
                }
            }

            bool tty = platform::is_terminal();
            bool color = tty && platform::environment_variable("NO_COLOR").empty();
            MultiTaskView ui(std::cout, tty, color, platform::terminal_width());
            ui.set_total(n);
            std::mutex mu;
            std::condition_variable cv;
            size_t completed = 0;
            auto ensure_ui = [&](size_t i) -> size_t {
                if (items[i].ui_id == static_cast<size_t>(-1)) {
                    items[i].ui_id = ui.add(
                        active_deps[i]->name + " (" + dep_source_kind(*active_deps[i]) + ")", i);
                }
                return items[i].ui_id;
            };

            auto first_nonempty = [](const std::string &s) -> std::string {
                size_t pos = 0;
                while (pos < s.size()) {
                    size_t end = s.find('\n', pos);
                    std::string line =
                        end == std::string::npos ? s.substr(pos) : s.substr(pos, end - pos);
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                        line.pop_back();
                    size_t start = line.find_first_not_of(' ');
                    if (start != std::string::npos)
                        return line.substr(start);
                    if (end == std::string::npos)
                        break;
                    pos = end + 1;
                }
                return {};
            };
            auto fail_reason = [&](size_t i) -> std::string {
                std::string line = first_nonempty(items[i].error_output);
                if (!line.empty())
                    return line;
                line = first_nonempty(items[i].error);
                if (!line.empty())
                    return line;
                return "failed";
            };

            auto dep_version = [&](size_t i) {
                const Dependency &dep = *active_deps[i];
                if (!dep.path.empty())
                    return std::string(" path");
                if (!dep.tag.empty())
                    return " " + dep.tag;
                if (!dep.rev.empty())
                    return " " + dep.rev.substr(0, 10);
                return " " + items[i].resolved_id.substr(0, 10);
            };

            auto make_stamp_text = [&](size_t i, const std::vector<size_t> &earlier_idx) {
                const Dependency &dep = *active_deps[i];
                std::string text = cc + " toolchain 5";
                for (size_t p : earlier_idx)
                    text += "\n" + active_deps[p]->name + " " + items[p].resolved_id;
                text += "\n" + dep.name + " " + items[i].resolved_id + " " + items[i].system;
                for (const auto *list :
                     {&dep.configure_args, &dep.build_args, &dep.build_command}) {
                    text += " |";
                    for (const auto &arg : *list)
                        text += " " + arg;
                }
                return text;
            };

            auto build_item = [&](size_t i, const std::vector<size_t> &earlier_idx,
                                  unsigned int jobs_count) {
                const Dependency &dep = *active_deps[i];
                fs::path source = items[i].source;
                fs::path inside = build_root(source, dep.name);
                items[i].system = (!dep.path.empty() && dep.build_system.empty() &&
                                   fs::exists(source / "crow.toml"))
                                      ? std::string("crow")
                                      : detect(source / inside, dep);
                std::string stamp_text = make_stamp_text(i, earlier_idx);
                fs::path prefix = items[i].prefix;
                fs::path work = items[i].work;
                fs::path stamp = deps / (dep.name + ".stamp");

                if (fs::exists(stamp) && read_file(stamp) == stamp_text) {
                    std::lock_guard<std::mutex> lk(mu);
                    ++result.up_to_date;
                    ++completed;
                    items[i].state = State::Done;
                    if (items[i].ui_id != static_cast<size_t>(-1)) {
                        ui.finish_task(items[i].ui_id, true,
                                       "[" + std::to_string(completed) + "/" + std::to_string(n) +
                                           "] " + dep.name + dep_version(i) + " (" +
                                           dep_source_kind(dep) + ") (" + items[i].system + ")",
                                       "(cached)");
                    } else {
                        ui.mark_completed();
                    }
                    return;
                }

                fs::path cache_dir = global_build_cache_dir(dep, stamp_text, cc, toolchain_file,
                                                            manifest.build, release);
                if (restore_from_global_cache(cache_dir, prefix)) {
                    write_file(stamp, stamp_text);
                    std::lock_guard<std::mutex> lk(mu);
                    ++result.up_to_date;
                    ++result.global_cached;
                    ++completed;
                    items[i].state = State::Done;
                    if (items[i].ui_id != static_cast<size_t>(-1)) {
                        ui.finish_task(items[i].ui_id, true,
                                       "[" + std::to_string(completed) + "/" + std::to_string(n) +
                                           "] " + dep.name + dep_version(i) + " (" +
                                           dep_source_kind(dep) + ") (" + items[i].system + ")",
                                       "(global cache)");
                    } else {
                        ui.mark_completed();
                    }
                    return;
                }

                size_t id;
                {
                    std::lock_guard<std::mutex> lk(mu);
                    id = ensure_ui(i);
                }
                ui.set_title(id, dep.name + " (" + dep_source_kind(dep) + ") (" + items[i].system +
                                     ")");

                fs::remove(stamp);
                remove_tree(prefix);
                remove_tree(work);
                fs::create_directories(deps);

                std::vector<fs::path> earlier_prefixes;
                earlier_prefixes.reserve(earlier_idx.size());
                for (size_t p : earlier_idx)
                    earlier_prefixes.push_back(items[p].prefix);

                std::string detail;
                int dep_warns = 0;
                if (items[i].system == "none") {
                    auto began = std::chrono::steady_clock::now();
                    deps_detail::install_headers(source, prefix);
                    std::string timed = done_line(began);
                    detail = "(" + timed.substr(timed.find("in "));
                } else if (items[i].system == "crow") {
                    auto began = std::chrono::steady_clock::now();
                    fs::path built = build_project(source, release, false);
                    fs::create_directories(prefix / "lib");
                    fs::copy_file(built, prefix / "lib" / built.filename(),
                                  fs::copy_options::overwrite_existing);
                    deps_detail::install_headers(source, prefix);
                    std::string timed = done_line(began);
                    detail = "(" + timed.substr(timed.find("in "));
                } else {
                    ui.update(id, "Copying source...");
                    deps_detail::copy_source_tree(source, work);
                    deps_detail::Steps steps(deps / (dep.name + ".log"),
                                             [&](const std::string &line) { ui.update(id, line); });
                    try {
                        deps_detail::build_one(dep, items[i].system, work / inside, prefix,
                                               earlier_prefixes, cc, toolchain_file, manifest.build,
                                               release, steps, jobs_count);
                    } catch (const Error &e) {
                        if (items[i].system == "make" && dep.build_system.empty() &&
                            steps.said("No rule to make target") && steps.said("install")) {
                            remove_tree(prefix);
                            deps_detail::install_headers(source, prefix);
                            if (!fs::exists(prefix / "include")) {
                                items[i].error_output = steps.error_output();
                                throw;
                            }
                            write_file(prefix / ".headers-only", "");
                        } else {
                            items[i].error_output = steps.error_output();
                            throw;
                        }
                    }
                    detail = steps.done_detail();
                    dep_warns = steps.warnings();
                }

                write_file(stamp, stamp_text);
                save_to_global_cache(cache_dir, prefix);
                if (items[i].system != "none")
                    remove_tree(work);

                std::lock_guard<std::mutex> lk(mu);
                ++result.rebuilt;
                result.dep_warnings += dep_warns;
                ++completed;
                items[i].state = State::Done;
                ui.finish_task(id, true,
                               "[" + std::to_string(completed) + "/" + std::to_string(n) + "] " +
                                   dep.name + dep_version(i) + " (" + dep_source_kind(dep) + ") (" +
                                   items[i].system + ")",
                               detail);
            };

            unsigned int cores = jobs > 0 ? jobs : std::thread::hardware_concurrency();
            if (cores == 0)
                cores = 4;
            size_t max_builds =
                jobs == 1 ? 1
                          : std::min<size_t>(n, std::max<size_t>(2, std::min<size_t>(4, cores)));
            size_t worker_count =
                jobs == 1 ? 1 : std::min<size_t>(n, std::max<size_t>(max_builds, 8));
            unsigned int per_build_jobs =
                std::max(1u, cores / static_cast<unsigned int>(max_builds));
            size_t active_builds = 0;

            std::vector<std::thread> workers;
            workers.reserve(worker_count);
            for (size_t w = 0; w < worker_count; ++w) {
                workers.emplace_back([&]() {
                    for (;;) {
                        size_t pick = n;
                        bool do_fetch = false;
                        {
                            std::unique_lock<std::mutex> lk(mu);
                            for (;;) {
                                bool active = false;
                                pick = n;
                                for (size_t i = 0; i < n; ++i) {
                                    if (items[i].state == State::Fetching ||
                                        items[i].state == State::Building)
                                        active = true;
                                    if (items[i].state == State::FetchPending && pick == n) {
                                        pick = i;
                                        do_fetch = true;
                                    }
                                }
                                if (pick == n && active_builds < max_builds) {
                                    for (size_t i = 0; i < n; ++i) {
                                        if (items[i].state != State::FetchDone)
                                            continue;
                                        bool ready = true;
                                        for (size_t p : parent_indices[i]) {
                                            if (items[p].state != State::Done) {
                                                ready = false;
                                                break;
                                            }
                                        }
                                        if (ready) {
                                            pick = i;
                                            do_fetch = false;
                                            break;
                                        }
                                    }
                                }
                                if (pick != n) {
                                    items[pick].state =
                                        do_fetch ? State::Fetching : State::Building;
                                    if (do_fetch) {
                                        size_t id = ensure_ui(pick);
                                        ui.update(id, "Fetching...");
                                    } else {
                                        ++active_builds;
                                    }
                                    break;
                                }
                                if (!active)
                                    return;
                                cv.wait(lk);
                            }
                        }

                        if (do_fetch) {
                            Lock local_lock;
                            {
                                std::lock_guard<std::mutex> lk(mu);
                                local_lock = lock;
                            }
                            try {
                                fs::path src = fetch(*active_deps[pick], local_lock,
                                                     [&](const std::string &status) {
                                                         ui.update(items[pick].ui_id, status);
                                                     });
                                std::lock_guard<std::mutex> lk(mu);
                                items[pick].source = src;
                                items[pick].locked = local_lock[active_deps[pick]->name];
                                items[pick].resolved_id = items[pick].locked.resolved;
                                items[pick].lock_updated = true;
                                items[pick].state = State::FetchDone;
                            } catch (const std::exception &e) {
                                std::lock_guard<std::mutex> lk(mu);
                                items[pick].error = e.what();
                                items[pick].state = State::Failed;
                                ui.finish_task(items[pick].ui_id, false, active_deps[pick]->name,
                                               fail_reason(pick));
                            }
                            cv.notify_all();
                        } else {
                            try {
                                build_item(pick, parent_indices[pick], per_build_jobs);
                                std::lock_guard<std::mutex> lk(mu);
                                --active_builds;
                            } catch (const Error &e) {
                                std::lock_guard<std::mutex> lk(mu);
                                --active_builds;
                                items[pick].error = e.what();
                                if (pick > 0 && parent_indices[pick].size() < pick &&
                                    items[pick].system != "none" && items[pick].system != "crow") {
                                    items[pick].state = State::NeedsRetry;
                                    ui.update(items[pick].ui_id,
                                              "Waiting for earlier dependencies to retry...");
                                } else {
                                    items[pick].state = State::Failed;
                                    ui.finish_task(items[pick].ui_id, false,
                                                   active_deps[pick]->name, fail_reason(pick));
                                }
                            }
                            cv.notify_all();
                        }
                    }
                });
            }
            for (auto &w : workers)
                w.join();

            bool any_lock = false;
            for (size_t i = 0; i < n; ++i) {
                if (items[i].lock_updated) {
                    lock[active_deps[i]->name] = items[i].locked;
                    any_lock = true;
                }
            }
            if (any_lock)
                save_lock(root / "crow.lock", lock);

            for (size_t i = 0; i < n; ++i) {
                if (items[i].state != State::NeedsRetry && items[i].state != State::FetchDone)
                    continue;
                std::vector<size_t> earlier_idx;
                bool dep_failed = false;
                if (items[i].state == State::NeedsRetry) {
                    for (size_t p = 0; p < i; ++p) {
                        if (items[p].state == State::Failed) {
                            dep_failed = true;
                            break;
                        }
                        if (items[p].state == State::Done)
                            earlier_idx.push_back(p);
                    }
                } else {
                    for (size_t p : parent_indices[i]) {
                        if (items[p].state != State::Done) {
                            dep_failed = true;
                            break;
                        }
                        earlier_idx.push_back(p);
                    }
                }
                if (dep_failed) {
                    items[i].state = State::Failed;
                    if (items[i].ui_id != static_cast<size_t>(-1))
                        ui.finish_task(items[i].ui_id, false, active_deps[i]->name,
                                       !items[i].error.empty() || !items[i].error_output.empty()
                                           ? fail_reason(i)
                                           : std::string("skipped (earlier dependency failed)"));
                    continue;
                }
                try {
                    build_item(i, earlier_idx, cores);
                } catch (const Error &e) {
                    items[i].error = e.what();
                    items[i].state = State::Failed;
                    if (items[i].ui_id != static_cast<size_t>(-1))
                        ui.finish_task(items[i].ui_id, false, active_deps[i]->name, fail_reason(i));
                }
            }

            ui.close();
            for (size_t i = 0; i < n; ++i) {
                if (items[i].state == State::Failed) {
                    fs::path log_p = deps / (active_deps[i]->name + ".log");
                    std::string log_text =
                        fs::exists(log_p) ? read_file(log_p) : items[i].error_output;
                    auto err_lines = extract_error_lines(log_text, 16);
                    if (!err_lines.empty())
                        render_lines(std::cout, err_lines, color, platform::terminal_width());
                    throw Error(items[i].error);
                }
            }

            std::vector<bool> collected(n, false);
            std::function<void(size_t)> collect_topo = [&](size_t i) {
                if (collected[i])
                    return;
                collected[i] = true;
                for (size_t p : parent_indices[i])
                    collect_topo(p);
                collect(*active_deps[i], items[i].prefix,
                        items[i].system == "none" || fs::exists(items[i].prefix / ".headers-only"),
                        result);
            };
            for (size_t i = 0; i < n; ++i)
                collect_topo(i);
            if (!manifest.deps.empty() || !old.empty())
                save_lock(root / "crow.lock", lock);
            return result;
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
                    source =
                        fetch(dep, lock, [&](const std::string &status) { prep.replace(status); });
                } catch (...) {
                    prep.clear();
                    throw;
                }
                save_lock(root / "crow.lock", lock);
                resolved_id = lock[dep.name].resolved;
            }
            fs::path inside = build_root(source, dep.name);
            std::string system = (dep.build_system.empty() && fs::exists(source / "crow.toml"))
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
            fs::path cache_dir =
                global_build_cache_dir(dep, chain, cc, toolchain_file, manifest.build, release);
            if (fs::exists(stamp) && read_file(stamp) == chain) {
                prep.clear();
                ++result.up_to_date;
            } else if (restore_from_global_cache(cache_dir, prefix)) {
                prep.clear();
                write_file(stamp, chain);
                ++result.up_to_date;
                ++result.global_cached;
            } else {
                ++result.rebuilt;
                int dep_warns = 0;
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
                                      version + " (" + dep_source_kind(dep) + ") (" + system + ")",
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
                                      " path (" + dep_source_kind(dep) + ") (" + system + ")",
                                  "(" + timed.substr(timed.find("in ")));
                } else {
                    prep.replace("Copying source...");
                    deps_detail::copy_source_tree(source, work);
                    prep.clear();
                    deps_detail::Steps steps(
                        "[" + std::to_string(index) + "/" + std::to_string(active_deps.size()) +
                            "] " + dep.name + " (" + dep_source_kind(dep) + ") (" + system + ")",
                        deps / (dep.name + ".log"), verbose);
                    try {
                        deps_detail::build_one(dep, system, work / inside, prefix, earlier, cc,
                                               toolchain_file, manifest.build, release, steps,
                                               jobs);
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
                               std::to_string(active_deps.size()) + "] " + dep.name + version +
                               " (" + dep_source_kind(dep) + ") (" + system + ")");
                    dep_warns = steps.warnings();
                }
                result.dep_warnings += dep_warns;
                write_file(stamp, chain);
                save_to_global_cache(cache_dir, prefix);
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
