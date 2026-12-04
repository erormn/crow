#include "fetch.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

TEST_CASE("the dependency name comes from the repository URL")
{
    CHECK(name_from_url("https://github.com/Immediate-Mode-UI/Nuklear") == "nuklear");
    CHECK(name_from_url("https://github.com/madler/zlib.git/") == "zlib");
    CHECK(name_from_url("git@host:zlib.git") == "zlib");
    CHECK(name_from_url("D:\\libs\\my.lib") == "my-lib");
    CHECK(name_from_url("https://x/pkg-1.0.tar.gz") == "pkg-1-0");
}

TEST_CASE("without a tag or rev the newest release tag is used, else the latest commit")
{
    fs::path repo = fs::temp_directory_path() / "crow tests" / "latest";
    remove_tree(repo);
    write_file(repo / "a", "a");
    auto git = [&](std::vector<std::string> args) {
        std::vector<std::string> argv = {"git", "-c", "user.name=t", "-c",
                                         "user.email=t@t.invalid"};
        argv.insert(argv.end(), args.begin(), args.end());
        return capture({argv, repo, {}});
    };
    git({"init", "-q"});
    git({"add", "-A"});
    git({"commit", "-qm", "c"});

    Dependency untagged;
    untagged.git = repo.string();
    pick_latest(untagged);
    CHECK(untagged.tag.empty());
    CHECK(untagged.rev.size() == 40);

    for (const char *tag : {"v1.9", "v1.10", "v2.0-rc1", "nightly"})
        git({"tag", tag});
    Dependency tagged;
    tagged.git = repo.string();
    pick_latest(tagged);
    CHECK(tagged.tag == "v1.10");
    CHECK(tagged.rev.empty());
}

TEST_CASE("an untagged dependency stays locked until update moves it to the newest tag")
{
    fs::path base = fs::temp_directory_path() / "crow tests" / "untagged";
    remove_tree(base);
    fs::path repo = base / "lib";
    platform::set_environment("CROW_CACHE", (base / "cache").string());
    auto git = [&](std::vector<std::string> args) {
        std::vector<std::string> argv = {"git", "-c", "user.name=t", "-c",
                                         "user.email=t@t.invalid"};
        argv.insert(argv.end(), args.begin(), args.end());
        capture({argv, repo, {}});
    };
    auto release = [&](const std::string &tag) {
        write_file(repo / "version.h", tag);
        git({"add", "-A"});
        git({"commit", "-qm", tag});
        git({"tag", tag});
    };
    write_file(repo / "version.h", "");
    git({"init", "-q"});
    release("v1.0");

    write_file(base / "crow.toml",
               "[package]\nname = \"a\"\n[dependencies.one]\ngit = '" + repo.string() + "'\n");
    Dependency dep = load_manifest(base / "crow.toml").deps.at(0);
    Lock lock;
    CHECK(read_file(fetch(dep, lock) / "version.h") == "v1.0");
    save_lock(base / "crow.lock", lock);

    release("v1.1");
    lock = load_lock(base / "crow.lock");
    CHECK(read_file(fetch(dep, lock) / "version.h") == "v1.0");

    update_lock(base, "one");
    lock = load_lock(base / "crow.lock");
    CHECK(read_file(fetch(dep, lock) / "version.h") == "v1.1");
}
