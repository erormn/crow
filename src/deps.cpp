#include "deps.hpp"
#include "cmake.hpp"
#include "fetch.hpp"
#include "pkgconfig.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>

namespace crow {

    namespace {

        bool is_header(const fs::path &file)
        {
            std::string kind = file.extension().string();
            return kind == ".h" || kind == ".hpp" || kind == ".inl";
        }

        void install_headers(const fs::path &source, const fs::path &prefix)
        {
            fs::path from = fs::is_directory(source / "include") ? source / "include" : source;
            for (const auto &entry : fs::recursive_directory_iterator(from)) {
                if (!entry.is_regular_file() || !is_header(entry.path()))
                    continue;
                fs::path to = prefix / "include" / entry.path().lexically_relative(from);
                fs::create_directories(to.parent_path());
                fs::copy_file(entry.path(), to);
            }
        }

        fs::path build_root(const fs::path &source, const std::string &name)
        {
            if (fs::exists(source / "CMakeLists.txt"))
                return "";
            for (const fs::path &dir : {fs::path("build") / "cmake", fs::path(name)})
                if (fs::exists(source / dir / "CMakeLists.txt"))
                    return dir;
            return "";
        }

        std::string detect(const fs::path &src, const Dependency &dep)
        {
            if (!dep.build_system.empty())
                return dep.build_system;
            if (fs::exists(src / "CMakeLists.txt"))
                return "cmake";
            if (fs::exists(src / "configure") || fs::exists(src / "configure.ac"))
                return "autotools";
            if (fs::exists(src / "Makefile"))
                return "make";
            for (const auto &entry : fs::recursive_directory_iterator(src))
                if (is_header(entry.path()))
                    return "none";
            throw Error("dependency '" + dep.name +
                        "': no CMakeLists.txt, configure, Makefile or headers found");
        }

        class Steps {
            public:
                Steps(const std::string &title, const fs::path &log, bool verbose)
                    : log_path_(log), log_(log, std::ios::binary), verbose_(verbose),
                      tty_(platform::is_terminal()),
                      view_(std::cout, title, tty_ && !verbose,
                            tty_ && platform::environment_variable("NO_COLOR").empty(),
                            platform::terminal_width())
                {
                }

                int attempt(const Command &command, std::string &output)
                {
                    if (verbose_)
                        std::cout << platform::command_line(command) << std::endl;
                    std::string pending;
                    int code = run_piped(command, [&](const std::string &chunk) {
                        output += chunk;
                        log_ << chunk;
                        if (verbose_)
                            std::cout << chunk;
                        pending += chunk;
                        for (size_t at; (at = pending.find('\n')) != std::string::npos;) {
                            take(pending.substr(0, at));
                            pending.erase(0, at + 1);
                        }
                    });
                    log_.flush();
                    return code;
                }

                void run(const Command &command, const std::string &what)
                {
                    std::string output;
                    if (attempt(command, output) != 0)
                        fail(command, what);
                }

                [[noreturn]] void fail(const Command &command, const std::string &what)
                {
                    view_.finish(false);
                    std::cout << error_;
                    throw Error(what + " failed\n  Command: " + platform::command_line(command) +
                                "\n  Log: " + log_path_.string());
                }

                bool said(const std::string &text) const
                {
                    return error_.find(text) != std::string::npos ||
                           seen_.find(text) != std::string::npos;
                }

                void phase(Phase next)
                {
                    report_.phase(next);
                }

                void configured()
                {
                    report_.configured();
                }

                void done(const std::string &label)
                {
                    std::string timed = done_line(start_);
                    std::string detail = "(" + timed.substr(timed.find("in "));
                    if (report_.warnings()) {
                        detail.pop_back();
                        detail += ", " + counted(report_.warnings(), "warning") + ")";
                    }
                    view_.collapse(label, detail);
                }

            private:
                void take(const std::string &line)
                {
                    if ((error_lines_ > 0 || line.find("error:") != std::string::npos ||
                         line.find("Error") != std::string::npos) &&
                        error_lines_ < 8) {
                        error_ += line + "\n";
                        ++error_lines_;
                    }
                    if (line.find("No rule to make target") != std::string::npos)
                        seen_ += line;
                    report_.take(line);
                }

                fs::path log_path_;
                std::ofstream log_;
                bool verbose_;
                bool tty_;
                TaskView view_;
                std::string error_;
                std::string seen_;
                int error_lines_ = 0;
                DepReport report_{view_};
                std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
        };

