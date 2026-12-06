#include "fetch.hpp"
#include "platform/platform.hpp"
#include "process.hpp"
#include "util.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include <thread>
#include <toml++/toml.hpp>

namespace crow {

    Lock load_lock(const fs::path &file)
    {
        Lock lock;
        if (!fs::exists(file))
            return lock;
        try {
            toml::table root = toml::parse(read_file(file));
            for (const auto &[key, node] : root) {
                const toml::table *t = node.as_table();
                if (!t)
                    continue;
                lock[std::string(key.str())] = {(*t)["source"].value_or(std::string()),
                                                (*t)["ref"].value_or(std::string()),
                                                (*t)["resolved"].value_or(std::string())};
            }
        } catch (const toml::parse_error &e) {
            throw Error(file.string() + ": " + std::string(e.description()));
        }
        return lock;
    }

    void save_lock(const fs::path &file, const Lock &lock)
    {
        toml::table root;
        for (const auto &[name, entry] : lock)
            root.insert(name, toml::table{{"source", entry.source},
                                          {"ref", entry.ref},
                                          {"resolved", entry.resolved}});
        std::ostringstream out;
        out << root << '\n';
        write_file(file, out.str());
    }

    std::string dep_source_kind(const Dependency &dep)
    {
        if (!dep.git.empty())
            return "git";
        if (!dep.svn.empty())
            return "svn";
        if (!dep.hg.empty())
            return "hg";
        if (!dep.url.empty())
            return "url";
        return "path";
    }

    std::string parse_fetch_progress(const std::string &raw)
    {
        size_t first = raw.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return {};
        size_t last = raw.find_last_not_of(" \t\r\n");
        std::string line = raw.substr(first, last - first + 1);

        auto format_git = [&](const char *prefix, const char *verb) -> std::string {
            if (line.rfind(prefix, 0) != 0)
                return {};
            size_t lp = line.find('(');
            size_t rp = line.find(')', lp == std::string::npos ? 0 : lp);
            size_t pct_pos = line.find('%');
            std::string pct;
            if (pct_pos != std::string::npos) {
                size_t pstart = pct_pos;
                while (pstart > 0 && std::isdigit(static_cast<unsigned char>(line[pstart - 1])))
                    --pstart;
                if (pstart < pct_pos)
                    pct = line.substr(pstart, pct_pos - pstart + 1);
            }
            std::string frac = (lp != std::string::npos && rp != std::string::npos && rp > lp)
                                   ? line.substr(lp, rp - lp + 1)
                                   : std::string();
            std::string out = verb;
            if (!pct.empty())
                out += " " + pct;
            if (!frac.empty())
                out += " " + frac;
            size_t comma = line.find(", ", rp == std::string::npos ? 0 : rp);
            if (comma != std::string::npos) {
                std::string tail = line.substr(comma + 2);
                size_t done_pos = tail.find(", done.");
                if (done_pos != std::string::npos)
                    tail.resize(done_pos);
                size_t pipe = tail.find(" | ");
                if (pipe != std::string::npos)
                    tail.replace(pipe, 3, " · ");
                if (!tail.empty())
                    out += " · " + tail;
            }
            return out;
        };

        if (auto s = format_git("Receiving objects:", "Downloading"); !s.empty())
            return s;
        if (auto s = format_git("Resolving deltas:", "Resolving deltas"); !s.empty())
            return s;
        if (line.rfind("Counting objects:", 0) == 0 || line.rfind("Compressing objects:", 0) == 0)
            return line;

        std::istringstream iss(line);
        std::vector<std::string> cols;
        for (std::string tok; iss >> tok;)
            cols.push_back(std::move(tok));
        auto is_digits = [](const std::string &s) {
            if (s.empty())
                return false;
            for (unsigned char c : s)
                if (!std::isdigit(c))
                    return false;
            return true;
        };
        if (cols.size() >= 7 && is_digits(cols[0]) && is_digits(cols[2])) {
            int pct = std::atoi(cols[0].c_str());
            if (pct >= 0 && pct <= 100 && cols[3] != "0") {
                if (cols[1] != "0" && cols[1] != "--:--:--")
                    return "Downloading " + cols[3] + " / " + cols[1] + " (" + cols[6] + "/s) [" +
                           cols[0] + "%]";
                return "Downloading " + cols[3] + " (" + cols[6] + "/s)";
            }
        }
        return {};
    }

