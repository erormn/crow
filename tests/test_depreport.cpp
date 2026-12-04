#include "report.hpp"
#include <doctest/doctest.h>
#include <sstream>

using namespace crow;

TEST_CASE("dependency output is restyled")
{
    std::ostringstream out;
    TaskView view(out, "[build 1/1] zlib", false, false, 60);
    DepReport report(view);
    report.phase(Phase::configure);
    report.take("-- Looking for fseeko - found");
    report.take("-- Check size of off64_t - failed");
    report.take("-- Configuring done (0.8s)");
    report.configured();
    report.phase(Phase::build);
    report.take("[1/2] Building C object CMakeFiles/z.dir/inflate.c.obj");
    report.take("C:/x/inflate.c:3:1: warning: odd");
    report.take("    3 | int x;");
    report.take("1 warning generated.");
    report.take("[2/2] Linking C static library zs.lib");
    report.phase(Phase::install);
    report.take("-- Installing: C:/x/include/zlib.h");
    CHECK(report.warnings() == 1);
    report.finish("target/debug/deps/zlib.log");
    view.finish(true);
    std::string text = out.str();
    CHECK(text.find("Configured (2 checks, in ") != std::string::npos);
    CHECK(text.find("(2/2) Built 1 unit, 1 warning\n") != std::string::npos);
    CHECK(text.find("Done (in ") != std::string::npos);
    CHECK(text.find("Log: target/debug/deps/zlib.log") != std::string::npos);
    CHECK(text.find("Installing") == std::string::npos);
}

TEST_CASE("progress lines name the source file, and make commands are restyled")
{
    CHECK(restyle("[7/15] Building C object a/b.dir/inflate.c.obj") ==
          "(7/15) Building unit inflate.c");
    CHECK(restyle("clang -c one.c -o one.o") == "Building unit one.c");
    CHECK(restyle("something else") == "something else");
}
