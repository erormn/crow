#include "build.hpp"
#include "deps.hpp"
#include "fetch.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "util.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace crow {

    namespace {

        std::string escape(const std::string &text)
        {
            return ninja_escape(text);
        }

        std::string dollars(const std::string &text)
        {
            return ninja_dollars(text);
        }

        bool is_cpp(const fs::path &file)
        {
            std::string ext = file.extension().string();
            return ext == ".cpp" || ext == ".cc" || ext == ".cxx";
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
            return file.extension() == ".c" || is_cpp(file) || is_asm(file) || is_rc(file);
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
                if (fs::is_directory(root / "src")) {
                    fs::path bin_dir = (root / "src" / "bin").lexically_normal();
                    for (fs::recursive_directory_iterator it(root / "src"), end; it != end; ++it) {
                        if (it->is_directory()) {
                            if (it->path().lexically_normal() == bin_dir)
                                it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file() &&
                            (it->path().extension() == ".c" || is_cpp(it->path())))
                            sources.push_back(it->path().lexically_relative(root));
                    }
                }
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

        std::string resolve_cxx(const Manifest &m)
        {
            return resolve_cxx_for_cc(m.build.cc, m.build.cxx);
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

        std::string format_dep_summary(const DepsResult &deps)
        {
            if (deps.rebuilt == 0 && deps.global_cached == 0)
                return dependencies(deps.up_to_date) + " up to date";
            std::string s = "deps: " + std::to_string(deps.up_to_date) + " cached";
            if (deps.global_cached > 0)
                s += " (" + std::to_string(deps.global_cached) + " global)";
            s += ", " + std::to_string(deps.rebuilt) + " built";
            return s;
        }

    }

    std::vector<BinTarget> discover_bins(const fs::path &root, const Manifest &m)
    {
        std::vector<BinTarget> bins = m.bins;
        if (m.build.sources.empty() && fs::is_directory(root / "src" / "bin")) {
            std::vector<fs::path> found;
            for (const auto &entry : fs::directory_iterator(root / "src" / "bin")) {
                if (entry.is_regular_file() &&
                    (entry.path().extension() == ".c" || is_cpp(entry.path())))
                    found.push_back(entry.path());
            }
            std::sort(found.begin(), found.end());
            for (const auto &file : found) {
                std::string stem = file.stem().string();
                std::string rel = file.lexically_relative(root).generic_string();
                if (!valid_name(stem))
                    continue;
                bool exists = false;
                for (const auto &b : bins) {
                    if (b.name == stem ||
                        (!b.path.empty() &&
                         fs::path(b.path).lexically_normal() == fs::path(rel).lexically_normal())) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) {
                    BinTarget b;
                    b.name = stem;
                    b.path = rel;
                    bins.push_back(std::move(b));
                }
            }
        }
        return bins;
    }

    std::set<fs::path> collect_bin_paths(const std::vector<BinTarget> &bins)
    {
        std::set<fs::path> paths;
        for (const auto &b : bins)
            if (!b.path.empty())
                paths.insert(fs::path(b.path).lexically_normal());
        return paths;
    }

    const char *compile_rule(const fs::path &source)
    {
        if (is_rc(source))
            return "rc";
        if (is_asm(source))
            return "as";
        if (is_cpp(source))
            return "cxx";
        return "cc";
    }

    bool any_cpp(const std::vector<fs::path> &sources)
    {
        for (const auto &s : sources)
            if (is_cpp(s))
                return true;
        return false;
    }

    std::vector<std::string> list_bins(const fs::path &root, const BuildOptions &options)
    {
        Manifest m = resolve_features(load_manifest(root / "crow.toml"), options.features,
                                      options.no_default_features, options.all_features);
        if (m.type == "custom")
            return {};
        std::vector<BinTarget> bins = discover_bins(root, m);
        std::set<fs::path> bin_paths = collect_bin_paths(bins);
        std::vector<fs::path> default_sources;
        for (const auto &s : expand_sources(root, m.build.sources))
            if (!bin_paths.count(s.lexically_normal()))
                default_sources.push_back(s);

        bool has_default = false;
        if (m.type == "bin") {
            if (bins.empty()) {
                has_default = !default_sources.empty();
            } else {
                for (const auto &s : default_sources) {
                    if ((s.extension() == ".c" || is_cpp(s)) && defines_main(root / s)) {
                        has_default = true;
                        break;
                    }
                }
            }
        }

        std::vector<std::string> names;
        if (has_default) {
            bool dup = false;
            for (const auto &b : bins)
                if (b.name == m.name)
                    dup = true;
            if (!dup)
                names.push_back(m.name);
        }
        for (const auto &b : bins)
            names.push_back(b.name);
        return names;
    }

    fs::path build_project(const fs::path &root, bool release, bool verbose)
    {
        BuildOptions opts;
        opts.release = release;
        opts.verbose = verbose;
        return build_project(root, opts);
    }

    fs::path build_project(const fs::path &root, const BuildOptions &options)
    {
        bool release = options.release;
        bool verbose = options.verbose;
        Manifest m = resolve_features(load_manifest(root / "crow.toml"), options.features,
                                      options.no_default_features, options.all_features);

        if (m.type == "custom") {
            if (!options.bin.empty())
                throw Error("custom projects do not support --bin");
            auto start = std::chrono::steady_clock::now();
            DepsResult deps = build_deps(root, m, release, verbose, options.jobs);
            std::vector<std::string> all_defines = m.build.defines;
            all_defines.insert(all_defines.end(), deps.defines.begin(), deps.defines.end());
            std::map<std::string, std::string> env = {
                {"CROW_PROFILE", release ? "release" : "debug"},
                {"CROW_INCLUDE_DIRS", join_paths(deps.include_dirs, ';')},
                {"CROW_LIBRARIES", join_paths(deps.libraries, ';')},
                {"CROW_LINK_ARGS", join_strings(deps.link_args, ' ')},
                {"CROW_DEFINES", join_strings(all_defines, ';')},
                {"CROW_FEATURES", join_strings(m.active_features, ',')},
            };
            std::string profile = release ? "release" : "debug";
            Command cmd{m.build.command, root, env};
            if (verbose) {
                std::cout << platform::command_line(cmd) << std::endl;
                run_checked(cmd, {}, "building " + m.name);
                return m.build.output.empty() ? root : root / m.build.output;
            }
            bool tty = platform::is_terminal();
            bool color = tty && platform::environment_variable("NO_COLOR").empty();
            fs::path outdir = fs::path("target") / profile;
            fs::create_directories(root / outdir);
            fs::path log = root / outdir / "build.log";
            std::ofstream log_file(log, std::ios::binary);
            TaskView view(std::cout, "[build] " + m.name + " (" + profile + ")", tty, color,
                          platform::terminal_width());
            CustomReport report(view);
            int code = run_piped(cmd, [&](const std::string &chunk) {
                log_file << chunk;
                report.feed(chunk);
            });
            report.flush();
            std::string log_rel = log.lexically_proximate(fs::current_path()).generic_string();
            if (code == 0) {
                std::vector<std::string> lines;
                if (report.units() > 0)
                    lines.push_back("Compiled " + counted(report.units(), "file") + ", " +
                                    counted(report.warnings(), "warning"));
                std::string done = done_line(start);
                if (!m.deps.empty())
                    done += ", " + format_dep_summary(deps);
                lines.push_back(done);
                if (report.warnings() > 0)
                    lines.push_back("Log: " + log_rel);
                view.summary(lines);
            } else {
                view.summary({counted(report.errors(), "error") + ", " +
                                  counted(report.warnings(), "warning"),
                              failed_line(start)});
            }
            view.finish(code == 0);
            if (code != 0 && !report.diagnostics().empty()) {
                std::cout << "\n";
                render_lines(std::cout, extract_error_lines(report.diagnostics(), 24), color,
                             platform::terminal_width());
            }
            if (code != 0)
                throw Error("building " + m.name + " failed\n  Log: " + log_rel);
            return m.build.output.empty() ? root : root / m.build.output;
        }

        std::vector<BinTarget> bins = discover_bins(root, m);
        std::set<fs::path> bin_paths = collect_bin_paths(bins);
        std::vector<fs::path> raw_sources = expand_sources(root, m.build.sources);
        std::vector<fs::path> default_sources;
        std::vector<fs::path> shared_sources;
        for (const auto &s : raw_sources) {
            if (!bin_paths.count(s.lexically_normal()))
                default_sources.push_back(s);
        }
        bool has_default_target = false;
        if (m.type != "bin") {
            has_default_target = !default_sources.empty();
        } else if (bins.empty()) {
            has_default_target = !default_sources.empty();
        } else {
            for (const auto &s : default_sources) {
                if ((s.extension() == ".c" || is_cpp(s)) && defines_main(root / s)) {
                    has_default_target = true;
                    break;
                }
            }
        }
        for (const auto &s : default_sources) {
            if ((s.extension() == ".c" || is_cpp(s)) && !defines_main(root / s))
                shared_sources.push_back(s);
        }
        if (!has_default_target && bins.empty())
            throw Error(m.build.sources.empty() ? "no source files under src/"
                                                : "no source files matched [build].sources");

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose, options.jobs);

        std::string cc = resolve_cc(m);
        std::string cxx = resolve_cxx(m);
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
        if (!is_within(root, root / outpath))
            throw Error("[build].output must stay inside the project directory");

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
        for (const auto &dir : deps.include_dirs) {
            reject_control_chars(dir.generic_string(), "dependency include dir");
            common_flags +=
                " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        }
        for (const auto &def : deps.defines) {
            reject_control_chars(def, "dependency define");
            common_flags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        }
        if (prof.lto)
            common_flags += " -flto";
        if (shared && platform::os_name() != "windows")
            common_flags += " -fPIC";

        std::string c_extra, cxx_extra;
        for (const auto &flag : platform::default_cxx_flags())
            cxx_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : m.build.cflags)
            c_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : m.build.cxxflags)
            cxx_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : prof.cflags) {
            std::string f = " " + dollars(platform::command_line({{flag}, {}, {}}));
            c_extra += f;
            cxx_extra += f;
        }

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "cxx = " + dollars(platform::command_line({{cxx}, {}, {}})) + "\n";
        ninja += "ar = " + platform::archiver() + "\n";
        ninja += "rc = " + platform::resource_compiler() + "\n";
        ninja += "cflags = -std=" + m.c_standard + " " + common_flags + c_extra + "\n";
        ninja += "cxxflags = -std=" + m.cpp_standard + " " + common_flags + cxx_extra + "\n";
        ninja += "asflags = " + common_flags + c_extra + "\n";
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
        for (const auto &arg : deps.link_args) {
            reject_control_chars(arg, "dependency link arg");
            libs += " " + platform::command_line({{arg}, {}, {}});
        }
        for (const auto &name : m.build.libs)
            libs += " " + platform::command_line({{"-l" + name}, {}, {}});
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
        ninja += "rule cxx\n  command = $cxx $cxxflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja += "rule as\n  command = $cc $asflags -c $in -o $out\n"
                 "  description = Assembling $in\n";
        ninja += "rule rc\n  command = $rc /C 65001 $rcflags /fo $out $in\n"
                 "  description = Compiling resource $in\n";
        ninja += "rule link\n  command = $cc $cflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule link_cxx\n  command = $cxx $cxxflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule shared\n  command = $cc -shared $cflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule shared_cxx\n  command = $cxx -shared $cxxflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule archive\n  command = $ar rcs $out $in\n  description = Archiving $out\n\n";

        auto append_implicit = [&](std::string &edge) {
            if (!deps.libraries.empty() || !m.build.linker_script.empty()) {
                edge += " |";
                for (const auto &library : deps.libraries)
                    edge += " " + escape(library.generic_string());
                if (!m.build.linker_script.empty())
                    edge += " " + escape(m.build.linker_script);
            }
        };

        if (has_default_target) {
            std::string objects;
            for (const auto &source : default_sources) {
                std::string in = source.generic_string();
                bool rc = is_rc(source);
                std::string object =
                    escape((outdir / "obj" / source).generic_string() + (rc ? ".res" : ".obj"));
                ninja += "build " + object + ": " + compile_rule(source) + " " + escape(in) + "\n";
                objects += " " + object;
            }
            bool cpp = any_cpp(default_sources);
            std::string rule = lib      ? "archive"
                               : shared ? (cpp ? "shared_cxx" : "shared")
                                        : (cpp ? "link_cxx" : "link");
            ninja += "build " + escape(outpath.generic_string()) + ": " + rule + objects;
            if (!lib)
                append_implicit(ninja);
            ninja += "\n";
        }

        fs::path first_bin_outpath;
        fs::path selected_outpath = outpath;
        bool selected_found = options.bin.empty() && has_default_target;
        if (!options.bin.empty() && m.type == "bin" && has_default_target &&
            options.bin == m.name) {
            selected_outpath = outpath;
            selected_found = true;
        }

        for (const auto &b : bins) {
            std::vector<fs::path> bin_sources;
            if (!b.sources.empty()) {
                bin_sources = expand_sources(root, b.sources);
                if (!b.path.empty()) {
                    fs::path bp(b.path);
                    if (std::find(bin_sources.begin(), bin_sources.end(), bp) == bin_sources.end())
                        bin_sources.push_back(bp);
                }
            } else {
                fs::path bp(b.path);
                if (!fs::is_regular_file(root / bp))
                    throw Error("binary '" + b.name + "': source file not found: " + b.path);
                bin_sources.push_back(bp);
                for (const auto &s : shared_sources)
                    bin_sources.push_back(s);
            }

            std::string extra_common;
            for (const auto &dir : b.include_dirs)
                extra_common += " " + dollars(platform::command_line({{"-I" + dir}, {}, {}}));
            for (const auto &def : b.defines)
                extra_common += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
            std::string extra_c = extra_common;
            for (const auto &flag : b.cflags)
                extra_c += " " + dollars(platform::command_line({{flag}, {}, {}}));
            std::string extra_cxx = extra_common;
            for (const auto &flag : b.cxxflags)
                extra_cxx += " " + dollars(platform::command_line({{flag}, {}, {}}));
            std::string extra_libs;
            for (const auto &name : b.libs)
                extra_libs += " -l" + name;
            std::string extra_ld;
            for (const auto &flag : b.ldflags)
                extra_ld += " " + dollars(platform::command_line({{flag}, {}, {}}));

            std::string objects;
            for (const auto &source : bin_sources) {
                bool rc = is_rc(source);
                std::string object =
                    escape((outdir / "obj" / ("bin-" + b.name) / source).generic_string() +
                           (rc ? ".res" : ".obj"));
                ninja += "build " + object + ": " + compile_rule(source) + " " +
                         escape(source.generic_string()) + "\n";
                if (!extra_c.empty() && !is_cpp(source) && !rc)
                    ninja += "  cflags = $cflags" + extra_c + "\n";
                if (!extra_cxx.empty() && is_cpp(source))
                    ninja += "  cxxflags = $cxxflags" + extra_cxx + "\n";
                objects += " " + object;
            }
            fs::path bin_out = outdir / (b.name + platform::exe_suffix());
            if (first_bin_outpath.empty())
                first_bin_outpath = bin_out;
            if (!options.bin.empty() && options.bin == b.name) {
                selected_outpath = bin_out;
                selected_found = true;
            }
            bool cpp = any_cpp(bin_sources);
            ninja += "build " + escape(bin_out.generic_string()) + ": " +
                     (cpp ? "link_cxx" : "link") + objects;
            append_implicit(ninja);
            ninja += "\n";
            if (!extra_c.empty() && !cpp)
                ninja += "  cflags = $cflags" + extra_c + "\n";
            if (!extra_cxx.empty() && cpp)
                ninja += "  cxxflags = $cxxflags" + extra_cxx + "\n";
            if (!extra_libs.empty())
                ninja += "  libs = $libs" + dollars(extra_libs) + "\n";
            if (!extra_ld.empty())
                ninja += "  ldflags = $ldflags" + extra_ld + "\n";
        }

        if (!options.bin.empty() && !selected_found)
            throw Error("no binary target named '" + options.bin + "'");
        fs::path default_outpath = outpath;
        if (!has_default_target && options.bin.empty() && !first_bin_outpath.empty())
            selected_outpath = first_bin_outpath;
        outpath = selected_outpath;

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        if (lib && has_default_target && options.bin.empty()) {
            std::error_code ec;
            fs::remove(root / default_outpath, ec);
        }
        if (deps.rebuilt > 0) {
            std::error_code ec;
            if (has_default_target && (options.bin.empty() || options.bin == m.name))
                fs::remove(root / default_outpath, ec);
            for (const auto &b : bins) {
                if (options.bin.empty() || options.bin == b.name)
                    fs::remove(root / outdir / (b.name + platform::exe_suffix()), ec);
            }
        }

        auto write_compdb = [&]() {
            std::string compdb = capture(
                {{"ninja", "-f", file.generic_string(), "-t", "compdb", "cc", "cxx"}, root, {}});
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
        if (options.jobs > 0) {
            command.argv.push_back("-j");
            command.argv.push_back(std::to_string(options.jobs));
        }
        if (!options.bin.empty())
            command.argv.push_back(outpath.generic_string());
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
            std::string done = done_line(start);
            if (!m.deps.empty())
                done += ", " + format_dep_summary(deps);
            std::vector<std::string> lines = {counts, done};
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
            std::cout << "\n";
            render_lines(std::cout, extract_error_lines(report.diagnostics(), 24), color,
                         platform::terminal_width());
        }
        if (code != 0)
            throw Error("building " + m.name + " failed\n  Log: " + log_rel);
        write_compdb();
        run_post_build();
        return root / outpath;
    }

    int test_project(const fs::path &root, bool release, bool verbose, const std::string &filter)
    {
        BuildOptions opts;
        opts.release = release;
        opts.verbose = verbose;
        return test_project(root, opts, filter);
    }

    int test_project(const fs::path &root, const BuildOptions &options, const std::string &filter)
    {
        bool release = options.release;
        bool verbose = options.verbose;
        Manifest m = resolve_features(load_manifest(root / "crow.toml"), options.features,
                                      options.no_default_features, options.all_features);
        if (!fs::is_directory(root / "tests"))
            throw Error("no tests/ directory found");

        std::vector<fs::path> test_files;
        for (const auto &entry : fs::recursive_directory_iterator(root / "tests")) {
            if (!entry.is_regular_file() ||
                (entry.path().extension() != ".c" && !is_cpp(entry.path())))
                continue;
            fs::path rel = entry.path().lexically_relative(root);
            if (!filter.empty() && rel.generic_string().find(filter) == std::string::npos)
                continue;
            test_files.push_back(rel);
        }
        std::sort(test_files.begin(), test_files.end());
        if (test_files.empty())
            throw Error(filter.empty() ? "no test files under tests/"
                                       : "no tests matched '" + filter + "'");

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose, options.jobs);

        bool is_lib = m.type == "lib" || m.type == "static";
        fs::path built_lib;
        std::vector<fs::path> extra_sources;
        if (is_lib) {
            built_lib = build_project(root, options);
        } else {
            std::set<fs::path> bin_paths = collect_bin_paths(discover_bins(root, m));
            for (const auto &src : expand_sources(root, m.build.sources)) {
                if (bin_paths.count(src.lexically_normal()))
                    continue;
                if ((src.extension() == ".c" || is_cpp(src)) && !defines_main(root / src))
                    extra_sources.push_back(src);
            }
        }

        std::string cc = resolve_cc(m);
        std::string cxx = resolve_cxx(m);
        fs::path outdir = fs::path("target") / (release ? "release" : "debug") / "tests";
        fs::create_directories(root / outdir);

        std::string common =
            (release ? std::string("-O2") : std::string("-g -O0")) + " -Iinclude -Isrc -Itests";
        for (const auto &dir : m.build.include_dirs)
            common += " " + dollars(platform::command_line({{"-I" + dir}, {}, {}}));
        for (const auto &def : m.build.defines)
            common += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        for (const auto &dir : deps.include_dirs)
            common +=
                " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        for (const auto &def : deps.defines)
            common += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));

        std::string cflags = "-std=" + m.c_standard + " " + common;
        for (const auto &flag : m.build.cflags)
            cflags += " " + dollars(platform::command_line({{flag}, {}, {}}));
        std::string cxxflags = "-std=" + m.cpp_standard + " " + common;
        for (const auto &flag : platform::default_cxx_flags())
            cxxflags += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : m.build.cxxflags)
            cxxflags += " " + dollars(platform::command_line({{flag}, {}, {}}));

        std::string libs;
        if (is_lib)
            libs += " " + platform::command_line({{built_lib.generic_string()}, {}, {}});
        for (const auto &library : deps.libraries)
            libs += " " + platform::command_line({{library.generic_string()}, {}, {}});
        for (const auto &arg : deps.link_args) {
            reject_control_chars(arg, "dependency link arg");
            libs += " " + platform::command_line({{arg}, {}, {}});
        }
        for (const auto &name : m.build.libs)
            libs += " " + platform::command_line({{"-l" + name}, {}, {}});
        if (!has_nostdlib(m.build))
            for (const auto &name : platform::default_link_libs())
                libs += " -l" + name;
        std::string ldflags;
        for (const auto &flag : m.build.ldflags)
            ldflags += " " + dollars(platform::command_line({{flag}, {}, {}}));

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "cxx = " + dollars(platform::command_line({{cxx}, {}, {}})) + "\n";
        ninja += "cflags = " + cflags + "\n";
        ninja += "cxxflags = " + cxxflags + "\n";
        ninja += "libs =" + dollars(libs) + "\n";
        ninja += "ldflags =" + ldflags + "\n\n";
        ninja += "rule cc\n  command = $cc $cflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja += "rule cxx\n  command = $cxx $cxxflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja += "rule link\n  command = $cc $cflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n";
        ninja += "rule link_cxx\n  command = $cxx $cxxflags $in $libs $ldflags -o $out\n"
                 "  description = Linking $out\n\n";

        std::string shared_objs;
        for (const auto &src : extra_sources) {
            std::string obj = escape((outdir / "obj" / src).generic_string() + ".obj");
            ninja += "build " + obj + ": " + compile_rule(src) + " " +
                     escape(src.generic_string()) + "\n";
            shared_objs += " " + obj;
        }
        bool extra_cpp = any_cpp(extra_sources);

        std::vector<std::pair<std::string, fs::path>> exes;
        for (const auto &tf : test_files) {
            std::string obj = escape((outdir / "obj" / tf).generic_string() + ".obj");
            ninja +=
                "build " + obj + ": " + compile_rule(tf) + " " + escape(tf.generic_string()) + "\n";
            std::string name = tf.stem().string();
            fs::path exe = outdir / (name + platform::exe_suffix());
            std::string lrule = (extra_cpp || is_cpp(tf)) ? "link_cxx" : "link";
            ninja +=
                "build " + escape(exe.generic_string()) + ": " + lrule + " " + obj + shared_objs;
            if (is_lib)
                ninja += " | " + escape(built_lib.generic_string());
            ninja += "\n";
            exes.emplace_back(tf.generic_string(), root / exe);
        }

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        Command compile{{"ninja", "-f", file.generic_string()}, root, {}};
        if (options.jobs > 0) {
            compile.argv.push_back("-j");
            compile.argv.push_back(std::to_string(options.jobs));
        }
        if (verbose)
            compile.argv.push_back("-v");
        run_checked(compile, {}, "building tests");

        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        std::vector<TestCaseResult> results(exes.size());
        size_t worker_count =
            options.jobs > 0
                ? std::min<size_t>(exes.size(), options.jobs)
                : std::min<size_t>(exes.size(),
                                   std::max<size_t>(1u, std::thread::hardware_concurrency()));
        if (worker_count <= 1) {
            for (size_t i = 0; i < exes.size(); ++i) {
                auto t0 = std::chrono::steady_clock::now();
                std::string output;
                int code = run_piped({{exes[i].second.string()}, root, {}},
                                     [&](const std::string &chunk) { output += chunk; });
                double dur =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                results[i] = {exes[i].first, code == 0, dur, std::move(output)};
            }
        } else {
            std::atomic<size_t> next{0};
            std::vector<std::thread> workers;
            workers.reserve(worker_count);
            for (size_t w = 0; w < worker_count; ++w) {
                workers.emplace_back([&]() {
                    for (;;) {
                        size_t i = next.fetch_add(1, std::memory_order_relaxed);
                        if (i >= exes.size())
                            break;
                        auto t0 = std::chrono::steady_clock::now();
                        std::string output;
                        int code = run_piped({{exes[i].second.string()}, root, {}},
                                             [&](const std::string &chunk) { output += chunk; });
                        double dur =
                            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0)
                                .count();
                        results[i] = {exes[i].first, code == 0, dur, std::move(output)};
                    }
                });
            }
            for (auto &w : workers)
                w.join();
        }

        int passed = 0;
        for (const auto &r : results)
            if (r.passed)
                ++passed;
        int total = static_cast<int>(results.size());
        double total_s =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        render_test_summary(std::cout,
                            "[test] " + m.name + " (" + (release ? "release" : "debug") + ")",
                            results, total_s, color, platform::terminal_width());
        return passed == total ? 0 : 1;
    }

    void check_project(const std::filesystem::path &root, bool release, bool verbose)
    {
        check_project(root, BuildOptions{release, verbose, "", {}, false, false});
    }

    void check_project(const std::filesystem::path &root, const BuildOptions &options)
    {
        namespace fs = std::filesystem;
        bool release = options.release;
        bool verbose = options.verbose;
        Manifest m = load_manifest(root / "crow.toml");
        resolve_features(m, options.features, options.no_default_features, options.all_features);

        std::vector<BinTarget> bins = discover_bins(root, m);
        std::set<fs::path> bin_paths = collect_bin_paths(bins);
        std::vector<fs::path> sources = expand_sources(root, m.build.sources);
        std::vector<fs::path> default_sources;
        for (const auto &s : sources) {
            if (!bin_paths.count(s.lexically_normal()) && !is_rc(s) && !is_asm(s))
                default_sources.push_back(s);
        }

        if (default_sources.empty() && bins.empty())
            throw Error(m.build.sources.empty() ? "no source files under src/"
                                                : "no source files matched [build].sources");

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose, options.jobs);

        std::string cc = resolve_cc(m);
        std::string cxx = resolve_cxx(m);
        const ProfileConfig &prof = release ? m.release_profile : m.debug_profile;
        std::string opt =
            !prof.opt_level.empty() ? ("-O" + prof.opt_level) : (release ? "-O2" : "-g -O0");
        std::string common_flags = opt + " -Iinclude -Isrc";
        for (const auto &dir : m.build.include_dirs)
            common_flags += " " + dollars(platform::command_line({{"-I" + dir}, {}, {}}));
        for (const auto &def : m.build.defines)
            common_flags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        for (const auto &dir : deps.include_dirs) {
            reject_control_chars(dir.generic_string(), "dependency include dir");
            common_flags +=
                " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        }
        for (const auto &def : deps.defines) {
            reject_control_chars(def, "dependency define");
            common_flags += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        }

        std::string c_extra, cxx_extra;
        for (const auto &flag : platform::default_cxx_flags())
            cxx_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : m.build.cflags)
            c_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : m.build.cxxflags)
            cxx_extra += " " + dollars(platform::command_line({{flag}, {}, {}}));
        for (const auto &flag : prof.cflags) {
            std::string f = " " + dollars(platform::command_line({{flag}, {}, {}}));
            c_extra += f;
            cxx_extra += f;
        }

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "cxx = " + dollars(platform::command_line({{cxx}, {}, {}})) + "\n";
        ninja += "cflags = -std=" + m.c_standard + " " + common_flags + c_extra + "\n";
        ninja += "cxxflags = -std=" + m.cpp_standard + " " + common_flags + cxx_extra + "\n";
        ninja += "\n"
                 "rule check_cc\n"
                 "  command = $cc -fsyntax-only $cflags $extra_cflags $in\n"
                 "  description = Checking $in\n"
                 "\n"
                 "rule check_cxx\n"
                 "  command = $cxx -fsyntax-only $cxxflags $extra_cxxflags $in\n"
                 "  description = Checking $in\n"
                 "\n";

        fs::path outdir = fs::path("target") / (release ? "release" : "debug");
        std::set<std::string> seen;
        auto add_check = [&](const fs::path &source, const std::string &extra_c,
                             const std::string &extra_cxx) {
            std::string in = source.generic_string();
            if (!seen.insert(in).second)
                return;
            std::string out = escape((outdir / "check" / source).generic_string() + ".chk");
            std::string rule = is_cpp(source) ? "check_cxx" : "check_cc";
            ninja += "build " + out + ": " + rule + " " + escape(in) + "\n";
            if (!extra_c.empty())
                ninja += "  extra_cflags =" + extra_c + "\n";
            if (!extra_cxx.empty())
                ninja += "  extra_cxxflags =" + extra_cxx + "\n";
        };

        for (const auto &s : default_sources)
            add_check(s, "", "");

        for (const auto &b : bins) {
            std::vector<fs::path> bin_sources;
            if (!b.sources.empty()) {
                bin_sources = expand_sources(root, b.sources);
            } else if (!b.path.empty()) {
                fs::path bp(b.path);
                if (!fs::is_regular_file(root / bp))
                    throw Error("binary '" + b.name + "': source file not found: " + b.path);
                bin_sources.push_back(bp);
            }
            std::string extra_common;
            for (const auto &dir : b.include_dirs)
                extra_common += " " + dollars(platform::command_line({{"-I" + dir}, {}, {}}));
            for (const auto &def : b.defines)
                extra_common += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
            std::string extra_c = extra_common;
            for (const auto &flag : b.cflags)
                extra_c += " " + dollars(platform::command_line({{flag}, {}, {}}));
            std::string extra_cxx = extra_common;
            for (const auto &flag : b.cxxflags)
                extra_cxx += " " + dollars(platform::command_line({{flag}, {}, {}}));
            for (const auto &s : bin_sources) {
                if (!is_rc(s) && !is_asm(s))
                    add_check(s, extra_c, extra_cxx);
            }
        }

        fs::path file = outdir / "check.ninja";
        write_file(root / file, ninja);

        Command compile{{"ninja", "-f", file.generic_string()}, root, {}};
        if (options.jobs > 0) {
            compile.argv.push_back("-j");
            compile.argv.push_back(std::to_string(options.jobs));
        }
        if (verbose) {
            compile.argv.push_back("-v");
            std::cout << platform::command_line(compile) << std::endl;
            run_checked(compile, {}, "checking " + m.name);
            return;
        }
        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        std::string profile = release ? "release" : "debug";
        TaskView view(std::cout, "[check] " + m.name + " (" + profile + ")", tty, color,
                      platform::terminal_width());
        NinjaReport report(view);
        int code = run_piped(compile, [&](const std::string &chunk) { report.feed(chunk); });
        report.flush();
        std::string summary = "Checked " + counted(report.units(), "file") + ", " +
                              counted(report.warnings(), "warning");
        if (code != 0) {
            std::string tail = report.diagnostics();
            if (tail.empty())
                view.summary({summary, failed_line(start)});
            else
                view.summary({summary, failed_line(start), tail});
            view.finish(false);
            throw Error("check failed");
        }
        view.summary({summary, done_line(start)});
        view.finish(true);
    }

    namespace {

        void format_dep_tree(const std::filesystem::path &root, const Manifest &m, const Lock &lock,
                             const std::string &prefix, std::set<std::string> &visited,
                             std::string &out)
        {
            namespace fs = std::filesystem;
            for (size_t i = 0; i < m.deps.size(); ++i) {
                const auto &dep = m.deps[i];
                bool last = (i + 1 == m.deps.size());
                out += prefix + (last ? "└── " : "├── ") + dep.name;
                if (!dep.path.empty()) {
                    out += " (path: " + dep.path + ")\n";
                    fs::path dep_root = root / dep.path;
                    std::error_code ec;
                    fs::path canon = fs::weakly_canonical(dep_root, ec);
                    std::string key = ec ? dep_root.generic_string() : canon.generic_string();
                    if (fs::is_regular_file(dep_root / "crow.toml") && visited.insert(key).second) {
                        Manifest sub = load_manifest(dep_root / "crow.toml");
                        Lock sub_lock = fs::is_regular_file(dep_root / "crow.lock")
                                            ? load_lock(dep_root / "crow.lock")
                                            : Lock{};
                        format_dep_tree(dep_root, sub, sub_lock, prefix + (last ? "    " : "│   "),
                                        visited, out);
                    }
                    continue;
                }
                if (dep.system)
                    out += " (system)\n";
                if (dep.system)
                    continue;
                if (!dep.svn.empty())
                    out += " (svn)";
                else if (!dep.hg.empty())
                    out += " (hg)";
                if (!dep.tag.empty())
                    out += " " + dep.tag;
                else if (!dep.rev.empty())
                    out += " (" + dep.rev.substr(0, std::min<size_t>(dep.rev.size(), 12)) + ")";

                auto it = lock.find(dep.name);
                if (it != lock.end() && !it->second.resolved.empty()) {
                    std::string r = it->second.resolved;
                    if (r.size() > 12)
                        r.resize(12);
                    out += " [" +
                           (dep.url.empty() ? std::string("rev: ") : std::string("sha256: ")) + r +
                           "]";
                }
                out += "\n";
            }
        }

    }

    std::string dependency_tree(const std::filesystem::path &root)
    {
        namespace fs = std::filesystem;
        Manifest m = load_manifest(root / "crow.toml");
        Lock lock =
            fs::is_regular_file(root / "crow.lock") ? load_lock(root / "crow.lock") : Lock{};
        std::string out = m.name + "\n";
        std::set<std::string> visited;
        std::error_code ec;
        fs::path canon = fs::weakly_canonical(root, ec);
        visited.insert(ec ? root.generic_string() : canon.generic_string());
        format_dep_tree(root, m, lock, "", visited, out);
        return out;
    }
}
