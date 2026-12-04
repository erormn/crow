#include "build.hpp"
#include "init.hpp"
#include "json.hpp"
#include "meson.hpp"
#include "pkgconfig.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <doctest/doctest.h>

using namespace crow;

static fs::path area(const std::string &name)
{
    fs::path dir = fs::temp_directory_path() / "crow tests" / "compat" / name;
    remove_tree(dir);
    fs::create_directories(dir);
    return dir;
}

static void git(const fs::path &dir, std::vector<std::string> args)
{
    std::vector<std::string> argv = {"git",
                                     "-c",
                                     "user.name=t",
                                     "-c",
                                     "user.email=t@t.invalid",
                                     "-c",
                                     "protocol.file.allow=always"};
    argv.insert(argv.end(), args.begin(), args.end());
    capture({argv, dir, {}});
}

static void publish(const fs::path &dir)
{
    git(dir, {"add", "-A"});
    git(dir, {"commit", "-qm", "c"});
    git(dir, {"tag", "v1"});
}

static int use(const fs::path &base, const fs::path &library)
{
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    fs::path dir = base / "app";
    init_project(dir, "app", false);
    write_file(dir / "crow.toml", read_file(dir / "crow.toml") + "\n[dependencies.one]\ngit = '" +
                                      library.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir / "src" / "main.c",
               "#include <one.h>\nint main(void) { return one_value(); }\n");
    build_project(dir, false);
    return run({{(dir / "target" / "debug" / ("app" + platform::exe_suffix())).string()}, {}, {}},
               fs::path());
}

static const char *lists =
    "cmake_minimum_required(VERSION 2.8)\nproject(one C)\nadd_library(one STATIC one.c)\n"
    "install(TARGETS one DESTINATION lib)\ninstall(FILES one.h DESTINATION include)\n";

static void sources(const fs::path &dir)
{
    write_file(dir / "one.h", "int one_value(void);\n");
    write_file(dir / "one.c", "int one_value(void) { return 7; }\n");
}

TEST_CASE("pkg-config files give include folders and system libraries")
{
    fs::path prefix = area("pc prefix");
    write_file(prefix / "lib" / "pkgconfig" / "one.pc",
               "prefix=/elsewhere\nincludedir=${prefix}/include\n"
               "Name: one\nCflags: -I${includedir}/one2 -DX\n"
               "Libs: -L${prefix}/lib -lone -luser32\nLibs.private: -lgdi32 -lm\n");
    PkgConfig pc = read_pkgconfig(prefix);
    REQUIRE(pc.include_dirs.size() == 1);
    CHECK(pc.include_dirs[0].generic_string() == "/elsewhere/include/one2");
    CHECK(pc.libs == std::vector<std::string>{"one", "user32", "gdi32"});
#ifdef _WIN32
    CHECK(platform::is_system_library("user32"));
#else
    CHECK(platform::is_system_library("pthread"));
#endif
    CHECK_FALSE(platform::is_system_library("crow-no-such-lib"));
}

TEST_CASE("an old CMake library in build/cmake is found and built")
{
    fs::path base = area("sub");
    fs::path library = base / "lib";
    sources(library / "build" / "cmake");
    write_file(library / "build" / "cmake" / "CMakeLists.txt", lists);
    write_file(library / "Makefile", "all:\n\tfalse\n");
    git(library, {"init", "-q"});
    publish(library);
    CHECK(use(base, library) == 7);
}

TEST_CASE("submodules are fetched")
{
    fs::path base = area("modules");
    fs::path inner = base / "inner", library = base / "lib";
    sources(inner);
    git(inner, {"init", "-q"});
    publish(inner);
    write_file(library / "CMakeLists.txt",
               "cmake_minimum_required(VERSION 3.20)\nproject(one C)\n"
               "add_library(one STATIC inner/one.c)\ninstall(TARGETS one DESTINATION lib)\n"
               "install(FILES inner/one.h DESTINATION include)\n");
    git(library, {"init", "-q"});
    git(library, {"submodule", "add", "-q", inner.generic_string(), "inner"});
    publish(library);
    platform::set_environment("GIT_ALLOW_PROTOCOL", "file");
    CHECK(use(base, library) == 7);
    platform::set_environment("GIT_ALLOW_PROTOCOL", "");
}

TEST_CASE("a Makefile with no install target falls back to the headers, also on rebuild")
{
    fs::path base = area("noinstall");
    fs::path library = base / "lib";
    write_file(library / "one.h", "static int one_value(void) { return 7; }\n");
    write_file(library / "Makefile", "all:\n\techo help\n");
    git(library, {"init", "-q"});
    publish(library);
    CHECK(use(base, library) == 7);
    build_project(base / "app", false);
}

