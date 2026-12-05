#include "build.hpp"
#include "cmake.hpp"
#include "doc.hpp"
#include "fetch.hpp"
#include "init.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "self_update.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <iostream>
#include <map>
#include <vector>

namespace {

    bool use_color()
    {
        return crow::platform::is_terminal() &&
               crow::platform::environment_variable("NO_COLOR").empty();
    }

    void print(std::ostream &out, const std::vector<std::string> &lines)
    {
        bool color = use_color();
        for (const auto &line : lines)
            out << crow::paint(line, color) << '\n';
    }

    void parse_feature_list(const std::string &arg, std::vector<std::string> &dst)
    {
        std::string cur;
        for (char c : arg) {
            if (c == ',' || c == ' ' || c == '\t') {
                if (!cur.empty()) {
                    dst.push_back(cur);
                    cur.clear();
                }
            } else {
                cur += c;
            }
        }
        if (!cur.empty())
            dst.push_back(cur);
    }

    int usage()
    {
        std::cerr
            << crow::paint("[usage]", use_color()) << "\n"
            << "usage: crow init [name] [--lib]\n"
               "       crow add <git-url> [--name <n>] [--tag <t> | --rev <r>] [--header-only]\n"
               "       crow add --svn <url> [--rev <r>] [--name <n>] [--header-only]\n"
               "       crow add --hg <url> [--tag <t> | --rev <r>] [--name <n>] [--header-only]\n"
               "       crow add --url <url> --sha256 <hash> [--name <n>]\n"
               "       crow remove <name>\n"
               "       crow build [--release] [--verbose] [--bin <name>] [--features <f1,f2>]\n"
               "                  [--no-default-features] [--all-features]\n"
               "       crow run [--release] [--verbose] [--bin <name>] [--features <f1,f2>]\n"
               "                [--no-default-features] [--all-features] [-- args]\n"
               "       crow test [--release] [--verbose] [--features <f1,f2>]\n"
               "                 [--no-default-features] [--all-features] [filter]\n"
               "       crow check [--release] [--verbose] [--features <f1,f2>]\n"
               "                  [--no-default-features] [--all-features]\n"
               "       crow tree\n"
               "       crow doc [--open]\n"
               "       crow clean\n"
               "       crow update [name]\n"
               "       crow self-update [--force]\n"
               "       crow --version\n";
        return 2;
    }

