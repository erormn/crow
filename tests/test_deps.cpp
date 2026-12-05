#include "build.hpp"
#include "fetch.hpp"
#include "init.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <doctest/doctest.h>

using namespace crow;

static fs::path base()
{
    return fs::temp_directory_path() / "crow tests" / ("deps-" + platform::process_id());
}

static void git(const fs::path &repo, std::vector<std::string> args)
{
    std::vector<std::string> argv = {"git", "-c", "user.name=t", "-c", "user.email=t@t.invalid"};
    argv.insert(argv.end(), args.begin(), args.end());
    capture({argv, repo, {}});
}

static void commit(const fs::path &repo, int value)
{
    write_file(repo / "one.c", "int one_value(void) { return " + std::to_string(value) + "; }\n");
    git(repo, {"add", "-A"});
    git(repo, {"commit", "-qm", "c"});
    git(repo, {"tag", "-f", "v1"});
}

static fs::path library(const std::string &name, const std::string &build_file,
                        const std::string &text)
{
    fs::path repo = base() / name;
    remove_tree(repo);
    write_file(repo / "one.h", "int one_value(void);\n");
    write_file(repo / build_file, text);
    git(repo, {"init", "-q"});
    commit(repo, 7);
    return repo;
}

static const char *cmake_lists =
    "cmake_minimum_required(VERSION 3.20)\nproject(one C)\nadd_library(one STATIC one.c)\n"
    "install(TARGETS one DESTINATION lib)\ninstall(FILES one.h DESTINATION include)\n";

static const char *makefile =
    "all: libone.a\n"
    "one.o: one.c\n\t$(CC) -c one.c -o one.o\n"
    "libone.a: one.o\n\t$(AR) rcs libone.a one.o\n"
    "install: all\n\tmkdir -p \"$(PREFIX)/lib\" \"$(PREFIX)/include\"\n"
    "\tcp libone.a \"$(PREFIX)/lib/\"\n\tcp one.h \"$(PREFIX)/include/\"\n";

static fs::path app(const std::string &name, const fs::path &repo)
{
    fs::path dir = base() / name;
    remove_tree(dir);
    init_project(dir, name, false);
    write_file(dir / "crow.toml", read_file(dir / "crow.toml") + "\n[dependencies.one]\ngit = '" +
                                      repo.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir / "src" / "main.c",
               "#include <one.h>\nint main(void) { return one_value(); }\n");
    return dir;
}

static int result(const fs::path &dir, const std::string &name)
{
    return run({{(dir / "target" / "debug" / (name + platform::exe_suffix())).string()}, {}, {}},
               fs::path());
}

TEST_CASE("a CMake dependency builds, stays locked and moves on update")
{
    platform::set_environment("CROW_CACHE", (base() / "cache").string());
    fs::path repo = library("cm", "CMakeLists.txt", cmake_lists);
    fs::path dir = app("usecm", repo);
    build_project(dir, false);
    CHECK(result(dir, "usecm") == 7);
    CHECK(fs::exists(dir / "crow.lock"));

    commit(repo, 9);
    remove_tree(dir / "target");
    build_project(dir, false);
    CHECK(result(dir, "usecm") == 7);

    update_lock(dir, "one");
    build_project(dir, false);
    CHECK(result(dir, "usecm") == 9);
    CHECK_THROWS_AS(update_lock(dir, "nope"), Error);
}

TEST_CASE("a Make dependency builds through MSYS2")
{
    platform::set_environment("CROW_CACHE", (base() / "cache").string());
    fs::path dir = app("usemk", library("mk", "Makefile", makefile));
    build_project(dir, false);
    CHECK(result(dir, "usemk") == 7);
}

TEST_CASE("an archive with the wrong hash is rejected and not cached")
{
    platform::set_environment("CROW_CACHE", (base() / "cache2").string());
    remove_tree(base() / "cache2");
    write_file(base() / "arc" / "pkg" / "a.txt", "a");
    capture({{"tar", "-cf", "pkg.tar", "pkg"}, base() / "arc", {}});
    Dependency d;
    d.name = "arc";
    d.url = "file:///" + (base() / "arc" / "pkg.tar").generic_string();
    d.sha256 = std::string(64, '0');
    std::string url = d.url;
    for (size_t at; (at = url.find(' ')) != std::string::npos;)
        url.replace(at, 1, "%20");
    d.url = url;
    Lock lock;
    CHECK_THROWS_AS(fetch(d, lock), Error);
    for (const auto &entry : fs::directory_iterator(base() / "cache2"))
        CHECK(entry.path().extension() == ".log");
    d.sha256 = platform::sha256(base() / "arc" / "pkg.tar");
    CHECK(fs::exists(fetch(d, lock) / "a.txt"));
}

