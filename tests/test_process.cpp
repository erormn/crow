#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "process.hpp"
#include <doctest/doctest.h>

using namespace crow;

TEST_CASE("capture keeps arguments with spaces, quotes and trailing backslashes intact")
{
    for (std::string arg : {"a b", "say \"hi\"", "dir with space\\", ""}) {
        CHECK(capture({{"cmake", "-E", "echo", arg}, {}, {}}) == arg + "\n");
    }
}

TEST_CASE("run reports failure")
{
    CHECK(run({{"cmake", "-E", "false"}, {}, {}}, "t.log") != 0);
}

TEST_CASE("run_checked names the step, command and log")
{
    std::string message;
    try {
        run_checked({{"cmake", "-E", "false"}, {}, {}}, "t.log", "building zlib");
    } catch (const Error &e) {
        message = e.what();
    }
    CHECK(message.find("building zlib") != std::string::npos);
    CHECK(message.find("cmake -E false") != std::string::npos);
    CHECK(message.find("t.log") != std::string::npos);
}

TEST_CASE("a missing program is a failure")
{
    CHECK_THROWS_AS(capture({{"crow-no-such-program"}, {}, {}}), Error);
}
