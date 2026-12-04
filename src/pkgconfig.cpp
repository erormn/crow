#include "pkgconfig.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <sstream>

namespace crow {

    namespace {

        std::string expand(std::string text, const std::map<std::string, std::string> &variables)
        {
            for (size_t at = 0; (at = text.find("${", at)) != std::string::npos;) {
                size_t end = text.find('}', at);
                if (end == std::string::npos)
                    break;
                auto found = variables.find(text.substr(at + 2, end - at - 2));
                std::string value = found == variables.end() ? "" : found->second;
                text.replace(at, end - at + 1, value);
                at += value.size();
            }
            return text;
        }

        template <class T> void add_once(std::vector<T> &list, const T &item)
        {
            if (std::find(list.begin(), list.end(), item) == list.end())
                list.push_back(item);
        }

        void read_file_into(const fs::path &file, PkgConfig &out)
        {
            std::map<std::string, std::string> variables;
            variables["pcfiledir"] = file.parent_path().generic_string();
            std::istringstream lines(read_file(file));
            for (std::string line; std::getline(lines, line);) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                size_t mark = line.find_first_of("=:");
                if (mark == std::string::npos || line[0] == '#')
                    continue;
                std::string key = line.substr(0, mark);
                std::string value = line.substr(mark + 1);
                if (line[mark] == '=') {
                    variables[key] = expand(value, variables);
                    continue;
                }
                if (key != "Cflags" && key != "Libs" && key != "Libs.private")
                    continue;
                std::istringstream words(value);
                for (std::string word; words >> word;) {
                    std::string flag = word.substr(0, 2);
                    std::string rest =
                        expand(word.substr(std::min<size_t>(2, word.size())), variables);
                    if (rest.find_first_of("\r\n\0", 0, 3) != std::string::npos)
                        continue;
                    if (key == "Cflags" && flag == "-I" && !rest.empty())
                        add_once(out.include_dirs, fs::path(rest));
                    if (key == "Cflags" && flag == "-D" && !rest.empty())
                        add_once(out.defines, rest);
                    if (key != "Cflags" && flag == "-l" && rest != "m" && rest != "c" &&
                        rest != "dl" && rest != "rt" && rest != "pthread" && !rest.empty()) {
                        bool safe = true;
                        for (unsigned char c : rest)
                            if (!(c < 128 && std::isalnum(c)) && c != '_' && c != '-' && c != '+' &&
                                c != '.') {
                                safe = false;
                                break;
                            }
                        if (safe)
                            add_once(out.libs, rest);
                    }
                }
            }
        }

    }

    PkgConfig read_pkgconfig(const fs::path &prefix)
    {
        PkgConfig out;
        for (const char *dir : {"lib/pkgconfig", "share/pkgconfig"}) {
            if (!fs::is_directory(prefix / dir))
                continue;
            std::vector<fs::path> files;
            for (const auto &entry : fs::directory_iterator(prefix / dir))
                if (entry.path().extension() == ".pc")
                    files.push_back(entry.path());
            std::sort(files.begin(), files.end());
            for (const auto &file : files)
                read_file_into(file, out);
        }
        return out;
    }

}