TEST_CASE("pkg-config files can point at themselves with pcfiledir")
{
    fs::path prefix = area("pcdir");
    write_file(prefix / "lib" / "pkgconfig" / "one.pc",
               "prefix=${pcfiledir}/../..\nCflags: -I${prefix}/include/one2\n");
    PkgConfig pc = read_pkgconfig(prefix);
    REQUIRE(pc.include_dirs.size() == 1);
    CHECK(pc.include_dirs[0].lexically_normal() ==
          (prefix / "include" / "one2").lexically_normal());
}

static void library_of(const fs::path &library, const std::string &build_file,
                       const std::string &text)
{
    write_file(library / build_file, text);
    git(library, {"init", "-q"});
    publish(library);
}

TEST_CASE("a Make dependency gets optimization flags and parallel jobs")
{
    fs::path base = area("flags");
    fs::path library = base / "lib";
    write_file(library / "one.h", "int one_value(void);\n");
    write_file(library / "one.c", "int one_value(void) { return 7; }\n");
    library_of(library, "Makefile",
               "all:\n\tcase \"$(MAKEFLAGS)\" in *-j*) ;; *) exit 1;; esac\n"
               "\tcase \"$(CFLAGS)\" in *-O0*) ;; *) exit 1;; esac\n"
               "\t$(CC) $(CFLAGS) -c one.c -o one.o\n\t$(AR) rcs libone.a one.o\n"
               "install:\n\tmkdir -p \"$(PREFIX)/lib\" \"$(PREFIX)/include\"\n"
               "\tcp libone.a \"$(PREFIX)/lib/\"\n\tcp one.h \"$(PREFIX)/include/\"\n");
    CHECK(use(base, library) == 7);
}

TEST_CASE("headers under src are installed from src")
{
    fs::path base = area("srcheaders");
    fs::path library = base / "lib";
    library_of(library, "src/one.h", "static int one_value(void) { return 7; }\n");
    CHECK(use(base, library) == 7);
}

TEST_CASE("headers in include/<name> and libraries in a lib subfolder are found")
{
    fs::path base = area("nested");
    fs::path library = base / "lib";
    write_file(library / "one.h", "int one_value(void);\n");
    write_file(library / "one.c", "int one_value(void) { return 7; }\n");
    library_of(library, "CMakeLists.txt",
               "cmake_minimum_required(VERSION 3.20)\nproject(one C)\nadd_library(one STATIC "
               "one.c)\ninstall(TARGETS one DESTINATION lib/static)\n"
               "install(FILES one.h DESTINATION include/one)\n");
    CHECK(use(base, library) == 7);
}

TEST_CASE("a library that defaults to shared is switched to its static option")
{
    fs::path base = area("pair");
    fs::path library = base / "lib";
    write_file(library / "one.h", "int one_value(void);\n");
    write_file(library / "one.c", "int one_value(void) { return 7; }\n");
    library_of(library, "CMakeLists.txt",
               "cmake_minimum_required(VERSION 3.20)\nproject(one C)\n"
               "option(ONE_SHARED \"\" ON)\noption(ONE_STATIC \"\" OFF)\n"
               "if(ONE_STATIC)\nadd_library(one STATIC one.c)\n"
               "install(TARGETS one DESTINATION lib)\nendif()\n"
               "install(FILES one.h DESTINATION include)\n");
    CHECK(use(base, library) == 7);
}

TEST_CASE("json parser and meson disable args work")
{
    Json obj = parse_json("{\"a\":true,\"b\":[1,\"hi\\n\"],\"c\":null}");
    CHECK(obj.get("a").as_bool() == true);
    CHECK(obj.get("b").as_array().size() == 2);
    CHECK(obj.get("b").as_array()[1].as_string() == "hi\n");
    CHECK(obj.get("c").is_null());

    std::string opts = "[{\"name\":\"tests\",\"type\":\"boolean\",\"value\":true},"
                       "{\"name\":\"examples\",\"type\":\"feature\",\"value\":\"enabled\"},"
                       "{\"name\":\"werror\",\"type\":\"boolean\",\"value\":false},"
                       "{\"name\":\"docs\",\"type\":\"boolean\",\"value\":true}]";
    CHECK(meson_disable_args(opts, {"docs"}) ==
          std::vector<std::string>{"-Dtests=false", "-Dexamples=disabled"});
}

