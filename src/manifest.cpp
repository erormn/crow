#include "manifest.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <toml++/toml.hpp>

namespace crow {

    namespace {

        toml::table parse(const std::string &text, const fs::path &file)
        {
            try {
                return toml::parse(text);
            } catch (const toml::parse_error &e) {
                throw Error(file.string() + ":" + std::to_string(e.source().begin.line) + ": " +
                            std::string(e.description()));
            }
        }

        std::string text_of(const toml::table &t, const char *key, const std::string &fallback = "")
        {
            const toml::node *node = t.get(key);
            if (!node)
                return fallback;
            if (auto value = node->value<std::string>()) {
                reject_control_chars(*value, std::string("'") + key + "'");
                return *value;
            }
            throw Error(std::string("'") + key + "' must be a string");
        }

        std::vector<std::string> list_of(const toml::table &t, const char *key)
        {
            std::vector<std::string> out;
            const toml::node *node = t.get(key);
            if (!node)
                return out;
            const toml::array *array = node->as_array();
            if (!array)
                throw Error(std::string("'") + key + "' must be an array of strings");
            for (const auto &item : *array) {
                auto value = item.value<std::string>();
                if (!value)
                    throw Error(std::string("'") + key + "' must be an array of strings");
                reject_control_chars(*value, std::string("'") + key + "'");
                out.push_back(*value);
            }
            return out;
        }

        void validate_token(const std::string &value, const char *what, bool allow_dots)
        {
            if (value.empty())
                throw Error(std::string(what) + " cannot be empty");
            for (unsigned char c : value) {
                bool ok = (c < 128 && std::isalnum(c)) || c == '+' || c == '-' || c == '_' ||
                          (allow_dots && c == '.');
                if (!ok)
                    throw Error(std::string(what) + " contains invalid character: " + value);
            }
        }

        Dependency dependency(const std::string &name, const toml::table &t)
        {
            auto fail = [&](const std::string &why) -> void {
                throw Error("dependency '" + name + "': " + why);
            };
            if (!valid_name(name))
                fail("invalid name");
            Dependency d;
            d.name = name;
            d.git = text_of(t, "git");
            d.svn = text_of(t, "svn");
            d.hg = text_of(t, "hg");
            d.tag = text_of(t, "tag");
            d.rev = text_of(t, "rev");
            d.url = text_of(t, "url");
            d.sha256 = text_of(t, "sha256");
            d.path = text_of(t, "path");
            d.build_system = text_of(t, "build-system");
            d.preset = text_of(t, "preset");
            d.install_component = text_of(t, "install-component");
            d.generator = text_of(t, "generator");
            d.pkg_config = text_of(t, "pkg-config");
            d.configure_args = list_of(t, "configure-args");
            d.build_args = list_of(t, "build-args");
            d.build_command = list_of(t, "build-command");
            d.libs = list_of(t, "libs");
            d.include_dirs = list_of(t, "include-dirs");
            d.depends_on = list_of(t, "depends-on");
            if (const toml::node *opt = t.get("optional")) {
                if (auto b = opt->value<bool>()) {
                    d.optional = *b;
                    d.enabled = !*b;
                } else {
                    fail("'optional' must be a boolean");
                }
            }
            if (const toml::node *sys = t.get("system")) {
                if (auto b = sys->value<bool>())
                    d.system = *b;
                else
                    fail("'system' must be a boolean");
            }
            int sources_count = (!d.git.empty() ? 1 : 0) + (!d.svn.empty() ? 1 : 0) +
                                (!d.hg.empty() ? 1 : 0) + (!d.url.empty() ? 1 : 0) +
                                (!d.path.empty() ? 1 : 0) + (d.system ? 1 : 0);
            if (sources_count != 1)
                fail("set exactly one of 'git', 'svn', 'hg', 'url', 'path', or 'system = true'");
            if (d.system &&
                (!d.tag.empty() || !d.rev.empty() || !d.sha256.empty() || !d.build_system.empty()))
                fail("'system' cannot be combined with 'tag', 'rev', 'sha256', or 'build-system'");
            if (!d.system && !d.pkg_config.empty())
                fail("'pkg-config' is only supported with 'system = true'");
            if (!d.path.empty() && (!d.tag.empty() || !d.rev.empty() || !d.sha256.empty()))
                fail("'path' cannot be combined with 'tag', 'rev', or 'sha256'");
            if (!d.svn.empty() && !d.tag.empty())
                fail("'svn' does not support 'tag'; use 'rev'");
            if ((!d.git.empty() || !d.hg.empty()) && !d.tag.empty() && !d.rev.empty())
                fail("set only one of 'tag' or 'rev'");
            if (d.url.empty() && !d.sha256.empty())
                fail("'sha256' is only supported with 'url'");
            if (!d.url.empty() && d.sha256.empty())
                fail("'url' needs 'sha256'");
            if (!d.build_system.empty() && d.build_system != "cmake" && d.build_system != "make" &&
                d.build_system != "autotools" && d.build_system != "meson" &&
                d.build_system != "perl-configure" && d.build_system != "b2" &&
                d.build_system != "bazel" && d.build_system != "xmake" &&
                d.build_system != "scons" && d.build_system != "premake" &&
                d.build_system != "sources" && d.build_system != "custom" &&
                d.build_system != "none")
                fail("'build-system' must be cmake, make, autotools, meson, perl-configure, b2, "
                     "bazel, xmake, scons, premake, sources, custom or none");
            return d;
        }

