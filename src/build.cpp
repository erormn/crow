#include "build.hpp"
#include "deps.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "util.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <vector>

namespace crow {

    namespace {

        std::string escape(const std::string &text)
        {
            std::string out;
            for (char c : text) {
                if (c == '$' || c == ':' || c == ' ')
                    out += '$';
                out += c;
            }
            return out;
        }

        std::string dollars(const std::string &text)
        {
            std::string out;
            for (char c : text) {
                if (c == '$')
                    out += '$';
                out += c;
            }
            return out;
        }

        bool is_asm(const fs::path &file)
        {
            std::string ext = file.extension().string();
            return ext == ".S" || ext == ".s" || ext == ".asm";
        }

        bool is_rc(const fs::path &file)
        {
            return file.extension() == ".rc";
        }

        bool is_compilable(const fs::path &file)
        {
            return file.extension() == ".c" || is_asm(file) || is_rc(file);
        }

        bool glob_match(const std::string &pat, const std::string &str)
        {
            size_t pi = 0, si = 0, star = std::string::npos, match = 0;
            while (si < str.size()) {
                if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == str[si])) {
                    ++pi;
                    ++si;
                } else if (pi + 1 < pat.size() && pat[pi] == '*' && pat[pi + 1] == '*') {
                    star = pi;
                    match = si;
                    pi += 2;
                    if (pi < pat.size() && pat[pi] == '/')
                        ++pi;
                } else if (pi < pat.size() && pat[pi] == '*') {
                    star = pi++;
                    match = si;
                } else if (star != std::string::npos) {
                    if (star + 1 < pat.size() && pat[star + 1] == '*') {
                        pi = star + 2;
                        if (pi < pat.size() && pat[pi] == '/')
                            ++pi;
                        si = ++match;
                    } else {
                        if (str[match] == '/')
                            return false;
                        pi = star + 1;
                        si = ++match;
                    }
                } else {
                    return false;
                }
            }
            while (pi < pat.size() && pat[pi] == '*')
                ++pi;
            return pi == pat.size();
        }

        std::vector<fs::path> expand_sources(const fs::path &root,
                                             const std::vector<std::string> &patterns)
        {
            std::vector<fs::path> sources;
            if (patterns.empty()) {
                if (fs::is_directory(root / "src"))
                    for (const auto &entry : fs::recursive_directory_iterator(root / "src"))
                        if (entry.is_regular_file() && entry.path().extension() == ".c")
                            sources.push_back(entry.path().lexically_relative(root));
                std::sort(sources.begin(), sources.end());
                return sources;
            }

            std::vector<fs::path> all_files;
            bool scanned = false;
            std::set<fs::path> seen;
            for (const auto &raw : patterns) {
                bool exclude = !raw.empty() && raw[0] == '!';
                std::string pat = exclude ? raw.substr(1) : raw;
                std::replace(pat.begin(), pat.end(), '\\', '/');
                if (exclude) {
                    sources.erase(std::remove_if(sources.begin(), sources.end(),
                                                 [&](const fs::path &p) {
                                                     if (glob_match(pat, p.generic_string())) {
                                                         seen.erase(p);
                                                         return true;
                                                     }
                                                     return false;
                                                 }),
                                  sources.end());
                    continue;
                }
                if (pat.find_first_of("*?") == std::string::npos) {
                    fs::path p = fs::path(pat);
                    if (fs::is_regular_file(root / p) && seen.insert(p).second)
                        sources.push_back(p);
                    continue;
                }
                if (!scanned) {
                    for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
                        if (it->is_directory()) {
                            std::string name = it->path().filename().string();
                            if (name == ".git" || name == "target" || name == "build")
                                it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file() && is_compilable(it->path()))
                            all_files.push_back(it->path().lexically_relative(root));
                    }
                    scanned = true;
                }
                for (const auto &rel : all_files) {
                    if (glob_match(pat, rel.generic_string()) && seen.insert(rel).second)
                        sources.push_back(rel);
                }
            }
            std::sort(sources.begin(), sources.end());
            return sources;
        }

        bool has_nostdlib(const BuildConfig &b)
        {
            for (const auto *list : {&b.cflags, &b.ldflags})
                for (const auto &flag : *list)
                    if (flag == "-nostdlib" || flag == "-nodefaultlibs")
                        return true;
            return false;
        }

        std::string resolve_cc(const Manifest &m)
        {
            if (!m.build.cc.empty())
                return m.build.cc;
            std::string env_cc = platform::environment_variable("CC");
            return env_cc.empty() ? platform::default_compiler() : env_cc;
        }

        std::string join_paths(const std::vector<fs::path> &paths, char sep)
        {
            std::string out;
            for (const auto &p : paths)
                out += (out.empty() ? "" : std::string(1, sep)) + p.generic_string();
            return out;
        }

        std::string join_strings(const std::vector<std::string> &items, char sep)
        {
            std::string out;
            for (const auto &s : items)
                out += (out.empty() ? "" : std::string(1, sep)) + s;
            return out;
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

    }

    fs::path build_project(const fs::path &root, bool release, bool verbose)
    {
        Manifest m = load_manifest(root / "crow.toml");

        if (m.type == "custom") {
            DepsResult deps = build_deps(root, m, release, verbose);
            std::map<std::string, std::string> env = {
                {"CROW_PROFILE", release ? "release" : "debug"},
                {"CROW_INCLUDE_DIRS", join_paths(deps.include_dirs, ';')},
                {"CROW_LIBRARIES", join_paths(deps.libraries, ';')},
                {"CROW_LINK_ARGS", join_strings(deps.link_args, ' ')},
                {"CROW_DEFINES", join_strings(deps.defines, ';')},
            };
            Command cmd{m.build.command, root, env};
            if (verbose)
                std::cout << platform::command_line(cmd) << std::endl;
            run_checked(cmd, {}, "building " + m.name);
            return m.build.output.empty() ? root : root / m.build.output;
        }

        std::vector<fs::path> sources = expand_sources(root, m.build.sources);
        if (sources.empty())
            throw Error(m.build.sources.empty() ? "no .c files under src/"
                                                : "no source files matched [build].sources");

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose);

        std::string cc = resolve_cc(m);
        bool lib = m.type == "lib" || m.type == "static";
        bool shared = m.type == "shared";
        std::string suffix = lib      ? platform::library_suffix()
                             : shared ? platform::shared_library_suffix()
                                      : platform::exe_suffix();
        fs::path outdir = fs::path("target") / (release ? "release" : "debug");
        fs::path outpath = m.build.output.empty() ? (outdir / (m.name + suffix))
                                                  : (fs::path(m.build.output).has_parent_path()
                                                         ? fs::path(m.build.output)
                                                         : outdir / m.build.output);

        const ProfileConfig &prof = release ? m.release_profile : m.debug_profile;
        std::string opt =
            !prof.opt_level.empty() ? ("-O" + prof.opt_level) : (release ? "-O2" : "-g -O0");
        if (prof.debug == 1 && opt.find("-g") == std::string::npos)
            opt += " -g";
        std::string common_flags = opt + " -Iinclude -Isrc";
        for (const auto &dir : m.build.include_dirs)
            common_flags += " " + dollars(platform::command_line({{"-I" + dir}, {}, {}}));
        for (const auto &def : m.build.defines)
            common_flags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        for (const auto &dir : deps.include_dirs)
            common_flags +=
                " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        for (const auto &def : deps.defines)
            common_flags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        if (prof.lto)
            common_flags += " -flto";
        if (shared && platform::os_name() != "windows")
            common_flags += " -fPIC";
        for (const auto &flag : m.build.cflags)
            common_flags += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : prof.cflags)
            common_flags += " " + dollars(platform::command_line({{flag}, {}, {}}));

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "ar = " + platform::archiver() + "\n";
        ninja += "rc = " + platform::resource_compiler() + "\n";
        ninja += "cflags = -std=" + m.c_standard + " " + common_flags + "\n";
        ninja += "asflags = " + common_flags + "\n";
        std::string rcflags = "/Iinclude /Isrc";
        for (const auto &dir : m.build.include_dirs)
            rcflags += " " + dollars(platform::command_line({{"/I" + dir}, {}, {}}));
        for (const auto &def : m.build.defines)
            rcflags += " " + dollars(platform::command_line({{"/D" + def}, {}, {}}));
        for (const auto &dir : deps.include_dirs)
            rcflags +=
                " " + dollars(platform::command_line({{"/I" + dir.generic_string()}, {}, {}}));
        for (const auto &def : deps.defines)
            rcflags += " " + dollars(platform::command_line({{"/D" + def}, {}, {}}));
        for (const auto &flag : m.build.cflags) {
            if (flag.rfind("-I", 0) == 0 && flag.size() > 2)
                rcflags += " " + dollars(platform::command_line({{"/I" + flag.substr(2)}, {}, {}}));
            else if (flag.rfind("-D", 0) == 0 && flag.size() > 2)
                rcflags += " " + dollars(platform::command_line({{"/D" + flag.substr(2)}, {}, {}}));
        }
        ninja += "rcflags = " + rcflags + "\n";

        std::string libs;
        for (const auto &library : deps.libraries)
            libs += " " + platform::command_line({{library.generic_string()}, {}, {}});
        for (const auto &arg : deps.link_args)
            libs += " " + platform::command_line({{arg}, {}, {}});
        for (const auto &name : m.build.libs)
            libs += " -l" + name;
        if (!has_nostdlib(m.build))
            for (const auto &name : platform::default_link_libs())
                libs += " -l" + name;
        ninja += "libs =" + dollars(libs) + "\n";

        std::string ldflags;
        if (prof.lto)
            ldflags += " -flto";
        for (const auto &flag : m.build.ldflags)
            ldflags += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : prof.ldflags)
            ldflags += " " + dollars(platform::command_line({{flag}, {}, {}}));
        if (!m.build.linker_script.empty())
            ldflags += " -T " + dollars(platform::command_line({{m.build.linker_script}, {}, {}}));
        ninja += "ldflags =" + ldflags + "\n\n";

        ninja += "rule cc\n  command = $cc $cflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja += "rule as\n  command = $cc $asflags -c $in -o $out\n"
                 "  description = Assembling $in\n";
        ninja += "rule rc\n  command = $rc /C 65001 $rcflags /fo $out $in\n"
                 "  description = Compiling resource $in\n";
        ninja += "rule link\n  command = $cc $cflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule shared\n  command = $cc -shared $cflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule archive\n  command = $ar rcs $out $in\n  description = Archiving $out\n\n";

        std::string objects;
        for (const auto &source : sources) {
            std::string in = source.generic_string();
            bool rc = is_rc(source);
            std::string object =
                escape((outdir / "obj" / source).generic_string() + (rc ? ".res" : ".obj"));
            ninja += "build " + object + ": " + (rc ? "rc" : (is_asm(source) ? "as" : "cc")) + " " +
                     escape(in) + "\n";
            objects += " " + object;
        }
        std::string rule = lib ? "archive" : (shared ? "shared" : "link");
        ninja += "build " + escape(outpath.generic_string()) + ": " + rule + objects;
        if (!lib && (!deps.libraries.empty() || !m.build.linker_script.empty())) {
            ninja += " |";
            for (const auto &library : deps.libraries)
                ninja += " " + escape(library.generic_string());
            if (!m.build.linker_script.empty())
                ninja += " " + escape(m.build.linker_script);
        }
        ninja += "\n";

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        if (lib)
            fs::remove(root / outpath);

        auto write_compdb = [&]() {
            std::string compdb =
                capture({{"ninja", "-f", file.generic_string(), "-t", "compdb", "cc"}, root, {}});
            if (!compdb.empty())
                write_file(root / "compile_commands.json", compdb);
        };

        auto run_post_build = [&]() {
            if (m.build.post_build.empty())
                return;
            Command post{{}, root, {}};
            std::string out_str = (root / outpath).generic_string();
            for (std::string arg : m.build.post_build) {
                for (size_t at = 0; (at = arg.find("{output}", at)) != std::string::npos;) {
                    arg.replace(at, 8, out_str);
                    at += out_str.size();
                }
                post.argv.push_back(std::move(arg));
            }
            if (verbose)
                std::cout << platform::command_line(post) << std::endl;
            run_checked(post, {}, "post-build");
        };

        if (!m.build.pre_build.empty()) {
            Command pre{m.build.pre_build, root, {}};
            if (verbose)
                std::cout << platform::command_line(pre) << std::endl;
            run_checked(pre, {}, "pre-build");
        }

        Command command{{"ninja", "-f", file.generic_string()}, root, {}};
        if (verbose) {
            command.argv.push_back("-v");
            std::cout << platform::command_line(command) << std::endl;
            run_checked(command, {}, "building " + m.name);
            write_compdb();
            run_post_build();
            return root / outpath;
        }

        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        std::string profile = release ? "release" : "debug";
        TaskView view(std::cout, "[build] " + m.name + " (" + profile + ")", tty, color,
                      platform::terminal_width());
        NinjaReport report(view);
        fs::path log = root / outdir / "build.log";
        std::ofstream log_file(log, std::ios::binary);
        int code = run_piped(command, [&](const std::string &chunk) {
            log_file << chunk;
            report.feed(chunk);
        });
        report.flush();

        std::string counts = "Compiled " + counted(report.units(), "file") + ", " +
                             counted(report.warnings(), "warning");
        std::string log_rel = log.lexically_proximate(fs::current_path()).generic_string();
        if (code == 0) {
            std::vector<std::string> lines = {
                counts, done_line(start) + ", " + dependencies(deps.up_to_date) + " up to date"};
            if (report.warnings() > 0)
                lines.push_back("Log: " + log_rel);
            view.summary(lines);
        } else {
            view.summary(
                {counted(report.errors(), "error") + ", " + counted(report.warnings(), "warning"),
                 failed_line(start)});
        }
        view.finish(code == 0);
        if (code != 0 && !report.diagnostics().empty()) {
            std::istringstream diags(report.diagnostics());
            std::string line;
            int shown = 0;
            std::cout << "\n";
            while (std::getline(diags, line)) {
                if (shown < 40)
                    std::cout << line << "\n";
                ++shown;
            }
            if (shown > 40)
                std::cout << "... (" << (shown - 40) << " more lines in " << log_rel << ")\n";
            std::cout << std::flush;
        }
        if (code != 0)
            throw Error("building " + m.name + " failed\n  Log: " + log_rel);
        write_compdb();
        run_post_build();
        return root / outpath;
    }

    int test_project(const fs::path &root, bool release, bool verbose, const std::string &filter)
    {
        Manifest m = load_manifest(root / "crow.toml");
        if (!fs::is_directory(root / "tests"))
            throw Error("no tests/ directory found");

        std::vector<fs::path> test_files;
        for (const auto &entry : fs::recursive_directory_iterator(root / "tests")) {
            if (!entry.is_regular_file() || entry.path().extension() != ".c")
                continue;
            fs::path rel = entry.path().lexically_relative(root);
            if (!filter.empty() && rel.generic_string().find(filter) == std::string::npos)
                continue;
            test_files.push_back(rel);
        }
        std::sort(test_files.begin(), test_files.end());
        if (test_files.empty())
            throw Error(filter.empty() ? "no .c files under tests/"
                                       : "no tests matched '" + filter + "'");

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose);

        bool is_lib = m.type == "lib" || m.type == "static";
        fs::path built_lib;
        std::vector<fs::path> extra_sources;
        if (is_lib) {
            built_lib = build_project(root, release, verbose);
        } else {
            for (const auto &src : expand_sources(root, m.build.sources)) {
                if (src.extension() == ".c" && !defines_main(root / src))
                    extra_sources.push_back(src);
            }
        }

        std::string cc = resolve_cc(m);
        fs::path outdir = fs::path("target") / (release ? "release" : "debug") / "tests";
        fs::create_directories(root / outdir);

        std::string cflags =
            "-std=" + m.c_standard + (release ? " -O2" : " -g -O0") + " -Iinclude -Isrc -Itests";
        for (const auto &dir : deps.include_dirs)
            cflags +=
                " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        for (const auto &def : deps.defines)
            cflags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        for (const auto &flag : m.build.cflags)
            cflags += " " + dollars(platform::command_line({{flag}, {}, {}}));

        std::string libs;
        if (is_lib)
            libs += " " + platform::command_line({{built_lib.generic_string()}, {}, {}});
        for (const auto &library : deps.libraries)
            libs += " " + platform::command_line({{library.generic_string()}, {}, {}});
        for (const auto &arg : deps.link_args)
            libs += " " + platform::command_line({{arg}, {}, {}});
        if (!has_nostdlib(m.build))
            for (const auto &name : platform::default_link_libs())
                libs += " -l" + name;

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "cflags = " + cflags + "\n";
        ninja += "libs =" + dollars(libs) + "\n\n";
        ninja += "rule cc\n  command = $cc $cflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja += "rule link\n  command = $cc $cflags $in $libs -o $out\n  description = Linking "
                 "$out\n\n";

        std::string shared_objs;
        for (const auto &src : extra_sources) {
            std::string obj = escape((outdir / "obj" / src).generic_string() + ".obj");
            ninja += "build " + obj + ": cc " + escape(src.generic_string()) + "\n";
            shared_objs += " " + obj;
        }

        std::vector<std::pair<std::string, fs::path>> exes;
        for (const auto &tf : test_files) {
            std::string obj = escape((outdir / "obj" / tf).generic_string() + ".obj");
            ninja += "build " + obj + ": cc " + escape(tf.generic_string()) + "\n";
            std::string name = tf.stem().string();
            fs::path exe = outdir / (name + platform::exe_suffix());
            ninja += "build " + escape(exe.generic_string()) + ": link " + obj + shared_objs;
            if (is_lib)
                ninja += " | " + escape(built_lib.generic_string());
            ninja += "\n";
            exes.emplace_back(tf.generic_string(), root / exe);
        }

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        Command compile{{"ninja", "-f", file.generic_string()}, root, {}};
        if (verbose)
            compile.argv.push_back("-v");
        run_checked(compile, {}, "building tests");

        bool color = platform::is_terminal() && platform::environment_variable("NO_COLOR").empty();
        int passed = 0;
        std::cout << paint("[test] " + m.name + " (" + (release ? "release" : "debug") + ")", color)
                  << '\n';
        for (const auto &[label, exe] : exes) {
            std::string output;
            int code = run_piped({{exe.string()}, root, {}},
                                 [&](const std::string &chunk) { output += chunk; });
            if (code == 0) {
                ++passed;
                std::cout << paint("  Done " + label, color) << '\n';
            } else {
                std::cout << paint("  Failed " + label, color) << '\n';
                if (!output.empty())
                    std::cout << output << '\n';
            }
        }
        int total = static_cast<int>(exes.size());
        std::cout << paint("  " + std::to_string(passed) + "/" + std::to_string(total) + " passed",
                           color)
                  << '\n';
        std::cout << paint("  " + (passed == total ? done_line(start) : failed_line(start)), color)
                  << '\n';
        return passed == total ? 0 : 1;
    }

}
