#include "cmake.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace crow {

    namespace {

        std::vector<std::string> tokens(const std::string &name)
        {
            std::vector<std::string> out;
            std::istringstream parts(name);
            for (std::string part; std::getline(parts, part, '_');)
                if (!part.empty())
                    out.push_back(part);
            return out;
        }

        std::string squash(const std::string &text)
        {
            std::string out;
            for (unsigned char c : text)
                if (std::isalnum(c))
                    out += (char)std::toupper(c);
            return out;
        }

        bool is_on(const std::string &value)
        {
            std::string v = squash(value);
            return v == "ON" || v == "TRUE" || v == "YES" || v == "1" || v == "Y";
        }

        bool negated(const std::vector<std::string> &parts)
        {
            for (const auto &part : parts)
                if (part == "DISABLE" || part == "NO" || part == "SKIP" || part == "WITHOUT")
                    return true;
            return false;
        }

    }

    CMakeCache read_cmake_cache(const fs::path &file)
    {
        CMakeCache cache;
        if (!fs::exists(file))
            return cache;
        std::istringstream lines(read_file(file));
        for (std::string line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#' || line.rfind("//", 0) == 0)
                continue;
            size_t colon = line.find(':'), equals = line.find('=');
            if (colon == std::string::npos || equals == std::string::npos || colon > equals)
                continue;
            if (line.compare(colon + 1, equals - colon - 1, "BOOL") != 0)
                continue;
            cache[line.substr(0, colon)] = line.substr(equals + 1);
        }
        return cache;
    }

    std::vector<std::string> optional_switches(const CMakeCache &cache,
                                               const std::set<std::string> &keep)
    {
        static const std::set<std::string> extras = {
            "TEST",        "TESTS",         "TESTING",  "EXAMPLE",   "EXAMPLES",   "DOC",
            "DOCS",        "DOCUMENTATION", "BENCH",    "BENCHMARK", "BENCHMARKS", "FUZZ",
            "FUZZER",      "FUZZERS",       "FUZZING",  "DEMO",      "DEMOS",      "TOOL",
            "TOOLS",       "PROGRAM",       "PROGRAMS", "EXE",       "EXES",       "EXECUTABLE",
            "EXECUTABLES", "SAMPLE",        "SAMPLES",  "UTILS",     "UTILITIES",  "MANPAGES",
            "WERROR"};
        std::vector<std::string> out;
        for (const auto &[name, value] : cache) {
            if (keep.count(name) || !is_on(value))
                continue;
            std::vector<std::string> parts = tokens(name);
            if (negated(parts))
                continue;
            bool extra = name.find("FATAL_WARNINGS") != std::string::npos ||
                         name.find("WARNINGS_AS_ERRORS") != std::string::npos;
            for (const auto &part : parts)
                extra = extra || extras.count(part);
            if (extra)
                out.push_back(name);
        }
        return out;
    }

    std::vector<std::string> missing_package_switches(const std::string &output,
                                                      const CMakeCache &cache,
                                                      const std::set<std::string> &keep)
    {
        std::set<std::string> packages;
        for (const char *marker : {"Could NOT find ", "provided by \""}) {
            for (size_t at = 0; (at = output.find(marker, at)) != std::string::npos;) {
                at += std::string(marker).size();
                size_t end = at;
                while (end < output.size() && (std::isalnum((unsigned char)output[end]) ||
                                               output[end] == '_' || output[end] == '-'))
                    ++end;
                std::string package = squash(output.substr(at, end - at));
                if (package.size() >= 3)
                    packages.insert(package);
            }
        }
        std::vector<std::string> out;
        for (const auto &[name, value] : cache) {
            if (keep.count(name) || !is_on(value) || negated(tokens(name)))
                continue;
            std::string squashed = squash(name);
            for (const auto &package : packages)
                if (squashed.find(package) != std::string::npos) {
                    out.push_back(name);
                    break;
                }
        }
        return out;
    }

    std::vector<std::string> wrap_compiler(std::vector<std::string> args)
    {
        auto end = std::find(args.begin(), args.end(), "--");
        args.insert(end, "-Wno-error");
        return args;
    }

    int compiler_wrapper_main(int argc, char **argv)
    {
        if (argc < 3 || std::string(argv[1]) != "__cc")
            return -1;
        Command compiler;
        compiler.argv = wrap_compiler({argv + 2, argv + argc});
        return run(compiler, fs::path());
    }

    std::vector<std::string> recipe_args(const std::string &name)
    {
        static const std::map<std::string, std::vector<std::string>> recipes = {
            {"mbedtls", {"-DGEN_FILES=ON"}},
        };
        auto found = recipes.find(name);
        return found == recipes.end() ? std::vector<std::string>{} : found->second;
    }

}
