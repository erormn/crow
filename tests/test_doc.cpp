#include <doctest/doctest.h>

#include "doc.hpp"
#include "manifest.hpp"
#include <filesystem>

using namespace crow;

TEST_CASE("generate_doxyfile includes project metadata and inputs")
{
    Manifest m;
    m.name = "demo";
    m.build.include_dirs = {"vendor/include"};

    std::string doxy = generate_doxyfile(m, std::filesystem::path("target/doc"));
    CHECK(doxy.find("PROJECT_NAME           = \"demo\"") != std::string::npos);
    CHECK(doxy.find("OUTPUT_DIRECTORY       = \"target/doc\"") != std::string::npos);
    CHECK(doxy.find("INPUT                  = include src \"vendor/include\"") !=
          std::string::npos);
    CHECK(doxy.find("GENERATE_HTML          = YES") != std::string::npos);
    CHECK(doxy.find("GENERATE_LATEX         = NO") != std::string::npos);
}
