#include "cmake.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static CMakeCache cache_of(const std::string &text)
{
    fs::path file = fs::temp_directory_path() / "crow tests" / ("cache-" + platform::process_id()) /
                    "CMakeCache.txt";
    write_file(file, text);
    return read_cmake_cache(file);
}

TEST_CASE("extra parts that are on get switched off, user choices are kept")
{
    CMakeCache cache = cache_of("// c\nENABLE_CJSON_TEST:BOOL=ON\nGLFW_BUILD_EXAMPLES:BOOL=ON\n"
                                "XZ_TOOL_XZDEC:BOOL=ON\nBUILD_CURL_EXE:BOOL=ON\n"
                                "FT_DISABLE_ZLIB:BOOL=ON\nUSE_LATEST:BOOL=ON\n"
                                "SDL_TESTS:BOOL=OFF\nZLIB_BUILD_TESTING:BOOL=ON\n"
                                "MBEDTLS_FATAL_WARNINGS:BOOL=ON\nNAME:STRING=TEST\n");
    std::vector<std::string> off = optional_switches(cache, {"ZLIB_BUILD_TESTING"});
    CHECK(off == std::vector<std::string>{"BUILD_CURL_EXE", "ENABLE_CJSON_TEST",
                                          "GLFW_BUILD_EXAMPLES", "MBEDTLS_FATAL_WARNINGS",
                                          "XZ_TOOL_XZDEC"});
}

TEST_CASE("an optional package that cannot be found is switched off")
{
    CMakeCache cache = cache_of("CURL_USE_LIBPSL:BOOL=ON\nCURL_USE_OPENSSL:BOOL=ON\n"
                                "USE_LIBPSL_STATIC:BOOL=OFF\n");
    std::string output = "CMake Error at x:1 (message):\n  Could NOT find Libpsl (missing: "
                         "LIBPSL_INCLUDE_DIR)\n";
    CHECK(missing_package_switches(output, cache, {}) ==
          std::vector<std::string>{"CURL_USE_LIBPSL"});
    std::string config = "  Could not find a package configuration file provided by \"OpenSSL\"";
    CHECK(missing_package_switches(config, cache, {}) ==
          std::vector<std::string>{"CURL_USE_OPENSSL"});
    CHECK(missing_package_switches("all fine", cache, {}).empty());
}

TEST_CASE("the compiler wrapper turns warnings-as-errors off before --")
{
    CHECK(wrap_compiler({"clang-cl", "/c", "-Werror", "--", "a.c"}) ==
          std::vector<std::string>{"clang-cl", "/c", "-Werror", "-Wno-error", "--", "a.c"});
    CHECK(wrap_compiler({"clang", "-c", "a.c"}) ==
          std::vector<std::string>{"clang", "-c", "a.c", "-Wno-error"});
}

TEST_CASE("recipes add known settings by repository name")
{
    CHECK(recipe_args("mbedtls") == std::vector<std::string>{"-DGEN_FILES=ON"});
    CHECK(recipe_args("zlib").empty());
}

TEST_CASE("static_switches flips shared/static pairs and BUILD_STATIC_LIBS")
{
    CMakeCache cache = cache_of("BUILD_STATIC_LIBS:BOOL=OFF\nCARES_SHARED:BOOL=ON\n"
                                "CARES_STATIC:BOOL=OFF\nKEEP_SHARED:BOOL=ON\n"
                                "KEEP_STATIC:BOOL=OFF\n");
    auto sw = static_switches(cache, {"KEEP_SHARED"});
    CHECK(sw.size() == 3);
    CHECK(sw[0] == std::pair<std::string, std::string>{"BUILD_STATIC_LIBS", "ON"});
    CHECK(sw[1] == std::pair<std::string, std::string>{"CARES_SHARED", "OFF"});
    CHECK(sw[2] == std::pair<std::string, std::string>{"CARES_STATIC", "ON"});
}

TEST_CASE("disable_extra_switches turns negated extra options on")
{
    CMakeCache cache = cache_of("EVENT__DISABLE_TESTS:BOOL=OFF\nEVENT__DISABLE_SAMPLES:BOOL=OFF\n"
                                "FT_DISABLE_ZLIB:BOOL=OFF\nKEEP_DISABLE_TESTS:BOOL=OFF\n");
    CHECK(disable_extra_switches(cache, {"KEEP_DISABLE_TESTS"}) ==
          std::vector<std::string>{"EVENT__DISABLE_SAMPLES", "EVENT__DISABLE_TESTS"});
}

TEST_CASE("string_static_switches flips STRING library type options to STATIC")
{
    fs::path file = fs::temp_directory_path() / "crow tests" /
                    ("strcache-" + platform::process_id()) / "CMakeCache.txt";
    write_file(file, "EVENT__LIBRARY_TYPE:STRING=BOTH\nFOO_LIB_TYPE:STRING=SHARED\n"
                     "KEEP_LIBRARY_TYPE:STRING=SHARED\nOTHER:STRING=SHARED\n");
    auto sw = string_static_switches(file, {"KEEP_LIBRARY_TYPE"});
    CHECK(sw.size() == 2);
    CHECK(sw[0] == std::pair<std::string, std::string>{"EVENT__LIBRARY_TYPE", "STATIC"});
    CHECK(sw[1] == std::pair<std::string, std::string>{"FOO_LIB_TYPE", "STATIC"});
}

TEST_CASE("read_cmake_preset_args resolves inheritance and cacheVariables")
{
    fs::path dir = fs::temp_directory_path() / "crow tests" / ("presets-" + platform::process_id());
    write_file(dir / "CMakePresets.json",
               "{\"configurePresets\":[{\"name\":\"base\",\"cacheVariables\":{\"A\":\"1\","
               "\"B\":true}},{\"name\":\"child\",\"inherits\":\"base\","
               "\"cacheVariables\":{\"B\":false,\"C\":{\"value\":\"hi\"}}}]}");
    CHECK(read_cmake_preset_args(dir, "child") ==
          std::vector<std::string>{"-DA=1", "-DB=OFF", "-DC=hi"});
    CHECK(recipe_args("openal-soft") ==
          std::vector<std::string>{"-DCMAKE_CXX_FLAGS=-Dnonblocking=__crow_no_nb"});
}

TEST_CASE("read_cmake_file_api ignores path traversal in jsonFile and artifacts")
{
    fs::path dir =
        fs::temp_directory_path() / "crow tests" / ("cmake-trav-" + platform::process_id());
    remove_tree(dir);
    write_file(dir / ".cmake" / "api" / "v1" / "reply" / "index-1.json",
               "{\"objects\":[{\"kind\":\"codemodel\",\"jsonFile\":\"codemodel.json\"}]}");
    write_file(dir / ".cmake" / "api" / "v1" / "reply" / "codemodel.json",
               "{\"configurations\":[{\"targets\":[{\"jsonFile\":\"../../outside.json\"},"
               "{\"jsonFile\":\"target-a.json\"}]}]}");
    write_file(dir / ".cmake" / "api" / "v1" / "reply" / "target-a.json",
               "{\"id\":\"a\",\"name\":\"a\",\"type\":\"STATIC_LIBRARY\","
               "\"artifacts\":[{\"path\":\"../../evil.a\"}]}");

    CMakeFileApi api = read_cmake_file_api(dir);
    CHECK(api.artifacts.empty());
}