TEST_CASE("multiple uncached dependencies are fetched in parallel")
{
    platform::set_environment("CROW_CACHE", (base() / "cache_par").string());
    remove_tree(base() / "cache_par");

    auto make_lib = [&](const std::string &name, int val) {
        fs::path repo = base() / ("par_" + name);
        remove_tree(repo);
        write_file(repo / (name + ".h"), "int " + name + "_val(void);\n");
        write_file(repo / (name + ".c"),
                   "int " + name + "_val(void) { return " + std::to_string(val) + "; }\n");
        write_file(repo / "CMakeLists.txt",
                   "cmake_minimum_required(VERSION 3.20)\nproject(" + name + " C)\nadd_library(" +
                       name + " STATIC " + name + ".c)\ninstall(TARGETS " + name +
                       " DESTINATION lib)\ninstall(FILES " + name + ".h DESTINATION include)\n");
        git(repo, {"init", "-q"});
        git(repo, {"add", "-A"});
        git(repo, {"commit", "-qm", "c"});
        git(repo, {"tag", "v1"});
        return repo;
    };

    fs::path r1 = make_lib("liba", 2);
    fs::path r2 = make_lib("libb", 3);
    fs::path r3 = make_lib("libc", 4);

    fs::path dir = base() / "usepar";
    remove_tree(dir);
    init_project(dir, "usepar", false);
    write_file(dir / "crow.toml",
               read_file(dir / "crow.toml") + "\n[dependencies.liba]\ngit = '" +
                   r1.generic_string() + "'\ntag = \"v1\"\n[dependencies.libb]\ngit = '" +
                   r2.generic_string() + "'\ntag = \"v1\"\n[dependencies.libc]\ngit = '" +
                   r3.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir / "src" / "main.c",
               "#include <liba.h>\n#include <libb.h>\n#include <libc.h>\n"
               "int main(void) { return liba_val() + libb_val() + libc_val(); }\n");

    build_project(dir, false);
    CHECK(result(dir, "usepar") == 9);
    Lock lock = load_lock(dir / "crow.lock");
    CHECK(lock.count("liba") == 1);
    CHECK(lock.count("libb") == 1);
    CHECK(lock.count("libc") == 1);
}

TEST_CASE("depends-on and automatic sequential fallback order dependent builds")
{
    platform::set_environment("CROW_CACHE", (base() / "cache_dag").string());
    remove_tree(base() / "cache_dag");

    fs::path repo_a = base() / "dag_a";
    remove_tree(repo_a);
    write_file(repo_a / "a.h", "int a_val(void);\n");
    write_file(repo_a / "a.c", "int a_val(void) { return 5; }\n");
    write_file(repo_a / "CMakeLists.txt",
               "cmake_minimum_required(VERSION 3.20)\nproject(a C)\nadd_library(a STATIC a.c)\n"
               "install(TARGETS a DESTINATION lib)\ninstall(FILES a.h DESTINATION include)\n");
    git(repo_a, {"init", "-q"});
    git(repo_a, {"add", "-A"});
    git(repo_a, {"commit", "-qm", "c"});
    git(repo_a, {"tag", "v1"});

    fs::path repo_b = base() / "dag_b";
    remove_tree(repo_b);
    write_file(repo_b / "b.h", "int b_val(void);\n");
    write_file(repo_b / "b.c", "#include <a.h>\nint b_val(void) { return a_val() + 2; }\n");
    write_file(repo_b / "CMakeLists.txt",
               "cmake_minimum_required(VERSION 3.20)\nproject(b C)\n"
               "find_path(A_INC a.h REQUIRED)\n"
               "add_library(b STATIC b.c)\n"
               "target_include_directories(b PRIVATE ${A_INC})\n"
               "install(TARGETS b DESTINATION lib)\ninstall(FILES b.h DESTINATION include)\n");
    git(repo_b, {"init", "-q"});
    git(repo_b, {"add", "-A"});
    git(repo_b, {"commit", "-qm", "c"});
    git(repo_b, {"tag", "v1"});

    fs::path dir1 = base() / "dag_explicit";
    remove_tree(dir1);
    init_project(dir1, "dag_explicit", false);
    write_file(dir1 / "crow.toml",
               read_file(dir1 / "crow.toml") + "\n[dependencies.b]\ngit = '" +
                   repo_b.generic_string() +
                   "'\ntag = \"v1\"\ndepends-on = [\"a\"]\n[dependencies.a]\ngit = '" +
                   repo_a.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir1 / "src" / "main.c", "#include <b.h>\nint main(void) { return b_val(); }\n");
    build_project(dir1, false);
    CHECK(result(dir1, "dag_explicit") == 7);

    fs::path dir2 = base() / "dag_fallback";
    remove_tree(dir2);
    init_project(dir2, "dag_fallback", false);
    write_file(dir2 / "crow.toml", read_file(dir2 / "crow.toml") + "\n[dependencies.a]\ngit = '" +
                                       repo_a.generic_string() +
                                       "'\ntag = \"v1\"\n[dependencies.b]\ngit = '" +
                                       repo_b.generic_string() + "'\ntag = \"v1\"\n");
    write_file(dir2 / "src" / "main.c", "#include <b.h>\nint main(void) { return b_val(); }\n");
    build_project(dir2, false);
    CHECK(result(dir2, "dag_fallback") == 7);
}

TEST_CASE("dep_source_kind, is_cached, and svn revision validation work")
{
    Dependency g;
    g.name = "g";
    g.git = "https://example.com/g.git";
    CHECK(dep_source_kind(g) == "git");

    Dependency s;
    s.name = "s";
    s.svn = "https://example.com/svn/trunk";
    s.rev = "r123";
    CHECK(dep_source_kind(s) == "svn");

    Dependency h;
    h.name = "h";
    h.hg = "https://example.com/hg/repo";
    h.tag = "v1";
    CHECK(dep_source_kind(h) == "hg");

    Dependency u;
    u.name = "u";
    u.url = "https://example.com/u.tar.gz";
    u.sha256 = "abcd";
    CHECK(dep_source_kind(u) == "url");

    Dependency p;
    p.name = "p";
    p.path = "local";
    CHECK(dep_source_kind(p) == "path");

    platform::set_environment("CROW_CACHE", (base() / "cache_vcs").string());
    fs::create_directories(base() / "cache_vcs" / "s-123");
    CHECK(is_cached(s, Lock{}));

    Lock lock;
    lock["h"] = {h.hg, "v1", "deadbeef"};
    fs::create_directories(base() / "cache_vcs" / "h-deadbeef");
    CHECK(is_cached(h, lock));

    s.rev = "abc";
    CHECK_THROWS_AS(fetch(s, lock), Error);
}
