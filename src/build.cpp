#include "build.hpp"
#include "deps.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "report.hpp"
#include "util.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <vector>

namespace crow {

    namespace {

        std::string escape(const std::string &text)
        {
            std::string out;
            for (char c : text) {
                if (c == '$' || c == ':' || c == ' ')
                    out += '$';
                out += c;
            }
            return out;
        }

        std::string dollars(const std::string &text)
        {
            std::string out;
            for (char c : text) {
                if (c == '$')
                    out += '$';
                out += c;
            }
            return out;
        }

    }

    fs::path build_project(const fs::path &root, bool release, bool verbose)
    {
        Manifest m = load_manifest(root / "crow.toml");

        std::vector<fs::path> sources;
        if (fs::is_directory(root / "src"))
            for (const auto &entry : fs::recursive_directory_iterator(root / "src"))
                if (entry.is_regular_file() && entry.path().extension() == ".c")
                    sources.push_back(entry.path().lexically_relative(root));
        if (sources.empty())
            throw Error("no .c files under src/");
        std::sort(sources.begin(), sources.end());

        auto start = std::chrono::steady_clock::now();
        DepsResult deps = build_deps(root, m, release, verbose);

        std::string env_cc = platform::environment_variable("CC");
        std::string cc = env_cc.empty() ? platform::default_compiler() : env_cc;
        bool lib = m.type == "lib";
        std::string output = m.name + (lib ? platform::library_suffix() : platform::exe_suffix());
        fs::path outdir = fs::path("target") / (release ? "release" : "debug");

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "ar = " + platform::archiver() + "\n";
        ninja +=
            "cflags = -std=" + m.c_standard + (release ? " -O2" : " -g -O0") + " -Iinclude -Isrc";
        for (const auto &dir : deps.include_dirs)
            ninja += " " + dollars(platform::command_line({{"-I" + dir.generic_string()}, {}, {}}));
        for (const auto &def : deps.defines)
            ninja += " " + dollars(platform::command_line({{"-D" + def}, {}, {}}));
        std::string libs;
        for (const auto &library : deps.libraries)
            libs += " " + platform::command_line({{library.generic_string()}, {}, {}});
        for (const auto &arg : deps.link_args)
            libs += " " + platform::command_line({{arg}, {}, {}});
        for (const auto &name : platform::default_link_libs())
            libs += " -l" + name;
        ninja += "\nlibs =" + dollars(libs) + "\n\n";
        ninja += "rule cc\n  command = $cc $cflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Compiling $in\n";
        ninja +=
            "rule link\n  command = $cc $cflags $in $libs -o $out\n  description = Linking $out\n";
        ninja += "rule archive\n  command = $ar rcs $out $in\n  description = Archiving $out\n\n";

        std::string objects;
        for (const auto &source : sources) {
            std::string in = source.generic_string();
            std::string object = escape((outdir / "obj" / source).generic_string() + ".obj");
            ninja += "build " + object + ": cc " + escape(in) + "\n";
            objects += " " + object;
        }
        ninja += "build " + escape((outdir / output).generic_string()) + ": " +
                 (lib ? "archive" : "link") + objects;
        if (!lib && !deps.libraries.empty()) {
            ninja += " |";
            for (const auto &library : deps.libraries)
                ninja += " " + escape(library.generic_string());
        }
        ninja += "\n";

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        if (lib)
            fs::remove(root / outdir / output);
        Command command{{"ninja", "-f", file.generic_string()}, root, {}};
        if (verbose) {
            command.argv.push_back("-v");
            std::cout << platform::command_line(command) << std::endl;
            run_checked(command, {}, "building " + m.name);
            return root / outdir / output;
        }

        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        std::string profile = release ? "release" : "debug";
        TaskView view(std::cout, "[build] " + m.name + " (" + profile + ")", tty, color,
                      platform::terminal_width());
        NinjaReport report(view);
        fs::path log = root / outdir / "build.log";
        std::ofstream log_file(log, std::ios::binary);
        int code = run_piped(command, [&](const std::string &chunk) {
            log_file << chunk;
            report.feed(chunk);
        });
        report.flush();

        std::string counts = "Compiled " + counted(report.units(), "file") + ", " +
                             counted(report.warnings(), "warning");
        if (code == 0)
            view.summary(
                {counts, done_line(start) + ", " + dependencies(deps.up_to_date) + " up to date"});
        else
            view.summary(
                {counted(report.errors(), "error") + ", " + counted(report.warnings(), "warning"),
                 failed_line(start)});
        view.finish(code == 0);
        if (!report.diagnostics().empty())
            std::cout << "\n" << report.diagnostics() << "\n" << std::flush;
        if (code != 0)
            throw Error("building " + m.name + " failed\n  Log: " +
                        log.lexically_proximate(fs::current_path()).generic_string());
        return root / outdir / output;
    }

}
