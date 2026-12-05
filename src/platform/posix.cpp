#include "platform.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifdef __APPLE__
    #include <mach-o/dyld.h>
#endif

extern char **environ;

namespace crow {
    namespace {

        std::string quote(const std::string &arg)
        {
            if (!arg.empty() &&
                arg.find_first_of(" \t\n\"'\\$`!*?()[]{}<>|;&~#") == std::string::npos)
                return arg;
            std::string out = "'";
            for (char c : arg) {
                if (c == '\'')
                    out += "'\\''";
                else
                    out += c;
            }
            return out + "'";
        }

        std::string resolve_exe_in_path(const std::string &prog, const std::string &path_env)
        {
            if (prog.find('/') != std::string::npos)
                return prog;
            size_t start = 0;
            while (start <= path_env.size()) {
                size_t end = path_env.find(':', start);
                if (end == std::string::npos)
                    end = path_env.size();
                std::string dir = end == start ? "." : path_env.substr(start, end - start);
                std::string cand = dir + "/" + prog;
                struct stat st{};
                if (access(cand.c_str(), X_OK) == 0 && stat(cand.c_str(), &st) == 0 &&
                    !S_ISDIR(st.st_mode))
                    return cand;
                if (end == path_env.size())
                    break;
                start = end + 1;
            }
            return prog;
        }

    }

    namespace platform {

        bool is_terminal()
        {
            return isatty(STDOUT_FILENO) != 0;
        }

        void enable_ansi()
        {
        }

        int terminal_width()
        {
            struct winsize ws{};
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
                return ws.ws_col;
            return 80;
        }

        std::string environment_variable(const char *name)
        {
            const char *val = std::getenv(name);
            return val ? std::string(val) : std::string();
        }

        void set_environment(const char *name, const std::string &value)
        {
            if (value.empty())
                unsetenv(name);
            else
                setenv(name, value.c_str(), 1);
        }

        fs::path self_path()
        {
#ifdef __APPLE__
            uint32_t size = 0;
            _NSGetExecutablePath(nullptr, &size);
            std::string buf(size, '\0');
            if (_NSGetExecutablePath(buf.data(), &size) == 0)
                return fs::canonical(fs::path(buf.c_str()));
            throw Error("cannot determine executable path");
#else
            std::string buf(4096, '\0');
            ssize_t len = readlink("/proc/self/exe", buf.data(), buf.size() - 1);
            if (len > 0 && static_cast<size_t>(len) < buf.size() - 1) {
                buf.resize(static_cast<size_t>(len));
                return fs::path(buf);
            }
            throw Error("cannot determine executable path");
#endif
        }

        std::vector<std::string> cmake_toolchain(const std::string &cc_override)
        {
            std::string wrapper = self_path().generic_string() + ";__cc";
            std::vector<std::string> args = {
                "-DCMAKE_C_COMPILER_LAUNCHER=" + wrapper,
                "-DCMAKE_CXX_COMPILER_LAUNCHER=" + wrapper,
            };
            if (!cc_override.empty())
                args.push_back("-DCMAKE_C_COMPILER=" + cc_override);
            return args;
        }

        std::vector<std::string> default_link_libs()
        {
#ifdef __APPLE__
            return {};
#else
            return {"m"};
#endif
        }

        bool is_system_library(const std::string &name)
        {
            if (name == "m" || name == "c" || name == "pthread" || name == "dl" || name == "rt")
                return true;
            static const char *dirs[] = {
                "/usr/lib",
                "/usr/lib/x86_64-linux-gnu",
                "/usr/lib/aarch64-linux-gnu",
                "/lib",
                "/lib/x86_64-linux-gnu",
                "/usr/local/lib",
                "/opt/homebrew/lib",
            };
            std::error_code ignored;
            for (const char *dir : dirs) {
                if (!fs::is_directory(dir, ignored))
                    continue;
                for (const char *ext : {".so", ".a", ".dylib"}) {
                    if (fs::exists(fs::path(dir) / ("lib" + name + ext), ignored))
                        return true;
                }
            }
            return false;
        }

        bool is_import_library(const fs::path &)
        {
            return false;
        }

        std::string process_id()
        {
            return std::to_string(getpid());
        }

        std::string default_compiler()
        {
            return "cc";
        }

        std::string default_cxx_compiler()
        {
            return "c++";
        }

        std::vector<std::string> default_cxx_flags()
        {
            return {};
        }

        std::string archiver()
        {
            return "ar";
        }

        std::string ranlib()
        {
            return "ranlib";
        }

        std::string linker()
        {
            return "";
        }

        std::string nm()
        {
            return "";
        }

        std::map<std::string, std::string> meson_environment(const std::string &)
        {
            return {};
        }

