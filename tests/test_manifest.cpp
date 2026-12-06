#include "manifest.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <algorithm>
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
          "[dependencies.a]\ngit = \"g\"\ntag = \"t\"\nbuild-system = \"unknown-bs\"\n",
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

TEST_CASE("build table and new package types are parsed")
{
    Manifest m = load_manifest(
        manifest_with("type = \"shared\"\n[build]\ncc = \"clang\"\nsources = [\"src/**/*.c\"]\n"
                      "cflags = [\"-ffreestanding\"]\nldflags = [\"-nostdlib\"]\n"
                      "linker-script = \"link.ld\"\noutput = \"out.dll\"\n"
                      "post-build = [\"echo\", \"{output}\"]\n"));
    CHECK(m.type == "shared");
    CHECK(m.build.cc == "clang");
    CHECK(m.build.sources == std::vector<std::string>{"src/**/*.c"});
    CHECK(m.build.cflags == std::vector<std::string>{"-ffreestanding"});
    CHECK(m.build.ldflags == std::vector<std::string>{"-nostdlib"});
    CHECK(m.build.linker_script == "link.ld");
    CHECK(m.build.output == "out.dll");
    CHECK(m.build.post_build == std::vector<std::string>{"echo", "{output}"});
    CHECK_THROWS_AS(load_manifest(manifest_with("type = \"custom\"\n")), Error);
}

TEST_CASE("toolchain-file, preset, and install-component are parsed")
{
    Manifest m = load_manifest(
        manifest_with("[build]\ntoolchain-file = \"tc.cmake\"\n"
                      "[dependencies.one]\ngit = \"g\"\ntag = \"v1\"\npreset = \"rel\"\n"
                      "install-component = \"dev\"\n"));
    CHECK(m.build.toolchain_file == "tc.cmake");
    REQUIRE(m.deps.size() == 1);
    CHECK(m.deps[0].preset == "rel");
    CHECK(m.deps[0].install_component == "dev");
}

TEST_CASE("target.windows, profile, build fields, and path dependencies are parsed")
{
    Manifest m = load_manifest(manifest_with(
        "[build]\ninclude-dirs = [\"inc\"]\ndefines = [\"A=1\"]\nlibs = [\"user32\"]\n"
        "pre-build = [\"echo\", \"pre\"]\n"
        "[target." +
        platform::os_name() +
        "]\ndefines = [\"WIN=1\"]\nlibs = [\"shlwapi\"]\n"
        "[profile.release]\nopt-level = \"3\"\ndebug = true\nlto = true\n"
        "cflags = [\"-Wall\"]\nldflags = [\"-s\"]\n"
        "[dependencies.local]\npath = \"../local\"\n"));
    CHECK(m.build.include_dirs == std::vector<std::string>{"inc"});
    CHECK(m.build.defines == std::vector<std::string>{"A=1", "WIN=1"});
    CHECK(m.build.libs == std::vector<std::string>{"user32", "shlwapi"});
    CHECK(m.build.pre_build == std::vector<std::string>{"echo", "pre"});
    CHECK(m.release_profile.opt_level == "3");
    CHECK(m.release_profile.debug == 1);
    CHECK(m.release_profile.lto == true);
    REQUIRE(m.deps.size() == 1);
    CHECK(m.deps[0].path == "../local");
    CHECK_THROWS_AS(
        load_manifest(manifest_with("[dependencies.bad]\npath = \"a\"\ntag = \"v1\"\n")), Error);
}

TEST_CASE("generator, target, cross-file, and native-file are parsed")
{
    Manifest m = load_manifest(manifest_with(
        "[build]\ntarget = \"aarch64-linux-gnu\"\ncross-file = \"cross.ini\"\n"
        "native-file = \"native.ini\"\n"
        "[dependencies.one]\ngit = \"g\"\ntag = \"v1\"\ngenerator = \"Unix Makefiles\"\n"));
    CHECK(m.build.target_triple == "aarch64-linux-gnu");
    CHECK(m.build.cross_file == "cross.ini");
    CHECK(m.build.native_file == "native.ini");
    REQUIRE(m.deps.size() == 1);
    CHECK(m.deps[0].generator == "Unix Makefiles");
}

