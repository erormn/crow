#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <ostream>
#include <string>
#include <thread>
#include <utility>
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

    class MultiTaskView {
        public:
            MultiTaskView(std::ostream &out, bool tty, bool color, int width);
            ~MultiTaskView();
            MultiTaskView(const MultiTaskView &) = delete;
            MultiTaskView &operator=(const MultiTaskView &) = delete;
            size_t add(const std::string &title, size_t order = static_cast<size_t>(-1));
            void set_title(size_t id, const std::string &title);
            void update(size_t id, const std::string &status_line);
            void finish_task(size_t id, bool ok, const std::string &label,
                             const std::string &detail);
            void set_total(size_t total);
            void mark_completed();
            void close();

        private:
            struct Row {
                    std::string title;
                    std::string detail;
                    size_t order = 0;
                    bool active = true;
                    bool failed = false;
            };

            void stop_locked();
            void draw_locked();

            std::ostream &out_;
            bool tty_;
            bool color_;
            int width_;
            int drawn_ = 0;
            std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
            std::vector<Row> rows_;
            size_t total_ = 0;
            size_t done_count_ = 0;
            std::mutex mu_;
            std::condition_variable cv_;
            bool active_ = false;
            std::thread ticker_;
    };

    void render_lines(std::ostream &out, const std::vector<std::string> &lines, bool color,
                      int width);
    void render_usage(std::ostream &out, bool color, int width);
    void render_dep_info(std::ostream &out, const std::string &name,
                         const std::vector<std::pair<std::string, std::string>> &fields, bool color,
                         int width);
    void render_tree(std::ostream &out, const std::string &tree_text, bool color, int width);

}