        std::vector<std::string> meson_setup_args()
        {
            return {};
        }

        std::string resource_compiler()
        {
            return "";
        }

        std::string exe_suffix()
        {
            return "";
        }

        std::string library_suffix()
        {
            return ".a";
        }

        std::string shared_library_suffix()
        {
#ifdef __APPLE__
            return ".dylib";
#else
            return ".so";
#endif
        }

        std::string os_name()
        {
#ifdef __APPLE__
            return "macos";
#else
            return "linux";
#endif
        }

        std::string unix_tool(const std::string &name)
        {
            return name;
        }

        std::map<std::string, std::string> unix_environment()
        {
            return {};
        }

        fs::path cache_dir()
        {
            std::string dir = environment_variable("CROW_CACHE");
            if (!dir.empty())
                return dir;
            std::string xdg = environment_variable("XDG_CACHE_HOME");
            if (!xdg.empty())
                return fs::path(xdg) / "crow";
            std::string home = environment_variable("HOME");
            if (home.empty())
                return fs::temp_directory_path() / "crow";
#ifdef __APPLE__
            return fs::path(home) / "Library" / "Caches" / "crow";
#else
            return fs::path(home) / ".cache" / "crow";
#endif
        }

        std::string sha256(const fs::path &file)
        {
#ifdef __APPLE__
            std::string text = capture({{"shasum", "-a", "256", file.string()}, {}, {}});
#else
            std::string text = capture({{"sha256sum", file.string()}, {}, {}});
#endif
            std::string hash;
            for (size_t i = 0; i < text.size() && hash.size() < 64; ++i) {
                unsigned char c = static_cast<unsigned char>(text[i]);
                if (std::isxdigit(c))
                    hash += static_cast<char>(std::tolower(c));
                else
                    break;
            }
            if (hash.size() != 64)
                throw Error("cannot hash " + file.string());
            return hash;
        }

        std::uintmax_t remove_tree(const fs::path &path,
                                   std::function<void(std::uintmax_t, std::uintmax_t)> progress)
        {
            struct stat st{};
            if (lstat(path.c_str(), &st) != 0)
                return 0;
            if (!S_ISDIR(st.st_mode)) {
                if (unlink(path.c_str()) != 0) {
                    chmod(path.c_str(), 0600);
                    return unlink(path.c_str()) == 0 ? 1 : 0;
                }
                return 1;
            }

            std::vector<std::string> files;
            std::vector<std::string> dirs;
            std::vector<std::string> stack = {path.string()};
            dirs.push_back(path.string());

            while (!stack.empty()) {
                std::string current = std::move(stack.back());
                stack.pop_back();
                DIR *d = opendir(current.c_str());
                if (!d)
                    continue;
                while (struct dirent *ent = readdir(d)) {
                    if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0)
                        continue;
                    std::string child = current + "/" + ent->d_name;
                    struct stat cst{};
                    if (lstat(child.c_str(), &cst) != 0)
                        continue;
                    if (S_ISDIR(cst.st_mode)) {
                        if ((cst.st_mode & S_IWUSR) == 0)
                            chmod(child.c_str(), cst.st_mode | S_IWUSR);
                        dirs.push_back(child);
                        stack.push_back(std::move(child));
                    } else {
                        if ((cst.st_mode & S_IWUSR) == 0)
                            chmod(child.c_str(), cst.st_mode | S_IWUSR);
                        files.push_back(std::move(child));
                    }
                }
                closedir(d);
            }

            std::uintmax_t total = files.size() + dirs.size();
            if (progress)
                progress(0, total);

            std::atomic<size_t> next{0};
            std::atomic<std::uintmax_t> removed{0};
            std::mutex progress_mu;
            unsigned int hw = std::thread::hardware_concurrency();
            size_t workers = std::min<size_t>(std::max<size_t>(2, hw ? hw : 4), 16);
            if (files.size() < 64)
                workers = 1;

            auto delete_files = [&]() {
                while (true) {
                    size_t i = next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= files.size())
                        break;
                    if (unlink(files[i].c_str()) == 0) {
                        std::uintmax_t cur = removed.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (progress && (cur % 64 == 0 || cur == files.size())) {
                            std::lock_guard<std::mutex> lock(progress_mu);
                            progress(cur, total);
                        }
                    }
                }
            };

            if (workers == 1) {
                delete_files();
            } else {
                std::vector<std::thread> pool;
                pool.reserve(workers);
                for (size_t w = 0; w < workers; ++w)
                    pool.emplace_back(delete_files);
                for (auto &t : pool)
                    t.join();
            }