TEST_CASE("features, optional deps, bin targets, and C++ fields are parsed and resolved")
{
    Manifest m = load_manifest(
        manifest_with("cpp-standard = \"c++20\"\n"
                      "[build]\ncxx = \"clang++\"\ncxxflags = [\"-fno-rtti\"]\n"
                      "[[bin]]\nname = \"cli\"\npath = \"src/cli.c\"\ndefines = [\"CLI=1\"]\n"
                      "[[bin]]\nname = \"tool\"\n"
                      "[dependencies.optlib]\npath = \"../optlib\"\noptional = true\n"
                      "[features]\ndefault = [\"fast\"]\nfast = [\"core\"]\ncore = []\n"
                      "extra = [\"dep:optlib\"]\ncycle_a = [\"cycle_b\"]\ncycle_b = [\"cycle_a\"]\n"
                      "[feature.fast]\ndefines = [\"FAST_MODE=1\"]\n"));

    CHECK(m.cpp_standard == "c++20");
    CHECK(m.build.cxx == "clang++");
    CHECK(m.build.cxxflags == std::vector<std::string>{"-fno-rtti"});
    REQUIRE(m.bins.size() == 2);
    CHECK(m.bins[0].name == "cli");
    CHECK(m.bins[0].path == "src/cli.c");
    CHECK(m.bins[1].path == "src/bin/tool.c");
    REQUIRE(m.deps.size() == 1);
    CHECK(m.deps[0].optional == true);
    CHECK(m.deps[0].enabled == false);

    Manifest def = resolve_features(m, {});
    CHECK(def.deps[0].enabled == false);
    CHECK(std::find(def.build.defines.begin(), def.build.defines.end(), "CROW_FEATURE_DEFAULT=1") !=
          def.build.defines.end());
    CHECK(std::find(def.build.defines.begin(), def.build.defines.end(), "CROW_FEATURE_FAST=1") !=
          def.build.defines.end());
    CHECK(std::find(def.build.defines.begin(), def.build.defines.end(), "CROW_FEATURE_CORE=1") !=
          def.build.defines.end());
    CHECK(std::find(def.build.defines.begin(), def.build.defines.end(), "FAST_MODE=1") !=
          def.build.defines.end());

    Manifest no_def = resolve_features(m, {"extra"}, true, false);
    CHECK(no_def.deps[0].enabled == true);
    CHECK(std::find(no_def.build.defines.begin(), no_def.build.defines.end(),
                    "CROW_FEATURE_FAST=1") == no_def.build.defines.end());

    Manifest all = resolve_features(m, {}, true, true);
    CHECK(all.deps[0].enabled == true);
    CHECK(std::find(all.build.defines.begin(), all.build.defines.end(), "CROW_FEATURE_CYCLE_A=1") !=
          all.build.defines.end());

    CHECK_THROWS_AS(resolve_features(m, {"missing"}), Error);
    CHECK_THROWS_AS(load_manifest(manifest_with("[features]\nbad = [\"nope\"]\n")), Error);
}

TEST_CASE("valid_name and manifest reject reserved device names, control chars, and bad tokens")
{
    for (std::string bad : {"CON", "nul", "Com1", "LPT9"})
        CHECK_FALSE(valid_name(bad));
    CHECK_THROWS_AS(load_manifest(manifest_with("[build]\ndefines = [\"A\\nB\"]\n")), Error);
    CHECK_THROWS_AS(load_manifest(manifest_with("c-standard = \"c17\\n\"\n")), Error);
    CHECK_THROWS_AS(load_manifest(manifest_with("c-standard = \"c17;evil\"\n")), Error);
    CHECK_THROWS_AS(load_manifest(manifest_with("[profile.release]\nopt-level = \"2;x\"\n")),
                    Error);
    CHECK_THROWS_AS(load_manifest(manifest_with("[build]\nlibs = [\"z;evil\"]\n")), Error);
}

TEST_CASE("depends-on parses and rejects unknown, self, and circular dependencies")
{
    Manifest m =
        load_manifest(manifest_with("[dependencies.a]\npath = \"a\"\n"
                                    "[dependencies.b]\npath = \"b\"\ndepends-on = [\"a\"]\n"));
    REQUIRE(m.deps.size() == 2);
    CHECK(m.deps[1].depends_on == std::vector<std::string>{"a"});

    CHECK_THROWS_AS(load_manifest(manifest_with(
                        "[dependencies.a]\npath = \"a\"\ndepends-on = [\"missing\"]\n")),
                    Error);
    CHECK_THROWS_AS(
        load_manifest(manifest_with("[dependencies.a]\npath = \"a\"\ndepends-on = [\"a\"]\n")),
        Error);
    CHECK_THROWS_AS(
        load_manifest(manifest_with("[dependencies.a]\npath = \"a\"\ndepends-on = [\"b\"]\n"
                                    "[dependencies.b]\npath = \"b\"\ndepends-on = [\"a\"]\n")),
        Error);
}

TEST_CASE("svn and hg dependencies parse and validate fields")
{
    Manifest m = load_manifest(manifest_with(
        "[dependencies.s]\nsvn = \"https://example.com/svn/repo/trunk\"\nrev = \"42\"\n"
        "[dependencies.h]\nhg = \"https://example.com/hg/repo\"\ntag = \"v1.0\"\n"));
    REQUIRE(m.deps.size() == 2);
    CHECK(m.deps[0].svn == "https://example.com/svn/repo/trunk");
    CHECK(m.deps[0].rev == "42");
    CHECK(m.deps[1].hg == "https://example.com/hg/repo");
    CHECK(m.deps[1].tag == "v1.0");

    CHECK_THROWS_AS(load_manifest(manifest_with(
                        "[dependencies.s]\nsvn = \"https://example.com/svn\"\ntag = \"v1\"\n")),
                    Error);
    CHECK_THROWS_AS(
        load_manifest(manifest_with("[dependencies.m]\ngit = \"https://example.com/g.git\"\nsvn = "
                                    "\"https://example.com/s\"\n")),
        Error);
    CHECK_THROWS_AS(load_manifest(manifest_with(
                        "[dependencies.h]\nhg = \"https://example.com/hg\"\nsha256 = \"abcd\"\n")),
                    Error);
}
