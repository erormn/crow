#include "report.hpp"
#include <doctest/doctest.h>
#include <sstream>

using namespace crow;

TEST_CASE("ninja progress is restyled and diagnostics are kept")
{
    std::ostringstream out;
    TaskView view(out, "[build] app", false, false, 60);
    NinjaReport report(view);
    report.feed("[1/2] Building unit src/ma");
    report.feed("in.c\r\nsrc/main.c:1:2: warning: odd\r\n    1 | x\r\n1 warning generated.\r\n");
    report.feed("[2/2] Linking target/debug/app.exe\r\n");
    CHECK(report.units() == 1);
    CHECK(report.warnings() == 1);
    CHECK(report.diagnostics().find("warning: odd\n    1 | x\n") != std::string::npos);
    view.finish(true);
    CHECK(out.str().find("(1/2) Building unit src/main.c") != std::string::npos);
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