        std::string quoted(const std::string &value)
        {
            std::ostringstream out;
            out << toml::value<std::string>{value};
            return out.str();
        }

        void merge_build_table(BuildConfig &dst, const toml::table &t)
        {
            if (auto v = text_of(t, "cc"); !v.empty())
                dst.cc = v;
            if (auto v = text_of(t, "cxx"); !v.empty())
                dst.cxx = v;
            if (auto v = text_of(t, "linker-script"); !v.empty())
                dst.linker_script = v;
            if (auto v = text_of(t, "output"); !v.empty())
                dst.output = v;
            if (auto v = text_of(t, "toolchain-file"); !v.empty())
                dst.toolchain_file = v;
            if (auto v = text_of(t, "target"); !v.empty())
                dst.target_triple = v;
            if (auto v = text_of(t, "cross-file"); !v.empty())
                dst.cross_file = v;
            if (auto v = text_of(t, "native-file"); !v.empty())
                dst.native_file = v;
            auto append = [&](std::vector<std::string> &out, const char *key) {
                auto items = list_of(t, key);
                out.insert(out.end(), items.begin(), items.end());
            };
            append(dst.sources, "sources");
            append(dst.include_dirs, "include-dirs");
            append(dst.defines, "defines");
            append(dst.libs, "libs");
            append(dst.cflags, "cflags");
            append(dst.cxxflags, "cxxflags");
            append(dst.ldflags, "ldflags");
            append(dst.command, "command");
            append(dst.pre_build, "pre-build");
            append(dst.post_build, "post-build");
        }

        void merge_build_config(BuildConfig &dst, const BuildConfig &src)
        {
            if (!src.cc.empty())
                dst.cc = src.cc;
            if (!src.cxx.empty())
                dst.cxx = src.cxx;
            if (!src.linker_script.empty())
                dst.linker_script = src.linker_script;
            if (!src.output.empty())
                dst.output = src.output;
            if (!src.toolchain_file.empty())
                dst.toolchain_file = src.toolchain_file;
            if (!src.target_triple.empty())
                dst.target_triple = src.target_triple;
            if (!src.cross_file.empty())
                dst.cross_file = src.cross_file;
            if (!src.native_file.empty())
                dst.native_file = src.native_file;
            auto append = [](std::vector<std::string> &out, const std::vector<std::string> &in) {
                out.insert(out.end(), in.begin(), in.end());
            };
            append(dst.sources, src.sources);
            append(dst.include_dirs, src.include_dirs);
            append(dst.defines, src.defines);
            append(dst.libs, src.libs);
            append(dst.cflags, src.cflags);
            append(dst.cxxflags, src.cxxflags);
            append(dst.ldflags, src.ldflags);
            append(dst.command, src.command);
            append(dst.pre_build, src.pre_build);
            append(dst.post_build, src.post_build);
        }

        std::string feature_macro(const std::string &name)
        {
            std::string out = "CROW_FEATURE_";
            for (unsigned char c : name)
                out += std::isalnum(c) ? static_cast<char>(std::toupper(c)) : '_';
            return out + "=1";
        }

    }

