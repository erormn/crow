#include "json.hpp"
#include "error.hpp"
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace crow {

    namespace {

        const Json &empty_json()
        {
            static const Json value;
            return value;
        }

        const Json::Array &empty_array()
        {
            static const Json::Array value;
            return value;
        }

        const Json::Object &empty_object()
        {
            static const Json::Object value;
            return value;
        }

        class Parser {
            public:
                explicit Parser(const std::string &text) : text_(text)
                {
                }

                Json parse()
                {
                    skip_ws();
                    Json value = parse_value();
                    skip_ws();
                    if (pos_ != text_.size())
                        throw Error("unexpected trailing characters in JSON");
                    return value;
                }

            private:
                const std::string &text_;
                size_t pos_ = 0;
                int depth_ = 0;
                static constexpr int max_depth_ = 256;

                struct DepthGuard {
                        int &depth;
                        explicit DepthGuard(int &d) : depth(d)
                        {
                            if (++depth > max_depth_)
                                throw Error("JSON nesting depth exceeded");
                        }
                        ~DepthGuard()
                        {
                            --depth;
                        }
                };

                void skip_ws()
                {
                    while (pos_ < text_.size() &&
                           std::isspace(static_cast<unsigned char>(text_[pos_])))
                        ++pos_;
                }

                char peek() const
                {
                    return pos_ < text_.size() ? text_[pos_] : '\0';
                }

                char take()
                {
                    if (pos_ >= text_.size())
                        throw Error("unexpected end of JSON");
                    return text_[pos_++];
                }

                bool consume(const char *literal)
                {
                    size_t i = 0;
                    while (literal[i]) {
                        if (pos_ + i >= text_.size() || text_[pos_ + i] != literal[i])
                            return false;
                        ++i;
                    }
                    pos_ += i;
                    return true;
                }

                static void append_utf8(std::string &out, unsigned int cp)
                {
                    if (cp <= 0x7F) {
                        out += static_cast<char>(cp);
                    } else if (cp <= 0x7FF) {
                        out += static_cast<char>(0xC0 | (cp >> 6));
                        out += static_cast<char>(0x80 | (cp & 0x3F));
                    } else if (cp <= 0xFFFF) {
                        out += static_cast<char>(0xE0 | (cp >> 12));
                        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        out += static_cast<char>(0x80 | (cp & 0x3F));
                    } else {
                        out += static_cast<char>(0xF0 | (cp >> 18));
                        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        out += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                }

                unsigned int parse_hex4()
                {
                    unsigned int v = 0;
                    for (int i = 0; i < 4; ++i) {
                        char c = take();
                        v <<= 4;
                        if (c >= '0' && c <= '9')
                            v |= static_cast<unsigned int>(c - '0');
                        else if (c >= 'a' && c <= 'f')
                            v |= static_cast<unsigned int>(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F')
                            v |= static_cast<unsigned int>(c - 'A' + 10);
                        else
                            throw Error("invalid unicode escape in JSON");
                    }
                    return v;
                }

                std::string parse_string()
                {
                    if (take() != '"')
                        throw Error("expected '\"' in JSON");
                    std::string out;
                    while (true) {
                        char c = take();
                        if (c == '"')
                            return out;
                        if (c != '\\') {
                            out += c;
                            continue;
                        }
                        char esc = take();
                        switch (esc) {
                            case '"':
                                out += '"';
                                break;
                            case '\\':
                                out += '\\';
                                break;
                            case '/':
                                out += '/';
                                break;
                            case 'b':
                                out += '\b';
                                break;
                            case 'f':
                                out += '\f';
                                break;
                            case 'n':
                                out += '\n';
                                break;
                            case 'r':
                                out += '\r';
                                break;
                            case 't':
                                out += '\t';
                                break;
                            case 'u':
                                {
                                    unsigned int cp = parse_hex4();
                                    if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 1 < text_.size() &&
                                        text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                                        pos_ += 2;
                                        unsigned int low = parse_hex4();
                                        if (low >= 0xDC00 && low <= 0xDFFF)
                                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                                    }
                                    append_utf8(out, cp);
                                    break;
                                }
                            default:
                                throw Error("invalid escape in JSON");
                        }
                    }
                }

                Json parse_number()
                {
                    size_t start = pos_;
                    if (peek() == '-')
                        ++pos_;
                    while (pos_ < text_.size() &&
                           std::isdigit(static_cast<unsigned char>(text_[pos_])))
                        ++pos_;
                    if (peek() == '.') {
                        ++pos_;
                        while (pos_ < text_.size() &&
                               std::isdigit(static_cast<unsigned char>(text_[pos_])))
                            ++pos_;
                    }
                    if (peek() == 'e' || peek() == 'E') {
                        ++pos_;
                        if (peek() == '+' || peek() == '-')
                            ++pos_;
                        while (pos_ < text_.size() &&
                               std::isdigit(static_cast<unsigned char>(text_[pos_])))
                            ++pos_;
                    }
                    if (pos_ == start)
                        throw Error("invalid number in JSON");
                    char *end = nullptr;
                    double v = std::strtod(text_.c_str() + start, &end);
                    if (end != text_.c_str() + pos_ || !std::isfinite(v))
                        throw Error("invalid number in JSON");
                    return Json{v};
                }

                Json parse_value()
                {
                    skip_ws();
                    char c = peek();
                    if (c == '"')
                        return Json{parse_string()};
                    if (c == '{') {
                        DepthGuard guard(depth_);
                        take();
                        Json::Object obj;
                        skip_ws();
                        if (peek() == '}') {
                            take();
                            return Json{std::move(obj)};
                        }
                        while (true) {
                            skip_ws();
                            std::string key = parse_string();
                            skip_ws();
                            if (take() != ':')
                                throw Error("expected ':' in JSON object");
                            obj[std::move(key)] = parse_value();
                            skip_ws();
                            char next = take();
                            if (next == '}')
                                return Json{std::move(obj)};
                            if (next != ',')
                                throw Error("expected ',' or '}' in JSON object");
                        }
                    }
                    if (c == '[') {
                        DepthGuard guard(depth_);
                        take();
                        Json::Array arr;
                        skip_ws();
                        if (peek() == ']') {
                            take();
                            return Json{std::move(arr)};
                        }
                        while (true) {
                            arr.push_back(parse_value());
                            skip_ws();
                            char next = take();
                            if (next == ']')
                                return Json{std::move(arr)};
                            if (next != ',')
                                throw Error("expected ',' or ']' in JSON array");
                        }
                    }
                    if (consume("true"))
                        return Json{true};
                    if (consume("false"))
                        return Json{false};
                    if (consume("null"))
                        return Json{nullptr};
                    if (c == '-' || std::isdigit(static_cast<unsigned char>(c)))
                        return parse_number();
                    throw Error("unexpected token in JSON");
                }
        };

    }

    const Json::Array &Json::as_array() const
    {
        return is_array() ? std::get<Array>(data) : empty_array();
    }

    const Json::Object &Json::as_object() const
    {
        return is_object() ? std::get<Object>(data) : empty_object();
    }

    const Json &Json::get(const std::string &key) const
    {
        if (!is_object())
            return empty_json();
        const auto &obj = std::get<Object>(data);
        auto it = obj.find(key);
        return it == obj.end() ? empty_json() : it->second;
    }

    Json parse_json(const std::string &text)
    {
        return Parser(text).parse();
    }

}
