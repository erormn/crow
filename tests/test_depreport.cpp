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
    CHECK(text.find("(2/2) Compiled 1 file, 1 warning\n") != std::string::npos);
    CHECK(text.find("Done (in ") != std::string::npos);
    CHECK(text.find("Log: target/debug/deps/zlib.log") != std::string::npos);
    CHECK(text.find("Installing") == std::string::npos);
}

TEST_CASE("progress lines name the source file, and make commands are restyled")
{
    CHECK(restyle("[7/15] Building C object a/b.dir/inflate.c.obj") ==
          "(7/15) Compiling inflate.c");
    CHECK(restyle("clang -c one.c -o one.o") == "Compiling one.c");
    CHECK(restyle("something else") == "something else");
}

TEST_CASE("meson configure lines are counted as checks")
{
    std::ostringstream out;
    TaskView view(out, "[build 1/1] harfbuzz", false, false, 60);
    DepReport report(view);
    report.phase(Phase::configure);
    report.take("Checking for function \"mmap\" : YES");
    report.take("Run-time dependency freetype2 found: YES");
    report.configured();
    report.finish("hb.log");
    view.finish(true);
    CHECK(out.str().find("Configured (2 checks, in ") != std::string::npos);
}

TEST_CASE("kbuild lines are restyled and counted by CustomReport")
{
    CHECK(restyle("  CC      kernel/fork.o") == "Compiling fork.o");
    CHECK(restyle("  HOSTCC  scripts/kconfig/conf.o") == "Compiling conf.o");
    CHECK(restyle("  LD      vmlinux") == "Linking vmlinux");
    CHECK(restyle("  WRAP    arch/x86/include/generated/uapi/asm/errno.h") == "Generating errno.h");

    std::ostringstream out;
    TaskView view(out, "[build] linux (debug)", false, false, 60);
    CustomReport report(view);
    report.feed("make[1]: Entering directory '/tmp/linux'\n"
                "  HOSTCC  scripts/kconfig/conf.o\n"
                "  CC      kernel/fork.o\n"
                "  LD      vmlinux\n"
                "make[1]: Leaving directory '/tmp/linux'\n");
    report.flush();
    CHECK(report.units() == 2);
    CHECK(report.warnings() == 0);
    CHECK(report.errors() == 0);
}
