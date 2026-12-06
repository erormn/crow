#include "ui.hpp"
#include <algorithm>
#include <chrono>
#include <doctest/doctest.h>
#include <sstream>
#include <thread>

using namespace crow;

static long lines(const std::string &s)
{
    return std::count(s.begin(), s.end(), '\n');
}

TEST_CASE("a block with no output is still 3 lines")
{
    std::ostringstream out;
    TaskView view(out, "[build] zlib", false, false, 40);
    view.finish(true);
    CHECK(lines(out.str()) == 3);
    CHECK(out.str().find("done") != std::string::npos);
}

TEST_CASE("a block keeps only the last 5 output lines")
{
    std::ostringstream out;
    TaskView view(out, "[build] zlib", false, false, 40);
    for (int i = 0; i < 20; ++i)
        view.line("line " + std::to_string(i));
    view.finish(false);
    CHECK(lines(out.str()) == 6);
    CHECK(out.str().find("line 14") == std::string::npos);
    CHECK(out.str().find("line 15") != std::string::npos);
    CHECK(out.str().find("failed") != std::string::npos);
    CHECK(out.str().find('\x1b') == std::string::npos);
}

TEST_CASE("a terminal block redraws over its previous height")
{
    std::ostringstream out;
    TaskView view(out, "t", true, false, 40);
    view.line("a");
    out.str("");
    view.line("b");
    CHECK(out.str().rfind("\x1b[3A", 0) == 0);
}

TEST_CASE("tool output is cleaned and cut to the width")
{
    std::ostringstream out;
    TaskView view(out, "t", false, false, 20);
    view.line("\x1b[31mred\x1b[0m\ttab\r");
    view.line(std::string(100, 'x'));
    view.finish(true);
    CHECK(out.str().find("  red tab\n") != std::string::npos);
    CHECK(out.str().find('\x1b') == std::string::npos);
    CHECK(out.str().find(std::string(18, 'x')) == std::string::npos);
}

TEST_CASE("color is only used when asked for")
{
    std::ostringstream out;
    TaskView view(out, "t", false, true, 40);
    view.finish(true);
    CHECK(out.str().find("\x1b[32m") != std::string::npos);
}

TEST_CASE("the status stays close to the title on a wide terminal")
{
    std::ostringstream out;
    TaskView view(out, "[build] app (debug)", false, false, 200);
    view.finish(true);
    CHECK(out.str().find('\n') == 48);
}

TEST_CASE("a shorter final block leaves no blank lines behind")
{
    std::ostringstream out;
    TaskView view(out, "t", true, false, 40);
    for (int i = 0; i < 5; ++i)
        view.line("x");
    out.str("");
    view.summary({"one", "two"});
    view.finish(true);
    std::string text = out.str();
    CHECK(std::count(text.begin(), text.end(), '\n') == 3);
    CHECK(text.find("\x1b[J") != std::string::npos);
}

TEST_CASE("a finished dependency collapses to one line over its block")
{
    std::ostringstream out;
    TaskView view(out, "[build 1/30] zlib (cmake)", true, false, 80);
    view.line("a");
    view.line("b");
    view.line("c");
    out.str("");
    view.collapse("[1/30] zlib v1.3.1", "(in 3.3s)");
    std::string text = out.str();
    CHECK(text.rfind("\x1b[4A\x1b[J", 0) == 0);
    CHECK(text.find("[1/30] zlib v1.3.1") != std::string::npos);
    CHECK(text.find("done   (in 3.3s)") != std::string::npos);
    CHECK(std::count(text.begin(), text.end(), '\n') == 1);
}

TEST_CASE("running status uses an animated yellow gradient when color is enabled")
{
    std::ostringstream out;
    TaskView view(out, "t", true, true, 40);
    std::this_thread::sleep_for(std::chrono::milliseconds(220));
    view.finish(true);
    std::string text = out.str();
    size_t first = text.find("\x1b[38;2;");
    REQUIRE(first != std::string::npos);
    size_t second = text.find("\x1b[38;2;", first + 10);
    CHECK(second != std::string::npos);
}

