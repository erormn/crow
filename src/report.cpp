#include "report.hpp"
#include <cctype>
#include <cstdio>
#include <sstream>
#include <vector>

namespace crow {

    namespace {

        bool parse_ninja_progress(const std::string &line, int &current, int &total, size_t &used)
        {
            if (line.empty() || line[0] != '[')
                return false;
            size_t i = 1;
            int cur = 0;
            if (i >= line.size() || !std::isdigit(static_cast<unsigned char>(line[i])))
                return false;
            while (i < line.size() && std::isdigit(static_cast<unsigned char>(line[i])))
                cur = cur * 10 + (line[i++] - '0');
            if (i >= line.size() || line[i] != '/')
                return false;
            ++i;
            int tot = 0;
            if (i >= line.size() || !std::isdigit(static_cast<unsigned char>(line[i])))
                return false;
            while (i < line.size() && std::isdigit(static_cast<unsigned char>(line[i])))
                tot = tot * 10 + (line[i++] - '0');
            if (i + 1 >= line.size() || line[i] != ']' || line[i + 1] != ' ')
                return false;
            current = cur;
            total = tot;
            used = i + 2;
            return true;
        }

        std::string timed(const char *word, std::chrono::steady_clock::time_point start)
        {
            char text[48];
            std::snprintf(
                text, sizeof text, "%s (in %.1fs)", word,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            return text;
        }

        bool parse_uint_with_commas(const std::string &s, size_t &i, int &out)
        {
            while (i < s.size() && s[i] == ' ')
                ++i;
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
                return false;
            long long val = 0;
            while (i < s.size() &&
                   (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == ',')) {
                if (s[i] != ',')
                    val = val * 10 + (s[i] - '0');
                ++i;
            }
            if (val > 1000000000LL)
                return false;
            out = static_cast<int>(val);
            return true;
        }

    }

