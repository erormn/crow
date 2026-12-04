#include "platform/platform.hpp"
#include <fstream>
#include <sstream>

namespace crow {

    int run(const Command &cmd, const fs::path &log)
    {
        if (log.empty())
            return platform::spawn(cmd, nullptr, false);
        std::ofstream out(log, std::ios::binary | std::ios::app);
        if (!out)
            throw Error("cannot write log " + log.string());
        return platform::spawn(cmd, &out, true);
    }

    int run_piped(const Command &cmd, const std::function<void(const std::string &)> &on_output)
    {
        struct Forward : std::streambuf {
                const std::function<void(const std::string &)> &call;
                explicit Forward(const std::function<void(const std::string &)> &c) : call(c)
                {
                }
                std::streamsize xsputn(const char *data, std::streamsize size) override
                {
                    call(std::string(data, (size_t)size));
                    return size;
                }
        } forward(on_output);
        std::ostream out(&forward);
        return platform::spawn(cmd, &out, true);
    }

    std::string capture(const Command &cmd)
    {
        std::ostringstream out;
        int code = platform::spawn(cmd, &out, false);
        if (code != 0)
            throw Error("command failed (" + std::to_string(code) +
                        "): " + platform::command_line(cmd));
        return out.str();
    }

    void run_checked(const Command &cmd, const fs::path &log, const std::string &what)
    {
        int code = run(cmd, log);
        if (code == 0)
            return;
        std::string message = what + " failed (exit " + std::to_string(code) +
                              ")\n  Command: " + platform::command_line(cmd);
        if (!log.empty())
            message += "\n  Log: " + log.string();
        throw Error(message);
    }

}
