#include "platform.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <algorithm>
#include <atomic>
#include <cctype>
#include <mutex>
#include <ostream>
#include <thread>
#include <vector>
#include <windows.h>

#include <shellapi.h>

namespace crow {
    namespace {

        std::wstring widen(const std::string &s)
        {
            if (s.empty())
                return L"";
            int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
            std::wstring w(n, 0);
            MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
            return w;
        }

        std::string quote(const std::string &arg)
        {
            if (!arg.empty() && arg.find_first_of(" \t\n\"") == std::string::npos)
                return arg;
            std::string out = "\"";
            size_t slashes = 0;
            for (char c : arg) {
                if (c == '\\') {
                    ++slashes;
                    continue;
                }
                out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
                slashes = 0;
                out += c;
            }
            out.append(slashes * 2, '\\');
            return out + "\"";
        }

        std::wstring environment(const std::map<std::string, std::string> &extra)
        {
            struct Less {
                    bool operator()(const std::wstring &a, const std::wstring &b) const
                    {
                        return _wcsicmp(a.c_str(), b.c_str()) < 0;
                    }
            };
            std::map<std::wstring, std::wstring, Less> vars;
            wchar_t *block = GetEnvironmentStringsW();
            for (wchar_t *p = block; *p; p += wcslen(p) + 1) {
                std::wstring entry = p;
                size_t eq = entry.find(L'=', 1);
                if (eq != std::wstring::npos)
                    vars[entry.substr(0, eq)] = entry.substr(eq + 1);
            }
            FreeEnvironmentStringsW(block);
            for (const auto &[k, v] : extra)
                vars[widen(k)] = widen(v);

            std::wstring out;
            for (const auto &[k, v] : vars)
                out += k + L"=" + v + L'\0';
            out += L'\0';
            return out;
        }

    }

    namespace platform {

        bool is_terminal()
        {
            HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
            DWORD mode = 0;
            if (!GetConsoleMode(out, &mode))
                return false;
            return SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
        }

        void enable_ansi()
        {
            SetConsoleOutputCP(CP_UTF8);
            HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
            DWORD mode = 0;
            if (GetConsoleMode(out, &mode) && !(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING))
                SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }

