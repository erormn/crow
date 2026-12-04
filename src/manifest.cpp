#include "manifest.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include <algorithm>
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
            if (auto value = node->value<std::string>())
                return *value;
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
                out.push_back(*value);
            }
            return out;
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
            d.tag = text_of(t, "tag");
            d.rev = text_of(t, "rev");
            d.url = text_of(t, "url");
            d.sha256 = text_of(t, "sha256");
            d.path = text_of(t, "path");
            d.build_system = text_of(t, "build-system");
            d.preset = text_of(t, "preset");
            d.install_component = text_of(t, "install-component");
            d.generator = text_of(t, "generator");
            d.configure_args = list_of(t, "configure-args");
            d.build_args = list_of(t, "build-args");
            d.libs = list_of(t, "libs");
            d.include_dirs = list_of(t, "include-dirs");
            int sources_count =
                (!d.git.empty() ? 1 : 0) + (!d.url.empty() ? 1 : 0) + (!d.path.empty() ? 1 : 0);
            if (sources_count != 1)
                fail("set exactly one of 'git', 'url', or 'path'");
            if (!d.path.empty() && (!d.tag.empty() || !d.rev.empty() || !d.sha256.empty()))
                fail("'path' cannot be combined with 'tag', 'rev', or 'sha256'");
            if (!d.git.empty() && !d.tag.empty() && !d.rev.empty())
                fail("set only one of 'tag' or 'rev'");
            if (!d.url.empty() && d.sha256.empty())
                fail("'url' needs 'sha256'");
            if (!d.build_system.empty() && d.build_system != "cmake" && d.build_system != "make" &&
                d.build_system != "autotools" && d.build_system != "meson" &&
                d.build_system != "sources" && d.build_system != "none")
                fail("'build-system' must be cmake, make, autotools, meson, sources or none");
            return d;
        }

        std::string quoted(const std::string &value)
        {
            std::ostringstream out;
            out << toml::value<std::string>{value};
            return out.str();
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
        if (!valid_name(m.name))
            throw Error(file.string() + ": invalid package name");
        if (m.type != "bin" && m.type != "lib" && m.type != "static" && m.type != "shared" &&
            m.type != "custom")
            throw Error(file.string() + ": 'type' must be bin, lib, static, shared or custom");

        auto merge_build = [&](const toml::table &t) {
            if (auto v = text_of(t, "cc"); !v.empty())
                m.build.cc = v;
            if (auto v = text_of(t, "linker-script"); !v.empty())
                m.build.linker_script = v;
            if (auto v = text_of(t, "output"); !v.empty())
                m.build.output = v;
            if (auto v = text_of(t, "toolchain-file"); !v.empty())
                m.build.toolchain_file = v;
            if (auto v = text_of(t, "target"); !v.empty())
                m.build.target_triple = v;
            if (auto v = text_of(t, "cross-file"); !v.empty())
                m.build.cross_file = v;
            if (auto v = text_of(t, "native-file"); !v.empty())
                m.build.native_file = v;
            auto append = [&](std::vector<std::string> &dst, const char *key) {
                auto items = list_of(t, key);
                dst.insert(dst.end(), items.begin(), items.end());
            };
            append(m.build.sources, "sources");
            append(m.build.include_dirs, "include-dirs");
            append(m.build.defines, "defines");
            append(m.build.libs, "libs");
            append(m.build.cflags, "cflags");
            append(m.build.ldflags, "ldflags");
            append(m.build.command, "command");
            append(m.build.pre_build, "pre-build");
            append(m.build.post_build, "post-build");
        };
        if (const toml::table *build = root["build"].as_table())
            merge_build(*build);
        if (const toml::table *target = root["target"].as_table())
            if (const toml::table *os = (*target)[platform::os_name()].as_table())
                merge_build(*os);

        auto parse_profile = [&](const char *name, ProfileConfig &p) {
            const toml::table *profiles = root["profile"].as_table();
            if (!profiles)
                return;
            const toml::table *t = (*profiles)[name].as_table();
            if (!t)
                return;
            p.opt_level = text_of(*t, "opt-level");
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

        if (const toml::table *deps = root["dependencies"].as_table()) {
            std::vector<std::pair<toml::source_position, Dependency>> found;
            for (const auto &[key, node] : *deps) {
                std::string name(key.str());
                const toml::table *t = node.as_table();
                if (!t)
                    throw Error("dependency '" + name + "' must be a table");
                found.push_back({t->source().begin, dependency(name, *t)});
            }
            std::sort(found.begin(), found.end(),
                      [](const auto &a, const auto &b) { return a.first < b.first; });
            for (auto &entry : found)
                m.deps.push_back(std::move(entry.second));
        }
        return m;
    }

    void add_dependency(const fs::path &file, const Dependency &dep)
    {
        for (const auto &existing : load_manifest(file).deps)
            if (existing.name == dep.name)
                throw Error("dependency '" + dep.name + "' already exists");

        std::string block = "\n[dependencies." + dep.name + "]\n";
        auto field = [&](const char *key, const std::string &value) {
            if (!value.empty())
                block += std::string(key) + " = " + quoted(value) + "\n";
        };
        field("git", dep.git);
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

}
