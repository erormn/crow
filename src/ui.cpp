#include "ui.hpp"
#include "report.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>

namespace crow {

    namespace {

        std::string clean(const std::string &text, size_t width)
        {
            std::string out;
            for (size_t i = 0; i < text.size(); ++i) {
                unsigned char c = text[i];
                if (c == 0x1b) {
                    if (i + 1 < text.size() && text[i + 1] == '[') {
                        i += 2;
                        while (i < text.size() && !std::isalpha((unsigned char)text[i]))
                            ++i;
                    }
                } else if (c == '\t') {
                    out += ' ';
                } else if (c >= 0x20) {
                    out += (char)c;
                }
            }
            if (out.size() > width) {
                size_t end = width;
                while (end > 0 && ((unsigned char)out[end] & 0xC0) == 0x80)
                    --end;
                out.resize(end);
            }
            return out;
        }

        std::string yellow_gradient(const std::string &text, size_t phase)
        {
            static const int palette[7][3] = {
                {170, 120, 20},  {205, 155, 30}, {235, 190, 50}, {255, 225, 85},
                {255, 245, 150}, {255, 225, 85}, {215, 165, 35},
            };
            constexpr size_t n = 7;
            std::string out;
            for (size_t i = 0; i < text.size(); ++i) {
                const int *c = palette[(i + n - (phase % n)) % n];
                out += "\x1b[38;2;" + std::to_string(c[0]) + ";" + std::to_string(c[1]) + ";" +
                       std::to_string(c[2]) + "m" + text[i];
            }
            out += "\x1b[0m";
            return out;
        }

    }

    TaskView::TaskView(std::ostream &out, std::string title, bool tty, bool color, int width)
        : out_(out), title_(std::move(title)), tty_(tty), color_(color), width_(std::max(width, 20))
    {
        if (tty_)
            draw("running", "33");
        if (tty_ && color_) {
            active_ = true;
            ticker_ = std::thread([this]() {
                std::unique_lock<std::mutex> lock(mu_);
                while (!cv_.wait_for(lock, std::chrono::milliseconds(80),
                                     [this]() { return !active_; })) {
                    draw("running", "33");
                }
            });
        }
    }

    TaskView::~TaskView()
    {
        stop();
    }

    void TaskView::stop()
    {
        {
            std::lock_guard<std::mutex> lock(mu_);
            active_ = false;
        }
        cv_.notify_one();
        if (ticker_.joinable())
            ticker_.join();
    }

    void TaskView::line(const std::string &text)
    {
        std::lock_guard<std::mutex> lock(mu_);
        std::string cleaned = clean(text, width_ - 3);
        if (cleaned.empty())
            return;
        tail_.push_back(cleaned);
        if (tail_.size() > 5)
            tail_.pop_front();
        if (tty_)
            draw("running", "33");
    }

    void TaskView::replace(const std::string &text)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!tail_.empty())
            tail_.pop_back();
        std::string cleaned = clean(text, width_ - 3);
        if (cleaned.empty())
            return;
        tail_.push_back(cleaned);
        if (tail_.size() > 5)
            tail_.pop_front();
        if (tty_)
            draw("running", "33");
    }

    void TaskView::summary(const std::vector<std::string> &lines)
    {
        std::lock_guard<std::mutex> lock(mu_);
        tail_.clear();
        for (const auto &text : lines)
            tail_.push_back(clean(text, width_ - 3));
        while (tail_.size() > 5)
            tail_.pop_front();
    }

    void TaskView::finish(bool ok)
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        draw(ok ? "done" : "failed", ok ? "32" : "31");
        out_.flush();
    }

    void TaskView::clear()
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        if (tty_ && drawn_) {
            out_ << "\x1b[" << drawn_ << "A\x1b[J";
            drawn_ = 0;
            out_.flush();
        }
    }

    void TaskView::collapse(const std::string &label, const std::string &detail)
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        if (tty_ && drawn_)
            out_ << "\x1b[" << drawn_ << "A\x1b[J";
        std::string name = clean(label, width_ - 1);
        std::string gap(name.size() < 36 ? 36 - name.size() : 1, ' ');
        std::string state = "done   " + detail;
        if (color_)
            out_ << "\x1b[1m" << name << "\x1b[0m" << gap << "\x1b[32m" << state << "\x1b[0m\n";
        else
            out_ << name << gap << state << '\n';
        drawn_ = 0;
        out_.flush();
    }

    void TaskView::draw(const char *status, const char *code)
    {
        if (tty_ && drawn_)
            out_ << "\x1b[" << drawn_ << 'A';
        const char *erase = tty_ ? "\x1b[2K" : "";
        std::string state = status;
        std::string title = clean(title_, width_ - state.size() - 2);
        size_t column = std::min<size_t>(width_ - 1, std::max<size_t>(48, title.size() + 8));
        std::string gap(column - title.size() - state.size(), ' ');

        out_ << erase;
        if (color_) {
            size_t phase =
                static_cast<size_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - start_)
                                        .count() /
                                    80);
            std::string rendered = state == "running"
                                       ? yellow_gradient(state, phase)
                                       : (std::string("\x1b[") + code + 'm' + state + "\x1b[0m");
            out_ << "\x1b[1m" << title << "\x1b[0m" << gap << rendered << '\n';
        } else {
            out_ << title << gap << state << '\n';
        }

        size_t body = std::max<size_t>(tail_.size(), 2);
        for (size_t i = 0; i < body; ++i) {
            out_ << erase;
            if (i < tail_.size())
                out_ << paint("  " + tail_[i], color_);
            out_ << '\n';
        }
        if (tty_ && drawn_ > (int)body + 1)
            out_ << "\x1b[J";
        drawn_ = (int)body + 1;
        out_.flush();
    }

}