TEST_CASE("MultiTaskView tracks and collapses multiple concurrent tasks")
{
    std::ostringstream out;
    MultiTaskView view(out, false, false, 80);
    size_t a = view.add("[1/2] zlib");
    size_t b = view.add("[2/2] fmt");
    view.update(a, "Configuring...");
    view.update(b, "Compiling...");
    view.finish_task(a, true, "[1/2] zlib v1.3.1", "(in 0.5s)");
    view.finish_task(b, true, "[2/2] fmt 10.2.1", "(in 0.7s)");
    view.close();
    std::string text = out.str();
    CHECK(text.find("[1/2] zlib v1.3.1") != std::string::npos);
    CHECK(text.find("done   (in 0.5s)") != std::string::npos);
    CHECK(text.find("[2/2] fmt 10.2.1") != std::string::npos);
    CHECK(text.find("done   (in 0.7s)") != std::string::npos);
}

TEST_CASE("MultiTaskView renders active rows sorted by order")
{
    std::ostringstream out;
    MultiTaskView view(out, true, false, 80);
    view.add("second", 1);
    out.str("");
    view.add("first", 0);
    view.close();
    std::string text = out.str();
    size_t first_pos = text.find("first");
    size_t second_pos = text.find("second");
    REQUIRE(first_pos != std::string::npos);
    REQUIRE(second_pos != std::string::npos);
    CHECK(first_pos < second_pos);
}

TEST_CASE("MultiTaskView::set_title updates active row title")
{
    std::ostringstream out;
    MultiTaskView view(out, true, false, 80);
    size_t id = view.add("[1/2] zlib (git)", 0);
    out.str("");
    view.set_title(id, "[1/2] zlib (git) (cmake)");
    view.close();
    CHECK(out.str().find("[1/2] zlib (git) (cmake)") != std::string::npos);
}

TEST_CASE("render_lines emits plain text without color and styled FTXUI with color")
{
    std::ostringstream plain;
    render_lines(plain, {"[add] fmt v10.2.1", "error: failed\n  Command: git\n  Done (in 0.1s)"},
                 false, 80);
    CHECK(plain.str().find('\x1b') == std::string::npos);
    CHECK(plain.str().find("[add] fmt v10.2.1\n") != std::string::npos);
    CHECK(plain.str().find("  Command: git\n") != std::string::npos);

    std::ostringstream colored;
    render_lines(colored, {"[add] fmt v10.2.1", "error: failed", "  Done (in 0.1s)"}, true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("fmt") != std::string::npos);
}

TEST_CASE("render_usage organizes commands into sections")
{
    std::ostringstream plain;
    render_usage(plain, false, 80);
    CHECK(plain.str().find('\x1b') == std::string::npos);
    CHECK(plain.str().find("Project:") != std::string::npos);
    CHECK(plain.str().find("Dependencies:") != std::string::npos);
    CHECK(plain.str().find("Build & Run:") != std::string::npos);
    CHECK(plain.str().find("Tools:") != std::string::npos);

    std::ostringstream colored;
    render_usage(colored, true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("Build & Run:") != std::string::npos);
}

TEST_CASE("render_dep_info formats aligned fields and card")
{
    std::ostringstream plain;
    render_dep_info(plain, "zlib", {{"Source", "https://example.com (git)"}, {"Status", "built"}},
                    false, 80);
    CHECK(plain.str().find('\x1b') == std::string::npos);
    CHECK(plain.str().find("[dep] zlib\n") != std::string::npos);
    CHECK(plain.str().find("Status:  built\n") != std::string::npos);

    std::ostringstream colored;
    render_dep_info(colored, "zlib", {{"Source", "https://example.com (git)"}, {"Status", "built"}},
                    true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("zlib") != std::string::npos);
}

