#include "deps_internal.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <iostream>

namespace crow::deps_detail {

    bool is_header(const fs::path &file)
    {
        std::string kind = file.extension().string();
        return kind == ".h" || kind == ".hpp" || kind == ".inl";
    }

    bool is_ignored_dir(const std::string &name)
    {
        std::string low;
        for (unsigned char c : name)
            low += static_cast<char>(std::tolower(c));
        return low == ".git" || low == "crow-build" || low.rfind("test", 0) == 0 ||
               low.rfind("example", 0) == 0 || low.rfind("bench", 0) == 0 ||
               low.rfind("demo", 0) == 0 || low.rfind("doc", 0) == 0 || low.rfind("fuzz", 0) == 0 ||
               low == "tools";
    }

    bool has_headers(const fs::path &dir)
    {
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            return false;
        for (fs::recursive_directory_iterator
                 it(dir, fs::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it->is_regular_file(ec) && is_header(it->path()))
                return true;
        }
        return false;
    }

    void install_headers(const fs::path &source, const fs::path &prefix)
    {
        fs::path from = source;
        if (has_headers(source / "include"))
            from = source / "include";
        else if (has_headers(source / "src"))
            from = source / "src";

        std::error_code ec;
        for (fs::recursive_directory_iterator
                 it(from, fs::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it->is_directory(ec)) {
                if (from == source && is_ignored_dir(it->path().filename().string()))
                    it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || !is_header(it->path()))
                continue;
            fs::path to = prefix / "include" / it->path().lexically_relative(from);
            fs::create_directories(to.parent_path());
            fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing);
        }
    }

    void copy_source_tree(const fs::path &source, const fs::path &dest)
    {
        fs::create_directories(dest);
        std::error_code ec;
        for (fs::recursive_directory_iterator
                 it(source, fs::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it->path().filename() == ".git") {
                it.disable_recursion_pending();
                continue;
            }
            fs::path rel = it->path().lexically_relative(source);
            fs::path target = dest / rel;
            if (it->is_symlink(ec)) {
                fs::copy_symlink(it->path(), target, ec);
                ec.clear();
                continue;
            }
            if (it->is_directory(ec)) {
                fs::create_directories(target, ec);
                ec.clear();
                continue;
            }
            if (it->is_regular_file(ec)) {
                fs::create_directories(target.parent_path(), ec);
                fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, ec);
                ec.clear();
            }
        }
    }

    bool is_static_lib_file(const fs::path &p)
    {
        std::string ext = p.extension().string();
        return (ext == ".lib" || ext == ".a") && !platform::is_import_library(p);
    }

    bool has_static_libs(const fs::path &prefix)
    {
        std::error_code ec;
        for (const char *dir : {"lib", "lib64"}) {
            if (!fs::is_directory(prefix / dir, ec))
                continue;
            for (fs::recursive_directory_iterator
                     it(prefix / dir, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->is_regular_file(ec) && is_static_lib_file(it->path()))
                    return true;
            }
        }
        return false;
    }

    std::vector<fs::path> collect_c_sources(const fs::path &root)
    {
        fs::path base = root;
        auto scan = [](const fs::path &dir) {
            std::vector<fs::path> found;
            std::error_code ec;
            if (!fs::is_directory(dir, ec))
                return found;
            for (fs::recursive_directory_iterator
                     it(dir, fs::directory_options::skip_permission_denied, ec),
                 end;
                 it != end; it.increment(ec)) {
                if (ec) {
                    ec.clear();
                    continue;
                }
                if (it->is_directory(ec)) {
                    if (is_ignored_dir(it->path().filename().string()))
                        it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(ec) || it->path().extension() != ".c")
                    continue;
                if (defines_main(it->path()))
                    continue;
                found.push_back(it->path());
            }
            std::sort(found.begin(), found.end());
            return found;
        };
        std::vector<fs::path> out = scan(base / "src");
        if (!out.empty())
            return out;
        out = scan(base / "lib");
        if (!out.empty())
            return out;
        return scan(base);
    }

    std::string path_fingerprint(const fs::path &dir)
    {
        std::uintmax_t count = 0;
        long long latest = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator
                 it(dir, fs::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (it->is_directory(ec)) {
                std::string name = it->path().filename().string();
                if (name == ".git" || name == "target" || name == "build")
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) {
                ++count;
                auto ft = it->last_write_time(ec).time_since_epoch().count();
                if (!ec && ft > latest)
                    latest = ft;
            }
        }
        return std::to_string(count) + ":" + std::to_string(latest);
    }

    Steps::Steps(const std::string &title, const fs::path &log, bool verbose)
        : log_path_(log), log_(log, std::ios::binary), verbose_(verbose),
          tty_(platform::is_terminal()),
          view_(std::cout, title, tty_ && !verbose,
                tty_ && platform::environment_variable("NO_COLOR").empty(),
                platform::terminal_width())
    {
    }

    int Steps::attempt(const Command &command, std::string &output)
    {
        if (verbose_)
            std::cout << platform::command_line(command) << std::endl;
        std::string pending;
        int code = run_piped(command, [&](const std::string &chunk) {
            output += chunk;
            log_ << chunk;
            if (verbose_)
                std::cout << chunk;
            pending += chunk;
            for (size_t at; (at = pending.find('\n')) != std::string::npos;) {
                take(pending.substr(0, at));
                pending.erase(0, at + 1);
            }
        });
        log_.flush();
        return code;
    }

    void Steps::run(const Command &command, const std::string &what)
    {
        std::string output;
        if (attempt(command, output) != 0)
            fail(command, what);
    }

    [[noreturn]] void Steps::fail(const Command &command, const std::string &what)
    {
        view_.finish(false);
        std::cout << error_;
        throw Error(what + " failed\n  Command: " + platform::command_line(command) +
                    "\n  Log: " + log_path_.string());
    }

    bool Steps::said(const std::string &text) const
    {
        return error_.find(text) != std::string::npos || seen_.find(text) != std::string::npos;
    }

    void Steps::phase(Phase next)
    {
        report_.phase(next);
    }

    void Steps::configured()
    {
        report_.configured();
    }

    void Steps::done(const std::string &label)
    {
        std::string timed = done_line(start_);
        std::string detail = "(" + timed.substr(timed.find("in "));
        if (report_.warnings()) {
            detail.pop_back();
            detail += ", " + counted(report_.warnings(), "warning") + ")";
        }
        view_.collapse(label, detail);
    }

    void Steps::take(const std::string &line)
    {
        if ((error_lines_ > 0 || line.find("error:") != std::string::npos ||
             line.find("Error") != std::string::npos) &&
            error_lines_ < 8) {
            error_ += line + "\n";
            ++error_lines_;
        }
        if (line.find("No rule to make target") != std::string::npos)
            seen_ += line;
        report_.take(line);
    }

}