        int terminal_width()
        {
            CONSOLE_SCREEN_BUFFER_INFO info;
            if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info))
                return 80;
            return info.srWindow.Right - info.srWindow.Left + 1;
        }

        std::string environment_variable(const char *name)
        {
            char buffer[32767];
            DWORD size = GetEnvironmentVariableA(name, buffer, sizeof buffer);
            return size && size < sizeof buffer ? std::string(buffer, size) : std::string();
        }

        fs::path self_path()
        {
            std::wstring buffer(32768, L'\0');
            DWORD size = GetModuleFileNameW(nullptr, buffer.data(), (DWORD)buffer.size());
            if (size == 0 || size >= buffer.size())
                throw Error("cannot determine executable path");
            buffer.resize(size);
            return fs::path(buffer);
        }

        void replace_self(const fs::path &new_binary)
        {
            fs::path current = self_path();
            fs::path backup = current;
            backup += ".old";
            std::error_code ec;
            fs::remove(backup, ec);
            fs::rename(current, backup);
            try {
                fs::copy_file(new_binary, current, fs::copy_options::overwrite_existing);
            } catch (...) {
                std::error_code restore_ec;
                fs::rename(backup, current, restore_ec);
                throw;
            }
        }

        std::vector<std::string> cmake_toolchain(const std::string &cc_override)
        {
            std::vector<std::string> args = {"-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
                                             "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"};
            if (!cc_override.empty()) {
                args.push_back("-DCMAKE_C_COMPILER=" + cc_override);
                return args;
            }
            std::string wrapper = self_path().generic_u8string() + ";__cc";
            auto find_opt = [](const char *tool) -> std::string {
                wchar_t found[MAX_PATH];
                std::wstring name = widen(tool);
                if (SearchPathW(nullptr, name.c_str(), L".exe", MAX_PATH, found, nullptr) == 0)
                    return {};
                return fs::path(found).generic_u8string();
            };
            if (std::string clang_cl = find_opt("clang-cl"); !clang_cl.empty()) {
                auto find = [&](const char *tool) {
                    std::string p = find_opt(tool);
                    if (p.empty())
                        throw Error(std::string(tool) + " not found on PATH; install LLVM");
                    return p;
                };
                args.push_back("-DCMAKE_C_COMPILER=" + clang_cl);
                args.push_back("-DCMAKE_CXX_COMPILER=" + clang_cl);
                args.push_back("-DCMAKE_LINKER=" + find("lld-link"));
                args.push_back("-DCMAKE_AR=" + find("llvm-lib"));
                args.push_back("-DCMAKE_RC_COMPILER=" + find("llvm-rc"));
                args.push_back("-DCMAKE_C_COMPILER_LAUNCHER=" + wrapper);
                args.push_back("-DCMAKE_CXX_COMPILER_LAUNCHER=" + wrapper);
                return args;
            }
            if (std::string cl = find_opt("cl"); !cl.empty()) {
                args.push_back("-DCMAKE_C_COMPILER=" + cl);
                args.push_back("-DCMAKE_CXX_COMPILER=" + cl);
                if (std::string ld = find_opt("link"); !ld.empty())
                    args.push_back("-DCMAKE_LINKER=" + ld);
                if (std::string ar = find_opt("lib"); !ar.empty())
                    args.push_back("-DCMAKE_AR=" + ar);
                if (std::string rc = find_opt("rc"); !rc.empty())
                    args.push_back("-DCMAKE_RC_COMPILER=" + rc);
                return args;
            }
            throw Error(
                "neither clang-cl nor cl found on PATH; install LLVM or Visual Studio Build "
                "Tools");
        }

        std::map<std::string, std::string> meson_environment(const std::string &cc_override)
        {
            std::map<std::string, std::string> env;
            if (!cc_override.empty())
                return env;
            auto find_opt = [](const char *tool) -> std::string {
                wchar_t found[MAX_PATH];
                std::wstring name = widen(tool);
                if (SearchPathW(nullptr, name.c_str(), L".exe", MAX_PATH, found, nullptr) == 0)
                    return {};
                return fs::path(found).generic_u8string();
            };
            if (std::string cc = find_opt("clang-cl"); !cc.empty()) {
                env["CC"] = cc;
                env["CXX"] = cc;
                if (std::string ar = find_opt("llvm-lib"); !ar.empty())
                    env["AR"] = ar;
                if (std::string rc = find_opt("llvm-rc"); !rc.empty())
                    env["WINDRES"] = rc;
                if (std::string ld = find_opt("lld-link"); !ld.empty()) {
                    env["CC_LD"] = "lld-link";
                    env["CXX_LD"] = "lld-link";
                }
            } else if (std::string cl = find_opt("cl"); !cl.empty()) {
                env["CC"] = cl;
                env["CXX"] = cl;
                if (std::string ar = find_opt("lib"); !ar.empty())
                    env["AR"] = ar;
                if (std::string rc = find_opt("rc"); !rc.empty())
                    env["WINDRES"] = rc;
            }
            return env;
        }

        std::vector<std::string> meson_setup_args()
        {
            return {"-Db_vscrt=mt"};
        }

        std::vector<std::string> default_link_libs()
        {
            return {"kernel32", "user32",   "gdi32",    "winspool", "shell32", "ole32",  "oleaut32",
                    "uuid",     "comdlg32", "advapi32", "winmm",    "ws2_32",  "dbghelp"};
        }

        bool is_system_library(const std::string &name)
        {
            static std::vector<fs::path> dirs = [] {
                std::vector<fs::path> found;
                std::string lib = environment_variable("LIB");
                for (size_t start = 0; start <= lib.size();) {
                    size_t end = lib.find(';', start);
                    if (end == std::string::npos)
                        end = lib.size();
                    if (end > start)
                        found.push_back(lib.substr(start, end - start));
                    start = end + 1;
                }
                fs::path kits = fs::path(environment_variable("ProgramFiles(x86)")) /
                                "Windows Kits" / "10" / "Lib";
                std::error_code ignored;
                if (fs::is_directory(kits, ignored))
                    for (const auto &version : fs::directory_iterator(kits, ignored))
                        for (const char *part : {"um", "ucrt"})
#if defined(_M_ARM64) || defined(__aarch64__)
                            found.push_back(version.path() / part / "arm64");
#else
                            found.push_back(version.path() / part / "x64");
#endif
                return found;
            }();
            std::string file = name + ".lib";
            for (char &c : file)
                c = (char)std::tolower((unsigned char)c);
            std::error_code ignored;
            for (const auto &dir : dirs)
                if (fs::exists(dir / file, ignored))
                    return true;
            return false;
        }

        bool is_import_library(const fs::path &library)
        {
            std::string members = capture({{"llvm-ar", "t", library.string()}, {}, {}});
            return members.find(".dll\n") != std::string::npos ||
                   members.find(".dll\r") != std::string::npos;
        }

        std::string process_id()
        {
            return std::to_string(GetCurrentProcessId());
        }

        std::string ranlib()
        {
            return "llvm-ranlib";
        }

        std::string linker()
        {
            wchar_t found[MAX_PATH];
            if (SearchPathW(nullptr, L"lld-link.exe", nullptr, MAX_PATH, found, nullptr) != 0)
                return "lld-link";
            return "link";
        }

        std::string nm()
        {
            return "llvm-nm";
        }

        std::string unix_tool(const std::string &name)
        {
            std::string root = environment_variable("CROW_MSYS2");
            fs::path tool =
                fs::path(root.empty() ? "C:/msys64" : root) / "usr" / "bin" / (name + ".exe");
            if (!fs::exists(tool))
                throw Error(tool.string() + " not found: install MSYS2 or set CROW_MSYS2");
            return tool.string();
        }

        std::map<std::string, std::string> unix_environment()
        {
            std::string bin = fs::path(unix_tool("sh")).parent_path().string();
            return {{"PATH", bin + ";" + environment_variable("PATH")}};
        }

        void set_environment(const char *name, const std::string &value)
        {
            SetEnvironmentVariableA(name, value.empty() ? nullptr : value.c_str());
        }

        std::uintmax_t remove_tree(const fs::path &path,
                                   std::function<void(std::uintmax_t, std::uintmax_t)> progress)
        {
            std::error_code ec;
            fs::path abs = fs::absolute(path, ec);
            std::wstring root = ec ? path.wstring() : abs.wstring();
            if (root.rfind(L"\\\\?\\", 0) != 0 && root.size() >= 2 && root[1] == L':')
                root = L"\\\\?\\" + root;

            DWORD root_attrs = GetFileAttributesW(root.c_str());
            if (root_attrs == INVALID_FILE_ATTRIBUTES)
                return 0;

            if ((root_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (root_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                if (root_attrs & FILE_ATTRIBUTE_READONLY)
                    SetFileAttributesW(root.c_str(), root_attrs & ~FILE_ATTRIBUTE_READONLY);
                if (root_attrs & FILE_ATTRIBUTE_DIRECTORY)
                    return RemoveDirectoryW(root.c_str()) ? 1 : 0;
                return DeleteFileW(root.c_str()) ? 1 : 0;
            }

            std::vector<std::wstring> files;
            std::vector<std::wstring> dirs;
            std::vector<std::wstring> stack = {root};
            dirs.push_back(root);

            while (!stack.empty()) {
                std::wstring current = std::move(stack.back());
                stack.pop_back();
                std::wstring pattern = current + L"\\*";
                WIN32_FIND_DATAW fd;
                HANDLE h =
                    FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                     nullptr, FIND_FIRST_EX_LARGE_FETCH);
                if (h == INVALID_HANDLE_VALUE)
                    continue;
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                        continue;
                    std::wstring child = current + L"\\" + fd.cFileName;
                    bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    bool is_reparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
                        SetFileAttributesW(child.c_str(),
                                           fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
                    if (is_dir && !is_reparse) {
                        dirs.push_back(child);
                        stack.push_back(std::move(child));
                    } else if (is_dir) {
                        dirs.push_back(std::move(child));
                    } else {
                        files.push_back(std::move(child));
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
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
                    if (DeleteFileW(files[i].c_str())) {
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
                if (RemoveDirectoryW(it->c_str())) {
                    ++dir_removed;
                    if (progress && (dir_removed % 32 == 0 || dir_removed == dirs.size()))
                        progress(removed.load() + dir_removed, total);
                }
            }
            return removed.load() + dir_removed;
        }

        fs::path cache_dir()
        {
            std::string dir = environment_variable("CROW_CACHE");
            if (!dir.empty())
                return dir;
            std::string local = environment_variable("LOCALAPPDATA");
            if (local.empty())
                return fs::temp_directory_path() / "crow" / "cache";
            return fs::path(local) / "crow" / "cache";
        }

        std::string sha256(const fs::path &file)
        {
            std::string text =
                capture({{"certutil", "-hashfile", file.string(), "SHA256"}, {}, {}});
            size_t nl = text.find('\n');
            if (nl == std::string::npos)
                throw Error("cannot hash " + file.string());
            size_t start = nl + 1;
            std::string hash;
            for (size_t i = start; i < text.size() && text[i] != '\n'; ++i)
                if (std::isxdigit((unsigned char)text[i]))
                    hash += (char)std::tolower((unsigned char)text[i]);
            if (hash.size() != 64)
                throw Error("cannot hash " + file.string());
            return hash;
        }

        std::string default_compiler()
        {
            wchar_t found[MAX_PATH];
            if (SearchPathW(nullptr, L"clang.exe", nullptr, MAX_PATH, found, nullptr) != 0)
                return "clang";
            return "cl";
        }

        std::string default_cxx_compiler()
        {
            wchar_t found[MAX_PATH];
            if (SearchPathW(nullptr, L"clang++.exe", nullptr, MAX_PATH, found, nullptr) != 0)
                return "clang++";
            return "cl";
        }

        std::vector<std::string> default_cxx_flags()
        {
            return {"-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH"};
        }

        std::string archiver()
        {
            wchar_t found[MAX_PATH];
            if (SearchPathW(nullptr, L"llvm-ar.exe", nullptr, MAX_PATH, found, nullptr) != 0)
                return "llvm-ar";
            return "lib";
        }

        std::string resource_compiler()
        {
            wchar_t found[MAX_PATH];
            if (SearchPathW(nullptr, L"llvm-rc.exe", nullptr, MAX_PATH, found, nullptr) != 0)
                return "llvm-rc";
            return "rc";
        }

        std::string exe_suffix()
        {
            return ".exe";
        }

        std::string library_suffix()
        {
            return ".lib";
        }

        std::string shared_library_suffix()
        {
            return ".dll";
        }

        std::string os_name()
        {
            return "windows";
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

            static std::mutex spawn_mu;
            HANDLE read = nullptr, write = nullptr, nul = INVALID_HANDLE_VALUE;
            PROCESS_INFORMATION pi{};
            {
                std::lock_guard<std::mutex> lock(spawn_mu);
                SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
                STARTUPINFOW si{};
                si.cb = sizeof si;
                if (sink) {
                    if (!CreatePipe(&read, &write, &sa, 0))
                        throw Error("cannot create a pipe");
                    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
                    nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    si.dwFlags = STARTF_USESTDHANDLES;
                    si.hStdInput =
                        nul != INVALID_HANDLE_VALUE ? nul : GetStdHandle(STD_INPUT_HANDLE);
                    si.hStdOutput = write;
                    si.hStdError = merge_stderr ? write : GetStdHandle(STD_ERROR_HANDLE);
                }

                std::wstring line = widen(command_line(cmd));
                std::wstring env = environment(cmd.env);
                std::wstring cwd = cmd.cwd.wstring();
                DWORD flags = CREATE_UNICODE_ENVIRONMENT | (sink ? CREATE_NO_WINDOW : 0);
                BOOL started =
                    CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, flags, env.data(),
                                   cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
                if (write)
                    CloseHandle(write);
                if (nul != INVALID_HANDLE_VALUE)
                    CloseHandle(nul);
                if (!started) {
                    if (read)
                        CloseHandle(read);
                    if (sink)
                        *sink << "cannot start " << cmd.argv[0] << "\n";
                    return 127;
                }
            }

            if (sink) {
                char buffer[4096];
                DWORD got = 0;
                while (ReadFile(read, buffer, sizeof buffer, &got, nullptr) && got)
                    sink->write(buffer, got);
                CloseHandle(read);
            }
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return (int)code;
        }

        void open_path(const std::filesystem::path &path)
        {
            std::wstring target = path.wstring();
            ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }

    }
}
