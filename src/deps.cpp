#include "deps.hpp"
#include "build.hpp"
#include "cmake.hpp"
#include "fetch.hpp"
#include "meson.hpp"
#include "pkgconfig.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>

namespace crow {

    namespace {

        bool is_header(const fs::path &file)
        {
            std::string kind = file.extension().string();
            return kind == ".h" || kind == ".hpp" || kind == ".inl";
        }

        bool is_ignored_dir(const std::string &name)
        {
            std::string low;
            for (unsigned char c : name)
                low += static_cast<char>(std::tolower(c));
            return low == ".git" || low == "crow-build" || low.rfind("test", 0) == 0 ||
                   low.rfind("example", 0) == 0 || low.rfind("bench", 0) == 0 ||
                   low.rfind("demo", 0) == 0 || low.rfind("doc", 0) == 0 ||
                   low.rfind("fuzz", 0) == 0 || low == "tools";
        }

        bool has_headers(const fs::path &dir)
        {
            if (!fs::is_directory(dir))
                return false;
            for (const auto &entry : fs::recursive_directory_iterator(dir))
                if (entry.is_regular_file() && is_header(entry.path()))
                    return true;
            return false;
        }

        void install_headers(const fs::path &source, const fs::path &prefix)
        {
            fs::path from = source;
            if (has_headers(source / "include"))
                from = source / "include";
            else if (has_headers(source / "src"))
                from = source / "src";

            for (fs::recursive_directory_iterator it(from), end; it != end; ++it) {
                if (it->is_directory()) {
                    if (from == source && is_ignored_dir(it->path().filename().string()))
                        it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file() || !is_header(it->path()))
                    continue;
                fs::path to = prefix / "include" / it->path().lexically_relative(from);
                fs::create_directories(to.parent_path());
                fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing);
            }
        }

