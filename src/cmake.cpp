#include "cmake.hpp"
#include "json.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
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

        const std::set<std::string> &extra_tokens()
        {
            static const std::set<std::string> extras = {
                "TEST",        "TESTS",         "TESTING",  "EXAMPLE",   "EXAMPLES",   "DOC",
                "DOCS",        "DOCUMENTATION", "BENCH",    "BENCHMARK", "BENCHMARKS", "FUZZ",
                "FUZZER",      "FUZZERS",       "FUZZING",  "DEMO",      "DEMOS",      "TOOL",
                "TOOLS",       "PROGRAM",       "PROGRAMS", "EXE",       "EXES",       "EXECUTABLE",
                "EXECUTABLES", "SAMPLE",        "SAMPLES",  "UTILS",     "UTILITIES",  "MANPAGES",
                "WERROR"};
            return extras;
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
        const auto &extras = extra_tokens();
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

    std::vector<std::string> disable_extra_switches(const CMakeCache &cache,
                                                    const std::set<std::string> &keep)
    {
        const auto &extras = extra_tokens();
        std::vector<std::string> out;
        for (const auto &[name, value] : cache) {
            if (keep.count(name) || is_on(value))
                continue;
            std::vector<std::string> parts = tokens(name);
            if (!negated(parts))
                continue;
            bool extra = false;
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

    std::vector<std::pair<std::string, std::string>>
    static_switches(const CMakeCache &cache, const std::set<std::string> &keep)
    {
        std::vector<std::pair<std::string, std::string>> out;
        auto bsl = cache.find("BUILD_STATIC_LIBS");
        if (bsl != cache.end() && !keep.count("BUILD_STATIC_LIBS") && !is_on(bsl->second))
            out.emplace_back("BUILD_STATIC_LIBS", "ON");

        auto ends_with = [](const std::string &s, const std::string &suffix) {
            return s.size() >= suffix.size() &&
                   s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        for (const auto &[name, value] : cache) {
            if (keep.count(name) || !is_on(value))
                continue;
            std::string prefix;
            if (ends_with(name, "_SHARED_LIBS"))
                prefix = name.substr(0, name.size() - 12);
            else if (ends_with(name, "_SHARED"))
                prefix = name.substr(0, name.size() - 7);
            else
                continue;
            for (const std::string &candidate : {prefix + "_STATIC_LIBS", prefix + "_STATIC"}) {
                auto found = cache.find(candidate);
                if (found != cache.end() && !keep.count(candidate) && !is_on(found->second)) {
                    out.emplace_back(name, "OFF");
                    out.emplace_back(candidate, "ON");
                    break;
                }
            }
        }
        return out;
    }

    std::vector<std::pair<std::string, std::string>>
    string_static_switches(const fs::path &cache_file, const std::set<std::string> &keep)
    {
        std::vector<std::pair<std::string, std::string>> out;
        if (!fs::exists(cache_file))
            return out;
        auto ends_with = [](const std::string &s, const std::string &suffix) {
            return s.size() >= suffix.size() &&
                   s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        std::istringstream lines(read_file(cache_file));
        for (std::string line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#' || line.rfind("//", 0) == 0)
                continue;
            size_t colon = line.find(':'), equals = line.find('=');
            if (colon == std::string::npos || equals == std::string::npos || colon > equals)
                continue;
            std::string type = line.substr(colon + 1, equals - colon - 1);
            if (type != "STRING" && type != "UNINITIALIZED")
                continue;
            std::string name = line.substr(0, colon);
            if (keep.count(name))
                continue;
            if (!ends_with(name, "LIBRARY_TYPE") && !ends_with(name, "LIB_TYPE") &&
                !ends_with(name, "LINK_TYPE") && !ends_with(name, "BUILD_LIB_TYPE"))
                continue;
            std::string val = squash(line.substr(equals + 1));
            if (val == "SHARED" || val == "BOTH" || val == "DYNAMIC" || val == "DEFAULT")
                out.emplace_back(name, "STATIC");
        }
        return out;
    }

    std::vector<std::string> read_cmake_preset_args(const fs::path &source,
                                                    const std::string &preset_name)
    {
        std::map<std::string, Json> presets;
        for (const char *file : {"CMakePresets.json", "CMakeUserPresets.json"}) {
            fs::path p = source / file;
            if (!fs::exists(p))
                continue;
            Json root = parse_json(read_file(p));
            const Json &configure_presets = json_field(root, "configurePresets");
            if (configure_presets.is_array()) {
                for (const auto &item : configure_presets) {
                    std::string name = json_string(json_field(item, "name"));
                    if (!name.empty())
                        presets[name] = item;
                }
            }
        }
        if (presets.find(preset_name) == presets.end())
            throw Error("CMake preset '" + preset_name + "' not found");

        std::map<std::string, std::string> vars;
        std::set<std::string> visited;
        std::function<void(const std::string &)> collect = [&](const std::string &name) {
            if (!visited.insert(name).second)
                return;
            auto it = presets.find(name);
            if (it == presets.end())
                return;
            const Json &inherits = json_field(it->second, "inherits");
            if (inherits.is_string())
                collect(json_string(inherits));
            else if (inherits.is_array())
                for (const auto &parent : inherits)
                    if (parent.is_string())
                        collect(json_string(parent));

            const Json &cache_vars = json_field(it->second, "cacheVariables");
            if (cache_vars.is_object()) {
                for (const auto &[key, val] : cache_vars.items()) {
                    const Json &v = val.is_object() ? json_field(val, "value") : val;
                    if (v.is_string())
                        vars[key] = json_string(v);
                    else if (v.is_boolean())
                        vars[key] = json_bool(v) ? "ON" : "OFF";
                }
            }
        };
        collect(preset_name);

        std::vector<std::string> out;
        for (const auto &[key, val] : vars)
            out.push_back("-D" + key + "=" + val);
        return out;
    }

    void write_cmake_api_query(const fs::path &build_dir)
    {
        write_file(build_dir / ".cmake" / "api" / "v1" / "query" / "client-crow" / "codemodel-v2",
                   "");
    }

    CMakeFileApi read_cmake_file_api(const fs::path &build_dir)
    {
        CMakeFileApi out;
        fs::path reply = build_dir / ".cmake" / "api" / "v1" / "reply";
        if (!fs::is_directory(reply))
            return out;

        std::vector<fs::path> indices;
        for (const auto &entry : fs::directory_iterator(reply)) {
            std::string name = entry.path().filename().string();
            if (name.rfind("index-", 0) == 0 && entry.path().extension() == ".json")
                indices.push_back(entry.path());
        }
        if (indices.empty())
            return out;
        std::sort(indices.begin(), indices.end());
        Json index = parse_json(read_file(indices.back()));
        std::string codemodel_file;
        const Json &objects = json_field(index, "objects");
        if (objects.is_array()) {
            for (const auto &obj : objects) {
                if (json_string(json_field(obj, "kind")) == "codemodel") {
                    codemodel_file = json_string(json_field(obj, "jsonFile"));
                    break;
                }
            }
        }
        if (codemodel_file.empty() || !is_within(reply, reply / codemodel_file) ||
            !fs::exists(reply / codemodel_file))
            return out;

        Json codemodel = parse_json(read_file(reply / codemodel_file));
        const Json &configs = json_field(codemodel, "configurations");
        if (!configs.is_array() || configs.empty())
            return out;

        auto is_extra_name = [](const std::string &s) {
            std::string up;
            for (unsigned char c : s)
                up += static_cast<char>(std::toupper(c));
            for (const char *bad : {"TEST", "EXAMPLE", "BENCH", "DEMO", "FUZZ", "SAMPLE"})
                if (up.find(bad) != std::string::npos)
                    return true;
            return false;
        };

        auto add_unique = [](std::vector<std::string> &list, const std::string &item) {
            if (std::find(list.begin(), list.end(), item) == list.end())
                list.push_back(item);
        };

        std::map<std::string, Json> targets_by_id;
        std::vector<std::string> static_ids;
        const Json &targets = json_field(configs[0], "targets");
        if (targets.is_array()) {
            for (const auto &ref : targets) {
                std::string file = json_string(json_field(ref, "jsonFile"));
                if (file.empty() || !is_within(reply, reply / file) || !fs::exists(reply / file))
                    continue;
                Json target = parse_json(read_file(reply / file));
                if (json_string(json_field(target, "type")) != "STATIC_LIBRARY")
                    continue;
                std::string name = json_string(json_field(target, "name"));
                std::string folder = json_string(json_field(json_field(target, "folder"), "name"));
                if (is_extra_name(name) || is_extra_name(folder))
                    continue;
                std::string id = json_string(json_field(target, "id"));
                targets_by_id[id] = std::move(target);
                static_ids.push_back(id);
            }
        }

        std::set<std::string> visited;
        std::vector<std::string> post_order;
        std::function<void(const std::string &)> visit = [&](const std::string &id) {
            if (!visited.insert(id).second)
                return;
            auto it = targets_by_id.find(id);
            if (it == targets_by_id.end())
                return;
            const Json &deps = json_field(it->second, "dependencies");
            if (deps.is_array()) {
                for (const auto &dep : deps)
                    visit(json_string(json_field(dep, "id")));
            }
            post_order.push_back(id);
        };
        for (const auto &id : static_ids)
            visit(id);

        std::reverse(post_order.begin(), post_order.end());
        for (const auto &id : post_order) {
            const Json &target = targets_by_id.at(id);
            const Json &artifacts = json_field(target, "artifacts");
            if (artifacts.is_array()) {
                for (const auto &art : artifacts) {
                    std::string rel = json_string(json_field(art, "path"));
                    if (!rel.empty() && is_within(build_dir, build_dir / rel)) {
                        fs::path full = (build_dir / rel).lexically_normal();
                        out.artifacts.push_back(full);
                        add_unique(out.lib_order, full.filename().string());
                    }
                }
            }
            const Json &compile_groups = json_field(target, "compileGroups");
            if (compile_groups.is_array()) {
                for (const auto &cg : compile_groups) {
                    const Json &defines = json_field(cg, "defines");
                    if (!defines.is_array())
                        continue;
                    for (const auto &def : defines) {
                        std::string d = json_string(json_field(def, "define"));
                        if (d.empty() || d == "NDEBUG" ||
                            d.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
                            (d.size() >= 8 && d.compare(d.size() - 8, 8, "_EXPORTS") == 0))
                            continue;
                        if (d.find("STATIC") != std::string::npos ||
                            d.find("WINAPI") != std::string::npos ||
                            d.find("NO_EXPORTS") != std::string::npos)
                            add_unique(out.defines, d);
                    }
                }
            }
            const Json &fragments = json_field(json_field(target, "link"), "commandFragments");
            if (fragments.is_array()) {
                for (const auto &frag : fragments) {
                    if (json_string(json_field(frag, "role")) != "libraries")
                        continue;
                    std::istringstream words(json_string(json_field(frag, "fragment")));
                    for (std::string word; words >> word;) {
                        if (word.rfind("-l", 0) == 0)
                            word = word.substr(2);
                        else if (word.size() > 4 && word.compare(word.size() - 4, 4, ".lib") == 0 &&
                                 word.find('/') == std::string::npos &&
                                 word.find('\\') == std::string::npos)
                            word = word.substr(0, word.size() - 4);
                        else
                            continue;
                        if (!word.empty() && platform::is_system_library(word))
                            add_unique(out.system_libs, word);
                    }
                }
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
            {"openal-soft", {"-DCMAKE_CXX_FLAGS=-Dnonblocking=__crow_no_nb"}},
        };
        auto found = recipes.find(name);
        return found == recipes.end() ? std::vector<std::string>{} : found->second;
    }
}
