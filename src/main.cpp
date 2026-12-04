#include "build.hpp"
#include "cmake.hpp"
#include "fetch.hpp"
#include "init.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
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

    int usage()
    {
        std::cerr
            << crow::paint("[usage]", use_color()) << "\n"
            << "usage: crow init [name] [--lib]\n"
               "       crow add <git-url> [--name <n>] [--tag <t> | --rev <r>] [--header-only]\n"
               "       crow add --url <url> --sha256 <hash> [--name <n>]\n"
               "       crow remove <name>\n"
               "       crow build [--release] [--verbose]\n"
               "       crow run [--release] [-- args]\n"
               "       crow test [--release] [--verbose] [filter]\n"
               "       crow clean\n"
               "       crow update [name]\n";
        return 2;
    }

    int dispatch(const std::vector<std::string> &args, std::chrono::steady_clock::time_point start)
    {
        namespace fs = std::filesystem;
        if (args.empty())
            return usage();
        const std::string &command = args[0];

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
                {"--name", &dep.name}, {"--git", &dep.git}, {"--tag", &dep.tag},
                {"--rev", &dep.rev},   {"--url", &dep.url}, {"--sha256", &dep.sha256}};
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
            if (dep.git.empty() && dep.url.empty())
                return usage();
            if (dep.name.empty())
                dep.name = crow::name_from_url(dep.git.empty() ? dep.url : dep.git);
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
            bool release = false, verbose = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    release = true;
                else if (args[i] == "--verbose")
                    verbose = true;
                else
                    return usage();
            }
            crow::build_project(fs::current_path(), release, verbose);
            return 0;
        }

        if (command == "run") {
            bool release = false;
            size_t i = 1;
            for (; i < args.size() && args[i] != "--"; ++i) {
                if (args[i] != "--release")
                    return usage();
                release = true;
            }
            if (crow::load_manifest("crow.toml").type != "bin")
                throw crow::Error("only a bin project can be run");
            crow::Command program;
            program.argv = {crow::build_project(fs::current_path(), release).string()};
            if (i < args.size())
                program.argv.insert(program.argv.end(), args.begin() + i + 1, args.end());
            std::cout << std::flush;
            return crow::run(program, fs::path());
        }

        if (command == "test") {
            bool release = false, verbose = false;
            std::string filter;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--release")
                    release = true;
                else if (args[i] == "--verbose")
                    verbose = true;
                else if (filter.empty() && args[i].rfind("-", 0) != 0)
                    filter = args[i];
                else
                    return usage();
            }
            return crow::test_project(fs::current_path(), release, verbose, filter);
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
