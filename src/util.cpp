#include "util.hpp"
#include "platform/platform.hpp"
#include <atomic>
#include <cctype>
#include <fstream>
#include <sstream>

namespace crow {

    std::string read_file(const fs::path &path, size_t max_bytes)
    {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
            throw Error("cannot read " + path.string());
        std::streamoff size = in.tellg();
        if (size < 0 || static_cast<size_t>(size) > max_bytes)
            throw Error("file too large: " + path.string());
        in.seekg(0, std::ios::beg);
        std::string text(static_cast<size_t>(size), '\0');
        if (size > 0 && !in.read(text.data(), size))
            throw Error("cannot read " + path.string());
        return text;
    }

    void write_file(const fs::path &path, const std::string &text)
    {
        if (path.has_parent_path())
            fs::create_directories(path.parent_path());
        static std::atomic<std::uint64_t> seq{0};
        fs::path tmp = path.parent_path() /
                       (path.filename().string() + "." + platform::process_id() + "." +
                        std::to_string(seq.fetch_add(1, std::memory_order_relaxed)) + ".tmp");
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        out.close();
        if (!out) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw Error("cannot write " + path.string());
        }
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) {
            std::error_code rm_ec;
            fs::remove(tmp, rm_ec);
            throw Error("cannot write " + path.string());
        }
    }

    std::uintmax_t remove_tree(const fs::path &path,
                               std::function<void(std::uintmax_t, std::uintmax_t)> progress)
    {
        return platform::remove_tree(path, std::move(progress));
    }

    bool valid_name(const std::string &name)
    {
        if (name.empty() || name[0] == '+' || name[0] == '-')
            return false;
        std::string upper;
        upper.reserve(name.size());
        for (unsigned char c : name) {
            if (!(c < 128 && std::isalnum(c)) && c != '_' && c != '+' && c != '-')
                return false;
            upper += static_cast<char>(std::toupper(c));
        }
        if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL")
            return false;
        if (upper.size() == 4 && (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) &&
            upper[3] >= '1' && upper[3] <= '9')
            return false;
        return true;
    }

    bool is_within(const fs::path &base, const fs::path &candidate)
    {
        fs::path b = base.lexically_normal();
        fs::path c = candidate.lexically_normal();
        if (c == b)
            return true;
        fs::path rel = c.lexically_relative(b);
        if (rel.empty() || rel.is_absolute())
            return false;
        std::string s = rel.generic_string();
        return s != ".." && s.rfind("../", 0) != 0;
    }

    void reject_control_chars(const std::string &text, const std::string &context)
    {
        for (char c : text)
            if (c == '\r' || c == '\n' || c == '\0')
                throw Error(context + ": control characters are not allowed");
    }

    bool defines_main(const fs::path &file)
    {
        std::string raw = read_file(file);
        std::string stripped;
        stripped.reserve(raw.size());
        bool in_block = false, in_line = false, in_str = false, in_chr = false;
        for (size_t i = 0; i < raw.size(); ++i) {
            char c = raw[i];
            bool has_next = i + 1 < raw.size();
            char next = has_next ? raw[i + 1] : '\0';
            if (in_block) {
                if (c == '*' && next == '/') {
                    in_block = false;
                    ++i;
                } else if (c == '\n') {
                    stripped += '\n';
                }
            } else if (in_line) {
                if (c == '\n') {
                    in_line = false;
                    stripped += '\n';
                }
            } else if (in_str) {
                if (c == '\\' && has_next)
                    ++i;
                else if (c == '"')
                    in_str = false;
            } else if (in_chr) {
                if (c == '\\' && has_next)
                    ++i;
                else if (c == '\'')
                    in_chr = false;
            } else if (c == '/' && next == '*') {
                in_block = true;
                ++i;
            } else if (c == '/' && next == '/') {
                in_line = true;
                ++i;
            } else if (c == '"') {
                in_str = true;
            } else if (c == '\'') {
                in_chr = true;
            } else {
                stripped += c;
            }
        }
        std::istringstream lines(stripped);
        for (std::string line; std::getline(lines, line);) {
            size_t at = line.find("main(");
            if (at == std::string::npos)
                continue;
            if (at > 0 &&
                (std::isalnum(static_cast<unsigned char>(line[at - 1])) || line[at - 1] == '_'))
                continue;
            size_t end = line.find_last_not_of(" \t\r");
            if (end != std::string::npos && line[end] == ';')
                continue;
            return true;
        }
        return false;
    }

    std::string ninja_escape(const std::string &text)
    {
        std::string out;
        for (char c : text) {
            if (c == '$' || c == ':' || c == ' ')
                out += '$';
            out += c;
        }
        return out;
    }

    std::string ninja_dollars(const std::string &text)
    {
        std::string out;
        for (char c : text) {
            if (c == '$')
                out += '$';
            out += c;
        }
        return out;
    }

    std::string resolve_cxx_for_cc(const std::string &cc, const std::string &cxx_override)
    {
        if (!cxx_override.empty())
            return cxx_override;
        std::string env_cxx = platform::environment_variable("CXX");
        if (!env_cxx.empty())
            return env_cxx;
        if (cc == "clang")
            return "clang++";
        if (cc == "gcc")
            return "g++";
        if (cc == "cc")
            return "c++";
        return platform::default_cxx_compiler();
    }

}
