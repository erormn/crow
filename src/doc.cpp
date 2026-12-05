#include "doc.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

namespace crow {

    std::string generate_doxyfile(const Manifest &m, const std::filesystem::path &output_dir)
    {
        std::string inputs;
        auto add_input = [&](const std::string &dir) {
            if (!inputs.empty())
                inputs += " ";
            inputs += dir;
        };
        add_input("include");
        add_input("src");
        for (const auto &dir : m.build.include_dirs)
            add_input("\"" + dir + "\"");

        std::string out;
        out += "PROJECT_NAME           = \"" + m.name + "\"\n";
        out += "OUTPUT_DIRECTORY       = \"" + output_dir.generic_string() + "\"\n";
        out += "INPUT                  = " + inputs + "\n";
        out += "RECURSIVE              = YES\n";
        out += "EXTRACT_ALL            = YES\n";
        out += "GENERATE_HTML          = YES\n";
        out += "GENERATE_LATEX         = NO\n";
        out += "QUIET                  = YES\n";
        out += "WARN_IF_UNDOCUMENTED   = NO\n";
        return out;
    }

    std::filesystem::path doc_project(const std::filesystem::path &root, bool open)
    {
        namespace fs = std::filesystem;
        Manifest m = load_manifest(root / "crow.toml");
        auto start = std::chrono::steady_clock::now();

        fs::path out_dir = root / "target" / "doc";
        fs::create_directories(out_dir);
        fs::path doxyfile = out_dir / "Doxyfile";
        write_file(doxyfile, generate_doxyfile(m, out_dir));

        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        TaskView view(std::cout, "[doc] " + m.name, tty, color, platform::terminal_width());
        std::string output;
        int code = run_piped({{"doxygen", doxyfile.string()}, root, {}},
                             [&](const std::string &chunk) { output += chunk; });
        if (code == 127) {
            view.summary({failed_line(start)});
            view.finish(false);
            throw Error("doxygen not found on PATH; install Doxygen to generate documentation");
        }
        if (code != 0) {
            if (output.empty())
                view.summary({failed_line(start)});
            else
                view.summary({failed_line(start), output});
            view.finish(false);
            throw Error("doxygen failed");
        }

        fs::path index = out_dir / "html" / "index.html";
        view.summary({index.generic_string(), done_line(start)});
        view.finish(true);
        if (open && fs::is_regular_file(index))
            platform::open_path(index);
        return index;
    }

}
