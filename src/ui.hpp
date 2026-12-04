#pragma once
#include <deque>
#include <ostream>
#include <string>
#include <vector>

namespace crow {

    class TaskView {
        public:
            TaskView(std::ostream &out, std::string title, bool tty, bool color, int width);
            void line(const std::string &text);
            void replace(const std::string &text);
            void summary(const std::vector<std::string> &lines);
            void finish(bool ok);
            void clear();
            void collapse(const std::string &label, const std::string &detail);

        private:
            void draw(const char *status, const char *code);

            std::ostream &out_;
            std::string title_;
            bool tty_;
            bool color_;
            int width_;
            int drawn_ = 0;
            size_t frame_ = 0;
            std::deque<std::string> tail_;
    };

}