    int dispatch(const std::vector<std::string> &args, std::chrono::steady_clock::time_point start)
    {
        namespace fs = std::filesystem;
        if (args.empty())
            return usage();
        const std::string &command = args[0];
        if (command == "--version" || command == "-V") {
            std::cout << "crow " << CROW_VERSION << '\n';
            return 0;
        }
        if (command == "self-update") {
            bool force = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--force")
                    force = true;
                else
                    return usage();
            }
            crow::self_update(CROW_VERSION, force);
            return 0;
        }
        if (command == "tree") {
            if (args.size() > 1)
                return usage();
            std::cout << crow::dependency_tree(fs::current_path());
            return 0;
        }
        if (command == "doc") {
            bool open = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--open")
                    open = true;
                else
                    return usage();
            }
            crow::doc_project(fs::current_path(), open);
            return 0;
        }
        if (command == "check") {
            crow::BuildOptions options;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else
                    return usage();
            }
            crow::check_project(fs::current_path(), options);
            return 0;
        }

        if (command == "init") {
            std::string name;
            bool lib = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--lib")
                    lib = true;
                else if (name.empty() && args[i].rfind("-", 0) != 0)
                    name = args[i];
                else
                    return usage();
            }
            fs::path dir = fs::current_path();
            if (name.empty())
                name = dir.filename().string();
            else
                dir /= name;
            crow::init_project(dir, name, lib);
            print(std::cout, {"[init] " + name, "  Created project in " + dir.string(),
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "add" && args.size() >= 2) {
            crow::Dependency dep;
            std::string positional;
            std::map<std::string, std::string *> flags = {
                {"--name", &dep.name}, {"--git", &dep.git},      {"--svn", &dep.svn},
                {"--hg", &dep.hg},     {"--tag", &dep.tag},      {"--rev", &dep.rev},
                {"--url", &dep.url},   {"--sha256", &dep.sha256}};
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--header-only") {
                    dep.build_system = "none";
                    continue;
                }
                auto flag = flags.find(args[i]);
                if (flag != flags.end() && i + 1 < args.size())
                    *flag->second = args[++i];
                else if (flag == flags.end() && positional.empty() && args[i].rfind("-", 0) != 0)
                    positional = args[i];
                else
                    return usage();
            }
            if (!positional.empty()) {
                if (positional.find_first_of("/\\:") != std::string::npos && dep.git.empty())
                    dep.git = positional;
                else if (dep.name.empty())
                    dep.name = positional;
                else
                    return usage();
            }
            if (dep.git.empty() && dep.svn.empty() && dep.hg.empty() && dep.url.empty())
                return usage();
            if (dep.name.empty()) {
                const std::string &src = !dep.git.empty()   ? dep.git
                                         : !dep.svn.empty() ? dep.svn
                                         : !dep.hg.empty()  ? dep.hg
                                                            : dep.url;
                dep.name = crow::name_from_url(src);
            }
            if (!crow::valid_name(dep.name))
                throw crow::Error("invalid dependency name '" + dep.name + "'");
            if (!dep.git.empty() && dep.tag.empty() && dep.rev.empty())
                crow::pick_latest(dep);
            crow::add_dependency("crow.toml", dep);
            print(std::cout, {"[add] " + dep.name,
                              "  Added " +
                                  (dep.tag.empty() ? dep.rev.empty() ? std::string("archive")
                                                                     : dep.rev.substr(0, 10)
                                                   : dep.tag) +
                                  " to dependencies",
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "remove" && args.size() == 2) {
            crow::remove_dependency("crow.toml", args[1]);
            print(std::cout, {"[remove] " + args[1], "  Removed from dependencies",
                              "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "build") {
            crow::BuildOptions options;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--bin" && i + 1 < args.size())
                    options.bin = args[++i];
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else
                    return usage();
            }
            crow::build_project(fs::current_path(), options);
            return 0;
        }

        if (command == "run") {
            crow::BuildOptions options;
            size_t i = 1;
            for (; i < args.size() && args[i] != "--"; ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--bin" && i + 1 < args.size())
                    options.bin = args[++i];
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else
                    return usage();
            }
            auto bins = crow::list_bins(fs::current_path(), options);
            if (!options.bin.empty()) {
                if (std::find(bins.begin(), bins.end(), options.bin) == bins.end())
                    throw crow::Error("no binary target named '" + options.bin + "'");
            } else if (bins.empty()) {
                throw crow::Error("only a bin project can be run");
            } else if (bins.size() == 1) {
                options.bin = bins[0];
            } else {
                std::string joined;
                for (const auto &b : bins)
                    joined += (joined.empty() ? "" : ", ") + b;
                throw crow::Error("multiple binary targets available (" + joined +
                                  "); pass --bin <name>");
            }
            crow::Command program;
            program.argv = {crow::build_project(fs::current_path(), options).string()};
            if (i < args.size())
                program.argv.insert(program.argv.end(), args.begin() + i + 1, args.end());
            std::cout << std::flush;
            return crow::run(program, fs::path());
        }

        if (command == "test") {
            crow::BuildOptions options;
            std::string filter;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    options.release = true;
                else if (args[i] == "--verbose")
                    options.verbose = true;
                else if (args[i] == "--no-default-features")
                    options.no_default_features = true;
                else if (args[i] == "--all-features")
                    options.all_features = true;
                else if (args[i] == "--features" && i + 1 < args.size())
                    parse_feature_list(args[++i], options.features);
                else if (filter.empty() && args[i].rfind("-", 0) != 0)
                    filter = args[i];
                else
                    return usage();
            }
            return crow::test_project(fs::current_path(), options, filter);
        }

        if (command == "update" && args.size() <= 2) {
            crow::update_lock(fs::current_path(), args.size() == 2 ? args[1] : "");
            print(std::cout, {"[update]", "  Wrote crow.lock", "  " + crow::done_line(start)});
            return 0;
        }

        if (command == "clean" && args.size() == 1) {
            if (!fs::exists("crow.toml"))
                throw crow::Error("no crow.toml here");
            bool tty = crow::platform::is_terminal();
            bool color = use_color();
            crow::TaskView view(std::cout, "[clean]", tty, color, crow::platform::terminal_width());
            view.line("Scanning target...");
            auto removed =
                crow::remove_tree("target", [&](std::uintmax_t done, std::uintmax_t total) {
                    view.replace("Removing " + std::to_string(done) + "/" + std::to_string(total) +
                                 " files and folders");
                });
            view.summary({"Removed " + std::to_string(removed) + " files and folders",
                          crow::done_line(start)});
            view.finish(true);
            return 0;
        }

        return usage();
    }

}

int main(int argc, char **argv)
{
    int wrapped = crow::compiler_wrapper_main(argc, argv);
    if (wrapped >= 0)
        return wrapped;
    auto start = std::chrono::steady_clock::now();
    try {
        return dispatch({argv + 1, argv + argc}, start);
    } catch (const std::exception &e) {
        print(std::cerr, {std::string("error: ") + e.what(), "  " + crow::failed_line(start)});
        return 1;
    }
}