        void build_one(const Dependency &dep, const std::string &system, const fs::path &work,
                       const fs::path &prefix, const std::vector<fs::path> &earlier,
                       const std::string &cc, bool release, Steps &steps)
        {
            std::string what = "building " + dep.name;
            std::string to = prefix.generic_string();
            std::string paths, cpp, ld;
            for (const auto &p : earlier) {
                paths += (paths.empty() ? "" : ";") + p.generic_string();
                cpp += "-I\"" + p.generic_string() + "/include\" ";
                ld += "-L\"" + p.generic_string() + "/lib\" ";
            }
            auto add = [](Command &c, const std::vector<std::string> &more) {
                c.argv.insert(c.argv.end(), more.begin(), more.end());
            };

            if (system == "cmake") {
                std::string build = (work / "crow-build").generic_string();
                std::string env_cc = platform::environment_variable("CC");
                Command configure{
                    {"cmake", "-S", work.generic_string(), "-B", build, "-G", "Ninja",
                     "-DCMAKE_INSTALL_PREFIX=" + to, "-DCMAKE_PREFIX_PATH=" + paths,
                     "-DCMAKE_INSTALL_LIBDIR=lib", "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_TESTING=OFF",
                     "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
                     std::string("-DCMAKE_BUILD_TYPE=") + (release ? "Release" : "Debug")},
                    {},
                    {}};
                add(configure, platform::cmake_toolchain(env_cc));
                add(configure, recipe_args(dep.name));
                std::set<std::string> keep;
                for (const auto &arg : dep.configure_args)
                    if (arg.rfind("-D", 0) == 0)
                        keep.insert(arg.substr(2, arg.find_first_of(":=") - 2));
                std::vector<std::string> switched;
                steps.phase(Phase::configure);
                for (int round = 0;; ++round) {
                    Command attempt = configure;
                    for (const auto &name : switched)
                        attempt.argv.push_back("-D" + name + "=OFF");
                    add(attempt, dep.configure_args);
                    std::string output;
                    int code = steps.attempt(attempt, output);
                    CMakeCache cache = read_cmake_cache(work / "crow-build" / "CMakeCache.txt");
                    std::vector<std::string> more =
                        code != 0 ? missing_package_switches(output, cache, keep)
                                  : optional_switches(cache, keep);
                    for (const auto &name : switched)
                        more.erase(std::remove(more.begin(), more.end(), name), more.end());
                    if (more.empty() || round >= 8) {
                        if (code != 0)
                            steps.fail(attempt, what + " (configure)");
                        break;
                    }
                    switched.insert(switched.end(), more.begin(), more.end());
                }
                steps.configured();
                steps.phase(Phase::build);
                Command compile{{"cmake", "--build", build}, {}, {}};
                if (!dep.build_args.empty()) {
                    compile.argv.push_back("--");
                    add(compile, dep.build_args);
                }
                steps.run(compile, what);
                steps.phase(Phase::install);
                steps.run({{"cmake", "--install", build}, {}, {}}, what + " (install)");
                return;
            }

            if ((to + paths).find('$') != std::string::npos)
                throw Error(what + " failed: Make and Autotools cannot build under a path "
                                   "containing '$'; move the project");

            std::map<std::string, std::string> env = platform::unix_environment();
            env["CPPFLAGS"] = cpp;
            env["LDFLAGS"] = ld;
            std::vector<std::string> tools = {"CC=" + cc, "AR=" + platform::archiver(),
                                              "RANLIB=" + platform::ranlib()};

            if (system == "autotools") {
                if (!fs::exists(work / "configure"))
                    steps.run({{platform::unix_tool("sh"), "-c", "autoreconf -i"}, work, env},
                              what + " (autoreconf)");
                Command configure{{platform::unix_tool("sh"), "./configure", "--prefix=" + to,
                                   "--enable-static", "--disable-shared"},
                                  work,
                                  env};
                add(configure, tools);
                add(configure, dep.configure_args);
                steps.phase(Phase::configure);
                steps.run(configure, what + " (configure)");
                steps.configured();
                steps.phase(Phase::build);
            }

            Command make{{platform::unix_tool("make")}, work, env};
            if (system == "make") {
                add(make, tools);
                add(make, dep.configure_args);
            }
            Command install = make;
            add(make, dep.build_args);
            steps.run(make, what);
            steps.phase(Phase::install);
            add(install, {"install", "PREFIX=" + to});
            add(install, dep.build_args);
            steps.run(install, what + " (install; set build-args if this Makefile differs)");
        }