    Manifest load_manifest(const fs::path &file)
    {
        toml::table root = parse(read_file(file), file);
        const toml::table *package = root["package"].as_table();
        if (!package)
            throw Error(file.string() + ": missing [package]");

        Manifest m;
        m.name = text_of(*package, "name");
        m.type = text_of(*package, "type", "bin");
        m.c_standard = text_of(*package, "c-standard", "c17");
        m.cpp_standard = text_of(*package, "cpp-standard", "c++17");
        if (!valid_name(m.name))
            throw Error(file.string() + ": invalid package name");
        validate_token(m.c_standard, "'c-standard'", true);
        validate_token(m.cpp_standard, "'cpp-standard'", true);
        if (m.type != "bin" && m.type != "lib" && m.type != "static" && m.type != "shared" &&
            m.type != "custom")
            throw Error(file.string() + ": 'type' must be bin, lib, static, shared or custom");

        if (const toml::table *build = root["build"].as_table())
            merge_build_table(m.build, *build);
        auto parse_deps_table = [&](const toml::table &deps_table) {
            std::vector<std::pair<toml::source_position, Dependency>> found;
            for (const auto &[k, v] : deps_table) {
                std::string name(k.str());
                const toml::table *t = v.as_table();
                if (!t)
                    throw Error("dependency '" + name + "' must be a table");
                for (const auto &existing : m.deps)
                    if (existing.name == name)
                        throw Error("duplicate dependency '" + name + "'");
                found.push_back({t->source().begin, dependency(name, *t)});
            }
            std::sort(found.begin(), found.end(),
                      [](const auto &a, const auto &b) { return a.first < b.first; });
            for (auto &entry : found)
                m.deps.push_back(std::move(entry.second));
        };

        if (const toml::table *target = root["target"].as_table()) {
            if (const toml::table *os = (*target)[platform::os_name()].as_table()) {
                merge_build_table(m.build, *os);
                if (const toml::table *os_deps = (*os)["dependencies"].as_table())
                    parse_deps_table(*os_deps);
            }
        }

        auto parse_profile = [&](const char *name, ProfileConfig &p) {
            const toml::table *profiles = root["profile"].as_table();
            if (!profiles)
                return;
            const toml::table *t = (*profiles)[name].as_table();
            if (!t)
                return;
            p.opt_level = text_of(*t, "opt-level");
            if (!p.opt_level.empty())
                validate_token(p.opt_level, "'opt-level'", false);
            if (const toml::node *d = t->get("debug")) {
                if (auto b = d->value<bool>())
                    p.debug = *b ? 1 : 0;
                else
                    throw Error(std::string("'debug' must be a boolean"));
            }
            if (const toml::node *l = t->get("lto")) {
                if (auto b = l->value<bool>())
                    p.lto = *b;
                else
                    throw Error(std::string("'lto' must be a boolean"));
            }
            p.cflags = list_of(*t, "cflags");
            p.ldflags = list_of(*t, "ldflags");
        };
        parse_profile("debug", m.debug_profile);
        parse_profile("release", m.release_profile);
        if (m.type == "custom" && m.build.command.empty())
            throw Error(file.string() + ": 'type = \"custom\"' requires [build].command");

        if (const toml::table *deps = root["dependencies"].as_table())
            parse_deps_table(*deps);

        if (const toml::node *bins_node = root.get("bin")) {
            const toml::array *arr = bins_node->as_array();
            if (!arr || !arr->is_array_of_tables())
                throw Error(file.string() + ": [[bin]] must be an array of tables");
            std::set<std::string> seen_bins;
            for (const auto &item : *arr) {
                const toml::table *t = item.as_table();
                BinTarget bin;
                bin.name = text_of(*t, "name");
                if (!valid_name(bin.name))
                    throw Error(file.string() + ": [[bin]] has invalid name '" + bin.name + "'");
                if (!seen_bins.insert(bin.name).second)
                    throw Error(file.string() + ": duplicate [[bin]] name '" + bin.name + "'");
                bin.path = text_of(*t, "path");
                bin.sources = list_of(*t, "sources");
                bin.include_dirs = list_of(*t, "include-dirs");
                bin.defines = list_of(*t, "defines");
                bin.libs = list_of(*t, "libs");
                bin.cflags = list_of(*t, "cflags");
                bin.cxxflags = list_of(*t, "cxxflags");
                bin.ldflags = list_of(*t, "ldflags");
                if (bin.path.empty() && bin.sources.empty())
                    bin.path = "src/bin/" + bin.name + ".c";
                m.bins.push_back(std::move(bin));
            }
        }

        for (const auto &lib : m.build.libs)
            validate_token(lib, "'libs' entry", true);
        for (const auto &bin : m.bins)
            for (const auto &lib : bin.libs)
                validate_token(lib, "'libs' entry", true);

        if (const toml::node *feat_node = root.get("features")) {
            const toml::table *feats = feat_node->as_table();
            if (!feats)
                throw Error(file.string() + ": [features] must be a table");
            for (const auto &[key, node] : *feats) {
                std::string fname(key.str());
                if (!valid_name(fname))
                    throw Error(file.string() + ": invalid feature name '" + fname + "'");
                const toml::array *arr = node.as_array();
                if (!arr)
                    throw Error("feature '" + fname + "' must be an array of strings");
                std::vector<std::string> items;
                for (const auto &entry : *arr) {
                    auto val = entry.value<std::string>();
                    if (!val)
                        throw Error("feature '" + fname + "' must be an array of strings");
                    items.push_back(*val);
                }
                m.features[fname] = std::move(items);
            }
        }

        if (const toml::node *fbuild_node = root.get("feature")) {
            const toml::table *fbuilds = fbuild_node->as_table();
            if (!fbuilds)
                throw Error(file.string() + ": [feature] must be a table");
            for (const auto &[key, node] : *fbuilds) {
                std::string fname(key.str());
                if (!m.features.count(fname))
                    throw Error(file.string() + ": unknown feature '" + fname + "' in [feature." +
                                fname + "]");
                const toml::table *t = node.as_table();
                if (!t)
                    throw Error("[feature." + fname + "] must be a table");
                merge_build_table(m.feature_builds[fname], *t);
            }
        }

        std::set<std::string> optional_deps;
        for (const auto &dep : m.deps)
            if (dep.optional)
                optional_deps.insert(dep.name);
        for (const auto &[fname, items] : m.features) {
            for (const auto &item : items) {
                if (item.rfind("dep:", 0) == 0) {
                    std::string dep_name = item.substr(4);
                    if (!optional_deps.count(dep_name))
                        throw Error("feature '" + fname +
                                    "' references unknown optional dependency '" + dep_name + "'");
                } else if (!m.features.count(item) && !optional_deps.count(item)) {
                    throw Error("feature '" + fname +
                                "' references unknown feature or optional dependency '" + item +
                                "'");
                }
            }
        }
        std::map<std::string, size_t> dep_index;
        for (size_t i = 0; i < m.deps.size(); ++i)
            dep_index[m.deps[i].name] = i;
        for (const auto &dep : m.deps) {
            for (const auto &parent : dep.depends_on) {
                if (parent == dep.name || !dep_index.count(parent))
                    throw Error("dependency '" + dep.name + "' depends on unknown dependency '" +
                                parent + "'");
            }
        }
        std::vector<int> color(m.deps.size(), 0);
        std::function<void(size_t)> dfs = [&](size_t u) {
            color[u] = 1;
            for (const auto &parent : m.deps[u].depends_on) {
                size_t v = dep_index[parent];
                if (color[v] == 1)
                    throw Error("circular dependency in 'depends-on'");
                if (color[v] == 0)
                    dfs(v);
            }
            color[u] = 2;
        };
        for (size_t i = 0; i < m.deps.size(); ++i) {
            if (color[i] == 0)
                dfs(i);
        }

        return m;
    }

