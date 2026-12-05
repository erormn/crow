#include "json.hpp"
#include "util.hpp"

namespace crow {

    Json parse_json(const std::string &text)
    {
        try {
            return nlohmann::json::parse(
                text, [](int depth, nlohmann::json::parse_event_t, nlohmann::json &) {
                    if (depth > 128)
                        throw Error("JSON nesting too deep");
                    return true;
                });
        } catch (const nlohmann::json::exception &e) {
            throw Error(std::string("invalid JSON: ") + e.what());
        }
    }

    const Json &json_field(const Json &obj, const char *key)
    {
        static const Json null_json(nullptr);
        if (!obj.is_object())
            return null_json;
        auto it = obj.find(key);
        return it == obj.end() ? null_json : *it;
    }

    std::string json_string(const Json &j, const std::string &fallback)
    {
        return j.is_string() ? j.get<std::string>() : fallback;
    }

    bool json_bool(const Json &j, bool fallback)
    {
        return j.is_boolean() ? j.get<bool>() : fallback;
    }

}