    fs::path fetch(const Dependency &dep, Lock &lock, FetchProgress on_progress)
    {
        bool is_git = !dep.git.empty();
        bool is_svn = !dep.svn.empty();
        bool is_hg = !dep.hg.empty();
        std::string source = is_git ? dep.git : is_svn ? dep.svn : is_hg ? dep.hg : dep.url;
        std::string ref;
        if (is_git || is_hg) {
            ref = dep.tag.empty() ? dep.rev : dep.tag;
        } else if (is_svn) {
            ref = dep.rev;
            if (!ref.empty() && (ref[0] == 'r' || ref[0] == 'R'))
                ref.erase(0, 1);
            for (unsigned char c : ref)
                if (!std::isdigit(c))
                    throw Error("dependency '" + dep.name + "': invalid svn revision '" + dep.rev +
                                "'");
        } else {
            ref = dep.sha256;
        }
        if (source.rfind('-', 0) == 0 || ref.rfind('-', 0) == 0)
            throw Error("dependency '" + dep.name + "': source and ref cannot start with '-'");

        std::string wanted;
        auto entry = lock.find(dep.name);
        if (entry != lock.end() && entry->second.source == source && entry->second.ref == ref)
            wanted = entry->second.resolved;
        if (!is_git && !is_svn && !is_hg) {
            wanted = dep.sha256;
            std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
        } else if (is_svn && wanted.empty()) {
            wanted = ref;
        }
        for (unsigned char c : wanted)
            if (is_svn ? !std::isdigit(c) : !std::isxdigit(c))
                throw Error("dependency '" + dep.name + "': invalid commit or hash");

        fs::path cache = platform::cache_dir();
        fs::create_directories(cache);
        if (!wanted.empty() && fs::exists(cache / (dep.name + "-" + wanted))) {
            lock[dep.name] = {source, ref, wanted};
            return cache / (dep.name + "-" + wanted);
        }

        fs::path partial = cache / (dep.name + "." + platform::process_id() + ".partial");
        fs::path archive = cache / (dep.name + "." + platform::process_id() + ".download");
        fs::path log = cache / (dep.name + "." + platform::process_id() + ".log");
        remove_tree(partial);
        std::error_code ec_init;
        fs::remove(archive, ec_init);
        fs::remove(log, ec_init);
        std::string what = "fetching " + dep.name;
        std::string resolved = wanted;
        std::string progress_buf;
        std::string last_progress;
        auto feed_progress = [&](const std::string &chunk) {
            if (!on_progress)
                return;
            progress_buf += chunk;
            size_t pos = 0;
            while (pos < progress_buf.size()) {
                size_t sep = progress_buf.find_first_of("\r\n", pos);
                if (sep == std::string::npos)
                    break;
                std::string seg = progress_buf.substr(pos, sep - pos);
                std::string msg = parse_fetch_progress(seg);
                if (!msg.empty() && msg != last_progress) {
                    last_progress = msg;
                    on_progress(msg);
                }
                pos = sep + 1;
            }
            progress_buf.erase(0, pos);
        };
        try {
            if (is_git) {
                Dependency picked = dep;
                if (wanted.empty() && dep.tag.empty() && dep.rev.empty())
                    pick_latest(picked);

                bool cloned = false;
                bool checked_out = false;
                const char *git_verb = on_progress ? "--progress" : "--quiet";
                if (!picked.tag.empty() && wanted.empty()) {
                    std::ofstream out(log, std::ios::binary | std::ios::app);
                    cloned = run_piped({{"git", "clone", "--depth", "1", "--branch", picked.tag,
                                         "--single-branch", "--no-tags", git_verb, "-c",
                                         "core.autocrlf=false", source, partial.string()},
                                        {},
                                        {}},
                                       [&](const std::string &chunk) {
                                           out << chunk;
                                           feed_progress(chunk);
                                       }) == 0;
                    if (cloned)
                        checked_out = true;
                    else
                        remove_tree(partial);
                } else {
                    std::string sha = !wanted.empty() ? wanted : picked.rev;
                    if (!sha.empty()) {
                        std::ofstream out(log, std::ios::binary | std::ios::app);
                        auto sink = [&](const std::string &chunk) {
                            out << chunk;
                            feed_progress(chunk);
                        };
                        bool ok = run_piped({{"git", "init", "--quiet", partial.string()}, {}, {}},
                                            sink) == 0 &&
                                  run_piped({{"git", "-C", partial.string(), "remote", "add",
                                              "origin", source},
                                             {},
                                             {}},
                                            sink) == 0 &&
                                  run_piped({{"git", "-C", partial.string(), "-c",
                                              "core.autocrlf=false", "fetch", "--depth", "1",
                                              "--no-tags", git_verb, "origin", sha},
                                             {},
                                             {}},
                                            sink) == 0;
                        if (ok) {
                            cloned = true;
                        } else {
                            remove_tree(partial);
                        }
                    }
                }
                if (!cloned) {
                    if (on_progress) {
                        std::ofstream out(log, std::ios::binary | std::ios::app);
                        Command cmd{{"git", "clone", "--progress", "-c", "core.autocrlf=false",
                                     source, partial.string()},
                                    {},
                                    {}};
                        int code = run_piped(cmd, [&](const std::string &chunk) {
                            out << chunk;
                            feed_progress(chunk);
                        });
                        if (code != 0)
                            throw Error(what + " failed\n  Command: " +
                                        platform::command_line(cmd) + "\n  Log: " + log.string());
                    } else {
                        run_checked({{"git", "clone", "--quiet", "-c", "core.autocrlf=false",
                                      source, partial.string()},
                                     {},
                                     {}},
                                    log, what);
                    }
                }
                std::string target = !wanted.empty()      ? wanted
                                     : picked.tag.empty() ? picked.rev
                                                          : "refs/tags/" + picked.tag;
                Command parse{{"git", "rev-parse", "--verify", target + "^{commit}"}, partial, {}};
                try {
                    resolved = capture(parse);
                } catch (const Error &) {
                    run(parse, log);
                    throw Error(what + " failed: '" + ref + "' not found in " + source +
                                "\n  Command: " + platform::command_line(parse) +
                                "\n  Log: " + log.string());
                }
                size_t last = resolved.find_last_not_of(" \r\n");
                resolved = last == std::string::npos ? "" : resolved.substr(0, last + 1);
                if (resolved.empty())
                    throw Error(what + " failed: empty commit hash");
                for (unsigned char c : resolved)
                    if (!std::isxdigit(c))
                        throw Error(what + " failed: invalid commit hash");
                if (!checked_out)
                    run_checked({{"git", "checkout", "--quiet", "--detach", resolved}, partial, {}},
                                log, what);
                if (fs::exists(partial / ".gitmodules")) {
                    std::ofstream out(log, std::ios::binary | std::ios::app);
                    if (run_piped({{"git", "submodule", "update", "--init", "--recursive",
                                    "--depth", "1", "--jobs", "4", "--quiet"},
                                   partial,
                                   {}},
                                  [&](const std::string &chunk) { out << chunk; }) != 0)
                        run_checked(
                            {{"git", "submodule", "update", "--init", "--recursive", "--quiet"},
                             partial,
                             {}},
                            log, what);
                }
                remove_tree(partial / ".git");
            } else if (is_svn) {
                if (resolved.empty()) {
                    std::string out_rev;
                    int code = run_piped({{"svn", "info", "--show-item", "last-changed-revision",
                                           "--non-interactive", source},
                                          {},
                                          {}},
                                         [&](const std::string &chunk) { out_rev += chunk; });
                    if (code == 127)
                        throw Error("svn not found on PATH; install Subversion to fetch SVN "
                                    "dependencies");
                    if (code != 0)
                        throw Error(what + " failed: cannot query svn revision for " + source);
                    size_t first = out_rev.find_first_not_of(" \t\r\n");
                    size_t last = out_rev.find_last_not_of(" \t\r\n");
                    resolved =
                        first == std::string::npos ? "" : out_rev.substr(first, last - first + 1);
                    if (resolved.empty())
                        throw Error(what + " failed: empty svn revision");
                    for (unsigned char c : resolved)
                        if (!std::isdigit(c))
                            throw Error(what + " failed: invalid svn revision '" + resolved + "'");
                }
                std::string exp_out;
                int exp_code = run_piped({{"svn", "export", "--force", "--non-interactive", "-r",
                                           resolved, source, partial.string()},
                                          {},
                                          {}},
                                         [&](const std::string &chunk) { exp_out += chunk; });
                if (exp_code == 127)
                    throw Error(
                        "svn not found on PATH; install Subversion to fetch SVN dependencies");
                if (exp_code != 0)
                    throw Error(what + " failed: svn export failed for " + source + "\n" + exp_out);
            } else if (is_hg) {
                std::string target = !wanted.empty() ? wanted : (!ref.empty() ? ref : "tip");
                std::string clone_out;
                int clone_code = run_piped({{"hg", "clone", "--noupdate", "--quiet", "-r", target,
                                             source, partial.string()},
                                            {},
                                            {}},
                                           [&](const std::string &chunk) { clone_out += chunk; });
                if (clone_code == 127)
                    throw Error(
                        "hg not found on PATH; install Mercurial to fetch Mercurial dependencies");
                bool used_rev_clone = (clone_code == 0);
                if (clone_code != 0) {
                    remove_tree(partial);
                    clone_out.clear();
                    clone_code = run_piped(
                        {{"hg", "clone", "--noupdate", "--quiet", source, partial.string()},
                         {},
                         {}},
                        [&](const std::string &chunk) { clone_out += chunk; });
                    if (clone_code != 0)
                        throw Error(what + " failed: hg clone failed for " + source + "\n" +
                                    clone_out);
                }
                std::string node_out;
                int log_code = run_piped(
                    {{"hg", "-R", partial.string(), "log", "-r", target, "--template", "{node}"},
                     {},
                     {}},
                    [&](const std::string &chunk) { node_out += chunk; });
                if (log_code != 0 && used_rev_clone) {
                    node_out.clear();
                    log_code = run_piped(
                        {{"hg", "-R", partial.string(), "log", "-r", "tip", "--template", "{node}"},
                         {},
                         {}},
                        [&](const std::string &chunk) { node_out += chunk; });
                }
                if (log_code != 0)
                    throw Error(what + " failed: '" + target + "' not found in " + source);
                size_t first = node_out.find_first_not_of(" \t\r\n");
                size_t last = node_out.find_last_not_of(" \t\r\n");
                resolved =
                    first == std::string::npos ? "" : node_out.substr(first, last - first + 1);
                if (resolved.empty())
                    throw Error(what + " failed: empty mercurial changeset hash");
                for (unsigned char c : resolved)
                    if (!std::isxdigit(c))
                        throw Error(what + " failed: invalid mercurial changeset hash");
                run_checked(
                    {{"hg", "-R", partial.string(), "update", "--clean", "--quiet", "-r", resolved},
                     {},
                     {}},
                    log, what);
                remove_tree(partial / ".hg");
            } else {
                if (on_progress) {
                    std::ofstream out(log, std::ios::binary | std::ios::app);
                    Command cmd{
                        {"curl", "-fL", "--proto-redir", "=https", "-o", archive.string(), source},
                        {},
                        {}};
                    int code = run_piped(cmd, [&](const std::string &chunk) {
                        out << chunk;
                        feed_progress(chunk);
                    });
                    if (code != 0)
                        throw Error(what + " failed\n  Command: " + platform::command_line(cmd) +
                                    "\n  Log: " + log.string());
                } else {
                    run_checked({{"curl", "-fsSL", "--proto-redir", "=https", "-o",
                                  archive.string(), source},
                                 {},
                                 {}},
                                log, what);
                }
                std::string actual = platform::sha256(archive);
                if (actual != wanted)
                    throw Error(what + " failed: sha256 is " + actual + ", expected " + wanted);
                std::istringstream members(capture({{"tar", "-tf", archive.string()}, {}, {}}));
                for (std::string member; std::getline(members, member);) {
                    if (!member.empty() && member.back() == '\r')
                        member.pop_back();
                    if (member.empty())
                        continue;
                    bool unsafe = member[0] == '/' || member[0] == '\\' ||
                                  (member.size() >= 2 && member[1] == ':');
                    if (!unsafe) {
                        size_t pos = 0;
                        while (pos <= member.size()) {
                            size_t sep = member.find_first_of("/\\", pos);
                            std::string seg = sep == std::string::npos
                                                  ? member.substr(pos)
                                                  : member.substr(pos, sep - pos);
                            if (seg == "..") {
                                unsafe = true;
                                break;
                            }
                            if (sep == std::string::npos)
                                break;
                            pos = sep + 1;
                        }
                    }
                    if (unsafe)
                        throw Error(what + " failed: archive contains unsafe path: " + member);
                }
                fs::create_directories(partial);
                run_checked({{"tar", "-xf", archive.string(), "--strip-components=1"}, partial, {}},
                            log, what);
                std::error_code sym_ec;
                for (fs::recursive_directory_iterator
                         it(partial, fs::directory_options::skip_permission_denied, sym_ec),
                     end;
                     it != end; it.increment(sym_ec)) {
                    if (sym_ec) {
                        sym_ec.clear();
                        continue;
                    }
                    if (it->is_symlink(sym_ec)) {
                        fs::path target = fs::read_symlink(it->path(), sym_ec);
                        if (sym_ec || target.is_absolute() ||
                            !is_within(partial, it->path().parent_path() / target))
                            throw Error(what + " failed: archive contains unsafe symlink");
                    }
                }
                std::error_code ec_arc;
                fs::remove(archive, ec_arc);
            }
        } catch (...) {
            remove_tree(partial);
            std::error_code ec_arc;
            fs::remove(archive, ec_arc);
            throw;
        }

        fs::path done = cache / (dep.name + "-" + resolved);
        std::error_code failed;
        if (!fs::exists(done))
            fs::rename(partial, done, failed);
        if (failed && !fs::exists(done))
            throw Error(what + " failed: " + failed.message());
        remove_tree(partial);
        std::error_code ec_log;
        fs::remove(log, ec_log);
        lock[dep.name] = {source, ref, resolved};
        return done;
    }

