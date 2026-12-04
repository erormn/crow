#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

namespace crow {

    class TaskView {
        public:
            TaskView(std::ostream &out, std::string title, bool tty, bool color, int width);
            ~TaskView();
            TaskView(const TaskView &) = delete;
            TaskView &operator=(const TaskView &) = delete;
            void line(const std::string &text);
            void replace(const std::string &text);
            void summary(const std::vector<std::string> &lines);
            void finish(bool ok);
            void clear();
            void collapse(const std::string &label, const std::string &detail);

        private:
            void stop();
            void draw(const char *status, const char *code);

            std::ostream &out_;
            std::string title_;
            bool tty_;
            bool color_;
            int width_;
            int drawn_ = 0;
            std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
            std::deque<std::string> tail_;
            std::mutex mu_;
            std::condition_variable cv_;
            bool active_ = false;
            std::thread ticker_;
    };

}
