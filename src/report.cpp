#include "report.hpp"
#include <cstdio>

namespace crow {

    namespace {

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
        size_t start = line.find_first_not_of(' ');
        std::string text = start == std::string::npos ? "" : line.substr(start);
        const char *code = "36";
        if (text.rfind("[", 0) == 0 && line[0] == '[')
            code = "1";
        else if (text.rfind("Done", 0) == 0)
            code = "32";
        else if (text.rfind("Failed", 0) == 0 || text.rfind("error", 0) == 0)
            code = "31";
        return std::string("\x1b[") + code + "m" + line + "\x1b[0m";
    }

    std::string done_line(std::chrono::steady_clock::time_point start)
    {
        return timed("Done", start);
    }

    std::string failed_line(std::chrono::steady_clock::time_point start)
    {
        return timed("Failed", start);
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

    void NinjaReport::take(std::string line)
    {
        int current = 0, total = 0, used = 0;
        if (std::sscanf(line.c_str(), "[%d/%d] %n", &current, &total, &used) == 2 && used > 0) {
            std::string what = line.substr(used);
            if (what.rfind("Building unit ", 0) == 0)
                ++units_;
            view_.line("(" + std::to_string(current) + "/" + std::to_string(total) + ") " + what);
            return;
        }
        if (line == "ninja: no work to do.")
            return;
        if (line.find("warning:") != std::string::npos)
            ++warnings_;
        diagnostics_ += line + "\n";
        view_.line(line);
    }

    int NinjaReport::units() const
    {
        return units_;
    }

    int NinjaReport::warnings() const
    {
        return warnings_;
    }

    const std::string &NinjaReport::diagnostics() const
    {
        return diagnostics_;
    }

}
