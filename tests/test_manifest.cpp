#include "manifest.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static fs::path manifest_with(const std::string &body)
{
    fs::path file = fs::temp_directory_path() / "crow tests" /
                    ("manifest-" + platform::process_id()) / "crow.toml";
    write_file(file, "[package]\nname = \"app\"\n" + body);
    return file;
}

TEST_CASE("dependencies keep file order")
{
    Manifest m = load_manifest(manifest_with("[dependencies.zeta]\ngit = \"g\"\ntag = \"v1\"\n"
                                             "[dependencies.alpha]\ngit = \"g\"\nrev = \"abc\"\n"));
    REQUIRE(m.deps.size() == 2);
    CHECK(m.deps[0].name == "zeta");
    CHECK(m.deps[1].name == "alpha");
    CHECK(m.type == "bin");
    CHECK(m.c_standard == "c17");
}

TEST_CASE("invalid manifests are rejected")
{
    for (std::string body :
         {"[dependencies.a]\n", "[dependencies.a]\ngit = \"g\"\nurl = \"u\"\n",
          "[dependencies.a]\ngit = \"g\"\ntag = \"t\"\nrev = \"r\"\n",
          "[dependencies.a]\nurl = \"u\"\n", "type = \"x\"\n",
          "[dependencies.a]\ngit = \"g\"\ntag = \"t\"\nbuild-system = \"scons\"\n",
          "[dependencies.\"../x\"]\ngit = \"g\"\ntag = \"t\"\n",
          "[dependencies.\"a/b\"]\ngit = \"g\"\ntag = \"t\"\n"}) {
        CAPTURE(body);
        CHECK_THROWS_AS(load_manifest(manifest_with(body)), Error);
    }
}

TEST_CASE("add and remove leave the rest of the file untouched")
{
    fs::path file = manifest_with("# keep me\n");
    std::string before = read_file(file);
    Dependency d;
    d.name = "zlib";
    d.git = "https://example.com/a\"b";
    d.tag = "v1";
    add_dependency(file, d);
    CHECK(read_file(file).rfind(before, 0) == 0);
    CHECK(load_manifest(file).deps[0].git == d.git);
    CHECK_THROWS_AS(add_dependency(file, d), Error);
    remove_dependency(file, "zlib");
    CHECK(read_file(file) == before);
    CHECK_THROWS_AS(remove_dependency(file, "zlib"), Error);
}
