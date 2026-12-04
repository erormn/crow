#include "build.hpp"
#include "init.hpp"
#include "process.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static fs::path project(const std::string &name, bool lib)
{
    fs::path dir = fs::temp_directory_path() / "crow tests" / "a b $x" / name;
    fs::remove_all(dir);
    init_project(dir, name, lib);
    return dir;
}

TEST_CASE("a new program builds and runs from a path with spaces and $")
{
    fs::path dir = project("hello", false);
    build_project(dir, false);
    fs::path exe = dir / "target" / "debug" / "hello.exe";
    CHECK(capture({{exe.string()}, {}, {}}).find("Hello from hello") != std::string::npos);
}

TEST_CASE("release builds a library, and same-named sources do not collide")
{
    fs::path dir = project("mylib", true);
    write_file(dir / "src" / "a" / "x.c", "int a(void) { return 1; }\n");
    write_file(dir / "src" / "b" / "x.c", "int b(void) { return 2; }\n");
    build_project(dir, true);
    CHECK(fs::exists(dir / "target" / "release" / "mylib.lib"));
}

TEST_CASE("changing a header rebuilds")
{
    fs::path dir = project("hdr", false);
    write_file(dir / "include" / "v.h", "#define V 1\n");
    write_file(dir / "src" / "main.c", "#include <v.h>\nint main(void) { return V; }\n");
    build_project(dir, false);
    fs::path exe = dir / "target" / "debug" / "hdr.exe";
    CHECK(run({{exe.string()}, {}, {}}, {}) == 1);
    write_file(dir / "include" / "v.h", "#define V 2\n");
    fs::last_write_time(dir / "include" / "v.h",
                        fs::file_time_type::clock::now() + std::chrono::seconds(2));
    build_project(dir, false);
    CHECK(run({{exe.string()}, {}, {}}, {}) == 2);
}

TEST_CASE("a project without sources is an error")
{
    fs::path dir = project("empty", false);
    fs::remove(dir / "src" / "main.c");
    CHECK_THROWS_AS(build_project(dir, false), Error);
}
