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
