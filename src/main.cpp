#include "build.hpp"
#include "cmake.hpp"
#include "doc.hpp"
#include "fetch.hpp"
#include "init.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "self_update.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>
#include <vector>

namespace {

    bool use_color()
    {
        return crow::platform::is_terminal() &&
               crow::platform::environment_variable("NO_COLOR").empty();
    }

    void print(std::ostream &out, const std::vector<std::string> &lines)
    {
        crow::render_lines(out, lines, use_color(), crow::platform::terminal_width());
    }

    void parse_feature_list(const std::string &arg, std::vector<std::string> &dst)
    {
        std::string cur;
        for (char c : arg) {
            if (c == ',' || c == ' ' || c == '\t') {
                if (!cur.empty()) {
                    dst.push_back(cur);
                    cur.clear();
                }
            } else {
                cur += c;
            }
        }
        if (!cur.empty())
            dst.push_back(cur);
    }

    unsigned int parse_jobs_value(const std::string &val)
    {
        if (val == "auto")
            return 0;
        if (val.empty())
            throw crow::Error("invalid -j value: expected positive integer or 'auto'");
        unsigned long parsed = 0;
        for (char c : val) {
            if (c < '0' || c > '9')
                throw crow::Error("invalid -j value '" + val +
                                  "': expected positive integer or 'auto'");
            parsed = parsed * 10 + static_cast<unsigned long>(c - '0');
            if (parsed > 1024)
                throw crow::Error("invalid -j value '" + val + "': too large");
        }
        if (parsed == 0)
            throw crow::Error("invalid -j value '0': expected positive integer or 'auto'");
        return static_cast<unsigned int>(parsed);
    }

    bool try_parse_jobs(const std::vector<std::string> &args, size_t &i, unsigned int &jobs)
    {
        const std::string &a = args[i];
        if (a == "-j" || a == "--jobs") {
            if (i + 1 >= args.size())
                throw crow::Error("missing value for " + a +
                                  ": expected positive integer or 'auto'");
            jobs = parse_jobs_value(args[++i]);
            return true;
        }
        if (a.rfind("-j", 0) == 0 && a.size() > 2) {
            jobs = parse_jobs_value(a.substr(2));
            return true;
        }
        if (a.rfind("--jobs=", 0) == 0) {
            jobs = parse_jobs_value(a.substr(7));
            return true;
        }
        return false;
    }

    using WatchSnapshot = std::map<std::string, std::pair<long long, std::uintmax_t>>;

    bool is_watched_file(const std::filesystem::path &p)
    {
        if (p.filename() == "crow.toml")
            return true;
        std::string ext = p.extension().string();
        return ext == ".c" || ext == ".cc" || ext == ".cpp" || ext == ".cxx" || ext == ".h" ||
               ext == ".hh" || ext == ".hpp" || ext == ".hxx" || ext == ".inl" || ext == ".s" ||
               ext == ".S" || ext == ".rc";
    }

