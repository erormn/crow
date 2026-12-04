#include "build.hpp"
#include "init.hpp"
#include "pkgconfig.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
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
    return run({{(dir / "target" / "debug" / "app.exe").string()}, {}, {}}, fs::path());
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
    CHECK(platform::is_system_library("user32"));
    CHECK_FALSE(platform::is_system_library("z"));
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
