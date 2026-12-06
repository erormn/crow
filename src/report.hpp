#pragma once
#include "ui.hpp"
#include <chrono>
#include <string>
#include <vector>

namespace crow {

    std::string done_line(std::chrono::steady_clock::time_point start);
    std::string failed_line(std::chrono::steady_clock::time_point start);

    std::string paint(const std::string &line, bool color);

    std::string restyle(const std::string &line);
    bool parse_sub_progress(const std::string &line, int &current, int &total);
    std::vector<std::string> extract_error_lines(const std::string &text, size_t max_lines = 12);
    std::string counted(int count, const std::string &word);

    std::string dependencies(int count);

    enum class Phase { configure, build, install };

    class DepReport {
        public:
            explicit DepReport(TaskView &view);
            void phase(Phase next);
            void take(const std::string &line);
            void configured();
            void finish(const std::string &log);
            int warnings() const;

        private:
            TaskView &view_;
            std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
            Phase phase_ = Phase::build;
            std::string configured_;
            std::string total_;
            bool checking_ = false;
            int checks_ = 0;
            int units_ = 0;
            int warnings_ = 0;
    };

    class NinjaReport {
        public:
            explicit NinjaReport(TaskView &view);
            void feed(const std::string &chunk);
            void flush();
            int units() const;
            int warnings() const;
            int errors() const;
            const std::string &diagnostics() const;

        private:
            void take(const std::string &line);

            TaskView &view_;
            std::string partial_;
            std::string diagnostics_;
            int units_ = 0;
            int warnings_ = 0;
            int errors_ = 0;
            bool command_next_ = false;
    };

    class CustomReport {
        public:
            explicit CustomReport(TaskView &view);
            void feed(const std::string &chunk);
            void flush();
            int units() const;
            int warnings() const;
            int errors() const;
            const std::string &diagnostics() const;

        private:
            void take(std::string line);

            TaskView &view_;
            std::string partial_;
            std::string diagnostics_;
            int units_ = 0;
            int warnings_ = 0;
            int errors_ = 0;
    };

}