        void collect(const Dependency &dep, const fs::path &prefix, bool headers_only,
                     DepsResult &out)
        {
            std::vector<fs::path> includes;
            if (dep.include_dirs.empty())
                includes.push_back(prefix / "include");
            for (const auto &dir : dep.include_dirs)
                includes.push_back(prefix / dir);

            std::vector<fs::path> found;
            std::vector<std::string> system;
            if (dep.libs.empty() && !headers_only) {
                for (const char *dir : {"lib", "lib64"})
                    if (fs::is_directory(prefix / dir))
                        for (const auto &entry : fs::directory_iterator(prefix / dir))
                            if ((entry.path().extension() == ".lib" ||
                                 entry.path().extension() == ".a") &&
                                !platform::is_import_library(entry.path()))
                                found.push_back(entry.path());
                std::sort(found.begin(), found.end());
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
                includes.insert(includes.end(), pc.include_dirs.begin(), pc.include_dirs.end());
            if (dep.libs.empty())
                for (const auto &name : pc.libs)
                    if (platform::is_system_library(name))
                        system.push_back("-l" + name);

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
        std::string cc = env_cc.empty() ? platform::default_compiler() : env_cc;
        fs::path deps = fs::absolute(root) / "target" / (release ? "release" : "debug") / "deps";
        std::vector<fs::path> earlier;
        std::string chain = cc + " toolchain 2";
        int index = 0;

        for (const auto &dep : manifest.deps) {
            ++index;
            fs::path source = fetch(dep, lock);
            save_lock(root / "crow.lock", lock);
            fs::path inside = build_root(source, dep.name);
            std::string system = detect(source / inside, dep);

            chain += "\n" + dep.name + " " + lock[dep.name].resolved + " " + system;
            for (const auto *list : {&dep.configure_args, &dep.build_args}) {
                chain += " |";
                for (const auto &arg : *list)
                    chain += " " + arg;
            }

            fs::path prefix = deps / dep.name;
            fs::path stamp = deps / (dep.name + ".stamp");
            if (fs::exists(stamp) && read_file(stamp) == chain) {
                ++result.up_to_date;
            } else {
                fs::path work = deps / (dep.name + ".src");
                fs::remove(stamp);
                remove_tree(prefix);
                remove_tree(work);
                fs::create_directories(deps);
                if (system == "none") {
                    auto began = std::chrono::steady_clock::now();
                    install_headers(source, prefix);
                    std::string timed = done_line(began);
                    std::string version =
                        !dep.tag.empty()
                            ? dep.tag
                            : (dep.rev.empty() ? lock[dep.name].resolved : dep.rev).substr(0, 10);
                    std::cout << paint("[" + std::to_string(index) + "/" +
                                           std::to_string(manifest.deps.size()) + "] " + dep.name +
                                           " " + version + "  done   (" +
                                           timed.substr(timed.find("in ")),
                                       platform::is_terminal() &&
                                           platform::environment_variable("NO_COLOR").empty())
                              << std::endl;
                } else {
                    fs::copy(source, work, fs::copy_options::recursive);
                    Steps steps("[build " + std::to_string(index) + "/" +
                                    std::to_string(manifest.deps.size()) + "] " + dep.name + " (" +
                                    system + ")",
                                deps / (dep.name + ".log"), verbose);
                    try {
                        build_one(dep, system, work / inside, prefix, earlier, cc, release, steps);
                    } catch (const Error &) {
                        if (system != "make" || !dep.build_system.empty() ||
                            !steps.said("No rule to make target 'install'"))
                            throw;
                        remove_tree(prefix);
                        install_headers(source, prefix);
                        if (!fs::exists(prefix / "include"))
                            throw;
                        write_file(prefix / ".headers-only", "");
                    }
                    std::string version = !dep.tag.empty() ? " " + dep.tag
                                          : !dep.rev.empty()
                                              ? " " + dep.rev.substr(0, 10)
                                              : " " + lock[dep.name].resolved.substr(0, 10);
                    steps.done("[" + std::to_string(index) + "/" +
                               std::to_string(manifest.deps.size()) + "] " + dep.name + version);
                }
                write_file(stamp, chain);
            }
            collect(dep, prefix, system == "none" || fs::exists(prefix / ".headers-only"), result);
            earlier.push_back(prefix);
        }

        if (!manifest.deps.empty() || !old.empty())
            save_lock(root / "crow.lock", lock);
        return result;
    }

}
