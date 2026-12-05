#include "build.hpp"
#include "init.hpp"
#include "platform/platform.hpp"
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
    fs::path exe = dir / "target" / "debug" / ("hello" + platform::exe_suffix());
    CHECK(capture({{exe.string()}, {}, {}}).find("Hello from hello") != std::string::npos);
}

TEST_CASE("release builds a library, and same-named sources do not collide")
{
    fs::path dir = project("mylib", true);
    write_file(dir / "src" / "a" / "x.c", "int a(void) { return 1; }\n");
    write_file(dir / "src" / "b" / "x.c", "int b(void) { return 2; }\n");
    build_project(dir, true);
    CHECK(fs::exists(dir / "target" / "release" / ("mylib" + platform::library_suffix())));
}

TEST_CASE("changing a header rebuilds")
{
    fs::path dir = project("hdr", false);
    write_file(dir / "include" / "v.h", "#define V 1\n");
    write_file(dir / "src" / "main.c", "#include <v.h>\nint main(void) { return V; }\n");
    build_project(dir, false);
    fs::path exe = dir / "target" / "debug" / ("hdr" + platform::exe_suffix());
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

TEST_CASE("compile_commands.json is generated on build")
{
    fs::path dir = project("compdb", false);
    build_project(dir, false);
    REQUIRE(fs::exists(dir / "compile_commands.json"));
    std::string json = read_file(dir / "compile_commands.json");
    CHECK(json.find("main.c") != std::string::npos);
}

TEST_CASE("shared type builds a shared library")
{
    fs::path dir = project("sharedlib", true);
    write_file(dir / "crow.toml", "[package]\nname = \"sharedlib\"\ntype = \"shared\"\n");
#ifdef _WIN32
    write_file(dir / "src" / "lib.c", "__declspec(dllexport) int api(void) { return 42; }\n");
#else
    write_file(dir / "src" / "lib.c", "int api(void) { return 42; }\n");
#endif
    fs::path out = build_project(dir, false);
    CHECK(out.filename() == ("sharedlib" + platform::shared_library_suffix()));
    CHECK(fs::exists(out));
}

TEST_CASE("build table supports globs, custom output, and post-build")
{
    fs::path dir = project("globbed", false);
    std::string out_name = "custom" + platform::exe_suffix();
    write_file(dir / "crow.toml", "[package]\nname = \"globbed\"\ntype = \"bin\"\n"
                                  "[build]\nsources = [\"extra/*.c\"]\ncflags = [\"-DVAL=9\"]\n"
                                  "output = \"" +
                                      out_name +
                                      "\"\n"
                                      "post-build = [\"cmake\", \"-E\", \"echo\", \"{output}\"]\n");
    write_file(dir / "extra" / "entry.c", "int main(void) { return VAL; }\n");
    fs::path out = build_project(dir, false);
    CHECK(out.filename() == out_name);
    CHECK(run({{out.string()}, {}, {}}, {}) == 9);
}

TEST_CASE("freestanding build compiles without default libs")
{
    fs::path dir = project("freestanding", true);
    write_file(dir / "crow.toml", "[package]\nname = \"freestanding\"\ntype = \"static\"\n"
                                  "[build]\ncflags = [\"-ffreestanding\", \"-nostdlib\"]\n");
    write_file(dir / "src" / "lib.c", "int kernel_main(void) { return 1; }\n");
    fs::path out = build_project(dir, false);
    CHECK(fs::exists(out));
}

TEST_CASE("custom type runs build.command")
{
    fs::path dir = project("custom", false);
    write_file(dir / "crow.toml", "[package]\nname = \"custom\"\ntype = \"custom\"\n"
                                  "[build]\ncommand = [\"cmake\", \"-E\", \"echo\", \"ok\"]\n");
    build_project(dir, false);
}

TEST_CASE("test_project builds and runs tests for lib and bin projects")
{
    fs::path lib_dir = project("testedlib", true);
    write_file(lib_dir / "src" / "lib.c", "int add_one(int x) { return x + 1; }\n");
    write_file(lib_dir / "tests" / "test_ok.c",
               "int add_one(int x);\nint main(void) { return add_one(1) == 2 ? 0 : 1; }\n");
    write_file(lib_dir / "tests" / "test_fail.c", "int main(void) { return 1; }\n");
    CHECK(test_project(lib_dir, false, false, "test_ok") == 0);
    CHECK(test_project(lib_dir, false, false) == 1);

    fs::path bin_dir = project("testedbin", false);
    write_file(bin_dir / "src" / "math.c", "int twice(int x) { return x * 2; }\n");
    write_file(bin_dir / "tests" / "test_math.c",
               "int twice(int x);\nint main(void) { return twice(3) == 6 ? 0 : 1; }\n");
    CHECK(test_project(bin_dir, false) == 0);
}

TEST_CASE("remove_tree deletes nested read-only files and returns count")
{
    fs::path dir = project("rm", false);
    fs::path nested = dir / "sub" / "ro.txt";
    write_file(nested, "hi");
    fs::permissions(nested, fs::perms::owner_write, fs::perm_options::remove);
    CHECK(remove_tree(dir / "does-not-exist") == 0);
    std::uintmax_t count = remove_tree(dir);
    CHECK(count >= 4);
    CHECK_FALSE(fs::exists(dir));
}

TEST_CASE("negated globs, build fields, target, profile, and path dependencies work")
{
    fs::path root = fs::temp_directory_path() / "crow tests" / ("flex-" + platform::process_id());
    remove_tree(root);

    fs::path local = root / "mylib";
    init_project(local, "mylib", true);
    write_file(local / "include" / "mylib.h", "int mylib_val(void);\n");
    write_file(local / "src" / "lib.c", "int mylib_val(void) { return 10; }\n");

    fs::path app = root / "app";
    init_project(app, "app", false);
    write_file(app / "crow.toml",
               "[package]\nname = \"app\"\ntype = \"bin\"\n"
               "[build]\nsources = [\"src/**/*.c\", \"!src/skip/*.c\", \"src/skip/keep.c\"]\n"
               "include-dirs = [\"inc\"]\ndefines = [\"BASE=5\"]\n"
               "[target." +
                   platform::os_name() +
                   "]\ndefines = [\"BONUS=2\"]\n"
                   "[profile.release]\nopt-level = \"2\"\n"
                   "[dependencies.mylib]\npath = \"../mylib\"\n");
    write_file(app / "inc" / "vals.h", "#define INC_OK 1\n");
    write_file(app / "src" / "skip" / "bad.c", "int bad_sym(void) { return 0; }\n");
    write_file(app / "src" / "skip" / "keep.c", "int keep_val(void) { return 3; }\n");
    write_file(app / "src" / "main.c",
               "#include <mylib.h>\n#include <vals.h>\nint keep_val(void);\n"
               "int main(void) { return mylib_val() + BASE + BONUS + keep_val() + INC_OK; }\n");

    fs::path exe = build_project(app, true);
    CHECK(run({{exe.string()}, {}, {}}, {}) == 21);
}

TEST_CASE("features toggle defines and optional path dependencies")
{
    fs::path root = fs::temp_directory_path() / "crow tests" / ("feat-" + platform::process_id());
    remove_tree(root);

    fs::path opt = root / "optlib";
    init_project(opt, "optlib", true);
    write_file(opt / "include" / "optlib.h", "int opt_val(void);\n");
    write_file(opt / "src" / "lib.c", "int opt_val(void) { return 10; }\n");

    fs::path app = root / "app";
    init_project(app, "app", false);
    write_file(app / "crow.toml",
               "[package]\nname = \"app\"\ntype = \"bin\"\n"
               "[dependencies.optlib]\npath = \"../optlib\"\noptional = true\n"
               "[features]\ndefault = [\"base\"]\nbase = []\nextra = [\"dep:optlib\"]\n"
               "[feature.base]\ndefines = [\"BASE_VAL=3\"]\n");
    write_file(app / "src" / "main.c", "#ifdef CROW_FEATURE_EXTRA\n#include <optlib.h>\n#endif\n"
                                       "int main(void) {\n"
                                       "  int v = 1;\n"
                                       "#ifdef BASE_VAL\n  v += BASE_VAL;\n#endif\n"
                                       "#ifdef CROW_FEATURE_EXTRA\n  v += opt_val();\n#endif\n"
                                       "  return v;\n}\n");

    fs::path exe_def = build_project(app, BuildOptions{});
    CHECK(run({{exe_def.string()}, {}, {}}, {}) == 4);

    BuildOptions no_def;
    no_def.no_default_features = true;
    fs::path exe_none = build_project(app, no_def);
    CHECK(run({{exe_none.string()}, {}, {}}, {}) == 1);

    BuildOptions with_extra;
    with_extra.features = {"extra"};
    fs::path exe_extra = build_project(app, with_extra);
    CHECK(run({{exe_extra.string()}, {}, {}}, {}) == 14);
}

TEST_CASE("multiple bin targets and src/bin auto-discovery build and run")
{
    fs::path dir = project("multibin", false);
    fs::remove(dir / "src" / "main.c");
    write_file(dir / "crow.toml",
               "[package]\nname = \"multibin\"\ntype = \"bin\"\n"
               "[[bin]]\nname = \"first\"\npath = \"src/first.c\"\ndefines = [\"VAL=4\"]\n");
    write_file(dir / "src" / "helper.c", "int helper(void) { return 3; }\n");
    write_file(dir / "src" / "first.c",
               "int helper(void);\nint main(void) { return helper() + VAL; }\n");
    write_file(dir / "src" / "bin" / "second.c",
               "int helper(void);\nint main(void) { return helper() + 6; }\n");

    auto bins = list_bins(dir);
    CHECK(bins == std::vector<std::string>{"first", "second"});

    build_project(dir, BuildOptions{});
    fs::path first_exe = dir / "target" / "debug" / ("first" + platform::exe_suffix());
    fs::path second_exe = dir / "target" / "debug" / ("second" + platform::exe_suffix());
    CHECK(run({{first_exe.string()}, {}, {}}, {}) == 7);
    CHECK(run({{second_exe.string()}, {}, {}}, {}) == 9);

    BuildOptions only_second;
    only_second.bin = "second";
    CHECK(build_project(dir, only_second) == second_exe);
}

TEST_CASE("mixed C and C++ sources and C++ tests build and run")
{
    fs::path dir = project("mixcpp", false);
    fs::remove(dir / "src" / "main.c");
    write_file(dir / "crow.toml",
               "[package]\nname = \"mixcpp\"\ntype = \"bin\"\ncpp-standard = \"c++17\"\n");
    write_file(dir / "src" / "cpart.c", "int c_val(void) { return 5; }\n");
    write_file(dir / "src" / "main.cpp",
               "#include <vector>\nextern \"C\" int c_val(void);\n"
               "int main() { std::vector<int> v{c_val(), 7}; return v[0] + v[1]; }\n");
    write_file(
        dir / "tests" / "test_cpp.cpp",
        "#include <string>\nextern \"C\" int c_val(void);\n"
        "int main() { std::string s = \"ok\"; return (s.size() == 2 && c_val() == 5) ? 0 : 1; }\n");

    fs::path exe = build_project(dir, false);
    CHECK(run({{exe.string()}, {}, {}}, {}) == 12);
    CHECK(read_file(dir / "compile_commands.json").find("main.cpp") != std::string::npos);
    CHECK(test_project(dir, false) == 0);
}

TEST_CASE("lib with bin target keeps bin exe and rejects escaping output path")
{
    fs::path dir = project("libwithbin", true);
    write_file(dir / "crow.toml", "[package]\nname = \"libwithbin\"\ntype = \"lib\"\n"
                                  "[[bin]]\nname = \"cli\"\npath = \"src/cli.c\"\n");
    write_file(dir / "src" / "cli.c",
               "int answer(void);\nint main(void) { return answer() == 42 ? 0 : 1; }\n");

    BuildOptions opts;
    opts.bin = "cli";
    fs::path cli_exe = build_project(dir, opts);
    CHECK(fs::exists(cli_exe));

    write_file(dir / "crow.toml", "[package]\nname = \"libwithbin\"\ntype = \"bin\"\n"
                                  "[build]\noutput = \"../escape.exe\"\n");
    CHECK_THROWS_AS(build_project(dir, false), Error);
}

TEST_CASE("check_project verifies syntax without linking")
{
    fs::path dir = project("checkonly", false);
    check_project(dir, false);
    CHECK(fs::is_regular_file(dir / "target" / "debug" / "check.ninja"));

    write_file(dir / "src" / "main.c", "int main(void) { return missing_symbol; }\n");
    CHECK_THROWS_AS(check_project(dir, false), Error);
}

TEST_CASE("dependency_tree formats local, system, and locked dependencies")
{
    fs::path dir = project("deptree", false);
    fs::path sub = dir / "sub";
    fs::create_directories(dir / "src");
    fs::create_directories(sub / "src");
    write_file(sub / "crow.toml",
               "[package]\nname = \"sub\"\ntype = \"lib\"\n"
               "[dependencies.fmt]\ngit = \"https://example.com/fmt.git\"\ntag = \"10.2.1\"\n");
    write_file(dir / "crow.toml",
               "[package]\nname = \"app\"\nversion = \"0.1.0\"\ntype = \"bin\"\n"
               "[dependencies.sub]\npath = \"sub\"\n"
               "[dependencies.zlib]\ngit = \"https://example.com/zlib.git\"\ntag = \"v1.3.1\"\n");
    write_file(dir / "crow.lock", "[zlib]\nsource = \"https://example.com/zlib.git\"\n"
                                  "ref = \"v1.3.1\"\nresolved = \"abcdef1234567890\"\n");

    std::string tree = dependency_tree(dir);
    CHECK(tree.find("app\n") != std::string::npos);
    CHECK(tree.find("├── sub (path: sub)\n") != std::string::npos);
    CHECK(tree.find("│   └── fmt 10.2.1\n") != std::string::npos);
    CHECK(tree.find("└── zlib v1.3.1 [rev: abcdef123456]\n") != std::string::npos);
}