    bool parse_sub_progress(const std::string &line, int &current, int &total)
    {
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] != '[' && line[i] != '(')
                continue;
            char close = line[i] == '[' ? ']' : ')';
            size_t j = i + 1;
            int cur = 0;
            if (!parse_uint_with_commas(line, j, cur))
                continue;
            while (j < line.size() && line[j] == ' ')
                ++j;
            if (j < line.size() && line[j] == '/') {
                ++j;
                int tot = 0;
                if (!parse_uint_with_commas(line, j, tot))
                    continue;
                while (j < line.size() && line[j] == ' ')
                    ++j;
                if (j < line.size() && line[j] == close && tot > 0 && cur >= 0 && cur <= tot) {
                    current = cur;
                    total = tot;
                    return true;
                }
            } else if (line[i] == '[' && j < line.size() && line[j] == '%') {
                ++j;
                while (j < line.size() && line[j] == ' ')
                    ++j;
                if (j < line.size() && line[j] == ']' && cur >= 0 && cur <= 100) {
                    current = cur;
                    total = 100;
                    return true;
                }
            }
        }
        for (size_t i = 0; i < line.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(line[i])))
                continue;
            if (i > 0 && std::isalnum(static_cast<unsigned char>(line[i - 1])))
                continue;
            size_t j = i;
            int pct = 0;
            while (j < line.size() && std::isdigit(static_cast<unsigned char>(line[j]))) {
                pct = pct * 10 + (line[j++] - '0');
                if (pct > 100)
                    break;
            }
            if (j < line.size() && line[j] == '%' && pct >= 0 && pct <= 100) {
                current = pct;
                total = 100;
                return true;
            }
            i = j;
        }
        return false;
    }

    std::vector<std::string> extract_error_lines(const std::string &text, size_t max_lines)
    {
        std::vector<std::string> all;
        size_t pos = 0;
        while (pos <= text.size()) {
            size_t next = text.find('\n', pos);
            std::string line =
                next == std::string::npos ? text.substr(pos) : text.substr(pos, next - pos);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty() && line.rfind("FAILED: ", 0) != 0 &&
                line.rfind("ninja: build stopped", 0) != 0 &&
                line.rfind("ninja: subcommand failed", 0) != 0) {
                all.push_back(std::move(line));
            }
            if (next == std::string::npos)
                break;
            pos = next + 1;
        }
        auto is_error_line = [](const std::string &l) {
            static const char *const tokens[] = {
                "error:",
                "fatal error:",
                "ERROR:",
                "CMake Error",
                "undefined reference",
                "unresolved external symbol",
                "LNK20",
                "LNK11",
                "ld.lld: error",
                "lld-link: error",
                "cannot find -l",
                "No such file or directory",
            };
            for (const char *tok : tokens) {
                if (l.find(tok) != std::string::npos)
                    return true;
            }
            return false;
        };
        auto is_context_line = [](const std::string &l) {
            if (l.empty())
                return false;
            return l[0] == ' ' || l[0] == '\t' || l.find('|') != std::string::npos ||
                   l.find('^') != std::string::npos;
        };

        std::vector<std::string> out;
        for (size_t i = 0; i < all.size() && out.size() < max_lines; ++i) {
            if (!is_error_line(all[i]))
                continue;
            out.push_back(all[i]);
            for (size_t k = 1; k <= 2 && i + k < all.size() && out.size() < max_lines; ++k) {
                if (!is_context_line(all[i + k]))
                    break;
                out.push_back(all[i + k]);
            }
        }
        if (out.empty() && !all.empty()) {
            size_t start = all.size() > max_lines ? all.size() - max_lines : 0;
            for (size_t i = start; i < all.size(); ++i)
                out.push_back(all[i]);
        }
        return out;
    }

    std::string paint(const std::string &line, bool color)
    {
        if (!color || line.empty())
            return line;
        auto paint_one = [](const std::string &single) {
            if (single.empty())
                return single;
            size_t start = single.find_first_not_of(' ');
            std::string text = start == std::string::npos ? "" : single.substr(start);
            const char *code = "36";
            if (text.rfind("[", 0) == 0 && single[0] == '[')
                code = "1";
            else if (text.rfind("Done", 0) == 0)
                code = "32";
            else if (text.rfind("Failed", 0) == 0 || text.rfind("error", 0) == 0)
                code = "31";
            else if (text.find("warning:") != std::string::npos ||
                     (text.find("warning") != std::string::npos &&
                      text.find("0 warnings") == std::string::npos))
                code = "33";
            else if (text.rfind("Configuring", 0) == 0 || text.rfind("Compiling ", 0) == 0 ||
                     text.rfind("Checking ", 0) == 0 || text.rfind("Assembling ", 0) == 0 ||
                     text.rfind("Generating ", 0) == 0 || text.rfind("Linking ", 0) == 0 ||
                     text.rfind("Archiving ", 0) == 0 || text.rfind("Command:", 0) == 0 ||
                     text.rfind("Log:", 0) == 0 || text.rfind("(", 0) == 0)
                code = "90";
            return std::string("\x1b[") + code + "m" + single + "\x1b[0m";
        };
        if (line.find('\n') == std::string::npos)
            return paint_one(line);
        std::string out;
        size_t pos = 0;
        while (pos <= line.size()) {
            size_t next = line.find('\n', pos);
            if (next == std::string::npos) {
                out += paint_one(line.substr(pos));
                break;
            }
            out += paint_one(line.substr(pos, next - pos)) + '\n';
            pos = next + 1;
        }
        return out;
    }

    std::string done_line(std::chrono::steady_clock::time_point start)
    {
        return timed("Done", start);
    }

    std::string failed_line(std::chrono::steady_clock::time_point start)
    {
        return timed("Failed", start);
    }

    std::string counted(int count, const std::string &word)
    {
        return std::to_string(count) + " " + word + (count == 1 ? "" : "s");
    }

    std::string dependencies(int count)
    {
        return std::to_string(count) + (count == 1 ? " dependency" : " dependencies");
    }

    std::string restyle(const std::string &line)
    {
        std::string progress, rest = line;
        int current = 0, total = 0;
        size_t used = 0;
        if (parse_ninja_progress(line, current, total, used)) {
            progress = "(" + std::to_string(current) + "/" + std::to_string(total) + ") ";
            rest = line.substr(used);
        }
        bool object = rest.rfind("Building ", 0) == 0 && rest.find(" object ") != std::string::npos;
        if (object || rest.find(" -c ") != std::string::npos) {
            std::istringstream words(rest);
            for (std::string word; words >> word;) {
                for (const char *suffix : {".obj", ".o"}) {
                    std::string end = suffix;
                    if (object && word.size() > end.size() &&
                        word.compare(word.size() - end.size(), end.size(), end) == 0) {
                        word.resize(word.size() - end.size());
                        break;
                    }
                }
                for (const char *suffix : {".c", ".cc", ".cpp", ".cxx", ".S", ".asm"}) {
                    std::string end = suffix;
                    if (word.size() > end.size() &&
                        word.compare(word.size() - end.size(), end.size(), end) == 0)
                        return progress + "Compiling " + word.substr(word.find_last_of("/\\") + 1);
                }
            }
            return progress + rest;
        }

        size_t first = rest.find_first_not_of(" \t");
        if (first != std::string::npos) {
            size_t sp = rest.find_first_of(" \t", first);
            if (sp != std::string::npos) {
                std::string tag = rest.substr(first, sp - first);
                size_t tstart = rest.find_first_not_of(" \t", sp);
                if (tstart != std::string::npos) {
                    size_t tend = rest.find_last_not_of(" \t\r");
                    std::string target = rest.substr(tstart, tend - tstart + 1);
                    std::string base = target.substr(target.find_last_of("/\\") + 1);
                    if (tag == "CC" || tag == "CXX" || tag == "HOSTCC" || tag == "HOSTCXX")
                        return progress + "Compiling " + base;
                    if (tag == "AS")
                        return progress + "Assembling " + base;
                    if (tag == "LD" || tag == "HOSTLD" || tag == "VDSO" || tag == "BZIMAGE")
                        return progress + "Linking " + base;
                    if (tag == "AR")
                        return progress + "Archiving " + base;
                    if (tag == "GEN" || tag == "WRAP" || tag == "UPD" || tag == "LEX" ||
                        tag == "YACC" || tag == "SYSHDR" || tag == "SYSTBL" || tag == "MKPIGGY" ||
                        tag == "XZKERN" || tag == "GZIP" || tag == "OBJCOPY" || tag == "STRIP" ||
                        tag == "SYNC" || tag == "CHK")
                        return progress + "Generating " + base;
                }
            }
        }
        return progress + rest;
    }

    DepReport::DepReport(TaskView &view) : view_(view)
    {
    }

    void DepReport::phase(Phase next)
    {
        phase_ = next;
    }

    void DepReport::take(const std::string &raw)
    {
        std::string line = raw;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find("warning:") != std::string::npos) {
            ++warnings_;
            return;
        }
        if (phase_ == Phase::install || line.empty())
            return;
        if (phase_ == Phase::configure) {
            if (line.rfind("-- ", 0) != 0 && line.rfind("checking ", 0) != 0 &&
                line.rfind("Checking ", 0) != 0 && line.rfind("Found ", 0) != 0 &&
                line.rfind("Run-time dependency ", 0) != 0 && line.rfind("Has header ", 0) != 0 &&
                line.rfind("Library ", 0) != 0)
                return;
            if (line.rfind("-- Configuring", 0) == 0 || line.rfind("-- Generating", 0) == 0 ||
                line.rfind("-- Build files", 0) == 0)
                return;
            std::string status = "Configuring... (" + counted(++checks_, "check") + ")";
            if (checking_)
                view_.replace(status);
            else
                view_.line(status);
            checking_ = true;
            return;
        }
        bool context = line[0] == ' ' || line.find(" generated.") != std::string::npos ||
                       line.find(": note:") != std::string::npos;
        if (context)
            return;
        std::string styled = restyle(line);
        if (styled.find("Compiling ") != std::string::npos)
            ++units_;
        if (styled[0] == '(')
            total_ = styled.substr(styled.find('/') + 1, styled.find(')') - styled.find('/') - 1);
        int cur = 0, tot = 0;
        if (parse_sub_progress(styled, cur, tot))
            view_.set_progress(cur, tot);
        view_.line(styled);
    }

    void DepReport::configured()
    {
        std::string timed = done_line(start_);
        configured_ =
            "Configured (" + counted(checks_, "check") + ", " + timed.substr(timed.find("in "));
        if (checking_)
            view_.replace(configured_);
        else
            view_.line(configured_);
        checking_ = false;
    }

    void DepReport::finish(const std::string &log)
    {
        std::vector<std::string> lines;
        if (!configured_.empty())
            lines.push_back(configured_);
        std::string progress = total_.empty() ? "" : "(" + total_ + "/" + total_ + ") ";
        lines.push_back(progress + "Compiled " + counted(units_, "file") + ", " +
                        counted(warnings_, "warning"));
        lines.push_back(done_line(start_));
        lines.push_back("Log: " + log);
        view_.summary(lines);
    }

    int DepReport::warnings() const
    {
        return warnings_;
    }

    NinjaReport::NinjaReport(TaskView &view) : view_(view)
    {
    }

    void NinjaReport::feed(const std::string &chunk)
    {
        for (char c : chunk) {
            if (c == '\n') {
                take(partial_);
                partial_.clear();
            } else if (c != '\r') {
                partial_ += c;
            }
        }
    }

    void NinjaReport::flush()
    {
        if (!partial_.empty())
            take(partial_);
        partial_.clear();
    }

    void NinjaReport::take(const std::string &line)
    {
        int current = 0, total = 0;
        size_t used = 0;
        if (parse_ninja_progress(line, current, total, used)) {
            std::string what = line.substr(used);
            if (what.rfind("Compiling ", 0) == 0 || what.rfind("Checking ", 0) == 0)
                ++units_;
            view_.set_progress(current, total);
            view_.line("(" + std::to_string(current) + "/" + std::to_string(total) + ") " + what);
            return;
        }
        if (command_next_) {
            command_next_ = false;
            return;
        }
        if (line.rfind("FAILED: ", 0) == 0) {
            command_next_ = true;
            return;
        }
        if (line.rfind("ninja: ", 0) == 0 ||
            (line.size() > 11 && line[0] >= '0' && line[0] <= '9' &&
             line.find(" generated.") != std::string::npos))
            return;
        if (line.find("error:") != std::string::npos)
            ++errors_;
        if (line.find("warning:") != std::string::npos)
            ++warnings_;
        diagnostics_ += line + "\n";
    }

    int NinjaReport::units() const
    {
        return units_;
    }

    int NinjaReport::warnings() const
    {
        return warnings_;
    }

    int NinjaReport::errors() const
    {
        return errors_;
    }

    const std::string &NinjaReport::diagnostics() const
    {
        return diagnostics_;
    }

    CustomReport::CustomReport(TaskView &view) : view_(view)
    {
    }

    void CustomReport::feed(const std::string &chunk)
    {
        for (char c : chunk) {
            if (c == '\n') {
                take(partial_);
                partial_.clear();
            } else if (c != '\r') {
                partial_ += c;
            }
        }
    }

    void CustomReport::flush()
    {
        if (!partial_.empty())
            take(partial_);
        partial_.clear();
    }

    void CustomReport::take(std::string line)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            return;
        if ((line.rfind("make[", 0) == 0 || line.rfind("make:", 0) == 0) &&
            (line.find("Entering directory") != std::string::npos ||
             line.find("Leaving directory") != std::string::npos))
            return;
        if (line[0] == '#' || line.rfind("Using .config", 0) == 0 ||
            line.rfind("Merging ", 0) == 0 || line.rfind("Value of CONFIG_", 0) == 0 ||
            line.rfind("Previous value:", 0) == 0 || line.rfind("New value:", 0) == 0 ||
            line.find(": note:") != std::string::npos ||
            (line.size() > 11 && line[0] >= '0' && line[0] <= '9' &&
             line.find(" generated.") != std::string::npos))
            return;
        if (line.find("error:") != std::string::npos || line.find("FAILED:") != std::string::npos) {
            ++errors_;
            diagnostics_ += line + "\n";
            return;
        }
        if (line.find("warning:") != std::string::npos) {
            ++warnings_;
            diagnostics_ += line + "\n";
            return;
        }
        std::string styled = restyle(line);
        if (styled.rfind("Compiling ", 0) == 0 || styled.rfind("Assembling ", 0) == 0)
            ++units_;
        if (styled != line || line[0] != ' ')
            view_.line(styled);
    }

    int CustomReport::units() const
    {
        return units_;
    }

    int CustomReport::warnings() const
    {
        return warnings_;
    }

    int CustomReport::errors() const
    {
        return errors_;
    }

    const std::string &CustomReport::diagnostics() const
    {
        return diagnostics_;
    }

}
