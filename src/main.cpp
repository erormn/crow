#include "build.hpp"
#include "fetch.hpp"
#include "init.hpp"
#include "manifest.hpp"
#include "report.hpp"
#include "util.hpp"
#include <iostream>
#include <map>
#include <vector>

namespace {

    int usage()
    {
        std::cerr << "usage: crow init [name] [--lib]\n"
                     "       crow add <name> --git <url> (--tag <t> | --rev <r>)\n"
                     "       crow add <name> --url <url> --sha256 <hash>\n"
                     "       crow remove <name>\n"
                     "       crow build [--release] [--verbose]\n"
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
            std::cout << "[init] " << name << "\n  Created project in " << dir.string() << "\n  "
                      << crow::done_line(start) << "\n";
            return 0;
        }

        if (command == "add" && args.size() >= 2) {
            crow::Dependency dep;
            dep.name = args[1];
            std::map<std::string, std::string *> flags = {{"--git", &dep.git},
                                                          {"--tag", &dep.tag},
                                                          {"--rev", &dep.rev},
                                                          {"--url", &dep.url},
                                                          {"--sha256", &dep.sha256}};
            for (size_t i = 2; i < args.size(); i += 2) {
                auto flag = flags.find(args[i]);
                if (flag == flags.end() || i + 1 >= args.size())
                    return usage();
                *flag->second = args[i + 1];
            }
            if (!crow::valid_name(dep.name))
                throw crow::Error("invalid dependency name '" + dep.name + "'");
            crow::add_dependency("crow.toml", dep);
            std::cout << "[add] " << dep.name << "\n  Recorded in crow.toml\n"
                      << "  Fetched and built on the next crow build\n  " << crow::done_line(start)
                      << "\n";
            return 0;
        }

        if (command == "remove" && args.size() == 2) {
            crow::remove_dependency("crow.toml", args[1]);
            std::cout << "[remove] " << args[1] << "\n  Removed from crow.toml\n  "
                      << crow::done_line(start) << "\n";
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

        if (command == "update" && args.size() <= 2) {
            crow::update_lock(fs::current_path(), args.size() == 2 ? args[1] : "");
            std::cout << "[update]\n  Wrote crow.lock\n  " << crow::done_line(start) << "\n";
            return 0;
        }

        if (command == "clean" && args.size() == 1) {
            if (!fs::exists("crow.toml"))
                throw crow::Error("no crow.toml here");
            auto removed = fs::remove_all("target");
            std::cout << "[clean]\n  Removed " << removed << " files and folders\n  "
                      << crow::done_line(start) << "\n";
            return 0;
        }

        return usage();
    }

}

int main(int argc, char **argv)
{
    auto start = std::chrono::steady_clock::now();
    try {
        return dispatch({argv + 1, argv + argc}, start);
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << "\n  " << crow::failed_line(start) << '\n';
        return 1;
    }
}