    bool is_cached(const Dependency &dep, const Lock &lock)
    {
        if (!dep.path.empty())
            return true;
        bool is_git = !dep.git.empty();
        bool is_svn = !dep.svn.empty();
        bool is_hg = !dep.hg.empty();
        std::string source = is_git ? dep.git : is_svn ? dep.svn : is_hg ? dep.hg : dep.url;
        std::string ref = (is_git || is_hg) ? (dep.tag.empty() ? dep.rev : dep.tag)
                          : is_svn          ? dep.rev
                                            : dep.sha256;
        if (is_svn && !ref.empty() && (ref[0] == 'r' || ref[0] == 'R'))
            ref.erase(0, 1);
        std::string wanted;
        auto entry = lock.find(dep.name);
        if (entry != lock.end() && entry->second.source == source && entry->second.ref == ref)
            wanted = entry->second.resolved;
        if (!is_git && !is_svn && !is_hg) {
            wanted = dep.sha256;
            std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
        } else if (is_svn && wanted.empty()) {
            wanted = ref;
        }
        return !wanted.empty() && fs::exists(platform::cache_dir() / (dep.name + "-" + wanted));
    }

    std::vector<FetchOutcome>
    fetch_parallel(const std::vector<Dependency> &deps, const Lock &lock,
                   std::function<void(size_t done, size_t total, const std::string &name)> on_done,
                   size_t max_jobs)
    {
        std::vector<FetchOutcome> outcomes(deps.size());
        if (deps.empty())
            return outcomes;

        fs::create_directories(platform::cache_dir());
        size_t hw = std::thread::hardware_concurrency();
        size_t workers = std::min(
            deps.size(), max_jobs ? max_jobs : std::max<size_t>(2, std::min<size_t>(8, hw)));
        std::atomic<size_t> next{0};
        std::atomic<size_t> completed{0};
        std::mutex cb_mu;

        auto work = [&]() {
            while (true) {
                size_t i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= deps.size())
                    break;
                Lock local;
                if (auto it = lock.find(deps[i].name); it != lock.end())
                    local[deps[i].name] = it->second;
                try {
                    outcomes[i].source = fetch(deps[i], local);
                    outcomes[i].locked = local[deps[i].name];
                } catch (const std::exception &e) {
                    outcomes[i].error = e.what();
                }
                size_t done = completed.fetch_add(1, std::memory_order_relaxed) + 1;
                if (on_done) {
                    std::lock_guard<std::mutex> guard(cb_mu);
                    on_done(done, deps.size(), deps[i].name);
                }
            }
        };

