#include "cmake.hpp"
#include "deps_internal.hpp"
#include "meson.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <set>
#include <thread>

namespace crow::deps_detail {

    namespace {

        void write_meta(const fs::path &prefix, const CMakeFileApi &api)
        {
            if (api.defines.empty() && api.system_libs.empty() && api.lib_order.empty())
                return;
            std::string text;
            for (const auto &d : api.defines) {
                reject_control_chars(d, "CMake define");
                text += "D:" + d + "\n";
            }
            for (const auto &s : api.system_libs) {
                reject_control_chars(s, "CMake system library");
                text += "S:" + s + "\n";
            }
            for (const auto &l : api.lib_order) {
                reject_control_chars(l, "CMake library name");
                text += "L:" + l + "\n";
            }
            write_file(prefix / ".crow-meta", text);
        }

        void build_sources(const Dependency &dep, const fs::path &work, const fs::path &prefix,
                           const std::vector<fs::path> &earlier, const std::string &cc,
                           bool release, Steps &steps, unsigned int jobs)
        {
            std::vector<fs::path> srcs = collect_c_sources(work);
            if (srcs.empty())
                throw Error("dependency '" + dep.name +
                            "': no compilable C/C++ source files found");

            fs::path build = work / "crow-build";
            fs::create_directories(build);
            fs::create_directories(prefix / "lib");

            std::string cflags = release ? "-O2" : "-g -O0";
            for (const auto &dir : {work, work / "include", work / "src", work / "lib"})
                if (fs::is_directory(dir))
                    cflags += " " + ninja_dollars(platform::command_line(
                                        {{"-I" + dir.generic_string()}, {}, {}}));
            for (const auto &p : earlier)
                cflags += " " + ninja_dollars(platform::command_line(
                                    {{"-I" + (p / "include").generic_string()}, {}, {}}));
            for (const auto &arg : dep.configure_args)
                cflags += " " + ninja_dollars(platform::command_line({{arg}, {}, {}}));

            std::string cxx = resolve_cxx_for_cc(cc);
            std::string cxxflags = cflags + " -std=c++17";
            for (const auto &flag : platform::default_cxx_flags())
                cxxflags += " " + ninja_dollars(platform::command_line({{flag}, {}, {}}));

            std::string ninja =
                "cc = " + ninja_dollars(platform::command_line({{cc}, {}, {}})) + "\n";
            ninja += "cxx = " + ninja_dollars(platform::command_line({{cxx}, {}, {}})) + "\n";
            ninja += "ar = " + platform::archiver() + "\n";
            ninja += "cflags = " + cflags + "\n";
            ninja += "cxxflags = " + cxxflags + "\n\n";
            ninja += "rule cc\n  command = $cc $cflags -c $in -o $out\n"
                     "  description = Compiling $in\n";
            ninja += "rule cxx\n  command = $cxx $cxxflags -c $in -o $out\n"
                     "  description = Compiling $in\n";
            ninja += "rule archive\n  command = $ar rcs $out $in\n"
                     "  description = Archiving $out\n\n";

            std::string objects;
            for (size_t i = 0; i < srcs.size(); ++i) {
                std::string obj = (build / ("obj_" + std::to_string(i) + ".obj")).generic_string();
                const char *rule = srcs[i].extension() == ".c" ? "cc" : "cxx";
                ninja += "build " + ninja_escape(obj) + ": " + rule + " " +
                         ninja_escape(srcs[i].generic_string()) + "\n";
                objects += " " + ninja_escape(obj);
            }
            fs::path out_lib = prefix / "lib" /
                               ((platform::os_name() == "windows" ? dep.name : "lib" + dep.name) +
                                platform::library_suffix());
            ninja +=
                "build " + ninja_escape(out_lib.generic_string()) + ": archive" + objects + "\n";
            write_file(build / "build.ninja", ninja);

            steps.phase(Phase::build);
            steps.run({{"ninja", "-f", (build / "build.ninja").generic_string(), "-j",
                        std::to_string(jobs)},
                       work,
                       {}},
                      "building " + dep.name);
            steps.phase(Phase::install);
            install_headers(work, prefix);
        }

