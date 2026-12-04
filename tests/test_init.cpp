#include "init.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static fs::path fresh(const std::string &name)
{
    fs::path dir = fs::temp_directory_path() / "crow tests" / name;
    fs::remove_all(dir);
    return dir;
}

TEST_CASE("init creates a program in a path with spaces")
{
    fs::path dir = fresh("my app");
    init_project(dir, "app", false);
    CHECK(read_file(dir / "crow.toml").find("type = \"bin\"") != std::string::npos);
    CHECK(read_file(dir / "crow.toml").find("c-standard = \"c17\"") != std::string::npos);
    CHECK(fs::exists(dir / "src" / "main.c"));
    CHECK(read_file(dir / ".gitignore").find("target/") != std::string::npos);
}

TEST_CASE("init --lib creates a source and header")
{
    fs::path dir = fresh("lib");
    init_project(dir, "mylib", true);
    CHECK(fs::exists(dir / "src" / "lib.c"));
    CHECK(fs::exists(dir / "include" / "mylib.h"));
}

TEST_CASE("init never overwrites files")
{
    fs::path dir = fresh("keep");
    write_file(dir / "src" / "main.c", "mine");
    init_project(dir, "keep", false);
    CHECK(read_file(dir / "src" / "main.c") == "mine");
    CHECK_THROWS_AS(init_project(dir, "keep", false), Error);
}

TEST_CASE("init rejects names that are not safe file names")
{
    CHECK_THROWS_AS(init_project(fresh("bad"), "../x", false), Error);
    CHECK_THROWS_AS(init_project(fresh("bad"), "a\"b", false), Error);
}