    Manifest resolve_features(const Manifest &manifest, const std::vector<std::string> &requested,
                              bool no_default_features, bool all_features)
    {
        Manifest out = manifest;
        out.active_features.clear();

        std::set<std::string> optional_deps;
        for (const auto &dep : out.deps)
            if (dep.optional)
                optional_deps.insert(dep.name);

        std::vector<std::string> queue;
        std::set<std::string> active;
        std::set<std::string> enabled_deps;

        if (!no_default_features && out.features.count("default"))
            queue.push_back("default");
        if (all_features) {
            for (const auto &[fname, _] : out.features)
                queue.push_back(fname);
            for (const auto &dname : optional_deps)
                enabled_deps.insert(dname);
        }
        for (const auto &req : requested) {
            if (req.empty())
                continue;
            if (out.features.count(req)) {
                queue.push_back(req);
            } else if (optional_deps.count(req)) {
                enabled_deps.insert(req);
                active.insert(req);
            } else {
                throw Error("unknown feature '" + req + "'");
            }
        }

        while (!queue.empty()) {
            std::string f = std::move(queue.back());
            queue.pop_back();
            if (!active.insert(f).second)
                continue;
            auto it = out.features.find(f);
            if (it == out.features.end())
                continue;
            for (const auto &item : it->second) {
                if (item.rfind("dep:", 0) == 0)
                    enabled_deps.insert(item.substr(4));
                else if (out.features.count(item))
                    queue.push_back(item);
                else if (optional_deps.count(item))
                    enabled_deps.insert(item);
            }
        }

        for (auto &dep : out.deps)
            dep.enabled = !dep.optional || enabled_deps.count(dep.name) > 0;

        for (const auto &f : active) {
            out.active_features.push_back(f);
            out.build.defines.push_back(feature_macro(f));
            if (auto it = out.feature_builds.find(f); it != out.feature_builds.end())
                merge_build_config(out.build, it->second);
        }
        return out;
    }