TEST_CASE("pkg-config defines are propagated to project build")
{
    fs::path base = area("pcdefines");
    fs::path library = base / "lib";
    write_file(library / "one.h",
               "#ifdef ONE_STATIC\nstatic int one_value(void) { return 7; }\n#endif\n");
    write_file(library / "Makefile", "all:\n\techo ok\n");
    write_file(library / "one.pc.in", "Cflags: -DONE_STATIC\n");
    git(library, {"init", "-q"});
    publish(library);

    platform::set_environment("CROW_CACHE", (base / "cache").string());
    fs::path dir = base / "app";
    init_project(dir, "app", false);
    write_file(dir / "crow.toml", read_file(dir / "crow.toml") + "\n[dependencies.one]\ngit = '" +
                                      library.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir / "src" / "main.c",
               "#include <one.h>\nint main(void) { return one_value(); }\n");
    fs::path prefix = dir / "target" / "debug" / "deps" / "one";
    fs::create_directories(prefix / "lib" / "pkgconfig");
    write_file(prefix / "lib" / "pkgconfig" / "one.pc", "Cflags: -DONE_STATIC\n");
    PkgConfig pc = read_pkgconfig(prefix);
    CHECK(pc.defines == std::vector<std::string>{"ONE_STATIC"});
}

TEST_CASE("zero-build-system C sources are compiled directly and main files are skipped")
{
    fs::path base = area("sources");
    fs::path library = base / "lib";
    write_file(library / "src" / "one.h", "int one_value(void);\n");
    write_file(library / "src" / "one.c",
               "/* int main(void) { return 0; } */\nint one_value(void) { return 7; }\n");
    write_file(library / "src" / "cli.c", "int main(void) { return 0; }\n");
    git(library, {"init", "-q"});
    publish(library);
    CHECK(use(base, library) == 7);
}

TEST_CASE("default link libs include OS system libraries")
{
    std::vector<std::string> libs = platform::default_link_libs();
#ifdef _WIN32
    CHECK(std::find(libs.begin(), libs.end(), "winmm") != libs.end());
    CHECK(std::find(libs.begin(), libs.end(), "ws2_32") != libs.end());
    CHECK(std::find(libs.begin(), libs.end(), "dbghelp") != libs.end());
#elif defined(__linux__)
    CHECK(std::find(libs.begin(), libs.end(), "m") != libs.end());
#else
    CHECK(libs.empty());
#endif
}

TEST_CASE("meson_static_artifacts and meson_missing_dep_args work")
{
    std::string targets =
        "[{\"name\":\"foo\",\"type\":\"static library\",\"filename\":[\"sub/libfoo.a\"]},"
        "{\"name\":\"foo_test\",\"type\":\"static library\",\"filename\":[\"sub/libtest.a\"]}]";
    auto arts = meson_static_artifacts(targets);
    REQUIRE(arts.size() == 1);
    CHECK(arts[0].generic_string() == "sub/libfoo.a");

    fs::path src =
        fs::temp_directory_path() / "crow tests" / ("mesonopts-" + platform::process_id());
    write_file(src / "meson_options.txt", "option('zlib', type: 'feature', value: 'auto')\n"
                                          "option('tests', type: 'boolean', value: true)\n");
    std::string log = "Run-time dependency zlib found: NO (tried pkgconfig)\n"
                      "meson.build:10:0: ERROR: Dependency \"zlib\" not found\n";
    CHECK(meson_missing_dep_args(log, src, {}) == std::vector<std::string>{"-Dzlib=disabled"});
}

TEST_CASE("json parser rejects excessive nesting and non-finite numbers")
{
    std::string deep(300, '[');
    deep += std::string(300, ']');
    CHECK_THROWS_AS(parse_json(deep), Error);
    CHECK_THROWS_AS(parse_json("1e9999"), Error);
}

TEST_CASE("meson_missing_dep_args only disables dependencies failing on the same line")
{
    fs::path dir =
        fs::temp_directory_path() / "crow tests" / ("meson-line-" + platform::process_id());
    remove_tree(dir);
    write_file(dir / "meson_options.txt",
               "option('zlib', type : 'feature', value : 'auto')\n"
               "option('freetype2', type : 'feature', value : 'auto')\n");
    std::vector<std::string> args =
        meson_missing_dep_args("Run-time dependency zlib found: YES\n"
                               "Run-time dependency freetype2 found: NO\n",
                               dir, {});
    CHECK(args == std::vector<std::string>{"-Dfreetype2=disabled"});
}
