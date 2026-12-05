#pragma once
#include "deps.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace crow::deps_detail {

    namespace fs = std::filesystem;

    bool is_header(const fs::path &file);
    bool is_ignored_dir(const std::string &name);
    bool has_headers(const fs::path &dir);
    void install_headers(const fs::path &source, const fs::path &prefix);
    void copy_source_tree(const fs::path &source, const fs::path &dest);
    bool is_static_lib_file(const fs::path &p);
    bool has_static_libs(const fs::path &prefix);
    std::vector<fs::path> collect_c_sources(const fs::path &root);
    std::string path_fingerprint(const fs::path &dir);

    class Steps {
        public:
            Steps(const std::string &title, const fs::path &log, bool verbose);
            Steps(const fs::path &log, std::function<void(const std::string &)> on_status);
            int attempt(const Command &command, std::string &output);
            void run(const Command &command, const std::string &what);
            [[noreturn]] void fail(const Command &command, const std::string &what);
            bool said(const std::string &text) const;
            void phase(Phase next);
            void configured();
            void done(const std::string &label);
            int warnings() const;
            const std::string &error_output() const;
            std::string done_detail() const;

        private:
            void take(const std::string &line);

            fs::path log_path_;
            std::ofstream log_;
            bool verbose_;
            bool quiet_ = false;
            bool tty_;
            std::ostringstream sink_;
            TaskView view_;
            std::function<void(const std::string &)> on_status_;
            Phase phase_ = Phase::configure;
            int checks_ = 0;
            std::string error_;
            std::string seen_;
            int error_lines_ = 0;
            DepReport report_{view_};
            std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    };

    void build_one(const Dependency &dep, const std::string &system, const fs::path &work,
                   const fs::path &prefix, const std::vector<fs::path> &earlier,
                   const std::string &cc, const std::string &toolchain_file,
                   const BuildConfig &build_cfg, bool release, Steps &steps, unsigned int jobs = 0);

}
