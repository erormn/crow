#define DOCTEST_CONFIG_IMPLEMENT
#include "cmake.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

int main(int argc, char **argv)
{
    int wrapped = crow::compiler_wrapper_main(argc, argv);
    if (wrapped >= 0)
        return wrapped;
    return doctest::Context(argc, argv).run();
}

using namespace crow;

static fs::path temp_log()
{
    fs::path log =
        fs::temp_directory_path() / "crow tests" / ("proc-" + platform::process_id() + ".log");
    fs::create_directories(log.parent_path());
    return log;
}

TEST_CASE("capture keeps arguments with spaces, quotes and trailing backslashes intact")
{
    for (std::string arg : {"a b", "say \"hi\"", "dir with space\\", ""}) {
        CHECK(capture({{"cmake", "-E", "echo", arg}, {}, {}}) == arg + "\n");
    }
}

TEST_CASE("run reports failure")
{
    fs::path log = temp_log();
    CHECK(run({{"cmake", "-E", "false"}, {}, {}}, log) != 0);
    fs::remove(log);
}

TEST_CASE("run_checked names the step, command and log")
{
    fs::path log = temp_log();
    std::string message;
    try {
        run_checked({{"cmake", "-E", "false"}, {}, {}}, log, "building zlib");
    } catch (const Error &e) {
        message = e.what();
    }
    CHECK(message.find("building zlib") != std::string::npos);
    CHECK(message.find("cmake -E false") != std::string::npos);
    CHECK(message.find(log.filename().string()) != std::string::npos);
    fs::remove(log);
}

TEST_CASE("a missing program is a failure")
{
    CHECK_THROWS_AS(capture({{"crow-no-such-program"}, {}, {}}), Error);
}
