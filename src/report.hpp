#pragma once
#include "ui.hpp"
#include <chrono>
#include <string>

namespace crow {

    std::string done_line(std::chrono::steady_clock::time_point start);
    std::string failed_line(std::chrono::steady_clock::time_point start);

    std::string paint(const std::string &line, bool color);

    class NinjaReport {
        public:
            explicit NinjaReport(TaskView &view);
            void feed(const std::string &chunk);
            void flush();
            int units() const;
            int warnings() const;
            const std::string &diagnostics() const;

        private:
            void take(std::string line);

            TaskView &view_;
            std::string partial_;
            std::string diagnostics_;
            int units_ = 0;
            int warnings_ = 0;
    };

}