        bool patch_old_cmake_policies(const fs::path &work, const std::string &output)
        {
            if (output.find("may not be set to OLD behavior") == std::string::npos)
                return false;
            bool any_patched = false;
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(work, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->is_directory(ec)) {
                    if (it->path().filename() == "crow-build")
                        it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(ec))
                    continue;
                std::string name = it->path().filename().string();
                if (name != "CMakeLists.txt" && it->path().extension() != ".cmake")
                    continue;
                std::istringstream in(read_file(it->path()));
                std::string line, out;
                bool changed = false;
                while (std::getline(in, line)) {
                    size_t start = line.find_first_not_of(" \t");
                    if (start != std::string::npos && line[start] != '#') {
                        std::string low = line;
                        for (char &c : low)
                            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        if (low.find("cmake_policy") != std::string::npos &&
                            low.find("set") != std::string::npos &&
                            low.find("cmp") != std::string::npos &&
                            low.find("old") != std::string::npos) {
                            out += "# " + line + "\n";
                            changed = true;
                            continue;
                        }
                    }
                    out += line + "\n";
                }
                if (changed) {
                    write_file(it->path(), out);
                    any_patched = true;
                }
            }
            return any_patched;
        }

        bool harvest_static_libs(const fs::path &root, const fs::path &prefix)
        {
            bool harvested = false;
            fs::create_directories(prefix / "lib");
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(root, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (!it->is_regular_file(ec))
                    continue;
                if (it->path().generic_string().find("crow-build") != std::string::npos)
                    continue;
                if (is_static_lib_file(it->path())) {
                    fs::path dst = prefix / "lib" / it->path().filename();
                    if (fs::exists(dst, ec)) {
                        fs::permissions(dst, fs::perms::owner_write, fs::perm_options::add, ec);
                        fs::remove(dst, ec);
                    }
                    ec.clear();
                    fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        fs::permissions(dst, fs::perms::owner_write, fs::perm_options::add, ec);
                        harvested = true;
                    }
                }
            }
            return harvested;
        }

    }

    void build_one(const Dependency &dep, const std::string &system, const fs::path &work,
                   const fs::path &prefix, const std::vector<fs::path> &earlier,
                   const std::string &cc, const std::string &toolchain_file,
                   const BuildConfig &build_cfg, bool release, Steps &steps, unsigned int jobs)
    {
        unsigned int effective_jobs = jobs > 0 ? jobs : std::thread::hardware_concurrency();
        if (effective_jobs == 0)
            effective_jobs = 4;
        std::string what = "building " + dep.name;
        std::string to = prefix.generic_string();
        std::string paths, cpp, ld, pc_paths;
        for (const auto &p : earlier) {
            paths += (paths.empty() ? "" : ";") + p.generic_string();
            cpp += "-I\"" + p.generic_string() + "/include\" ";
            ld += "-L\"" + p.generic_string() + "/lib\" ";
            pc_paths += (pc_paths.empty() ? "" : ":") + (p / "lib" / "pkgconfig").generic_string();
        }
        auto add = [](Command &c, const std::vector<std::string> &more) {
            c.argv.insert(c.argv.end(), more.begin(), more.end());
        };

        if (system == "sources") {
            build_sources(dep, work, prefix, earlier, cc, release, steps, effective_jobs);
            return;
        }

        if (system == "custom") {
            if (dep.build_command.empty())
                throw Error("dependency '" + dep.name +
                            "': 'build-system = \"custom\"' requires 'build-command'");
            auto subst = [&](std::string s) {
                for (const auto &[k, v] : std::vector<std::pair<std::string, std::string>>{
                         {"{prefix}", to},
                         {"{src}", work.generic_string()},
                         {"{jobs}", std::to_string(effective_jobs)}}) {
                    for (size_t pos = 0; (pos = s.find(k, pos)) != std::string::npos;) {
                        s.replace(pos, k.size(), v);
                        pos += v.size();
                    }
                }
                return s;
            };
            std::vector<std::string> argv;
            argv.reserve(dep.build_command.size());
            for (const auto &arg : dep.build_command)
                argv.push_back(subst(arg));
            std::map<std::string, std::string> env = {
                {"CROW_PREFIX", to},
                {"CROW_SRC", work.generic_string()},
                {"CROW_JOBS", std::to_string(effective_jobs)}};
            steps.phase(Phase::build);
            steps.run(Command{std::move(argv), work, std::move(env)}, what);
            if (!has_static_libs(prefix)) {
                fs::create_directories(prefix / "lib");
                std::error_code ec;
                for (fs::recursive_directory_iterator
                         it(work, fs::directory_options::skip_permission_denied, ec),
                     end;
                     it != end; it.increment(ec)) {
                    if (ec) {
                        ec.clear();
                        continue;
                    }
                    if (!it->is_regular_file(ec))
                        continue;
                    if (it->path().generic_string().find("crow-build") != std::string::npos)
                        continue;
                    if (is_static_lib_file(it->path()))
                        fs::copy_file(it->path(), prefix / "lib" / it->path().filename(),
                                      fs::copy_options::overwrite_existing);
                }
            }
            if (!has_headers(prefix / "include"))
                install_headers(work, prefix);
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
                 "-DCMAKE_INSTALL_LIBDIR=lib", "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_STATIC_LIBS=ON",
                 "-DBUILD_TESTING=OFF", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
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
            bool patched_policies = false;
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
                    if (!patched_policies && round < 8 && patch_old_cmake_policies(work, output)) {
                        patched_policies = true;
                        remove_tree(build);
                        write_cmake_api_query(build);
                        continue;
                    }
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
                    for (const auto &kv : string_static_switches(build / "CMakeCache.txt", keep))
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
            Command compile{{"cmake", "--build", build.generic_string(), "--parallel",
                             std::to_string(effective_jobs)},
                            {},
                            {}};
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
            std::map<std::string, std::string> menv =
                platform::meson_environment(cc != platform::default_compiler() ? cc : "");
            std::string cxx = resolve_cxx_for_cc(cc);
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
            add(setup, platform::meson_setup_args());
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
            for (const auto &arg : dep.configure_args) {
                if (arg.rfind("-D", 0) == 0) {
                    size_t eq = arg.find('=');
                    keep.insert(eq == std::string::npos ? arg.substr(2) : arg.substr(2, eq - 2));
                }
            }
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
            Command compile{{"meson", "compile", "-C", build.generic_string(), "-j",
                             std::to_string(effective_jobs)},
                            {},
                            menv};
            add(compile, dep.build_args);
            steps.run(compile, what);
            steps.phase(Phase::install);
            Command minstall{{"meson", "install", "-C", build.generic_string()}, {}, menv};
            std::string install_out;
            int install_code = steps.attempt(minstall, install_out);
            if (install_code != 0 || !has_static_libs(prefix)) {
                std::string tjson =
                    capture({{"meson", "introspect", "--targets", build.generic_string()}, {}, {}});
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

        if (system == "perl-configure") {
            std::string script = read_file(work / "Configure");
            Command cfg{{"perl", "Configure", "--prefix=" + to}, work, {}};
            if (platform::os_name() == "windows" && script.find("VC-WIN64A") != std::string::npos) {
                cfg.argv.push_back(sizeof(void *) == 8 ? "VC-WIN64A" : "VC-WIN32");
                cfg.argv.push_back("no-asm");
            }
            if (script.find("--libdir") != std::string::npos)
                cfg.argv.push_back("--libdir=lib");
            if (script.find("no-shared") != std::string::npos)
                cfg.argv.push_back("no-shared");
            if (script.find("no-tests") != std::string::npos)
                cfg.argv.push_back("no-tests");
            if (script.find("no-docs") != std::string::npos)
                cfg.argv.push_back("no-docs");
            add(cfg, dep.configure_args);
            steps.phase(Phase::configure);
            steps.run(cfg, what + " (configure)");
            steps.configured();
            std::string makefile =
                fs::exists(work / "Makefile") ? read_file(work / "Makefile") : "";
            steps.phase(Phase::build);
            Command build =
                platform::os_name() == "windows"
                    ? Command{{"nmake"}, work, {}}
                    : Command{{platform::unix_tool("make"), "-j" + std::to_string(effective_jobs)},
                              work,
                              {}};
            if (makefile.find("build_libs:") != std::string::npos)
                build.argv.push_back("build_libs");
            add(build, dep.build_args);
            steps.run(build, what);
            steps.phase(Phase::install);
            std::string install_target =
                makefile.find("install_dev:") != std::string::npos ? "install_dev" : "install";
            Command install_cmd =
                platform::os_name() == "windows"
                    ? Command{{"nmake", install_target}, work, {}}
                    : Command{{platform::unix_tool("make"), install_target}, work, {}};
            std::string install_out;
            int install_code = steps.attempt(install_cmd, install_out);
            if (install_code != 0 || !has_static_libs(prefix)) {
                bool harvested = false;
                fs::create_directories(prefix / "lib");
                std::error_code ec;
                for (fs::recursive_directory_iterator
                         it(work, fs::directory_options::skip_permission_denied, ec),
                     end;
                     it != end; it.increment(ec)) {
                    if (ec) {
                        ec.clear();
                        continue;
                    }
                    if (!it->is_regular_file(ec))
                        continue;
                    if (is_static_lib_file(it->path())) {
                        fs::copy_file(it->path(), prefix / "lib" / it->path().filename(),
                                      fs::copy_options::overwrite_existing);
                        harvested = true;
                    }
                }
                if (!has_headers(prefix / "include"))
                    install_headers(work, prefix);
                if (install_code != 0 && !harvested && !has_static_libs(prefix))
                    steps.fail(install_cmd, what + " (install)");
            }
            return;
        }

        if (system == "b2") {
            steps.phase(Phase::configure);
            Command boot =
                platform::os_name() == "windows"
                    ? Command{{"cmd", "/c", "bootstrap.bat"}, work, {}}
                    : Command{{platform::unix_tool("sh"), "./bootstrap.sh", "--prefix=" + to},
                              work,
                              {}};
            steps.run(boot, what + " (bootstrap)");
            steps.configured();
            steps.phase(Phase::build);
            std::string b2_bin = platform::os_name() == "windows" ? (work / "b2.exe").string()
                                                                  : (work / "b2").string();
            Command build{{b2_bin, "-j" + std::to_string(effective_jobs), "--prefix=" + to,
                           "link=static", std::string("variant=") + (release ? "release" : "debug"),
                           "--layout=system"},
                          work,
                          {}};
            if (platform::os_name() == "windows")
                build.argv.push_back("runtime-link=static");
            add(build, dep.configure_args);
            add(build, dep.build_args);
            build.argv.push_back("install");
            steps.run(build, what);
            return;
        }

        if (system == "xmake") {
            Command cfg{{"xmake", "f", "-m", release ? "release" : "debug", "-k", "static", "-y"},
                        work,
                        {}};
            add(cfg, dep.configure_args);
            steps.phase(Phase::configure);
            steps.run(cfg, what + " (configure)");
            steps.configured();
            steps.phase(Phase::build);
            Command build{{"xmake", "-j", std::to_string(effective_jobs)}, work, {}};
            add(build, dep.build_args);
            steps.run(build, what);
            steps.phase(Phase::install);
            Command install_cmd{{"xmake", "install", "-o", to}, work, {}};
            std::string install_out;
            if (steps.attempt(install_cmd, install_out) != 0 || !has_static_libs(prefix)) {
                bool harvested = harvest_static_libs(work, prefix);
                if (!has_headers(prefix / "include"))
                    install_headers(work, prefix);
                if (!harvested && !has_static_libs(prefix))
                    steps.fail(install_cmd, what + " (install)");
            }
            return;
        }

        if (system == "bazel") {
            steps.phase(Phase::build);
            Command build{{"bazel", "build", "-c", release ? "opt" : "dbg",
                           "--jobs=" + std::to_string(effective_jobs), "//..."},
                          work,
                          {}};
            add(build, dep.configure_args);
            add(build, dep.build_args);
            steps.run(build, what);
            steps.phase(Phase::install);
            fs::path bin_dir = fs::is_directory(work / "bazel-bin") ? (work / "bazel-bin") : work;
            std::error_code ec;
            fs::path canon_bin = fs::weakly_canonical(bin_dir, ec);
            harvest_static_libs(ec ? bin_dir : canon_bin, prefix);
            if (!has_headers(prefix / "include"))
                install_headers(work, prefix);
            return;
        }

        if (system == "scons") {
            steps.phase(Phase::build);
            Command build{{"scons", "-j", std::to_string(effective_jobs)}, work, {}};
            add(build, dep.configure_args);
            add(build, dep.build_args);
            steps.run(build, what);
            steps.phase(Phase::install);
            harvest_static_libs(work, prefix);
            if (!has_headers(prefix / "include"))
                install_headers(work, prefix);
            return;
        }

        if (system == "premake") {
            bool has_p5 = fs::exists(work / "premake5.lua");
            Command cfg = has_p5 ? Command{{"premake5", "gmake2"}, work, {}}
                                 : Command{{"premake4", "gmake"}, work, {}};
            add(cfg, dep.configure_args);
            steps.phase(Phase::configure);
            steps.run(cfg, what + " (configure)");
            steps.configured();
            steps.phase(Phase::build);
            Command build{
                {platform::unix_tool("make"), "-j" + std::to_string(effective_jobs)}, work, {}};
            add(build, dep.build_args);
            steps.run(build, what);
            steps.phase(Phase::install);
            harvest_static_libs(work, prefix);
            if (!has_headers(prefix / "include"))
                install_headers(work, prefix);
            return;
        }

        if ((to + paths).find('$') != std::string::npos)
            throw Error(what + " failed: Make and Autotools cannot build under a path "
                               "containing '$'; move the project");

        std::map<std::string, std::string> env = platform::unix_environment();
        env["CPPFLAGS"] = cpp;
        env["LDFLAGS"] = ld;
        env["CFLAGS"] = release ? "-O2" : "-g -O0";
        env["CXXFLAGS"] = release ? "-O2" : "-g -O0";
        if (!pc_paths.empty())
            env["PKG_CONFIG_PATH"] = pc_paths;
        std::string cxx = resolve_cxx_for_cc(cc);
        std::vector<std::string> tools = {"CC=" + cc, "CXX=" + cxx, "AR=" + platform::archiver(),
                                          "RANLIB=" + platform::ranlib()};

        if (system == "autotools") {
            if (!fs::exists(work / "configure")) {
                std::string gen = fs::exists(work / "autogen.sh")     ? "./autogen.sh"
                                  : fs::exists(work / "bootstrap.sh") ? "./bootstrap.sh"
                                                                      : "autoreconf -fi";
                auto gen_env = env;
                gen_env["NOCONFIGURE"] = "1";
                steps.run({{platform::unix_tool("sh"), "-c", gen}, work, gen_env},
                          what + " (autoreconf)");
            }
            std::string cfg_script =
                fs::exists(work / "configure") ? read_file(work / "configure") : "";
            Command configure{
                {platform::unix_tool("sh"), "./configure", "--prefix=" + to}, work, env};
            if (cfg_script.find("enable-static") != std::string::npos)
                configure.argv.push_back("--enable-static");
            if (cfg_script.find("disable-shared") != std::string::npos ||
                cfg_script.find("enable-shared") != std::string::npos)
                configure.argv.push_back("--disable-shared");
            if (cfg_script.find("disable-dependency-tracking") != std::string::npos)
                configure.argv.push_back("--disable-dependency-tracking");
            if (cfg_script.find("disable-docs") != std::string::npos)
                configure.argv.push_back("--disable-docs");
            else if (cfg_script.find("disable-doc") != std::string::npos)
                configure.argv.push_back("--disable-doc");
            if (cfg_script.find("disable-examples") != std::string::npos)
                configure.argv.push_back("--disable-examples");
            if (cfg_script.find("disable-tests") != std::string::npos)
                configure.argv.push_back("--disable-tests");
            if (cfg_script.find("lt_cv_deplibs_check_method") != std::string::npos)
                configure.argv.push_back("lt_cv_deplibs_check_method=pass_all");
            if (!build_cfg.target_triple.empty())
                configure.argv.push_back("--host=" + build_cfg.target_triple);
            add(configure, tools);
            if (std::string linker = platform::linker(); !linker.empty())
                configure.argv.push_back("LD=" + linker);
            if (std::string nm_tool = platform::nm(); !nm_tool.empty())
                configure.argv.push_back("NM=" + nm_tool);
            add(configure, dep.configure_args);
            steps.phase(Phase::configure);
            steps.run(configure, what + " (configure)");
            steps.configured();
            steps.phase(Phase::build);
        }

        auto harvest_work = [&]() -> bool {
            bool harvested = false;
            fs::create_directories(prefix / "lib");
            std::error_code ec;
            for (fs::recursive_directory_iterator
                     it(work, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (!it->is_regular_file(ec))
                    continue;
                if (it->path().generic_string().find("crow-build") != std::string::npos)
                    continue;
                if (is_static_lib_file(it->path())) {
                    fs::path dst = prefix / "lib" / it->path().filename();
                    if (fs::exists(dst, ec)) {
                        fs::permissions(dst, fs::perms::owner_write, fs::perm_options::add, ec);
                        fs::remove(dst, ec);
                    }
                    ec.clear();
                    fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, ec);
                    if (!ec) {
                        fs::permissions(dst, fs::perms::owner_write, fs::perm_options::add, ec);
                        harvested = true;
                    }
                }
            }
            return harvested;
        };

        std::string make_bin = platform::unix_tool("make");
        if (system == "make" && fs::exists(work / "BSDmakefile") &&
            !fs::exists(work / "GNUmakefile") && !fs::exists(work / "Makefile")) {
            std::string bmake_out;
            if (run_piped({{"bmake", "-V", "MAKE"}, work, env},
                          [&](const std::string &chunk) { bmake_out += chunk; }) == 0)
                make_bin = "bmake";
        }
        Command make{{make_bin, "-j" + std::to_string(effective_jobs)}, work, env};
        if (system == "make") {
            add(make, tools);
            add(make, dep.configure_args);
        }
        Command install = make;
        add(make, dep.build_args);
        std::string make_out;
        if (steps.attempt(make, make_out) != 0) {
            if (harvest_work()) {
                if (!has_headers(prefix / "include"))
                    install_headers(work, prefix);
                return;
            }
            if ((system == "make" || system == "autotools") && dep.build_system.empty() &&
                !collect_c_sources(work).empty()) {
                build_sources(dep, work, prefix, earlier, cc, release, steps, effective_jobs);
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
            if (harvest_work()) {
                if (!has_headers(prefix / "include"))
                    install_headers(work, prefix);
                return;
            }
            if (install_code != 0)
                steps.fail(install, what + " (install; set build-args if this Makefile differs)");
        }
    }

}
