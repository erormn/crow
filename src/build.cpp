#include "build.hpp"
#include "manifest.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <algorithm>
#include <cstdlib>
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

    void build_project(const fs::path &root, bool release)
    {
        Manifest m = load_manifest(root / "crow.toml");
        if (!m.deps.empty())
            throw Error("building dependencies is not implemented yet");

        std::vector<fs::path> sources;
        if (fs::is_directory(root / "src"))
            for (const auto &entry : fs::recursive_directory_iterator(root / "src"))
                if (entry.is_regular_file() && entry.path().extension() == ".c")
                    sources.push_back(entry.path().lexically_relative(root));
        if (sources.empty())
            throw Error("no .c files under src/");
        std::sort(sources.begin(), sources.end());

        const char *env_cc = std::getenv("CC");
        std::string cc = env_cc && *env_cc ? env_cc : platform::default_compiler();
        bool lib = m.type == "lib";
        std::string output = m.name + (lib ? platform::library_suffix() : platform::exe_suffix());
        fs::path outdir = fs::path("target") / (release ? "release" : "debug");

        std::string ninja = "cc = " + dollars(platform::command_line({{cc}, {}, {}})) + "\n";
        ninja += "ar = " + platform::archiver() + "\n";
        ninja += "cflags = -std=" + m.c_standard + (release ? " -O2" : " -g -O0") +
                 " -Iinclude -Isrc\n\n";
        ninja += "rule cc\n  command = $cc $cflags -MMD -MF $out.d -c $in -o $out\n"
                 "  depfile = $out.d\n  deps = gcc\n  description = Building unit $in\n";
        ninja += "rule link\n  command = $cc $cflags $in -o $out\n  description = Linking $out\n";
        ninja += "rule archive\n  command = $ar rcs $out $in\n  description = Archiving $out\n\n";

        std::string objects;
        for (const auto &source : sources) {
            std::string in = source.generic_string();
            std::string object = escape((outdir / "obj" / source).generic_string() + ".obj");
            ninja += "build " + object + ": cc " + escape(in) + "\n";
            objects += " " + object;
        }
        ninja += "build " + escape((outdir / output).generic_string()) + ": " +
                 (lib ? "archive" : "link") + objects + "\n";

        fs::path file = outdir / "build.ninja";
        write_file(root / file, ninja);
        if (lib)
            fs::remove(root / outdir / output);
        run_checked({{"ninja", "-f", file.generic_string()}, root, {}}, {}, "building " + m.name);
    }

}
