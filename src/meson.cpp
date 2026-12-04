#include "meson.hpp"
#include "json.hpp"
#include <cctype>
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
        for (const auto &opt : options.as_array()) {
            std::string name = opt.get("name").as_string();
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
            std::string type = opt.get("type").as_string();
            const Json &value = opt.get("value");
            if (type == "boolean" && value.as_bool(false))
                out.push_back("-D" + name + "=false");
            else if (type == "feature" && value.as_string() == "enabled")
                out.push_back("-D" + name + "=disabled");
        }
        return out;
    }

}
