#include "build.hpp"
#include "init.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static fs::path root(const std::string &name)
{
    fs::path dir = fs::temp_directory_path() / "crow tests" / "review" / name;
    remove_tree(dir);
    fs::create_directories(dir);
    return dir;
}

static fs::path repo(const fs::path &dir, const std::string &file, const std::string &text)
{
    write_file(dir / "one.c", "int one_value(void) { return 7; }\n");
    write_file(dir / "one.h", "int one_value(void);\n");
    write_file(dir / file, text);
    for (std::vector<std::string> args : {std::vector<std::string>{"init", "-q"},
                                          {"add", "-A"},
                                          {"commit", "-qm", "c"},
                                          {"tag", "v1"}}) {
        std::vector<std::string> argv = {"git", "-c", "user.name=t", "-c",
                                         "user.email=t@t.invalid"};
        argv.insert(argv.end(), args.begin(), args.end());
        capture({argv, dir, {}});
    }
    return dir;
}

static void app(const fs::path &dir, const fs::path &library, const std::string &tag)
{
    init_project(dir, "app", false);
    write_file(dir / "crow.toml", read_file(dir / "crow.toml") + "\n[dependencies.one]\ngit = '" +
                                      library.generic_string() + "'\ntag = \"" + tag + "\"\n");
    write_file(dir / "src" / "main.c",
               "#include <one.h>\nint main(void) { return one_value(); }\n");
}

static const char *static_lib =
    "cmake_minimum_required(VERSION 3.20)\nproject(one C)\nadd_library(one STATIC one.c)\n"
    "install(TARGETS one DESTINATION lib)\ninstall(FILES one.h DESTINATION include)\n";

static std::string failure(const fs::path &dir)
{
    try {
        build_project(dir, false);
    } catch (const Error &e) {
        return e.what();
    }
    return "";
}

TEST_CASE("non-ASCII paths work for dependencies")
{
    fs::path base = root("jos\xc3\xa9");
    platform::set_environment("CROW_CACHE", (base / "cach\xc3\xa9").string());
    app(base / "app", repo(base / "lib", "CMakeLists.txt", static_lib), "v1");
    CHECK(failure(base / "app") == "");
    int entries = 0;
    for (const auto &entry : fs::directory_iterator(base))
        entries += entry.is_directory();
    CHECK(entries == 3);
}

TEST_CASE("import libraries are not linked")
{
    fs::path base = root("shared");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    std::string lists =
        "cmake_minimum_required(VERSION 3.20)\nproject(one C)\n"
        "add_library(one SHARED one.c)\nset_target_properties(one PROPERTIES "
        "WINDOWS_EXPORT_ALL_SYMBOLS ON)\nadd_library(onestatic STATIC one.c)\n"
        "install(TARGETS one onestatic ARCHIVE DESTINATION lib RUNTIME DESTINATION bin)\n"
        "install(FILES one.h DESTINATION include)\n";
    app(base / "app", repo(base / "lib", "CMakeLists.txt", lists), "v1");
    CHECK(failure(base / "app") == "");
    fs::path exe = base / "app" / "target" / "debug" / ("app" + platform::exe_suffix());
    CHECK(run({{exe.string()}, {}, {}}, fs::path()) == 7);
}

TEST_CASE("a $ in the path is refused for Make dependencies before anything is installed")
{
    fs::path base = root("p $x");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    app(base / "app", repo(base / "lib", "Makefile", "all:\ninstall:\n"), "v1");
    CHECK(failure(base / "app").find("'$'") != std::string::npos);
    CHECK_FALSE(fs::exists(base.parent_path() / "p "));
}

TEST_CASE("a mistyped tag names the dependency and the log")
{
    fs::path base = root("typo");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    app(base / "app", repo(base / "lib", "CMakeLists.txt", static_lib), "v9");
    std::string message = failure(base / "app");
    CHECK(message.find("fetching one") != std::string::npos);
    CHECK(message.find("v9") != std::string::npos);
    CHECK(message.find("Log:") != std::string::npos);
}

TEST_CASE("another run's partial download is left alone")
{
    fs::path base = root("parallel");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    write_file(base / "cache" / "one.partial" / "busy", "x");
    app(base / "app", repo(base / "lib", "CMakeLists.txt", static_lib), "v1");
    CHECK(failure(base / "app") == "");
    CHECK(fs::exists(base / "cache" / "one.partial" / "busy"));
}

TEST_CASE("headers and timed lines are colored")
{
    CHECK(paint("[add] zlib", true).find("\x1b[1m") == 0);
    CHECK(paint("  Done (in 0.1s)", true).find("\x1b[32m") != std::string::npos);
    CHECK(paint("  Failed (in 0.1s)", true).find("\x1b[31m") != std::string::npos);
    CHECK(paint("error: x", true).find("\x1b[31m") == 0);
    CHECK(paint("  Recorded", true).find("\x1b[36m") != std::string::npos);
    CHECK(paint("[add] zlib", false) == "[add] zlib");
}

TEST_CASE("a library with only headers is used without a build step")
{
    fs::path base = root("headers");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    app(base / "app", repo(base / "lib", "README", "x"), "v1");
    write_file(base / "app" / "src" / "main.c",
               "#include <one.h>\nint one_value(void) { return 5; }\n"
               "int main(void) { return one_value(); }\n");
    CHECK(failure(base / "app") == "");
    fs::path exe = base / "app" / "target" / "debug" / ("app" + platform::exe_suffix());
    CHECK(run({{exe.string()}, {}, {}}, fs::path()) == 5);
}

TEST_CASE("header-only can be forced when the library also has a build file")
{
    fs::path base = root("forced");
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    app(base / "app", repo(base / "lib", "Makefile", "all:\n\tfalse\n"), "v1");
    write_file(base / "app" / "crow.toml",
               read_file(base / "app" / "crow.toml") + "build-system = \"none\"\n");
    write_file(base / "app" / "src" / "main.c", "#include <one.h>\nint main(void) { return 0; }\n");
    CHECK(failure(base / "app") == "");
}
