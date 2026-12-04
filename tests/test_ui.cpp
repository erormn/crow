#include "ui.hpp"
#include <algorithm>
#include <doctest/doctest.h>
#include <sstream>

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
    std::string first = out.str();
    CHECK(first.find("\x1b[38;2;") != std::string::npos);
    out.str("");
    view.line("step");
    std::string second = out.str();
    CHECK(second.find("\x1b[38;2;") != std::string::npos);
    CHECK(first != second);
}