TEST_CASE("render_size_report formats binary breakdown in plain and colored modes")
{
    std::vector<SizeEntry> entries = {
        {"app (project)", 50 * 1024, true},
        {"sqlite3", 950 * 1024, false},
        {"zlib", 100 * 1024, false},
    };
    std::ostringstream plain;
    render_size_report(plain, "[size] app (release)", 550 * 1024,
                       "Sections: text 400.0 KB · data 80.0 KB · bss 12.0 KB", entries, false, 100);
    std::string p = plain.str();
    CHECK(p.find('\x1b') == std::string::npos);
    CHECK(p.find("Binary: 550.0 KB") != std::string::npos);
    CHECK(p.find("50% stripped") != std::string::npos);
    size_t pos_sqlite = p.find("sqlite3");
    size_t pos_zlib = p.find("zlib");
    size_t pos_app = p.find("app (project)");
    REQUIRE(pos_sqlite != std::string::npos);
    REQUIRE(pos_zlib != std::string::npos);
    REQUIRE(pos_app != std::string::npos);
    CHECK(pos_sqlite < pos_zlib);
    CHECK(pos_zlib < pos_app);

    std::ostringstream colored;
    render_size_report(colored, "[size] app (release)", 550 * 1024, "", entries, true, 100);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("\xe2\x95\xad") != std::string::npos);
    CHECK(colored.str().find("Binary:") != std::string::npos);
    CHECK(colored.str().find("sqlite3") != std::string::npos);
}

TEST_CASE("MultiTaskView renders elapsed timer and OSC 9-4 progress")
{
    std::ostringstream out;
    MultiTaskView view(out, true, true, 100);
    view.set_total(2);
    size_t id = view.add("abseil-cpp (git) (bazel)", 0);
    view.update(id, "[412 / 2,579] Compiling log.cc");
    std::string active = out.str();
    CHECK(active.find("s") != std::string::npos);
    CHECK(active.find("\x1b]9;4;1;") != std::string::npos);
    out.str("");
    view.close();
    CHECK(out.str().find("\x1b]9;4;0;0\x07") != std::string::npos);
}

TEST_CASE("render_doctor_report renders sections and status pills")
{
    std::vector<DoctorRow> rows = {
        {"Toolchain", "C compiler", "OK", "clang 19.1.0"},
        {"Build Systems", "Bazel", "OPTIONAL", "bazel not found"},
    };
    std::ostringstream plain;
    render_doctor_report(plain, "[doctor] crow 0.4.1", rows, false, 80);
    CHECK(plain.str().find('\x1b') == std::string::npos);
    CHECK(plain.str().find("[OK]") != std::string::npos);

    std::ostringstream colored;
    render_doctor_report(colored, "[doctor] crow 0.4.1", rows, true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("\xe2\x95\xad") != std::string::npos);
    CHECK(colored.str().find("Toolchain") != std::string::npos);
    CHECK(colored.str().find("clang 19.1.0") != std::string::npos);
}

TEST_CASE("render_test_summary renders PASS, SLOW, and FAIL results")
{
    std::vector<TestCaseResult> results = {
        {"tests/test_ok.cpp", true, 0.2, ""},
        {"tests/test_slow.cpp", true, 6.1, ""},
        {"tests/test_bad.cpp", false, 0.4, "assertion failed\nerror: expected 1"},
    };
    std::ostringstream plain;
    render_test_summary(plain, "[test] app (debug)", results, 6.7, false, 80);
    CHECK(plain.str().find('\x1b') == std::string::npos);
    CHECK(plain.str().find("PASS") != std::string::npos);
    CHECK(plain.str().find("SLOW") != std::string::npos);
    CHECK(plain.str().find("FAIL") != std::string::npos);
    CHECK(plain.str().find("2/3 passed") != std::string::npos);

    std::ostringstream colored;
    render_test_summary(colored, "[test] app (debug)", results, 6.7, true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("2/3 passed") != std::string::npos);
    CHECK(colored.str().find("expected 1") != std::string::npos);
}

TEST_CASE("render_tree preserves plain text and colorizes connectors when enabled")
{
    std::string sample = "app 0.1.0\n├── zlib v1.3.1 (git)\n└── fmt 10.2.1\n";
    std::ostringstream plain;
    render_tree(plain, sample, false, 80);
    CHECK(plain.str() == sample);

    std::ostringstream colored;
    render_tree(colored, sample, true, 80);
    CHECK(colored.str().find("\x1b[") != std::string::npos);
    CHECK(colored.str().find("zlib") != std::string::npos);
}
