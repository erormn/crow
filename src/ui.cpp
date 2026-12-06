#include "ui.hpp"
#include "platform/platform.hpp"
#include "report.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>
#include <mutex>

namespace crow {

    namespace {

        std::once_flag color_init_flag;

        void ensure_truecolor()
        {
            std::call_once(color_init_flag, []() {
                ftxui::Terminal::SetColorSupport(ftxui::Terminal::Color::TrueColor);
            });
        }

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

        ftxui::Element styled_line(const std::string &single, bool color)
        {
            if (!color || single.empty())
                return ftxui::text(single);
            size_t start = single.find_first_not_of(' ');
            std::string trimmed = start == std::string::npos ? "" : single.substr(start);
            if (trimmed.rfind("[", 0) == 0 && single[0] == '[')
                return ftxui::text(single) | ftxui::bold;
            if (trimmed.rfind("Done", 0) == 0)
                return ftxui::text(single) | ftxui::color(ftxui::Color::Green);
            if (trimmed.rfind("Failed", 0) == 0 || trimmed.rfind("error", 0) == 0)
                return ftxui::text(single) | ftxui::color(ftxui::Color::Red);
            if (trimmed.find("warning:") != std::string::npos ||
                (trimmed.find("warning") != std::string::npos &&
                 trimmed.find("0 warnings") == std::string::npos))
                return ftxui::text(single) | ftxui::color(ftxui::Color::Yellow);
            if (trimmed.rfind("Configuring", 0) == 0 || trimmed.rfind("Compiling ", 0) == 0 ||
                trimmed.rfind("Fetching", 0) == 0 || trimmed.rfind("Copying ", 0) == 0 ||
                trimmed.rfind("Checking ", 0) == 0 || trimmed.rfind("Assembling ", 0) == 0 ||
                trimmed.rfind("Generating ", 0) == 0 || trimmed.rfind("Linking ", 0) == 0 ||
                trimmed.rfind("Archiving ", 0) == 0 || trimmed.rfind("Command:", 0) == 0 ||
                trimmed.rfind("Log:", 0) == 0 || trimmed.rfind("(", 0) == 0)
                return ftxui::text(single) | ftxui::color(ftxui::Color::GrayDark);
            return ftxui::text(single) | ftxui::color(ftxui::Color::Cyan);
        }

        ftxui::Element gradient_text(const std::string &text, size_t phase)
        {
            static const int palette[7][3] = {
                {170, 120, 20},  {205, 155, 30}, {235, 190, 50}, {255, 225, 85},
                {255, 245, 150}, {255, 225, 85}, {215, 165, 35},
            };
            constexpr size_t n = 7;
            ftxui::Elements parts;
            parts.reserve(text.size());
            for (size_t i = 0; i < text.size(); ++i) {
                const int *c = palette[(i + n - (phase % n)) % n];
                parts.push_back(ftxui::text(std::string(1, text[i])) |
                                ftxui::color(ftxui::Color::RGB(c[0], c[1], c[2])));
            }
            return ftxui::hbox(std::move(parts));
        }

        std::string animate_ellipsis(const std::string &text, size_t phase)
        {
            size_t pos = text.find("...");
            if (pos == std::string::npos)
                return text;
            static const char *const frames[3] = {".  ", ".. ", "..."};
            std::string out = text;
            out.replace(pos, 3, frames[(phase / 4) % 3]);
            return out;
        }

        constexpr size_t status_column = 48;