        if (workers <= 1) {
            work();
        } else {
            std::vector<std::thread> pool;
            pool.reserve(workers);
            for (size_t w = 0; w < workers; ++w)
                pool.emplace_back(work);
            for (auto &t : pool)
                t.join();
        }
        return outcomes;
    }

    std::string name_from_url(const std::string &url)
    {
        std::string name = url;
        while (!name.empty() && (name.back() == '/' || name.back() == '\\'))
            name.pop_back();
        if (name.size() > 6 && name.compare(name.size() - 6, 6, "/trunk") == 0)
            name.resize(name.size() - 6);
        else {
            size_t last = name.find_last_of("/\\");
            if (last != std::string::npos && last > 0) {
                size_t prev = name.find_last_of("/\\", last - 1);
                if (prev != std::string::npos) {
                    std::string parent = name.substr(prev + 1, last - prev - 1);
                    if (parent == "branches" || parent == "tags")
                        name.resize(prev);
                }
            }
        }
        name = name.substr(name.find_last_of("/\\:") + 1);
        for (const std::string &suffix : {".git", ".tar.gz", ".tar.xz", ".tgz", ".zip", ".tar"})
            if (name.size() > suffix.size() &&
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
                name.resize(name.size() - suffix.size());
                break;
            }
        for (char &c : name) {
            c = (char)std::tolower((unsigned char)c);
            if (c == '.' || c == ' ')
                c = '-';
        }
        if (!valid_name(name))
            throw Error("cannot derive a name from '" + url + "'; pass --name");
        return name;
    }

    void pick_latest(Dependency &dep)
    {
        if (dep.git.rfind('-', 0) == 0)
            throw Error("a repository URL cannot start with '-'");
        std::istringstream refs(
            capture({{"git", "ls-remote", dep.git, "HEAD", "refs/tags/*"}, {}, {}}));
        std::vector<int> best_dotted, best_plain;
        std::string tag_dotted, tag_plain;
        std::string head_rev;
        std::string hash, ref;
        while (refs >> hash >> ref) {
            if (ref == "HEAD") {
                head_rev = hash;
                continue;
            }
            if (ref.rfind("refs/tags/", 0) != 0)
                continue;
            if (ref.size() >= 3 && ref.compare(ref.size() - 3, 3, "^{}") == 0)
                continue;
            std::string tag = ref.substr(std::string("refs/tags/").size());
            std::string digits = tag.rfind('v', 0) == 0 ? tag.substr(1) : tag;
            if (digits.empty() || digits.find_first_not_of("0123456789.") != std::string::npos)
                continue;
            std::vector<int> version;
            std::istringstream parts(digits);
            for (std::string part; std::getline(parts, part, '.');)
                version.push_back(std::atoi(part.substr(0, 8).c_str()));
            if (digits.find('.') != std::string::npos) {
                if (tag_dotted.empty() || version > best_dotted) {
                    best_dotted = version;
                    tag_dotted = tag;
                }
            } else {
                if (tag_plain.empty() || version > best_plain) {
                    best_plain = version;
                    tag_plain = tag;
                }
            }
        }
        dep.tag = !tag_dotted.empty() ? tag_dotted : tag_plain;
        if (!dep.tag.empty())
            return;
        if (head_rev.empty())
            throw Error("no tags or commits found in " + dep.git);
        for (unsigned char c : head_rev)
            if (!std::isxdigit(c))
                throw Error("invalid commit hash from " + dep.git);
        dep.rev = head_rev;
    }

    void update_lock(const fs::path &root, const std::string &name)
    {
        Manifest m = load_manifest(root / "crow.toml");
        Lock lock = load_lock(root / "crow.lock");
        bool found = name.empty();
        std::vector<Dependency> to_update;
        for (const auto &dep : m.deps) {
            if (!name.empty() && dep.name != name)
                continue;
            found = true;
            if (!dep.path.empty())
                continue;
            lock.erase(dep.name);
            to_update.push_back(dep);
        }
        if (!found)
            throw Error("no dependency named '" + name + "'");
        if (to_update.size() == 1) {
            fetch(to_update[0], lock);
        } else if (to_update.size() >= 2) {
            auto outcomes = fetch_parallel(to_update, Lock{});
            std::string first_error;
            for (size_t i = 0; i < to_update.size(); ++i) {
                if (outcomes[i].error.empty())
                    lock[to_update[i].name] = outcomes[i].locked;
                else if (first_error.empty())
                    first_error = outcomes[i].error;
            }
            if (!first_error.empty()) {
                save_lock(root / "crow.lock", lock);
                throw Error(first_error);
            }
        }
        save_lock(root / "crow.lock", lock);
    }

}