            std::uintmax_t dir_removed = 0;
            for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
                if (rmdir(it->c_str()) == 0) {
                    ++dir_removed;
                    if (progress && (dir_removed % 32 == 0 || dir_removed == dirs.size()))
                        progress(removed.load() + dir_removed, total);
                }
            }
            return removed.load() + dir_removed;
        }

        std::string command_line(const Command &cmd)
        {
            std::string line;
            for (const auto &a : cmd.argv)
                line += (line.empty() ? "" : " ") + quote(a);
            return line;
        }

        int spawn(const Command &cmd, std::ostream *sink, bool merge_stderr)
        {
            if (cmd.argv.empty())
                throw Error("empty command");

            std::vector<char *> argv;
            argv.reserve(cmd.argv.size() + 1);
            for (const auto &a : cmd.argv)
                argv.push_back(const_cast<char *>(a.c_str()));
            argv.push_back(nullptr);

            std::vector<std::string> env_strings;
            std::vector<char *> envp;
            std::string resolved_exe;
            if (!cmd.env.empty()) {
                std::map<std::string, std::string> env_map;
                if (environ) {
                    for (char **e = environ; *e; ++e) {
                        std::string entry(*e);
                        size_t eq = entry.find('=');
                        if (eq != std::string::npos)
                            env_map[entry.substr(0, eq)] = entry.substr(eq + 1);
                    }
                }
                for (const auto &[k, v] : cmd.env) {
                    if (v.empty())
                        env_map.erase(k);
                    else
                        env_map[k] = v;
                }
                std::string path_env = env_map.count("PATH") ? env_map["PATH"] : "";
                resolved_exe = resolve_exe_in_path(cmd.argv[0], path_env);
                env_strings.reserve(env_map.size());
                envp.reserve(env_map.size() + 1);
                for (const auto &[k, v] : env_map) {
                    env_strings.push_back(k + "=" + v);
                    envp.push_back(const_cast<char *>(env_strings.back().c_str()));
                }
                envp.push_back(nullptr);
            }

            static std::mutex spawn_mu;
            int pipefd[2] = {-1, -1};
            pid_t pid = -1;
            {
                std::lock_guard<std::mutex> lock(spawn_mu);
                if (sink) {
                    if (pipe(pipefd) != 0)
                        throw Error("cannot create a pipe");
                    fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
                    fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
                }
                pid = fork();
                if (pid < 0) {
                    if (sink) {
                        close(pipefd[0]);
                        close(pipefd[1]);
                    }
                    throw Error("cannot fork");
                }
            }

            if (pid == 0) {
                if (sink) {
                    close(pipefd[0]);
                    dup2(pipefd[1], STDOUT_FILENO);
                    if (merge_stderr)
                        dup2(pipefd[1], STDERR_FILENO);
                    close(pipefd[1]);
                }
                if (!cmd.cwd.empty() && chdir(cmd.cwd.c_str()) != 0)
                    _exit(127);
                if (!cmd.env.empty())
                    execve(resolved_exe.c_str(), argv.data(), envp.data());
                else
                    execvp(argv[0], argv.data());
                _exit(127);
            }

            if (sink) {
                close(pipefd[1]);
                char buffer[4096];
                ssize_t got = 0;
                while ((got = read(pipefd[0], buffer, sizeof buffer)) > 0)
                    sink->write(buffer, got);
                close(pipefd[0]);
            }

            int status = 0;
            while (waitpid(pid, &status, 0) < 0)
                if (errno != EINTR)
                    return 1;
            if (WIFEXITED(status))
                return WEXITSTATUS(status);
            if (WIFSIGNALED(status))
                return 128 + WTERMSIG(status);
            return 1;
        }

        void replace_self(const std::filesystem::path &new_binary)
        {
            std::filesystem::path current = self_path();
            std::filesystem::path staged = current;
            staged += ".new";
            std::filesystem::copy_file(new_binary, staged,
                                       std::filesystem::copy_options::overwrite_existing);
            chmod(staged.c_str(), 0755);
            std::filesystem::rename(staged, current);
        }

        void open_path(const std::filesystem::path &path)
        {
#ifdef __APPLE__
            const char *opener = "open";
#else
            const char *opener = "xdg-open";
#endif
            pid_t pid = fork();
            if (pid == 0) {
                int devnull = open("/dev/null", O_RDWR);
                if (devnull >= 0) {
                    dup2(devnull, STDIN_FILENO);
                    dup2(devnull, STDOUT_FILENO);
                    dup2(devnull, STDERR_FILENO);
                    close(devnull);
                }
                std::string target = path.string();
                char *const argv[] = {const_cast<char *>(opener),
                                      const_cast<char *>(target.c_str()), nullptr};
                execvp(opener, argv);
                _exit(127);
            }
        }

    }
}
