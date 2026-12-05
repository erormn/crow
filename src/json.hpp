#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace crow {

    using Json = nlohmann::json;

    Json parse_json(const std::string &text);
    const Json &json_field(const Json &obj, const char *key);
    std::string json_string(const Json &j, const std::string &fallback = "");
    bool json_bool(const Json &j, bool fallback = false);

}