        size_t animation_phase(std::chrono::steady_clock::time_point start)
        {
            return static_cast<size_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - start)
                                           .count() /
                                       80);
        }

        ftxui::Element styled_title(const std::string &title, bool color)
        {
            if (!color || title.empty())
                return ftxui::text(title);
            ftxui::Elements parts;
            bool seen_name = false;
            size_t i = 0;
            while (i < title.size()) {
                if (title[i] == ' ') {
                    size_t j = i;
                    while (j < title.size() && title[j] == ' ')
                        ++j;
                    parts.push_back(ftxui::text(title.substr(i, j - i)));
                    i = j;
                    continue;
                }
                size_t j = i;
                while (j < title.size() && title[j] != ' ')
                    ++j;
                std::string tok = title.substr(i, j - i);
                if (tok.size() >= 2 && tok.front() == '[' && tok.back() == ']') {
                    parts.push_back(ftxui::text(tok) | ftxui::color(ftxui::Color::Cyan));
                } else if (tok.size() >= 2 && tok.front() == '(' && tok.back() == ')') {
                    parts.push_back(ftxui::text(tok) | ftxui::color(ftxui::Color::GrayDark));
                } else if (!seen_name) {
                    parts.push_back(ftxui::text(tok) | ftxui::bold);
                    seen_name = true;
                } else {
                    parts.push_back(ftxui::text(tok) | ftxui::color(ftxui::Color::GrayLight));
                }
                i = j;
            }
            return ftxui::hbox(std::move(parts));
        }

        ftxui::Element styled_done(const std::string &detail, bool color)
        {
            if (!color)
                return ftxui::text("done   " + detail);
            bool warn = detail.find("warning") != std::string::npos &&
                        detail.find("0 warnings") == std::string::npos;
            auto done_elem =
                ftxui::text("done   ") | ftxui::color(ftxui::Color::Green) | ftxui::bold;
            auto detail_elem = ftxui::text(detail) |
                               ftxui::color(warn ? ftxui::Color::Yellow : ftxui::Color::GrayDark);
            return ftxui::hbox({done_elem, detail_elem});
        }

        ftxui::Element status_badge(const std::string &state, size_t phase, bool color)
        {
            if (!color)
                return ftxui::text(state);
            if (state == "running")
                return gradient_text(state, phase);
            if (state == "done")
                return ftxui::text(state) | ftxui::color(ftxui::Color::Green);
            return ftxui::text(state) | ftxui::color(ftxui::Color::Red) | ftxui::bold;
        }

        ftxui::Element styled_detail_line(const std::string &text, bool failed, bool animate,
                                          size_t phase, bool color)
        {
            if (failed) {
                return color ? (ftxui::text("  " + text) | ftxui::color(ftxui::Color::Red))
                             : ftxui::text("  " + text);
            }
            return styled_line("  " + (animate ? animate_ellipsis(text, phase) : text), color);
        }

        ftxui::Element progress_footer(size_t done, size_t total,
                                       std::chrono::steady_clock::time_point start, bool color)
        {
            constexpr size_t bar_width = 20;
            size_t clamped = std::min(done, total);
            size_t filled = total > 0 ? (clamped * bar_width) / total : 0;
            std::string filled_str, empty_str;
            for (size_t i = 0; i < filled; ++i)
                filled_str += color ? "\xe2\x94\x81" : "=";
            for (size_t i = filled; i < bar_width; ++i)
                empty_str += color ? "\xe2\x94\x80" : "-";
            double secs =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            char buf[32];
            std::snprintf(buf, sizeof(buf), "  %zu/%zu  %.1fs", clamped, total, secs);
            if (!color)
                return ftxui::text("  " + filled_str + empty_str + buf);
            return ftxui::hbox({ftxui::text("  "),
                                ftxui::text(filled_str) | ftxui::color(ftxui::Color::Cyan),
                                ftxui::text(empty_str) | ftxui::color(ftxui::Color::GrayDark),
                                ftxui::text(buf) | ftxui::color(ftxui::Color::GrayDark)});
        }

        std::vector<std::string> render_element(ftxui::Element elem, int width, int height)
        {
            auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(width),
                                                ftxui::Dimension::Fixed(height));
            ftxui::Render(screen, elem);
            std::string raw = screen.ToString();
            std::vector<std::string> lines;
            size_t pos = 0;
            while (pos <= raw.size()) {
                size_t next = raw.find('\n', pos);
                std::string line =
                    next == std::string::npos ? raw.substr(pos) : raw.substr(pos, next - pos);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                lines.push_back(std::move(line));
                if (next == std::string::npos)
                    break;
                pos = next + 1;
            }
            while (lines.size() > static_cast<size_t>(height))
                lines.pop_back();
            return lines;
        }

        std::string render_done_row(const std::string &label, const std::string &detail, bool color,
                                    int width)
        {
            std::string name = clean(label, width - 1);
            std::string gap(name.size() < status_column ? status_column - name.size() : 2, ' ');
            auto rendered = render_element(ftxui::hbox({styled_title(name, color), ftxui::text(gap),
                                                        styled_done(detail, color)}),
                                           width, 1);
            return rendered.empty() ? std::string() : rendered[0] + '\n';
        }

        std::string osc_progress(int state, int percent)
        {
            if (state == 0)
                return "\x1b]9;4;0;0\x07";
            int clamped = std::max(0, std::min(100, percent));
            return "\x1b]9;4;" + std::to_string(state) + ";" + std::to_string(clamped) + "\x07";
        }

        std::string format_elapsed(double secs)
        {
            if (secs < 0.0)
                secs = 0.0;
            char buf[32];
            if (secs >= 60.0) {
                int total = static_cast<int>(secs);
                std::snprintf(buf, sizeof(buf), "%dm%02ds", total / 60, total % 60);
            } else {
                std::snprintf(buf, sizeof(buf), "%.1fs", secs);
            }
            return buf;
        }

    }

    TaskView::TaskView(std::ostream &out, std::string title, bool tty, bool color, int width)
        : out_(out), title_(std::move(title)), tty_(tty), color_(color), width_(std::max(width, 20))
    {
        if (color_)
            ensure_truecolor();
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

    void TaskView::set_progress(int current, int total)
    {
        std::lock_guard<std::mutex> lock(mu_);
        progress_current_ = current;
        progress_total_ = total;
    }

    void TaskView::finish(bool ok)
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        draw(ok ? "done" : "failed", ok ? "32" : "31");
        if (tty_ && color_ && osc_emitted_) {
            out_ << osc_progress(0, 0);
            osc_emitted_ = false;
        }
        out_.flush();
    }

    void TaskView::clear()
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        if (tty_ && drawn_) {
            platform::enable_ansi();
            out_ << "\x1b[" << drawn_ << "A\x1b[J";
            drawn_ = 0;
            if (color_ && osc_emitted_) {
                out_ << osc_progress(0, 0);
                osc_emitted_ = false;
            }
            out_.flush();
        }
    }

    void TaskView::collapse(const std::string &label, const std::string &detail)
    {
        stop();
        std::lock_guard<std::mutex> lock(mu_);
        std::string frame;
        if (tty_ && drawn_) {
            platform::enable_ansi();
            frame += "\x1b[" + std::to_string(drawn_) + "A\x1b[J";
        }
        frame += render_done_row(label, detail, color_, width_);
        if (tty_ && color_ && osc_emitted_) {
            frame += osc_progress(0, 0);
            osc_emitted_ = false;
        }
        out_ << frame;
        drawn_ = 0;
        out_.flush();
    }

    void TaskView::draw(const char *status, const char *)
    {
        std::string frame;
        if (tty_)
            platform::enable_ansi();
        if (tty_ && drawn_)
            frame += "\x1b[" + std::to_string(drawn_) + 'A';
        const char *erase = tty_ ? "\x1b[2K" : "";
        std::string state = status;
        std::string title = clean(title_, width_ - state.size() - 2);
        size_t column = std::min<size_t>(width_ - 1, std::max<size_t>(48, title.size() + 8));
        std::string gap(column - title.size() - state.size(), ' ');

        ftxui::Element title_elem = styled_title(title, color_);
        size_t phase = state == "running" ? animation_phase(start_) : 0;
        ftxui::Element status_elem = status_badge(state, phase, color_);

        ftxui::Elements rows;
        rows.push_back(ftxui::hbox({title_elem, ftxui::text(gap), status_elem}));
        size_t body = std::max<size_t>(tail_.size(), 2);
        for (size_t i = 0; i < body; ++i) {
            if (i < tail_.size())
                rows.push_back(
                    styled_detail_line(tail_[i], false, tty_ && state == "running", phase, color_));
            else
                rows.push_back(ftxui::text(""));
        }

        auto rendered = render_element(ftxui::vbox(std::move(rows)), width_, 1 + (int)body);
        for (const auto &line : rendered) {
            frame += erase;
            frame += line;
            frame += '\n';
        }
        if (tty_ && drawn_ > (int)body + 1)
            frame += "\x1b[J";
        if (tty_ && color_ && state == "running" && progress_total_ > 0) {
            int pct = static_cast<int>((static_cast<long long>(progress_current_) * 100LL) /
                                       progress_total_);
            frame += osc_progress(1, pct);
            osc_emitted_ = true;
        }
        out_ << frame;
        drawn_ = (int)body + 1;
        out_.flush();
    }

    MultiTaskView::MultiTaskView(std::ostream &out, bool tty, bool color, int width)
        : out_(out), tty_(tty), color_(color), width_(std::max(width, 20))
    {
        if (color_)
            ensure_truecolor();
        if (tty_ && color_) {
            active_ = true;
            ticker_ = std::thread([this]() {
                std::unique_lock<std::mutex> lock(mu_);
                while (!cv_.wait_for(lock, std::chrono::milliseconds(80),
                                     [this]() { return !active_; })) {
                    draw_locked();
                }
            });
        }
    }

    MultiTaskView::~MultiTaskView()
    {
        close();
    }

    size_t MultiTaskView::add(const std::string &title, size_t order)
    {
        std::lock_guard<std::mutex> lock(mu_);
        size_t id = rows_.size();
        auto now = std::chrono::steady_clock::now();
        rows_.push_back({clean(title, width_ - 2), "",
                         order == static_cast<size_t>(-1) ? id : order, true, false, now, now, 0,
                         0});
        if (tty_)
            draw_locked();
        return id;
    }

    void MultiTaskView::set_title(size_t id, const std::string &title)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (id >= rows_.size() || !rows_[id].active)
            return;
        rows_[id].title = clean(title, width_ - 2);
        rows_[id].sub_done = 0;
        rows_[id].sub_total = 0;
        rows_[id].last_update = std::chrono::steady_clock::now();
        if (tty_)
            draw_locked();
    }

    void MultiTaskView::update(size_t id, const std::string &status_line)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (id >= rows_.size() || !rows_[id].active)
            return;
        rows_[id].detail = clean(status_line, width_ - 3);
        rows_[id].last_update = std::chrono::steady_clock::now();
        int cur = 0, tot = 0;
        if (parse_sub_progress(status_line, cur, tot)) {
            rows_[id].sub_done = cur;
            rows_[id].sub_total = tot;
        }
        if (tty_)
            draw_locked();
    }

    void MultiTaskView::set_progress(size_t id, int done, int total)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (id >= rows_.size() || !rows_[id].active)
            return;
        rows_[id].sub_done = done;
        rows_[id].sub_total = total;
        rows_[id].last_update = std::chrono::steady_clock::now();
        if (tty_)
            draw_locked();
    }

    void MultiTaskView::finish_task(size_t id, bool ok, const std::string &label,
                                    const std::string &detail)
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (id >= rows_.size())
            return;
        if (!ok) {
            rows_[id].failed = true;
            rows_[id].detail = clean(detail, width_ - 3);
            if (tty_) {
                if (color_ && total_ > 0) {
                    int pct = static_cast<int>((done_count_ * 100) / total_);
                    out_ << osc_progress(2, pct);
                    osc_emitted_ = true;
                }
                draw_locked();
            }
            return;
        }
        rows_[id].active = false;
        ++done_count_;
        std::string frame;
        if (tty_ && drawn_) {
            platform::enable_ansi();
            frame += "\x1b[" + std::to_string(drawn_) + "A\x1b[J";
            drawn_ = 0;
        }
        frame += render_done_row(label, detail, color_, width_);
        out_ << frame;
        if (tty_)
            draw_locked();
        else
            out_.flush();
    }

    void MultiTaskView::set_total(size_t total)
    {
        std::lock_guard<std::mutex> lock(mu_);
        total_ = total;
        if (tty_)
            draw_locked();
    }

    void MultiTaskView::mark_completed()
    {
        std::lock_guard<std::mutex> lock(mu_);
        ++done_count_;
        if (tty_)
            draw_locked();
    }

    void MultiTaskView::close()
    {
        {
            std::lock_guard<std::mutex> lock(mu_);
            active_ = false;
        }
        cv_.notify_one();
        if (ticker_.joinable())
            ticker_.join();
        std::lock_guard<std::mutex> lock(mu_);
        bool any_failed = false;
        for (const auto &r : rows_)
            if (r.active && r.failed)
                any_failed = true;
        if (tty_ && drawn_ && !any_failed) {
            platform::enable_ansi();
            out_ << "\x1b[" << drawn_ << "A\x1b[J";
            drawn_ = 0;
        }
        if (tty_ && color_ && osc_emitted_) {
            out_ << osc_progress(0, 0);
            osc_emitted_ = false;
        }
        out_.flush();
    }

    void MultiTaskView::draw_locked()
    {
        if (!tty_)
            return;
        platform::enable_ansi();
        ftxui::Elements elems;
        size_t phase = animation_phase(start_);
        std::vector<size_t> order;
        for (size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].active)
                order.push_back(i);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (rows_[a].order != rows_[b].order)
                return rows_[a].order < rows_[b].order;
            return a < b;
        });
        bool has_running = false;
        for (size_t idx : order)
            if (!rows_[idx].failed)
                has_running = true;
        constexpr size_t max_visible = 8;
        size_t limit = std::min(order.size(), max_visible);
        auto now = std::chrono::steady_clock::now();
        for (size_t k = 0; k < limit; ++k) {
            const auto &r = rows_[order[k]];
            std::string state = r.failed ? "failed" : "running";
            size_t max_title = width_ > static_cast<int>(state.size() + 2)
                                   ? static_cast<size_t>(width_) - state.size() - 2
                                   : 1;
            std::string title = clean(r.title, max_title);
            size_t target = std::min<size_t>(status_column, max_title);
            std::string gap(title.size() < target ? target - title.size() : 2, ' ');
            auto title_elem = styled_title(title, color_);
            auto status_elem = status_badge(state, phase, color_);
            ftxui::Elements row_elems = {title_elem, ftxui::text(gap), status_elem};
            if (!r.failed) {
                double elapsed = std::chrono::duration<double>(now - r.started).count();
                double idle = std::chrono::duration<double>(now - r.last_update).count();
                std::string timer_str = "  " + format_elapsed(elapsed);
                auto timer_elem = ftxui::text(timer_str);
                if (color_) {
                    timer_elem = timer_elem | ftxui::color(idle >= 30.0 ? ftxui::Color::Yellow
                                                                        : ftxui::Color::GrayDark);
                }
                row_elems.push_back(timer_elem);
            }
            elems.push_back(ftxui::hbox(std::move(row_elems)));
            if (!r.detail.empty())
                elems.push_back(styled_detail_line(r.detail, r.failed, !r.failed, phase, color_));
        }
        if (order.size() > max_visible) {
            elems.push_back(styled_detail_line("+" + std::to_string(order.size() - max_visible) +
                                                   " more active",
                                               false, false, phase, color_));
        }
        if (total_ > 0 && has_running)
            elems.push_back(progress_footer(done_count_, total_, start_, color_));
        std::string frame;
        if (drawn_)
            frame += "\x1b[" + std::to_string(drawn_) + 'A';
        if (elems.empty()) {
            if (drawn_)
                frame += "\x1b[J";
            out_ << frame;
            drawn_ = 0;
            out_.flush();
            return;
        }
        int total = static_cast<int>(elems.size());
        auto rendered = render_element(ftxui::vbox(std::move(elems)), width_, total);
        for (const auto &line : rendered) {
            frame += "\x1b[2K";
            frame += line;
            frame += '\n';
        }
        if (drawn_ > total)
            frame += "\x1b[J";
        if (color_ && total_ > 0 && has_running) {
            double frac_sum = static_cast<double>(done_count_);
            for (size_t idx : order) {
                if (!rows_[idx].failed && rows_[idx].sub_total > 0) {
                    frac_sum += static_cast<double>(rows_[idx].sub_done) /
                                static_cast<double>(rows_[idx].sub_total);
                }
            }
            int pct = static_cast<int>((frac_sum * 100.0) / static_cast<double>(total_));
            frame += osc_progress(1, pct);
            osc_emitted_ = true;
        }
        out_ << frame;
        drawn_ = total;
        out_.flush();
    }

    namespace {

        ftxui::Element styled_output_line(const std::string &line, bool color)
        {
            if (!color || line.empty())
                return ftxui::text(line);
            if (line[0] == '[')
                return styled_title(line, true);
            if (line.rfind("error:", 0) == 0) {
                return ftxui::hbox({
                    ftxui::text("error:") | ftxui::color(ftxui::Color::Red) | ftxui::bold,
                    ftxui::text(line.substr(6)) | ftxui::color(ftxui::Color::Red),
                });
            }
            size_t start = line.find_first_not_of(' ');
            std::string trimmed = start == std::string::npos ? "" : line.substr(start);
            std::string indent = start == std::string::npos ? line : line.substr(0, start);
            if (trimmed.rfind("Done", 0) == 0) {
                size_t sp = trimmed.find(' ');
                std::string head = sp == std::string::npos ? trimmed : trimmed.substr(0, sp);
                std::string rest = sp == std::string::npos ? "" : trimmed.substr(sp);
                return ftxui::hbox({
                    ftxui::text(indent),
                    ftxui::text(head) | ftxui::color(ftxui::Color::Green) | ftxui::bold,
                    ftxui::text(rest) | ftxui::color(ftxui::Color::GrayDark),
                });
            }
            if (trimmed.rfind("Failed", 0) == 0) {
                size_t sp = trimmed.find(' ');
                std::string head = sp == std::string::npos ? trimmed : trimmed.substr(0, sp);
                std::string rest = sp == std::string::npos ? "" : trimmed.substr(sp);
                return ftxui::hbox({
                    ftxui::text(indent),
                    ftxui::text(head) | ftxui::color(ftxui::Color::Red) | ftxui::bold,
                    ftxui::text(rest) | ftxui::color(ftxui::Color::GrayDark),
                });
            }
            if (trimmed.rfind("Command:", 0) == 0 || trimmed.rfind("Log:", 0) == 0) {
                size_t colon = trimmed.find(':');
                std::string label = trimmed.substr(0, colon + 1);
                std::string val = trimmed.substr(colon + 1);
                return ftxui::hbox({
                    ftxui::text(indent),
                    ftxui::text(label) | ftxui::color(ftxui::Color::GrayDark) | ftxui::bold,
                    ftxui::text(val) | ftxui::color(ftxui::Color::GrayDark),
                });
            }
            return styled_line(line, true);
        }

        std::vector<std::string> split_lines(const std::vector<std::string> &lines)
        {
            std::vector<std::string> out;
            for (const auto &item : lines) {
                size_t pos = 0;
                while (pos <= item.size()) {
                    size_t next = item.find('\n', pos);
                    if (next == std::string::npos) {
                        out.push_back(item.substr(pos));
                        break;
                    }
                    out.push_back(item.substr(pos, next - pos));
                    pos = next + 1;
                }
            }
            return out;
        }

    }

    void render_lines(std::ostream &out, const std::vector<std::string> &lines, bool color,
                      int width)
    {
        auto flat = split_lines(lines);
        if (!color) {
            for (const auto &line : flat)
                out << line << '\n';
            return;
        }
        ensure_truecolor();
        int w = std::max(width, 20);
        ftxui::Elements elems;
        elems.reserve(flat.size());
        for (const auto &line : flat)
            elems.push_back(styled_output_line(clean(line, static_cast<size_t>(w)), true));
        auto rendered =
            render_element(ftxui::vbox(std::move(elems)), w, static_cast<int>(flat.size()));
        for (const auto &line : rendered)
            out << line << '\n';
    }

    void render_usage(std::ostream &out, bool color, int width)
    {
        struct Entry {
                const char *cmd;
                const char *args;
        };
        struct Section {
                const char *title;
                std::vector<Entry> entries;
        };
        const std::vector<Section> sections = {
            {"Project",
             {
                 {"init", "[name] [--lib]"},
                 {"check", "[--release] [--verbose] [--features <f1,f2>]"},
                 {"clean", ""},
                 {"doc", "[--open]"},
                 {"tree", ""},
             }},
            {"Dependencies",
             {
                 {"add", "<git-url> [--name <n>] [--tag <t> | --rev <r>] [--header-only]"},
                 {"add", "--svn <url> [--rev <r>] [--name <n>] [--header-only]"},
                 {"add", "--hg <url> [--tag <t> | --rev <r>] [--name <n>] [--header-only]"},
                 {"add", "--url <url> --sha256 <hash> [--name <n>]"},
                 {"remove", "<name>..."},
                 {"dep", "<name> [info | version <tag> | rev <hash> | build-system <sys|auto>]"},
                 {"fetch", "[name]"},
                 {"update", "[name]"},
             }},
            {"Build & Run",
             {
                 {"build",
                  "[--release] [--verbose] [-j <n|auto>] [--bin <name>] [--features <f1,f2>]"},
                 {"run", "[--release] [--verbose] [-j <n|auto>] [--bin <name>] [-- args]"},
                 {"test", "[--release] [--verbose] [-j <n|auto>] [filter]"},
                 {"watch", "[build | check | test | run] [args...]"},
             }},
            {"Tools",
             {
                 {"doctor", ""},
                 {"size", "[--release] [--bin <name>]"},
                 {"self-update", "[--force]"},
                 {"--version", ""},
             }},
        };

        if (!color) {
            out << "[usage]\n";
            for (const auto &sec : sections) {
                out << "\n" << sec.title << ":\n";
                for (const auto &e : sec.entries) {
                    std::string line = std::string("  crow ") + e.cmd;
                    if (e.args[0] != '\0')
                        line += std::string(" ") + e.args;
                    out << line << '\n';
                }
            }
            return;
        }

        ensure_truecolor();
        int w = std::max(width, 40);
        ftxui::Elements rows;
        rows.push_back(styled_title("[usage] crow", true));
        for (const auto &sec : sections) {
            rows.push_back(ftxui::text(""));
            rows.push_back(ftxui::text(std::string(sec.title) + ":") |
                           ftxui::color(ftxui::Color::Cyan) | ftxui::bold);
            for (const auto &e : sec.entries) {
                ftxui::Elements cols;
                cols.push_back(ftxui::text("  crow ") | ftxui::color(ftxui::Color::GrayDark));
                cols.push_back(ftxui::text(e.cmd) | ftxui::bold);
                if (e.args[0] != '\0') {
                    cols.push_back(ftxui::text(" "));
                    cols.push_back(ftxui::text(e.args) | ftxui::color(ftxui::Color::GrayLight));
                }
                rows.push_back(ftxui::hbox(std::move(cols)));
            }
        }
        int h = static_cast<int>(rows.size());
        auto rendered = render_element(ftxui::vbox(std::move(rows)), w, h);
        for (const auto &line : rendered)
            out << line << '\n';
    }

    void render_dep_info(std::ostream &out, const std::string &name,
                         const std::vector<std::pair<std::string, std::string>> &fields, bool color,
                         int width)
    {
        size_t max_label = 0;
        for (const auto &f : fields)
            max_label = std::max(max_label, f.first.size());

        if (!color) {
            out << "[dep] " << name << '\n';
            for (const auto &f : fields) {
                std::string pad(max_label - f.first.size() + 2, ' ');
                out << "  " << f.first << ":" << pad << f.second << '\n';
            }
            return;
        }

        ensure_truecolor();
        size_t max_content = 0;
        for (const auto &f : fields)
            max_content = std::max(max_content, max_label + 3 + f.second.size());
        int card_w = std::min(std::max(width, 40), std::max(36, static_cast<int>(max_content) + 4));
        ftxui::Elements card_rows;
        for (const auto &f : fields) {
            std::string pad(max_label - f.first.size() + 2, ' ');
            auto val_elem = ftxui::text(f.second);
            if (f.first == "Status") {
                val_elem =
                    val_elem |
                    ftxui::color(f.second == "built" ? ftxui::Color::Green : ftxui::Color::Yellow) |
                    ftxui::bold;
            } else {
                val_elem = val_elem | ftxui::color(ftxui::Color::GrayLight);
            }
            card_rows.push_back(ftxui::hbox({
                ftxui::text(" "),
                ftxui::text(f.first + ":" + pad) | ftxui::color(ftxui::Color::GrayDark),
                val_elem,
                ftxui::text(" "),
            }));
        }
        auto doc = ftxui::vbox({
            styled_title("[dep] " + name, true),
            ftxui::vbox(std::move(card_rows)) | ftxui::borderRounded |
                ftxui::color(ftxui::Color::GrayDark),
        });
        int h = static_cast<int>(fields.size()) + 3;
        auto rendered = render_element(std::move(doc), card_w, h);
        for (const auto &line : rendered)
            out << line << '\n';
    }

    void render_tree(std::ostream &out, const std::string &tree_text, bool color, int width)
    {
        if (!color) {
            out << tree_text;
            return;
        }
        ensure_truecolor();
        int w = std::max(width, 20);
        std::vector<std::string> lines;
        size_t pos = 0;
        while (pos < tree_text.size()) {
            size_t next = tree_text.find('\n', pos);
            if (next == std::string::npos) {
                lines.push_back(tree_text.substr(pos));
                break;
            }
            lines.push_back(tree_text.substr(pos, next - pos));
            pos = next + 1;
        }
        if (lines.empty())
            return;

        ftxui::Elements elems;
        elems.reserve(lines.size());
        for (const auto &line : lines) {
            size_t idx = 0;
            while (idx < line.size()) {
                unsigned char c = static_cast<unsigned char>(line[idx]);
                if (c == ' ' || c >= 0x80) {
                    ++idx;
                } else {
                    break;
                }
            }
            std::string prefix = line.substr(0, idx);
            std::string rest = line.substr(idx);
            ftxui::Elements parts;
            if (!prefix.empty())
                parts.push_back(ftxui::text(prefix) | ftxui::color(ftxui::Color::GrayDark));
            if (!rest.empty())
                parts.push_back(styled_title(rest, true));
            elems.push_back(ftxui::hbox(std::move(parts)));
        }
        auto rendered =
            render_element(ftxui::vbox(std::move(elems)), w, static_cast<int>(lines.size()));
        for (const auto &line : rendered)
            out << line << '\n';
    }

    namespace {

        std::string format_bytes(std::uint64_t bytes)
        {
            char buf[32];
            if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
                std::snprintf(buf, sizeof(buf), "%.2f GB",
                              static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
            } else if (bytes >= 1024ULL * 1024ULL) {
                std::snprintf(buf, sizeof(buf), "%.2f MB",
                              static_cast<double>(bytes) / (1024.0 * 1024.0));
            } else if (bytes >= 1024ULL) {
                std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
            } else {
                std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
            }
            return buf;
        }

    }

    void render_size_report(std::ostream &out, const std::string &title, std::uint64_t binary_bytes,
                            const std::string &sections_line, const std::vector<SizeEntry> &entries,
                            bool color, int width)
    {
        std::vector<SizeEntry> sorted = entries;
        std::sort(sorted.begin(), sorted.end(),
                  [](const SizeEntry &a, const SizeEntry &b) { return a.bytes > b.bytes; });

        std::uint64_t total_inputs = 0;
        size_t max_label = 0;
        for (const auto &e : sorted) {
            total_inputs += e.bytes;
            max_label = std::max(max_label, e.label.size());
        }

        std::string extra;
        if (total_inputs > 0) {
            if (total_inputs > binary_bytes && binary_bytes > 0) {
                int stripped_pct =
                    static_cast<int>(((total_inputs - binary_bytes) * 100ULL) / total_inputs);
                extra = " (" + format_bytes(total_inputs) + " inputs Â· " +
                        std::to_string(stripped_pct) + "% stripped)";
            } else {
                extra = " (" + format_bytes(total_inputs) + " inputs)";
            }
        }

        constexpr size_t bar_w = 24;
        if (!color) {
            out << title << '\n';
            out << "  Binary: " << format_bytes(binary_bytes) << extra << '\n';
            if (!sections_line.empty())
                out << "  " << sections_line << '\n';
            for (const auto &e : sorted) {
                double pct = total_inputs > 0 ? (static_cast<double>(e.bytes) * 100.0) /
                                                    static_cast<double>(total_inputs)
                                              : 0.0;
                size_t filled =
                    total_inputs > 0 ? static_cast<size_t>((e.bytes * bar_w) / total_inputs) : 0;
                filled = std::min(filled, bar_w);
                std::string bar(filled, '#');
                bar += std::string(bar_w - filled, '-');
                std::string lpad(max_label - e.label.size() + 2, ' ');
                std::string sz = format_bytes(e.bytes);
                std::string spad(sz.size() < 10 ? 10 - sz.size() : 1, ' ');
                char pbuf[16];
                std::snprintf(pbuf, sizeof(pbuf), "(%5.1f%%)", pct);
                out << "  " << e.label << lpad << bar << spad << sz << "  " << pbuf << '\n';
            }
            return;
        }

        ensure_truecolor();
        size_t max_row_len = std::string("Binary: " + format_bytes(binary_bytes) + extra).size();
        if (!sections_line.empty())
            max_row_len = std::max(max_row_len, sections_line.size());
        max_row_len = std::max(max_row_len, max_label + 2 + bar_w + 10 + 10);
        int card_w = std::min(std::max(width, 52), std::max(48, static_cast<int>(max_row_len) + 4));

        ftxui::Elements rows;
        rows.push_back(ftxui::hbox({
            ftxui::text(" Binary: ") | ftxui::color(ftxui::Color::GrayDark),
            ftxui::text(format_bytes(binary_bytes)) | ftxui::bold,
            ftxui::text(extra + " ") | ftxui::color(ftxui::Color::GrayDark),
        }));
        if (!sections_line.empty()) {
            rows.push_back(ftxui::text(" " + sections_line + " ") |
                           ftxui::color(ftxui::Color::GrayDark));
        }
        if (!sorted.empty())
            rows.push_back(ftxui::text(""));

        for (const auto &e : sorted) {
            double pct = total_inputs > 0 ? (static_cast<double>(e.bytes) * 100.0) /
                                                static_cast<double>(total_inputs)
                                          : 0.0;
            size_t filled =
                total_inputs > 0 ? static_cast<size_t>((e.bytes * bar_w) / total_inputs) : 0;
            if (filled == 0 && e.bytes > 0)
                filled = 1;
            filled = std::min(filled, bar_w);

            std::string full_str, empty_str;
            for (size_t i = 0; i < filled; ++i)
                full_str += "\xe2\x96\x88";
            for (size_t i = filled; i < bar_w; ++i)
                empty_str += "\xe2\x96\x91";

            ftxui::Color bar_color = e.is_project  ? ftxui::Color::Cyan
                                     : pct >= 40.0 ? ftxui::Color::Yellow
                                     : pct >= 15.0 ? ftxui::Color::Green
                                                   : ftxui::Color::Blue;

            std::string lpad(max_label - e.label.size() + 2, ' ');
            std::string sz = format_bytes(e.bytes);
            std::string spad(sz.size() < 10 ? 10 - sz.size() : 1, ' ');
            char pbuf[16];
            std::snprintf(pbuf, sizeof(pbuf), "(%5.1f%%)", pct);

            rows.push_back(ftxui::hbox({
                ftxui::text(" "),
                ftxui::text(e.label + lpad) |
                    (e.is_project ? ftxui::bold : ftxui::color(ftxui::Color::GrayLight)),
                ftxui::text(full_str) | ftxui::color(bar_color),
                ftxui::text(empty_str) | ftxui::color(ftxui::Color::GrayDark),
                ftxui::text(spad + sz + "  ") | ftxui::bold,
                ftxui::text(std::string(pbuf) + " ") | ftxui::color(ftxui::Color::GrayDark),
            }));
        }

        int h = static_cast<int>(rows.size()) + 3;
        auto doc = ftxui::vbox({
            styled_title(title, true),
            ftxui::vbox(std::move(rows)) | ftxui::borderRounded |
                ftxui::color(ftxui::Color::GrayDark),
        });
        auto rendered = render_element(std::move(doc), card_w, h);
        for (const auto &line : rendered)
            out << line << '\n';
    }

    void render_doctor_report(std::ostream &out, const std::string &title,
                              const std::vector<DoctorRow> &rows_in, bool color, int width)
    {
        size_t max_label = 0;
        size_t max_status = 0;
        for (const auto &r : rows_in) {
            max_label = std::max(max_label, r.label.size());
            max_status = std::max(max_status, r.status.size());
        }

        if (!color) {
            out << title << '\n';
            std::string cur_sec;
            for (const auto &r : rows_in) {
                if (r.section != cur_sec) {
                    cur_sec = r.section;
                    out << "\n  " << cur_sec << ":\n";
                }
                std::string lpad(max_label - r.label.size() + 2, ' ');
                std::string spad(max_status - r.status.size() + 2, ' ');
                out << "    " << r.label << lpad << "[" << r.status << "]" << spad << r.detail
                    << '\n';
            }
            return;
        }

        ensure_truecolor();
        size_t max_w = 0;
        for (const auto &r : rows_in)
            max_w = std::max(max_w, max_label + max_status + r.detail.size() + 10);
        int card_w = std::min(std::max(width, 52), std::max(48, static_cast<int>(max_w) + 4));

        ftxui::Elements rows;
        std::string cur_sec;
        for (const auto &r : rows_in) {
            if (r.section != cur_sec) {
                if (!cur_sec.empty())
                    rows.push_back(ftxui::text(""));
                cur_sec = r.section;
                rows.push_back(ftxui::text(" " + cur_sec + " ") | ftxui::color(ftxui::Color::Cyan) |
                               ftxui::bold);
            }
            std::string lpad(max_label - r.label.size() + 2, ' ');
            std::string spad(max_status - r.status.size() + 2, ' ');
            ftxui::Color sc = r.status == "OK"         ? ftxui::Color::Green
                              : r.status == "MISSING"  ? ftxui::Color::Red
                              : r.status == "OPTIONAL" ? ftxui::Color::Yellow
                                                       : ftxui::Color::Cyan;
            rows.push_back(ftxui::hbox({
                ftxui::text("  " + r.label + lpad) | ftxui::color(ftxui::Color::GrayLight),
                ftxui::text(r.status) | ftxui::color(sc) | ftxui::bold,
                ftxui::text(spad + r.detail + " ") | ftxui::color(ftxui::Color::GrayDark),
            }));
        }

        int h = static_cast<int>(rows.size()) + 3;
        auto doc = ftxui::vbox({
            styled_title(title, true),
            ftxui::vbox(std::move(rows)) | ftxui::borderRounded |
                ftxui::color(ftxui::Color::GrayDark),
        });
        auto rendered = render_element(std::move(doc), card_w, h);
        for (const auto &line : rendered)
            out << line << '\n';
    }

    void render_test_summary(std::ostream &out, const std::string &title,
                             const std::vector<TestCaseResult> &results, double total_s, bool color,
                             int width)
    {
        int passed = 0;
        int failed = 0;
        size_t max_label = 0;
        for (const auto &r : results) {
            if (r.passed)
                ++passed;
            else
                ++failed;
            max_label = std::max(max_label, r.label.size());
        }
        int total = static_cast<int>(results.size());

        if (!color) {
            out << title << '\n';
            for (const auto &r : results) {
                std::string lpad(max_label - r.label.size() + 2, ' ');
                std::string tag = r.passed ? (r.duration_s >= 5.0 ? "SLOW" : "PASS") : "FAIL";
                out << "  " << tag << "  " << r.label << lpad << "(" << format_elapsed(r.duration_s)
                    << ")\n";
                if (!r.passed && !r.output.empty())
                    out << r.output << '\n';
            }
            out << "  " << passed << "/" << total << " passed\n";
            out << "  " << (failed == 0 ? "Done" : "Failed") << " (in " << format_elapsed(total_s)
                << ")\n";
            return;
        }

        ensure_truecolor();
        int w = std::max(width, 40);
        ftxui::Elements rows;
        rows.push_back(styled_title(title, true));
        for (const auto &r : results) {
            std::string lpad(max_label - r.label.size() + 2, ' ');
            std::string tag = r.passed ? (r.duration_s >= 5.0 ? "SLOW" : "PASS") : "FAIL";
            ftxui::Color tc = !r.passed             ? ftxui::Color::Red
                              : r.duration_s >= 5.0 ? ftxui::Color::Yellow
                                                    : ftxui::Color::Green;
            rows.push_back(ftxui::hbox({
                ftxui::text("  "),
                ftxui::text(tag) | ftxui::color(tc) | ftxui::bold,
                ftxui::text("  " + r.label + lpad) | ftxui::color(ftxui::Color::GrayLight),
                ftxui::text("(" + format_elapsed(r.duration_s) + ")") |
                    ftxui::color(ftxui::Color::GrayDark),
            }));
        }
        rows.push_back(
            ftxui::text("  " + std::to_string(passed) + "/" + std::to_string(total) + " passed") |
            ftxui::color(failed == 0 ? ftxui::Color::Green : ftxui::Color::Red) | ftxui::bold);
        rows.push_back(ftxui::text("  " + std::string(failed == 0 ? "Done" : "Failed") + " (in " +
                                   format_elapsed(total_s) + ")") |
                       ftxui::color(failed == 0 ? ftxui::Color::Green : ftxui::Color::Red));
        int h = static_cast<int>(rows.size());
        auto rendered = render_element(ftxui::vbox(std::move(rows)), w, h);
        for (const auto &line : rendered)
            out << line << '\n';

        for (const auto &r : results) {
            if (!r.passed && !r.output.empty()) {
                auto err_lines = extract_error_lines(r.output, 20);
                std::vector<std::string> block = {"  " + r.label + ":"};
                for (const auto &l : err_lines)
                    block.push_back("    " + l);
                render_lines(out, block, true, width);
            }
        }
    }

}
