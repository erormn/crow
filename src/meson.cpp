#include "meson.hpp"
#include "json.hpp"
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>

namespace crow {

    namespace {

        std::string upper_token(const std::string &text)
        {
            std::string out;
            for (unsigned char c : text)
                out += static_cast<char>(std::toupper(c));
            return out;
        }

        std::vector<std::string> split_option(const std::string &name)
        {
            std::vector<std::string> out;
            std::string current;
            for (char c : name) {
                if (c == '_' || c == '-') {
                    if (!current.empty()) {
                        out.push_back(upper_token(current));
                        current.clear();
                    }
                } else {
                    current += c;
                }
            }
            if (!current.empty())
                out.push_back(upper_token(current));
            return out;
        }

    }

    std::vector<std::string> meson_disable_args(const std::string &introspect_json,
                                                const std::set<std::string> &keep)
    {
        static const std::set<std::string> extras = {
            "TEST",       "TESTS", "TESTING", "EXAMPLE", "EXAMPLES", "DOC",   "DOCS",  "BENCHMARK",
            "BENCHMARKS", "FUZZ",  "DEMO",    "DEMOS",   "TOOL",     "TOOLS", "WERROR"};
        static const std::set<std::string> negated = {"DISABLE", "NO", "SKIP", "WITHOUT"};

        Json options = parse_json(introspect_json);
        std::vector<std::string> out;
        if (!options.is_array())
            return out;
        for (const auto &opt : options) {
            std::string name = json_string(json_field(opt, "name"));
            if (name.empty() || keep.count(name))
                continue;
            std::vector<std::string> parts = split_option(name);
            bool is_negated = false;
            bool is_extra = false;
            for (const auto &part : parts) {
                if (negated.count(part))
                    is_negated = true;
                if (extras.count(part))
                    is_extra = true;
            }
            if (is_negated || !is_extra)
                continue;
            std::string type = json_string(json_field(opt, "type"));
            const Json &value = json_field(opt, "value");
            if (type == "boolean" && json_bool(value, false))
                out.push_back("-D" + name + "=false");
            else if (type == "feature" && json_string(value) == "enabled")
                out.push_back("-D" + name + "=disabled");
        }
        return out;
    }

    std::vector<std::filesystem::path> meson_static_artifacts(const std::string &targets_json)
    {
        auto is_extra_name = [](const std::string &s) {
            std::string up = upper_token(s);
            for (const char *bad : {"TEST", "EXAMPLE", "BENCH", "DEMO", "FUZZ", "SAMPLE"})
                if (up.find(bad) != std::string::npos)
                    return true;
            return false;
        };
        std::vector<std::filesystem::path> out;
        Json targets = parse_json(targets_json);
        if (!targets.is_array())
            return out;
        for (const auto &t : targets) {
            if (json_string(json_field(t, "type")) != "static library")
                continue;
            if (is_extra_name(json_string(json_field(t, "name"))))
                continue;
            const Json &filenames = json_field(t, "filename");
            if (!filenames.is_array())
                continue;
            for (const auto &f : filenames) {
                std::string p = json_string(f);
                if (!p.empty())
                    out.emplace_back(p);
            }
        }
        return out;
    }

    std::vector<std::string> meson_missing_dep_args(const std::string &setup_output,
                                                    const std::filesystem::path &source,
                                                    const std::set<std::string> &keep)
    {
        auto squash = [](const std::string &text) {
            std::string out;
            for (unsigned char c : text)
                if (std::isalnum(c))
                    out += static_cast<char>(std::tolower(c));
            return out;
        };

        std::set<std::string> missing;
        for (const char *marker : {"Dependency \"", "Run-time dependency "}) {
            for (size_t at = 0; (at = setup_output.find(marker, at)) != std::string::npos;) {
                at += std::strlen(marker);
                size_t end = at;
                while (end < setup_output.size() &&
                       (std::isalnum(static_cast<unsigned char>(setup_output[end])) ||
                        setup_output[end] == '_' || setup_output[end] == '-'))
                    ++end;
                std::string dep = squash(setup_output.substr(at, end - at));
                size_t eol = setup_output.find('\n', end);
                std::string rest = setup_output.substr(
                    end, eol == std::string::npos ? std::string::npos : eol - end);
                if (dep.size() >= 2 && (rest.find("found: NO") != std::string::npos ||
                                        rest.find("not found") != std::string::npos))
                    missing.insert(dep);
            }
        }
        if (missing.empty())
            return {};

        std::string opts_text;
        for (const char *file : {"meson_options.txt", "meson.options"}) {
            std::filesystem::path p = source / file;
            if (std::filesystem::exists(p)) {
                std::ifstream in(p, std::ios::binary);
                std::ostringstream buf;
                buf << in.rdbuf();
                opts_text += buf.str() + "\n";
            }
        }
        if (opts_text.empty())
            return {};

        std::vector<std::string> out;
        for (size_t at = 0; (at = opts_text.find("option(", at)) != std::string::npos;) {
            size_t close = opts_text.find(')', at);
            if (close == std::string::npos)
                break;
            std::string block = opts_text.substr(at, close - at + 1);
            at = close + 1;
            size_t q1 = block.find('\'');
            size_t q2 = q1 == std::string::npos ? std::string::npos : block.find('\'', q1 + 1);
            if (q1 == std::string::npos || q2 == std::string::npos)
                continue;
            std::string name = block.substr(q1 + 1, q2 - q1 - 1);
            if (keep.count(name))
                continue;
            std::string sq = squash(name);
            bool matched = false;
            for (const auto &m : missing)
                if (sq.find(m) != std::string::npos)
                    matched = true;
            if (!matched)
                continue;
            if (block.find("'feature'") != std::string::npos)
                out.push_back("-D" + name + "=disabled");
            else if (block.find("'boolean'") != std::string::npos)
                out.push_back("-D" + name + "=false");
        }
        return out;
    }
}
