#include "util.hpp"
#include <cctype>
#include <fstream>
#include <sstream>

namespace crow {

    std::string read_file(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            throw Error("cannot read " + path.string());
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }

    void write_file(const fs::path &path, const std::string &text)
    {
        if (path.has_parent_path())
            fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out << text;
        out.close();
        if (!out)
            throw Error("cannot write " + path.string());
    }

    void remove_tree(const fs::path &path)
    {
        if (!fs::exists(path))
            return;
        if (fs::is_directory(path))
            for (const auto &entry : fs::recursive_directory_iterator(path))
                fs::permissions(entry.path(), fs::perms::owner_write, fs::perm_options::add);
        fs::remove_all(path);
    }

    bool valid_name(const std::string &name)
    {
        if (name.empty() || name[0] == '+' || name[0] == '-')
            return false;
        for (unsigned char c : name)
            if (!(c < 128 && std::isalnum(c)) && c != '_' && c != '+' && c != '-')
                return false;
        return true;
    }

}
