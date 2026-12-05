#include "self_update.hpp"
#include "json.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "report.hpp"
#include "ui.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>

namespace crow {

    std::string release_asset_name(const std::string &os_name)
    {
        if (os_name == "windows")
            return "crow-windows-x86_64.zip";
        if (os_name == "linux")
            return "crow-linux-x86_64.tar.gz";
        if (os_name == "macos")
            return "crow-macos-arm64.tar.gz";
        throw Error("unsupported OS for self-update: " + os_name);
    }

    std::string find_checksum_for_asset(const std::string &sums_text, const std::string &asset)
    {
        std::istringstream lines(sums_text);
        for (std::string line; std::getline(lines, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            std::istringstream words(line);
            std::string hash, name;
            if (!(words >> hash >> name))
                continue;
            if (!name.empty() && name[0] == '*')
                name.erase(0, 1);
            if (name != asset)
                continue;
            std::transform(hash.begin(), hash.end(), hash.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            if (hash.empty())
                break;
            for (unsigned char c : hash)
                if (!std::isxdigit(c))
                    throw Error("invalid checksum in SHA256SUMS.txt for " + asset);
            return hash;
        }
        throw Error("checksum not found for " + asset);
    }

    void self_update(const std::string &current_version, bool force)
    {
        namespace fs = std::filesystem;
        auto start = std::chrono::steady_clock::now();
        bool tty = platform::is_terminal();
        bool color = tty && platform::environment_variable("NO_COLOR").empty();
        TaskView view(std::cout, "[self-update]", tty, color, platform::terminal_width());
        view.line("Checking latest release...");

        std::string meta_raw =
            capture({{"curl", "-fsSL", "-H", "Accept: application/vnd.github+json",
                      "https://api.github.com/repos/erorndev/crow/releases/latest"},
                     {},
                     {}});
        Json meta = parse_json(meta_raw);
        std::string tag = json_string(json_field(meta, "tag_name"));
        if (tag.empty()) {
            view.summary({failed_line(start)});
            view.finish(false);
            throw Error("could not determine latest release tag");
        }
        std::string latest_version =
            (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag;
        if (!force && latest_version == current_version) {
            view.summary({"Already up to date (crow " + current_version + ")", done_line(start)});
            view.finish(true);
            return;
        }

        std::string asset = release_asset_name(platform::os_name());
        std::string base_url = "https://github.com/erorndev/crow/releases/download/" + tag;
        fs::path temp_dir =
            fs::temp_directory_path() / ("crow-self-update-" + platform::process_id());
        remove_tree(temp_dir);
        fs::create_directories(temp_dir);

        try {
            fs::path archive = temp_dir / asset;
            fs::path sums = temp_dir / "SHA256SUMS.txt";
            fs::path log = temp_dir / "self-update.log";

            view.replace("Downloading " + asset + " (" + tag + ")...");
            run_checked({{"curl", "-fsSL", "--proto-redir", "=https", "-o", archive.string(),
                          base_url + "/" + asset},
                         {},
                         {}},
                        log, "downloading " + asset);
            run_checked({{"curl", "-fsSL", "--proto-redir", "=https", "-o", sums.string(),
                          base_url + "/SHA256SUMS.txt"},
                         {},
                         {}},
                        log, "downloading SHA256SUMS.txt");

            view.replace("Verifying SHA256 checksum...");
            std::string expected = find_checksum_for_asset(read_file(sums), asset);
            std::string actual = platform::sha256(archive);
            if (actual != expected)
                throw Error("checksum mismatch for " + asset + ": got " + actual + ", expected " +
                            expected);

            fs::path extracted = temp_dir / "extracted";
            fs::create_directories(extracted);
            run_checked({{"tar", "-xf", archive.string()}, extracted, {}}, log,
                        "extracting " + asset);

            fs::path new_bin = extracted / ("crow" + platform::exe_suffix());
            if (!fs::is_regular_file(new_bin))
                throw Error("extracted archive missing " + new_bin.filename().string());

            view.replace("Replacing crow binary...");
            platform::replace_self(new_bin);
            remove_tree(temp_dir);
        } catch (...) {
            remove_tree(temp_dir);
            view.summary({failed_line(start)});
            view.finish(false);
            throw;
        }

        view.summary(
            {"Updated crow " + current_version + " -> " + latest_version, done_line(start)});
        view.finish(true);
    }

}