    void add_dependency(const fs::path &file, const Dependency &dep)
    {
        Manifest existing_manifest = load_manifest(file);
        for (const auto &existing : existing_manifest.deps)
            if (existing.name == dep.name)
                throw Error("dependency '" + dep.name + "' already exists");

        std::string block = "\n[dependencies." + dep.name + "]\n";
        auto field = [&](const char *key, const std::string &value) {
            if (!value.empty())
                block += std::string(key) + " = " + quoted(value) + "\n";
        };
        field("git", dep.git);
        field("svn", dep.svn);
        field("hg", dep.hg);
        field("tag", dep.tag);
        field("rev", dep.rev);
        field("url", dep.url);
        field("sha256", dep.sha256);
        field("path", dep.path);
        field("build-system", dep.build_system);

        toml::table check = parse(block, file);
        const toml::table *t = check["dependencies"][dep.name].as_table();
        dependency(dep.name, *t);
        write_file(file, read_file(file) + block);
    }

    void remove_dependency(const fs::path &file, const std::string &name)
    {
        std::istringstream in(read_file(file));
        std::string line, out, blank;
        bool inside = false, found = false;
        const std::string header = "[dependencies." + name;
        while (std::getline(in, line)) {
            size_t start = line.find_first_not_of(" \t");
            if (start != std::string::npos && line[start] == '[') {
                std::string rest = line.substr(start);
                inside = rest.rfind(header + "]", 0) == 0 || rest.rfind(header + ".", 0) == 0;
                found = found || inside;
            }
            if (inside)
                continue;
            if (line.empty() || line == "\r") {
                blank += line + "\n";
                continue;
            }
            out += blank + line + "\n";
            blank.clear();
        }
        if (!found)
            throw Error("no dependency named '" + name + "'");
        write_file(file, out);
    }

    void set_dependency_fields(const fs::path &file, const std::string &name,
                               const std::map<std::string, std::string> &updates)
    {
        std::istringstream in(read_file(file));
        std::string line, out;
        bool inside = false, found = false;
        std::map<std::string, bool> written;
        const std::string header = "[dependencies." + name + "]";
        auto flush_missing = [&]() {
            for (const auto &[k, v] : updates) {
                if (!v.empty() && !written[k])
                    out += k + " = " + quoted(v) + "\n";
            }
        };
        while (std::getline(in, line)) {
            size_t start = line.find_first_not_of(" \t");
            if (start != std::string::npos && line[start] == '[') {
                if (inside) {
                    flush_missing();
                    inside = false;
                }
                std::string rest = line.substr(start);
                if (rest.rfind(header, 0) == 0 &&
                    (rest.size() == header.size() || rest[header.size()] == ' ' ||
                     rest[header.size()] == '\t' || rest[header.size()] == '\r')) {
                    inside = true;
                    found = true;
                }
                out += line + "\n";
                continue;
            }
            if (inside && start != std::string::npos && line[start] != '#') {
                size_t eq = line.find('=', start);
                if (eq != std::string::npos) {
                    std::string key = line.substr(start, eq - start);
                    while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
                        key.pop_back();
                    auto it = updates.find(key);
                    if (it != updates.end()) {
                        written[key] = true;
                        if (!it->second.empty())
                            out += key + " = " + quoted(it->second) + "\n";
                        continue;
                    }
                }
            }
            out += line + "\n";
        }
        if (inside)
            flush_missing();
        if (!found)
            throw Error("no dependency named '" + name + "'");

        toml::table check = parse(out, file);
        const toml::table *t = check["dependencies"][name].as_table();
        if (!t)
            throw Error("no dependency named '" + name + "'");
        dependency(name, *t);
        write_file(file, out);
    }

}