    WatchSnapshot snapshot_watch_files(const std::filesystem::path &root)
    {
        WatchSnapshot snap;
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator
                 it(root, std::filesystem::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it->is_directory(ec)) {
                std::string name = it->path().filename().string();
                if (name == "target" || name == ".git" || name == "build" || name == ".crow" ||
                    name == ".vs" || name == ".vscode" || name == ".idea" || name == "node_modules")
                    it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || !is_watched_file(it->path()))
                continue;
            auto mtime = it->last_write_time(ec);
            if (ec) {
                ec.clear();
                continue;
            }
            auto size = it->file_size(ec);
            if (ec) {
                ec.clear();
                continue;
            }
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch())
                          .count();
            snap[it->path().lexically_relative(root).generic_string()] = {ns, size};
        }
        return snap;
    }

    std::string first_changed_file(const WatchSnapshot &a, const WatchSnapshot &b)
    {
        for (const auto &[k, v] : b) {
            auto it = a.find(k);
            if (it == a.end() || it->second != v)
                return k;
        }
        for (const auto &[k, _] : a) {
            if (b.find(k) == b.end())
                return k;
        }
        return {};
    }

    int usage()
    {
        crow::render_usage(std::cerr, use_color(), crow::platform::terminal_width());
        return 2;
    }

    int dispatch(const std::vector<std::string> &args, std::chrono::steady_clock::time_point start)
    {
        namespace fs = std::filesystem;
        if (args.empty())
            return usage();
        const std::string &command = args[0];
        if (command == "--version" || command == "-V") {
            std::cout << "crow " << CROW_VERSION << '\n';
            return 0;
        }
        if (command == "self-update") {
            bool force = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--force")
                    force = true;
                else
                    return usage();
            }
            crow::self_update(CROW_VERSION, force);
            return 0;
        }
        if (command == "doctor") {
            if (args.size() > 1)
                return usage();
            auto probe_tool = [](const std::vector<std::string> &argv) -> std::string {
                std::string out;
                if (crow::run_piped({argv, {}, {}}, [&](const std::string &c) { out += c; }) != 0)
                    return {};
                size_t pos = 0;
                while (pos <= out.size()) {
                    size_t next = out.find('\n', pos);
                    std::string line =
                        next == std::string::npos ? out.substr(pos) : out.substr(pos, next - pos);
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                        line.pop_back();
                    size_t st = line.find_first_not_of(' ');
                    if (st != std::string::npos) {
                        std::string trimmed = line.substr(st);
                        if (trimmed.size() > 72)
                            trimmed.resize(72);
                        return trimmed;
                    }
                    if (next == std::string::npos)
                        break;
                    pos = next + 1;
                }
                return "available";
            };
            auto add_tool = [&](std::vector<crow::DoctorRow> &rows, const std::string &section,
                                const std::string &label, const std::vector<std::string> &argv,
                                bool required) {
                std::string ver =
                    argv.empty() || argv[0].empty() ? std::string() : probe_tool(argv);
                rows.push_back(
                    {section, label, ver.empty() ? (required ? "MISSING" : "OPTIONAL") : "OK",
                     ver.empty() ? (argv.empty() ? "not set" : argv[0] + " not found") : ver});
            };

            std::vector<crow::DoctorRow> rows;
            std::string env_cc = crow::platform::environment_variable("CC");
            std::string cc = env_cc.empty() ? crow::platform::default_compiler() : env_cc;
            add_tool(rows, "Toolchain", "C compiler", {cc, "--version"}, true);
            add_tool(rows, "Toolchain", "C++ compiler",
                     {crow::platform::default_cxx_compiler(), "--version"}, true);
            add_tool(rows, "Toolchain", "Ninja", {"ninja", "--version"}, true);
            add_tool(rows, "Toolchain", "Archiver", {crow::platform::archiver(), "--version"},
                     true);
            add_tool(rows, "Toolchain", "Linker", {crow::platform::linker(), "--version"}, true);
            add_tool(rows, "Toolchain", "Git", {"git", "--version"}, true);

            add_tool(rows, "Build Systems", "CMake", {"cmake", "--version"}, false);
            add_tool(rows, "Build Systems", "Meson", {"meson", "--version"}, false);
            add_tool(rows, "Build Systems", "Bazel", {"bazel", "--version"}, false);
            std::string make_tool = crow::platform::unix_tool("make");
            add_tool(rows, "Build Systems", "Make",
                     {make_tool.empty() ? "make" : make_tool, "--version"}, false);
            add_tool(rows, "Build Systems", "pkg-config", {"pkg-config", "--version"}, false);
            std::string sh_tool = crow::platform::unix_tool("sh");
            add_tool(rows, "Build Systems", "Shell (sh)",
                     {sh_tool.empty() ? "sh" : sh_tool, "--version"}, false);

            unsigned int hw = std::thread::hardware_concurrency();
            rows.push_back(
                {"Environment", "Platform", "INFO",
                 crow::platform::os_name() + " (" + std::to_string(hw > 0 ? hw : 1) + " threads)"});
            fs::path cache = crow::platform::cache_dir();
            std::error_code ec;
            std::uint64_t cache_bytes = 0;
            size_t cache_entries = 0;
            if (fs::is_directory(cache, ec)) {
                for (const auto &entry : fs::directory_iterator(cache, ec)) {
                    if (entry.is_directory(ec))
                        ++cache_entries;
                }
                for (fs::recursive_directory_iterator
                         it(cache, fs::directory_options::skip_permission_denied, ec),
                     end;
                     it != end; it.increment(ec)) {
                    if (ec) {
                        ec.clear();
                        continue;
                    }
                    if (it->is_regular_file(ec))
                        cache_bytes += it->file_size(ec);
                }
            }
            char cbuf[64];
            if (cache_bytes >= 1024ULL * 1024ULL * 1024ULL) {
                std::snprintf(cbuf, sizeof(cbuf), "%.2f GB",
                              static_cast<double>(cache_bytes) / (1024.0 * 1024.0 * 1024.0));
            } else if (cache_bytes >= 1024ULL * 1024ULL) {
                std::snprintf(cbuf, sizeof(cbuf), "%.1f MB",
                              static_cast<double>(cache_bytes) / (1024.0 * 1024.0));
            } else {
                std::snprintf(cbuf, sizeof(cbuf), "%.1f KB",
                              static_cast<double>(cache_bytes) / 1024.0);
            }
            rows.push_back({"Environment", "Cache", "INFO",
                            cache.generic_string() + " (" + std::to_string(cache_entries) +
                                " entries, " + std::string(cbuf) + ")"});

            if (fs::exists("crow.toml")) {
                crow::Manifest m = crow::load_manifest("crow.toml");
                rows.push_back({"Project", "Name", "INFO", m.name + " (" + m.type + ")"});
                rows.push_back({"Project", "Standards", "INFO",
                                "C " + m.c_standard + ", C++ " + m.cpp_standard});
                size_t built_deps = 0;
                for (const auto &d : m.deps) {
                    if (fs::exists(fs::path("target/debug/deps") / (d.name + ".stamp")) ||
                        fs::exists(fs::path("target/release/deps") / (d.name + ".stamp")))
                        ++built_deps;
                }
                rows.push_back({"Project", "Dependencies", "INFO",
                                std::to_string(m.deps.size()) + " declared (" +
                                    std::to_string(built_deps) + " built)"});
            }

            crow::render_doctor_report(std::cout, "[doctor] crow " + std::string(CROW_VERSION),
                                       rows, use_color(), crow::platform::terminal_width());
            return 0;
        }

        if (command == "tree") {
            if (args.size() > 1)
                return usage();
            crow::render_tree(std::cout, crow::dependency_tree(fs::current_path()), use_color(),
                              crow::platform::terminal_width());
            return 0;
        }

        if (command == "size") {
            bool release = false;
            std::string bin;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    release = true;
                else if (args[i] == "--bin" && i + 1 < args.size())
                    bin = args[++i];
                else
                    return usage();
            }
            crow::Manifest m = crow::load_manifest("crow.toml");
            fs::path outdir = fs::path("target") / (release ? "release" : "debug");
            fs::path artifact;
            if (!bin.empty()) {
                artifact = outdir / (bin + crow::platform::exe_suffix());
            } else if (!m.build.output.empty()) {
                fs::path p(m.build.output);
                artifact = p.has_parent_path() ? p : outdir / p;
            } else {
                bool lib = m.type == "lib" || m.type == "static";
                bool shared = m.type == "shared";
                std::string suffix = lib      ? crow::platform::library_suffix()
                                     : shared ? crow::platform::shared_library_suffix()
                                              : crow::platform::exe_suffix();
                artifact = outdir / (m.name + suffix);
            }
            if (!fs::exists(artifact))
                throw crow::Error("no built artifact at '" + artifact.generic_string() +
                                  "'; run 'crow build" + std::string(release ? " --release" : "") +
                                  "' first");

            std::uint64_t binary_bytes = fs::file_size(artifact);

            std::string sections_line;
            for (const char *tool : {"llvm-size", "size"}) {
                std::string size_out;
                if (crow::run_piped({{tool, artifact.string()}, {}, {}},
                                    [&](const std::string &chunk) { size_out += chunk; }) == 0) {
                    std::istringstream iss(size_out);
                    std::string header, vals;
                    if (std::getline(iss, header) && std::getline(iss, vals)) {
                        std::istringstream vs(vals);
                        std::uint64_t t = 0, d = 0, b = 0;
                        if (vs >> t >> d >> b) {
                            auto fmt_kb = [](std::uint64_t v) {
                                char buf[32];
                                std::snprintf(buf, sizeof(buf), "%.1f KB",
                                              static_cast<double>(v) / 1024.0);
                                return std::string(buf);
                            };
                            sections_line = "Sections: text " + fmt_kb(t) + " · data " + fmt_kb(d) +
                                            " · bss " + fmt_kb(b);
                        }
                    }
                    break;
                }
            }

            std::vector<crow::SizeEntry> entries;
            std::error_code ec;
            fs::path obj_dir = outdir / "obj";
            if (fs::is_directory(obj_dir, ec)) {
                std::uint64_t proj_bytes = 0;
                for (fs::recursive_directory_iterator
                         it(obj_dir, fs::directory_options::skip_permission_denied, ec),
                     end;
                     it != end; it.increment(ec)) {
                    if (ec) {
                        ec.clear();
                        continue;
                    }
                    if (!it->is_regular_file(ec))
                        continue;
                    std::string ext = it->path().extension().string();
                    if (ext == ".obj" || ext == ".o" || ext == ".res")
                        proj_bytes += it->file_size(ec);
                }
                if (proj_bytes > 0)
                    entries.push_back({m.name + " (project)", proj_bytes, true});
            }

            fs::path deps_dir = outdir / "deps";
            if (fs::is_directory(deps_dir, ec)) {
                for (const auto &entry : fs::directory_iterator(deps_dir, ec)) {
                    if (!entry.is_directory(ec))
                        continue;
                    fs::path lib_dir = entry.path() / "lib";
                    if (!fs::is_directory(lib_dir, ec))
                        continue;
                    std::uint64_t dep_bytes = 0;
                    for (fs::recursive_directory_iterator
                             it(lib_dir, fs::directory_options::skip_permission_denied, ec),
                         end;
                         it != end; it.increment(ec)) {
                        if (ec) {
                            ec.clear();
                            continue;
                        }
                        if (!it->is_regular_file(ec))
                            continue;
                        std::string ext = it->path().extension().string();
                        if (ext == ".a" || ext == ".lib")
                            dep_bytes += it->file_size(ec);
                    }
                    if (dep_bytes > 0)
                        entries.push_back({entry.path().filename().string(), dep_bytes, false});
                }
            }

            std::string title =
                "[size] " + (bin.empty() ? m.name : bin) + (release ? " (release)" : " (debug)");
            crow::render_size_report(std::cout, title, binary_bytes, sections_line, entries,
                                     use_color(), crow::platform::terminal_width());
            return 0;
        }
        if (command == "doc") {
            bool open = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--open")
                    open = true;
                else
                    return usage();
            }
            crow::doc_project(fs::current_path(), open);
            return 0;
        }
        if (command == "check") {
            crow::BuildOptions options;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else if (try_parse_jobs(args, i, options.jobs)) {
                } else
                    return usage();
            }
            crow::check_project(fs::current_path(), options);
            return 0;
        }

        if (command == "init") {
            std::string name;
            bool lib = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--lib")
                    lib = true;
                else if (name.empty() && args[i].rfind("-", 0) != 0)
                    name = args[i];
                else
                    return usage();
            }
            fs::path dir = fs::current_path();
            if (name.empty())
                name = dir.filename().string();
            else
                dir /= name;
            crow::init_project(dir, name, lib);
            print(std::cout, {"[init] " + name, "  Created project in " + dir.string(),
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "add" && args.size() >= 2) {
            crow::Dependency dep;
            std::string positional;
            std::map<std::string, std::string *> flags = {
                {"--name", &dep.name}, {"--git", &dep.git},      {"--svn", &dep.svn},
                {"--hg", &dep.hg},     {"--tag", &dep.tag},      {"--rev", &dep.rev},
                {"--url", &dep.url},   {"--sha256", &dep.sha256}};
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--header-only") {
                    dep.build_system = "none";
                    continue;
                }
                auto flag = flags.find(args[i]);
                if (flag != flags.end() && i + 1 < args.size())
                    *flag->second = args[++i];
                else if (flag == flags.end() && positional.empty() && args[i].rfind("-", 0) != 0)
                    positional = args[i];
                else
                    return usage();
            }
            if (!positional.empty()) {
                if (positional.find_first_of("/\\:") != std::string::npos && dep.git.empty() &&
                    dep.svn.empty() && dep.hg.empty() && dep.url.empty()) {
                    if (positional.rfind("svn://", 0) == 0 ||
                        positional.find("/svn/") != std::string::npos)
                        dep.svn = positional;
                    else if (positional.find("/hg/") != std::string::npos)
                        dep.hg = positional;
                    else
                        dep.git = positional;
                } else if (dep.name.empty())
                    dep.name = positional;
                else
                    return usage();
            }
            if (dep.git.empty() && dep.svn.empty() && dep.hg.empty() && dep.url.empty())
                return usage();
            if (dep.name.empty()) {
                const std::string &src = !dep.git.empty()   ? dep.git
                                         : !dep.svn.empty() ? dep.svn
                                         : !dep.hg.empty()  ? dep.hg
                                                            : dep.url;
                dep.name = crow::name_from_url(src);
            }
            if (!crow::valid_name(dep.name))
                throw crow::Error("invalid dependency name '" + dep.name + "'");
            if (!dep.git.empty() && dep.tag.empty() && dep.rev.empty())
                crow::pick_latest(dep);
            crow::add_dependency("crow.toml", dep);
            const std::string label = !dep.tag.empty()   ? dep.tag
                                      : !dep.rev.empty() ? dep.rev.substr(0, 10)
                                      : !dep.hg.empty()  ? std::string("hg (tip)")
                                      : !dep.svn.empty() ? std::string("svn (HEAD)")
                                                         : std::string("archive");
            print(std::cout, {"[add] " + dep.name, "  Added " + label + " to dependencies",
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "remove" && args.size() >= 2) {
            for (size_t i = 1; i < args.size(); ++i)
                if (!args[i].empty() && args[i][0] == '-')
                    return usage();
            std::string joined;
            for (size_t i = 1; i < args.size(); ++i) {
                crow::remove_dependency("crow.toml", args[i]);
                if (i > 1)
                    joined += ", ";
                joined += args[i];
            }
            const size_t count = args.size() - 1;
            const std::string detail = count == 1
                                           ? "  Removed from dependencies"
                                           : "  Removed " + std::to_string(count) + " dependencies";
            print(std::cout, {"[remove] " + joined, detail, "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "dep" || command == "dependency") {
            if (args.size() < 2)
                return usage();
            const std::string &name = args[1];
            if (args.size() == 2 || (args.size() == 3 && args[2] == "info")) {
                crow::Manifest m = crow::load_manifest("crow.toml");
                const crow::Dependency *found = nullptr;
                for (const auto &d : m.deps) {
                    if (d.name == name) {
                        found = &d;
                        break;
                    }
                }
                if (!found)
                    throw crow::Error("no dependency named '" + name + "'");
                auto lock = fs::exists("crow.lock") ? crow::load_lock("crow.lock")
                                                    : decltype(crow::load_lock("crow.lock")){};
                std::string kind = found->system         ? "system"
                                   : !found->git.empty() ? "git"
                                   : !found->svn.empty() ? "svn"
                                   : !found->hg.empty()  ? "hg"
                                   : !found->url.empty() ? "archive"
                                                         : "path";
                std::string src =
                    found->system ? (found->pkg_config.empty() ? found->name : found->pkg_config)
                    : !found->git.empty() ? found->git
                    : !found->svn.empty() ? found->svn
                    : !found->hg.empty()  ? found->hg
                    : !found->url.empty() ? found->url
                                          : found->path;
                std::string ver = !found->tag.empty()   ? found->tag
                                  : !found->rev.empty() ? found->rev
                                                        : "unpinned";
                std::string locked = lock.count(name) && !lock[name].resolved.empty()
                                         ? lock[name].resolved.substr(0, 12)
                                         : "none";
                std::string sys = found->build_system.empty() ? "auto" : found->build_system;
                bool built = fs::exists(fs::path("target/debug/deps") / (name + ".stamp")) ||
                             fs::exists(fs::path("target/release/deps") / (name + ".stamp"));
                crow::render_dep_info(std::cout, name,
                                      {{"Source", src + " (" + kind + ")"},
                                       {"Version", ver + " (locked: " + locked + ")"},
                                       {"Build system", sys},
                                       {"Status", built ? "built" : "not built"}},
                                      use_color(), crow::platform::terminal_width());
                return 0;
            }
            if (args.size() == 4 && args[2] == "version") {
                crow::set_dependency_fields("crow.toml", name, {{"tag", args[3]}, {"rev", ""}});
                print(std::cout, {"[dep] " + name, "  Set version to " + args[3],
                                  "  " + crow::done_line(start)});
                return 0;
            }
            if (args.size() == 4 && args[2] == "rev") {
                crow::set_dependency_fields("crow.toml", name, {{"rev", args[3]}, {"tag", ""}});
                print(std::cout,
                      {"[dep] " + name, "  Set rev to " + args[3], "  " + crow::done_line(start)});
                return 0;
            }
            if (args.size() == 4 && args[2] == "build-system") {
                crow::set_dependency_fields("crow.toml", name,
                                            {{"build-system", args[3] == "auto" ? "" : args[3]}});
                print(std::cout, {"[dep] " + name, "  Set build-system to " + args[3],
                                  "  " + crow::done_line(start)});
                return 0;
            }
            return usage();
        }

        if (command == "build") {
            crow::BuildOptions options;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--bin" && i + 1 < args.size())
                    options.bin = args[++i];
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else if (try_parse_jobs(args, i, options.jobs)) {
                } else
                    return usage();
            }
            crow::build_project(fs::current_path(), options);
            return 0;
        }

        if (command == "run") {
            crow::BuildOptions options;
            size_t i = 1;
            for (; i < args.size() && args[i] != "--"; ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--bin" && i + 1 < args.size())
                    options.bin = args[++i];
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else if (try_parse_jobs(args, i, options.jobs)) {
                } else
                    return usage();
            }
            auto bins = crow::list_bins(fs::current_path(), options);
            if (!options.bin.empty()) {
                if (std::find(bins.begin(), bins.end(), options.bin) == bins.end())
                    throw crow::Error("no binary target named '" + options.bin + "'");
            } else if (bins.empty()) {
                throw crow::Error("only a bin project can be run");
            } else if (bins.size() == 1) {
                options.bin = bins[0];
            } else {
                std::string joined;
                for (const auto &b : bins)
                    joined += (joined.empty() ? "" : ", ") + b;
                throw crow::Error("multiple binary targets available (" + joined +
                                  "); pass --bin <name>");
            }
            crow::Command program;
            program.argv = {crow::build_project(fs::current_path(), options).string()};
            if (i < args.size())
                program.argv.insert(program.argv.end(), args.begin() + i + 1, args.end());
            std::cout << std::flush;
            return crow::run(program, fs::path());
        }

        if (command == "test") {
            crow::BuildOptions options;
            std::string filter;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else if (try_parse_jobs(args, i, options.jobs)) {
                } else if (filter.empty() && args[i].rfind("-", 0) != 0)
                    filter = args[i];
                else
                    return usage();
            }
            return crow::test_project(fs::current_path(), options, filter);
        }

        if (command == "watch") {
            if (!fs::exists("crow.toml"))
                throw crow::Error("no crow.toml here");
            std::vector<std::string> sub_args;
            if (args.size() == 1) {
                sub_args = {"build"};
            } else if (args[1] == "build" || args[1] == "check" || args[1] == "test" ||
                       args[1] == "run") {
                sub_args.assign(args.begin() + 1, args.end());
            } else if (!args[1].empty() && args[1][0] == '-') {
                sub_args.push_back("build");
                sub_args.insert(sub_args.end(), args.begin() + 1, args.end());
            } else {
                return usage();
            }
            auto run_once = [&]() {
                auto run_start = std::chrono::steady_clock::now();
                try {
                    dispatch(sub_args, run_start);
                } catch (const std::exception &e) {
                    print(std::cerr,
                          {std::string("error: ") + e.what(), "  " + crow::failed_line(run_start)});
                }
            };
            run_once();
            WatchSnapshot prev = snapshot_watch_files(fs::current_path());
            print(std::cout, {"[watch] Watching for changes (Ctrl+C to stop)..."});
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                WatchSnapshot curr = snapshot_watch_files(fs::current_path());
                std::string changed = first_changed_file(prev, curr);
                if (changed.empty())
                    continue;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                print(std::cout, {"[watch] " + changed + " changed"});
                run_once();
                prev = snapshot_watch_files(fs::current_path());
                print(std::cout, {"[watch] Watching for changes (Ctrl+C to stop)..."});
            }
        }

        if (command == "update" && args.size() <= 2) {
            crow::update_lock(fs::current_path(), args.size() == 2 ? args[1] : "");
            print(std::cout, {"[update]", "  Wrote crow.lock", "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "fetch" && args.size() <= 2) {
            crow::Manifest m = crow::load_manifest("crow.toml");
            auto lock = crow::load_lock("crow.lock");
            std::string target = args.size() == 2 ? args[1] : "";
            size_t count = 0;
            bool found = target.empty();
            for (const auto &dep : m.deps) {
                if (!target.empty() && dep.name != target)
                    continue;
                found = true;
                if (!dep.path.empty() || dep.system)
                    continue;
                crow::fetch(dep, lock);
                ++count;
            }
            if (!found)
                throw crow::Error("no dependency named '" + target + "'");
            if (count > 0)
                crow::save_lock("crow.lock", lock);
            std::string detail = count == 1
                                     ? "  Fetched 1 dependency"
                                     : "  Fetched " + std::to_string(count) + " dependencies";
            print(std::cout, {target.empty() ? "[fetch]" : "[fetch] " + target, detail,
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "clean" && args.size() == 1) {
            if (!fs::exists("crow.toml"))
                throw crow::Error("no crow.toml here");
            bool tty = crow::platform::is_terminal();
            bool color = use_color();
            crow::TaskView view(std::cout, "[clean]", tty, color, crow::platform::terminal_width());
            view.line("Scanning target...");
            auto removed =
                crow::remove_tree("target", [&](std::uintmax_t done, std::uintmax_t total) {
                    view.replace("Removing " + std::to_string(done) + "/" + std::to_string(total) +
                                 " files and folders");
                });
            view.summary({"Removed " + std::to_string(removed) + " files and folders",
                          crow::done_line(start)});
            view.finish(true);
            return 0;
        }

        return usage();
    }

}

int main(int argc, char **argv)
{
    int wrapped = crow::compiler_wrapper_main(argc, argv);
    if (wrapped >= 0)
        return wrapped;
    crow::platform::enable_ansi();
    auto start = std::chrono::steady_clock::now();
    try {
        return dispatch({argv + 1, argv + argc}, start);
    } catch (const std::exception &e) {
        print(std::cerr, {std::string("error: ") + e.what(), "  " + crow::failed_line(start)});
        return 1;
    }
}