        void copy_source_tree(const fs::path &source, const fs::path &dest)
        {
            fs::create_directories(dest);
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(source, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->path().filename() == ".git") {
                    it.disable_recursion_pending();
                    continue;
                }
                fs::path rel = it->path().lexically_relative(source);
                fs::path target = dest / rel;
                if (it->is_symlink(ec)) {
                    fs::copy_symlink(it->path(), target, ec);
                    ec.clear();
                    continue;
                }
                if (it->is_directory(ec)) {
                    fs::create_directories(target, ec);
                    ec.clear();
                    continue;
                }
                if (it->is_regular_file(ec)) {
                    fs::create_directories(target.parent_path(), ec);
                    fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
                    ec.clear();
                }
            }
        }

        bool is_static_lib_file(const fs::path &p)
        {
            std::string ext = p.extension().string();
            return (ext == ".lib" || ext == ".a") && !platform::is_import_library(p);
        }

        bool has_static_libs(const fs::path &prefix)
        {
            for (const char *dir : {"lib", "lib64"}) {
                if (!fs::is_directory(prefix / dir))
                    continue;
                for (const auto &entry : fs::recursive_directory_iterator(prefix / dir))
                    if (entry.is_regular_file() && is_static_lib_file(entry.path()))
                        return true;
            }
            return false;
        }

        bool defines_main(const fs::path &file)
        {
            std::string raw = read_file(file);
            std::string stripped;
            stripped.reserve(raw.size());
            bool in_block = false, in_line = false, in_str = false, in_chr = false;
            for (size_t i = 0; i < raw.size(); ++i) {
                char c = raw[i];
                char next = i + 1 < raw.size() ? raw[i + 1] : '\0';
                if (in_block) {
                    if (c == '*' && next == '/') {
                        in_block = false;
                        ++i;
                    } else if (c == '\n') {
                        stripped += '\n';
                    }
                } else if (in_line) {
                    if (c == '\n') {
                        in_line = false;
                        stripped += '\n';
                    }
                } else if (in_str) {
                    if (c == '\\' && i + 1 < raw.size())
                        ++i;
                    else if (c == '"')
                        in_str = false;
                } else if (in_chr) {
                    if (c == '\\' && i + 1 < raw.size())
                        ++i;
                    else if (c == '\'')
                        in_chr = false;
                } else if (c == '/' && next == '*') {
                    in_block = true;
                    ++i;
                } else if (c == '/' && next == '/') {
                    in_line = true;
                    ++i;
                } else if (c == '"') {
                    in_str = true;
                } else if (c == '\'') {
                    in_chr = true;
                } else {
                    stripped += c;
                }
            }
            std::istringstream lines(stripped);
            for (std::string line; std::getline(lines, line);) {
                size_t at = line.find("main(");
                if (at == std::string::npos)
                    continue;
                if (at > 0 &&
                    (std::isalnum(static_cast<unsigned char>(line[at - 1])) || line[at - 1] == '_'))
                    continue;
                size_t end = line.find_last_not_of(" \t\r");
                if (end != std::string::npos && line[end] == ';')
                    continue;
                return true;
            }
            return false;
        }

        std::vector<fs::path> collect_c_sources(const fs::path &root)
        {
            fs::path base = root;
            auto scan = [](const fs::path &dir) {
                std::vector<fs::path> found;
                if (!fs::is_directory(dir))
                    return found;
                for (fs::recursive_directory_iterator it(dir), end; it != end; ++it) {
                    if (it->is_directory()) {
                        if (is_ignored_dir(it->path().filename().string()))
                            it.disable_recursion_pending();
                        continue;
                    }
                    if (!it->is_regular_file() || it->path().extension() != ".c")
                        continue;
                    if (defines_main(it->path()))
                        continue;
                    found.push_back(it->path());
                }
                std::sort(found.begin(), found.end());
                return found;
            };
            std::vector<fs::path> out = scan(base / "src");
            if (!out.empty())
                return out;
            out = scan(base / "lib");
            if (!out.empty())
                return out;
            return scan(base);
        }

        std::string path_fingerprint(const fs::path &dir)
        {
            std::uintmax_t count = 0;
            long long latest = 0;
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(dir, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->is_directory()) {
                    std::string name = it->path().filename().string();
                    if (name == ".git" || name == "target" || name == "build")
                        it.disable_recursion_pending();
                    continue;
                }
                if (it->is_regular_file(ec)) {
                    ++count;
                    auto ft = it->last_write_time(ec).time_since_epoch().count();
                    if (!ec && ft > latest)
                        latest = ft;
                }
            }
            return std::to_string(count) + ":" + std::to_string(latest);
        }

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
            if (!collect_c_sources(src).empty())
                return "sources";
            for (const auto &entry : fs::recursive_directory_iterator(src))
                if (is_header(entry.path()))
                    return "none";
            throw Error("dependency '" + dep.name +
                        "': no CMakeLists.txt, meson.build, configure, Makefile or headers found");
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

        void write_meta(const fs::path &prefix, const CMakeFileApi &api)
        {
            if (api.defines.empty() && api.system_libs.empty() && api.lib_order.empty())
                return;
            std::string text;
            for (const auto &d : api.defines)
                text += "D:" + d + "\n";
            for (const auto &s : api.system_libs)
                text += "S:" + s + "\n";
            for (const auto &l : api.lib_order)
                text += "L:" + l + "\n";
            write_file(prefix / ".crow-meta", text);
        }

        void build_sources(const Dependency &dep, const fs::path &work, const fs::path &prefix,
                           const std::vector<fs::path> &earlier, const std::string &cc,
                           bool release, Steps &steps)
        {
            std::vector<fs::path> srcs = collect_c_sources(work);
            if (srcs.empty())
                throw Error("dependency '" + dep.name + "': no compilable .c files found");

            auto escape = [](const std::string &text) {
                std::string out;
                for (char c : text) {
                    if (c == '$' || c == ':' || c == ' ')
                        out += '$';
                    out += c;
                }
                return out;
            };
            auto dollars = [](const std::string &text) {
                std::string out;
                for (char c : text) {
                    if (c == '$')
                        out += '$';
                    out += c;
                }
                return out;
            };

            fs::path build = work / "crow-build";
            fs::create_directories(build);
            fs::create_directories(prefix / "lib");

            std::string cflags = release ? "-O2" : "-g -O0";
            for (const auto &dir : {work, work / "include", work / "src", work / "lib"})
                if (fs::is_directory(dir))
                    cflags +=
                        " " +
                        dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
            for (const auto &p : earlier)
                cflags += " " + dollars(platform::command_line(
                                    {{"-I" + (p / "include").generic_string()}, {}, {}}));
            for (const auto &arg : dep.configure_args)
                cflags += " " + dollars(platform::command_line({{arg}, {}, {}}));

            std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
            ninja += "ar = " + platform::archiver() + "\n";
            ninja += "cflags = " + cflags + "\n\n";
            ninja += "rule cc\n  command = $cc $cflags -c $in -o $out\n"
                     "  description = Compiling $in\n";
            ninja += "rule archive\n  command = $ar rcs $out $in\n"
                     "  description = Archiving $out\n\n";

            std::string objects;
            for (size_t i = 0; i < srcs.size(); ++i) {
                std::string obj = (build / ("obj_" + std::to_string(i) + ".obj")).generic_string();
                ninja += "build " + escape(obj) + ": cc " + escape(srcs[i].generic_string()) + "\n";
                objects += " " + escape(obj);
            }
            fs::path out_lib = prefix / "lib" /
                               ((platform::os_name() == "windows" ? dep.name : "lib" + dep.name) +
                                platform::library_suffix());
            ninja += "build " + escape(out_lib.generic_string()) + ": archive" + objects + "\n";
            write_file(build / "build.ninja", ninja);

            steps.phase(Phase::build);
            steps.run({{"ninja", "-f", (build / "build.ninja").generic_string()}, work, {}},
                      "building " + dep.name);
            steps.phase(Phase::install);
            install_headers(work, prefix);
        }

        void build_one(const Dependency &dep, const std::string &system, const fs::path &work,
                       const fs::path &prefix, const std::vector<fs::path> &earlier,
                       const std::string &cc, const std::string &toolchain_file,
                       const BuildConfig &build_cfg, bool release, Steps &steps)
        {
            std::string what = "building " + dep.name;
            std::string to = prefix.generic_string();
            std::string paths, cpp, ld, pc_paths;
            for (const auto &p : earlier) {
                paths += (paths.empty() ? "" : ";") + p.generic_string();
                cpp += "-I\"" + p.generic_string() + "/include\" ";
                ld += "-L\"" + p.generic_string() + "/lib\" ";
                pc_paths +=
                    (pc_paths.empty() ? "" : ":") + (p / "lib" / "pkgconfig").generic_string();
            }
            auto add = [](Command &c, const std::vector<std::string> &more) {
                c.argv.insert(c.argv.end(), more.begin(), more.end());
            };

            if (system == "sources") {
                build_sources(dep, work, prefix, earlier, cc, release, steps);
                return;
            }

            if (system == "cmake") {
                fs::path build = work / "crow-build";
                write_cmake_api_query(build);
                std::string env_cc = platform::environment_variable("CC");
                std::string cc_override = cc != platform::default_compiler() ? cc : env_cc;
                Command configure{
                    {"cmake", "-S", work.generic_string(), "-B", build.generic_string(), "-G",
                     dep.generator.empty() ? std::string("Ninja") : dep.generator,
                     "-DCMAKE_INSTALL_PREFIX=" + to, "-DCMAKE_PREFIX_PATH=" + paths,
                     "-DCMAKE_INSTALL_LIBDIR=lib", "-DBUILD_SHARED_LIBS=OFF",
                     "-DBUILD_STATIC_LIBS=ON", "-DBUILD_TESTING=OFF",
                     "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
                     std::string("-DCMAKE_BUILD_TYPE=") + (release ? "Release" : "Debug")},
                    {},
                    {}};
                std::string env_tc = platform::environment_variable("CMAKE_TOOLCHAIN_FILE");
                std::string tc = !toolchain_file.empty() ? toolchain_file : env_tc;
                if (!tc.empty())
                    configure.argv.push_back("-DCMAKE_TOOLCHAIN_FILE=" + tc);
                else
                    add(configure, platform::cmake_toolchain(cc_override));
                add(configure, recipe_args(dep.name));
                if (!dep.preset.empty())
                    add(configure, read_cmake_preset_args(work, dep.preset));
                std::set<std::string> keep;
                for (const auto &arg : dep.configure_args)
                    if (arg.rfind("-D", 0) == 0)
                        keep.insert(arg.substr(2, arg.find_first_of(":=") - 2));
                std::vector<std::pair<std::string, std::string>> switched;
                std::set<std::string> switched_keys;
                steps.phase(Phase::configure);
                for (int round = 0;; ++round) {
                    Command attempt = configure;
                    for (const auto &[name, val] : switched)
                        attempt.argv.push_back("-D" + name + "=" + val);
                    add(attempt, dep.configure_args);
                    std::string output;
                    int code = steps.attempt(attempt, output);
                    CMakeCache cache = read_cmake_cache(build / "CMakeCache.txt");
                    std::vector<std::pair<std::string, std::string>> more;
                    if (code != 0) {
                        for (const auto &name : missing_package_switches(output, cache, keep))
                            if (!switched_keys.count(name))
                                more.emplace_back(name, "OFF");
                    } else {
                        for (const auto &name : optional_switches(cache, keep))
                            if (!switched_keys.count(name))
                                more.emplace_back(name, "OFF");
                        for (const auto &name : disable_extra_switches(cache, keep))
                            if (!switched_keys.count(name))
                                more.emplace_back(name, "ON");
                        for (const auto &kv : static_switches(cache, keep))
                            if (!switched_keys.count(kv.first))
                                more.push_back(kv);
                        for (const auto &kv :
                             string_static_switches(build / "CMakeCache.txt", keep))
                            if (!switched_keys.count(kv.first))
                                more.push_back(kv);
                    }
                    if (more.empty() || round >= 8) {
                        if (code != 0)
                            steps.fail(attempt, what + " (configure)");
                        break;
                    }
                    for (const auto &kv : more) {
                        switched.push_back(kv);
                        switched_keys.insert(kv.first);
                    }
                }
                steps.configured();
                steps.phase(Phase::build);
                Command compile{{"cmake", "--build", build.generic_string()}, {}, {}};
                if (!dep.build_args.empty()) {
                    compile.argv.push_back("--");
                    add(compile, dep.build_args);
                }
                steps.run(compile, what);
                steps.phase(Phase::install);
                Command install_cmd{{"cmake", "--install", build.generic_string()}, {}, {}};
                if (!dep.install_component.empty()) {
                    install_cmd.argv.push_back("--component");
                    install_cmd.argv.push_back(dep.install_component);
                }
                std::string install_out;
                int install_code = steps.attempt(install_cmd, install_out);
                CMakeFileApi api = read_cmake_file_api(build);
                if (install_code != 0 || !has_static_libs(prefix)) {
                    fs::create_directories(prefix / "lib");
                    bool copied = false;
                    for (const auto &art : api.artifacts) {
                        if (fs::exists(art) && is_static_lib_file(art)) {
                            fs::copy_file(art, prefix / "lib" / art.filename(),
                                          fs::copy_options::overwrite_existing);
                            copied = true;
                        }
                    }
                    if (!has_headers(prefix / "include"))
                        install_headers(work, prefix);
                    if (install_code != 0 && !copied && !has_static_libs(prefix))
                        steps.fail(install_cmd, what + " (install)");
                }
                if (!has_headers(prefix / "include"))
                    install_headers(work, prefix);
                write_meta(prefix, api);
                return;
            }

            if (system == "meson") {
                fs::path build = work / "crow-build";
                std::map<std::string, std::string> menv;
                std::string cxx = cc == "clang" ? "clang++" : (cc == "cc" ? "c++" : cc);
                if (cc != platform::default_compiler()) {
                    menv["CC"] = cc;
                    menv["CXX"] = cxx;
                }
                if (!paths.empty())
                    menv["CMAKE_PREFIX_PATH"] = paths;
                Command setup{{"meson", "setup", build.generic_string(), work.generic_string(),
                               "--prefix=" + to, "--default-library=static",
                               std::string("--buildtype=") + (release ? "release" : "debug"),
                               "-Dlibdir=lib"},
                              {},
                              menv};
                if (!pc_paths.empty())
                    setup.argv.push_back("--pkg-config-path=" + pc_paths);
                if (!build_cfg.cross_file.empty()) {
                    setup.argv.push_back("--cross-file");
                    setup.argv.push_back(build_cfg.cross_file);
                }
                if (!build_cfg.native_file.empty()) {
                    setup.argv.push_back("--native-file");
                    setup.argv.push_back(build_cfg.native_file);
                }
                std::set<std::string> keep;
                for (const auto &arg : dep.configure_args)
                    if (arg.rfind("-D", 0) == 0)
                        keep.insert(arg.substr(2, arg.find('=') - 2));
                steps.phase(Phase::configure);
                std::vector<std::string> extra_args;
                for (int round = 0;; ++round) {
                    Command attempt = setup;
                    if (round > 0) {
                        remove_tree(build);
                        add(attempt, extra_args);
                    }
                    add(attempt, dep.configure_args);
                    std::string output;
                    int code = steps.attempt(attempt, output);
                    if (code == 0)
                        break;
                    std::vector<std::string> more = meson_missing_dep_args(output, work, keep);
                    if (more.empty() || round >= 4)
                        steps.fail(attempt, what + " (configure)");
                    for (const auto &a : more)
                        if (std::find(extra_args.begin(), extra_args.end(), a) == extra_args.end())
                            extra_args.push_back(a);
                }
                std::string introspect = capture(
                    {{"meson", "introspect", "--buildoptions", build.generic_string()}, {}, {}});
                std::vector<std::string> disable = meson_disable_args(introspect, keep);
                if (!disable.empty()) {
                    Command cfg{{"meson", "configure", build.generic_string()}, {}, menv};
                    add(cfg, disable);
                    steps.run(cfg, what + " (configure)");
                }
                steps.configured();
                steps.phase(Phase::build);
                Command compile{{"meson", "compile", "-C", build.generic_string()}, {}, menv};
                add(compile, dep.build_args);
                steps.run(compile, what);
                steps.phase(Phase::install);
                Command minstall{{"meson", "install", "-C", build.generic_string()}, {}, menv};
                std::string install_out;
                int install_code = steps.attempt(minstall, install_out);
                if (install_code != 0 || !has_static_libs(prefix)) {
                    std::string tjson = capture(
                        {{"meson", "introspect", "--targets", build.generic_string()}, {}, {}});
                    fs::create_directories(prefix / "lib");
                    bool copied = false;
                    for (const auto &art : meson_static_artifacts(tjson)) {
                        if (fs::exists(art) && is_static_lib_file(art)) {
                            fs::copy_file(art, prefix / "lib" / art.filename(),
                                          fs::copy_options::overwrite_existing);
                            copied = true;
                        }
                    }
                    if (!has_headers(prefix / "include"))
                        install_headers(work, prefix);
                    if (install_code != 0 && !copied && !has_static_libs(prefix))
                        steps.fail(minstall, what + " (install)");
                }
                return;
            }

            if ((to + paths).find('$') != std::string::npos)
                throw Error(what + " failed: Make and Autotools cannot build under a path "
                                   "containing '$'; move the project");

            unsigned int jobs = std::thread::hardware_concurrency();
            if (jobs == 0)
                jobs = 4;

            std::map<std::string, std::string> env = platform::unix_environment();
            env["CPPFLAGS"] = cpp;
            env["LDFLAGS"] = ld;
            env["CFLAGS"] = release ? "-O2" : "-g -O0";
            env["CXXFLAGS"] = release ? "-O2" : "-g -O0";
            if (!pc_paths.empty())
                env["PKG_CONFIG_PATH"] = pc_paths;
            std::string cxx = cc == "clang" ? "clang++" : (cc == "cc" ? "c++" : cc);
            std::vector<std::string> tools = {"CC=" + cc, "CXX=" + cxx,
                                              "AR=" + platform::archiver(),
                                              "RANLIB=" + platform::ranlib()};

            if (system == "autotools") {
                if (!fs::exists(work / "configure")) {
                    std::string gen = fs::exists(work / "autogen.sh")     ? "./autogen.sh"
                                      : fs::exists(work / "bootstrap.sh") ? "./bootstrap.sh"
                                                                          : "autoreconf -fi";
                    steps.run({{platform::unix_tool("sh"), "-c", gen}, work, env},
                              what + " (autoreconf)");
                }
                Command configure{{platform::unix_tool("sh"), "./configure", "--prefix=" + to,
                                   "--enable-static", "--disable-shared",
                                   "lt_cv_deplibs_check_method=pass_all"},
                                  work,
                                  env};
                if (!build_cfg.target_triple.empty())
                    configure.argv.push_back("--host=" + build_cfg.target_triple);
                add(configure, tools);
                add(configure, dep.configure_args);
                steps.phase(Phase::configure);
                steps.run(configure, what + " (configure)");
                steps.configured();
                steps.phase(Phase::build);
            }

            Command make{{platform::unix_tool("make"), "-j" + std::to_string(jobs)}, work, env};
            if (system == "make") {
                add(make, tools);
                add(make, dep.configure_args);
            }
            Command install = make;
            add(make, dep.build_args);
            std::string make_out;
            if (steps.attempt(make, make_out) != 0) {
                if (system == "make" && dep.build_system.empty() &&
                    !collect_c_sources(work).empty()) {
                    build_sources(dep, work, prefix, earlier, cc, release, steps);
                    return;
                }
                steps.fail(make, what);
            }
            steps.phase(Phase::install);
            add(install, {"install", "PREFIX=" + to, "prefix=" + to, "LIBDIR=" + to + "/lib",
                          "libdir=" + to + "/lib", "INCLUDEDIR=" + to + "/include",
                          "includedir=" + to + "/include"});
            add(install, dep.build_args);
            std::string install_out;
            int install_code = steps.attempt(install, install_out);
            if (install_code != 0 || !has_static_libs(prefix)) {
                bool harvested = false;
                fs::create_directories(prefix / "lib");
                for (const auto &entry : fs::recursive_directory_iterator(work)) {
                    if (!entry.is_regular_file())
                        continue;
                    if (entry.path().generic_string().find("crow-build") != std::string::npos)
                        continue;
                    if (is_static_lib_file(entry.path())) {
                        fs::copy_file(entry.path(), prefix / "lib" / entry.path().filename(),
                                      fs::copy_options::overwrite_existing);
                        harvested = true;
                    }
                }
                if (harvested) {
                    if (!fs::is_directory(prefix / "include"))
                        install_headers(work, prefix);
                    return;
                }
                if (install_code != 0)
                    steps.fail(install,
                               what + " (install; set build-args if this Makefile differs)");
            }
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
                        if (entry.is_regular_file() && is_header(entry.path()))
                            has_direct_headers = true;
                        else if (entry.is_directory() && has_headers(entry.path()))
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
                for (const char *dir : {"lib", "lib64"}) {
                    if (!fs::is_directory(prefix / dir))
                        continue;
                    for (fs::recursive_directory_iterator it(prefix / dir), end; it != end; ++it) {
                        if (it->is_directory()) {
                            std::string name = it->path().filename().string();
                            if (name == "pkgconfig" || name == "cmake")
                                it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file() && is_static_lib_file(it->path()))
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
                resolved_id = path_fingerprint(source);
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
                fs::path work = deps / (dep.name + ".src");
                fs::remove(stamp);
                remove_tree(prefix);
                remove_tree(work);
                fs::create_directories(deps);
                if (system == "none") {
                    prep.clear();
                    auto began = std::chrono::steady_clock::now();
                    install_headers(source, prefix);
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
                    install_headers(source, prefix);
                    std::string timed = done_line(began);
                    TaskView view(std::cout, "", false, color, platform::terminal_width());
                    view.collapse("[" + std::to_string(index) + "/" +
                                      std::to_string(active_deps.size()) + "] " + dep.name +
                                      " path",
                                  "(" + timed.substr(timed.find("in ")));
                } else {
                    prep.replace("Copying source...");
                    copy_source_tree(source, work);
                    prep.clear();
                    Steps steps("[build " + std::to_string(index) + "/" +
                                    std::to_string(active_deps.size()) + "] " + dep.name + " (" +
                                    system + ")",
                                deps / (dep.name + ".log"), verbose);
                    try {
                        build_one(dep, system, work / inside, prefix, earlier, cc, toolchain_file,
                                  manifest.build, release, steps);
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
