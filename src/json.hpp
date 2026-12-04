#pragma once
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace crow {

    struct Json {
            using Array = std::vector<Json>;
            using Object = std::map<std::string, Json>;
            using Value = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

            Value data = nullptr;

            bool is_null() const
            {
                return std::holds_alternative<std::nullptr_t>(data);
            }
            bool is_bool() const
            {
                return std::holds_alternative<bool>(data);
            }
            bool is_number() const
            {
                return std::holds_alternative<double>(data);
            }
            bool is_string() const
            {
                return std::holds_alternative<std::string>(data);
            }
            bool is_array() const
            {
                return std::holds_alternative<Array>(data);
            }
            bool is_object() const
            {
                return std::holds_alternative<Object>(data);
            }

            bool as_bool(bool fallback = false) const
            {
                return is_bool() ? std::get<bool>(data) : fallback;
            }
            double as_number(double fallback = 0.0) const
            {
                return is_number() ? std::get<double>(data) : fallback;
            }
            std::string as_string(const std::string &fallback = "") const
            {
                return is_string() ? std::get<std::string>(data) : fallback;
            }
            const Array &as_array() const;
            const Object &as_object() const;
            const Json &get(const std::string &key) const;
    };

    Json parse_json(const std::string &text);

}
