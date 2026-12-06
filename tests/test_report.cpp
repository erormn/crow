#include "report.hpp"
#include <doctest/doctest.h>
#include <sstream>

using namespace crow;

TEST_CASE("ninja progress is restyled and diagnostics are kept")
{
    std::ostringstream out;
    TaskView view(out, "[build] app", false, false, 60);
    NinjaReport report(view);
    report.feed("[1/2] Compiling src/ma");
    report.feed("in.c\r\nsrc/main.c:1:2: warning: odd\r\n    1 | x\r\n1 warning generated.\r\n");
    report.feed("[2/2] Linking target/debug/app.exe\r\n");
    CHECK(report.units() == 1);
    CHECK(report.warnings() == 1);
    CHECK(report.diagnostics().find("warning: odd\n    1 | x\n") != std::string::npos);
    view.finish(true);
    CHECK(out.str().find("(1/2) Compiling src/main.c") != std::string::npos);
}

TEST_CASE("a summary replaces the progress lines")
{
    std::ostringstream out;
    TaskView view(out, "t", false, false, 60);
    view.line("old");
    view.summary({"Done (in 1.0s)", "Output: x"});
    view.finish(true);
    CHECK(out.str().find("old") == std::string::npos);
    CHECK(out.str().find("Output: x") != std::string::npos);
}

TEST_CASE("a Done line always carries the elapsed time")
{
    auto start = std::chrono::steady_clock::now() - std::chrono::milliseconds(1500);
    CHECK(done_line(start).rfind("Done (in 1.5s)", 0) == 0);
}

TEST_CASE("a failure line carries the elapsed time too")
{
    CHECK(failed_line(std::chrono::steady_clock::now()).rfind("Failed (in 0.0s)", 0) == 0);
}

TEST_CASE("ninja noise is dropped from diagnostics and errors are counted")
{
    std::ostringstream out;
    TaskView view(out, "t", false, false, 60);
    NinjaReport report(view);
    report.feed("[1/2] Compiling src/main.c\n"
                "FAILED: [code=1] target/debug/obj/src/main.c.obj\n"
                "clang -std=c17 -c src/main.c\n"
                "src/main.c:1:1: error: nope\n"
                "    1 | x\n"
                "1 error generated.\n"
                "ninja: build stopped: subcommand failed.\n");
    CHECK(report.errors() == 1);
    CHECK(report.diagnostics() == "src/main.c:1:1: error: nope\n    1 | x\n");
}

TEST_CASE("dependency is pluralised properly")
{
    CHECK(dependencies(1) == "1 dependency");
    CHECK(dependencies(0) == "0 dependencies");
}

TEST_CASE("paint applies visual hierarchy and colors multi-line errors per line")
{
    CHECK(paint("[build] app", true) == "\x1b[1m[build] app\x1b[0m");
    CHECK(paint("  Done (in 0.2s)", true) == "\x1b[32m  Done (in 0.2s)\x1b[0m");
    CHECK(paint("  1 warning", true) == "\x1b[33m  1 warning\x1b[0m");
    std::string err = paint("error: build failed\n  Command: clang\n  Log: out.log", true);
    CHECK(err.find("\x1b[31merror: build failed\x1b[0m\n") != std::string::npos);
    CHECK(err.find("\x1b[90m  Command: clang\x1b[0m\n") != std::string::npos);
    CHECK(err.find("\x1b[90m  Log: out.log\x1b[0m") != std::string::npos);
}

TEST_CASE("parse_sub_progress handles ninja, bazel, and cmake progress formats")
{
    int cur = 0, tot = 0;
    REQUIRE(parse_sub_progress("[7/15] Building C object foo.c.obj", cur, tot));
    CHECK(cur == 7);
    CHECK(tot == 15);

    REQUIRE(parse_sub_progress("(12/40) Compiling bar.cpp", cur, tot));
    CHECK(cur == 12);
    CHECK(tot == 40);

    REQUIRE(parse_sub_progress("[412 / 2,579] Compiling absl/base/log.cc", cur, tot));
    CHECK(cur == 412);
    CHECK(tot == 2579);

    REQUIRE(parse_sub_progress("[ 42%] Building CXX object baz.cpp.obj", cur, tot));
    CHECK(cur == 42);
    CHECK(tot == 100);

    CHECK_FALSE(parse_sub_progress("Configuring...", cur, tot));
    CHECK_FALSE(parse_sub_progress("[20/10] invalid", cur, tot));
}

TEST_CASE("extract_error_lines filters wrapper noise and keeps diagnostics")
{
    std::string log = "FAILED: target/debug/obj/main.c.obj\n"
                      "clang -c src/main.c\n"
                      "src/main.c:4:5: error: use of undeclared identifier 'x'\n"
                      "    4 |     x = 1;\n"
                      "      |     ^\n"
                      "ninja: build stopped: subcommand failed.\n";
    auto lines = extract_error_lines(log, 10);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].find("error: use of undeclared identifier") != std::string::npos);
    CHECK(lines[1].find("x = 1;") != std::string::npos);
    CHECK(lines[2].find("^") != std::string::npos);
}
