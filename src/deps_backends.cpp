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
                throw Error("dependency '" + dep.name + "': no compilable .c files found");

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

            std::string ninja =
                "cc = " + ninja_dollars(platform::command_line({{cc}, {}, {}})) + "\n";
            ninja += "ar = " + platform::archiver() + "\n";
            ninja += "cflags = " + cflags + "\n\n";
            ninja += "rule cc\n  command = $cc $cflags -c $in -o $out\n"
                     "  description = Compiling $in\n";
            ninja += "rule archive\n  command = $ar rcs $out $in\n"
                     "  description = Archiving $out\n\n";

            std::string objects;
            for (size_t i = 0; i < srcs.size(); ++i) {
                std::string obj = (build / ("obj_" + std::to_string(i) + ".obj")).generic_string();
                ninja += "build " + ninja_escape(obj) + ": cc " +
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
            std::map<std::string, std::string> menv;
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
            if (std::string linker = platform::linker(); !linker.empty())
                configure.argv.push_back("LD=" + linker);
            add(configure, dep.configure_args);
            steps.phase(Phase::configure);
            steps.run(configure, what + " (configure)");
            steps.configured();
            steps.phase(Phase::build);
        }

        Command make{
            {platform::unix_tool("make"), "-j" + std::to_string(effective_jobs)}, work, env};
        if (system == "make") {
            add(make, tools);
            add(make, dep.configure_args);
        }
        Command install = make;
        add(make, dep.build_args);
        std::string make_out;
        if (steps.attempt(make, make_out) != 0) {
            if (system == "make" && dep.build_system.empty() && !collect_c_sources(work).empty()) {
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
                    fs::copy_file(it->path(), prefix / "lib" / it->path().filename(),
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
                steps.fail(install, what + " (install; set build-args if this Makefile differs)");
        }
    }

}
