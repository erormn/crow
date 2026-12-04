#include "init.hpp"
#include "util.hpp"

namespace crow {

    void init_project(const fs::path &dir, const std::string &name, bool lib)
    {
        if (!valid_name(name))
            throw Error("invalid project name '" + name + "': use letters, digits, _ + -");
        if (fs::exists(dir / "crow.toml"))
            throw Error("crow.toml already exists in " + dir.string());

        auto create = [&](const fs::path &file, const std::string &text) {
            if (!fs::exists(dir / file))
                write_file(dir / file, text);
        };

        create("crow.toml", "[package]\nname = \"" + name + "\"\ntype = \"" +
                                (lib ? "lib" : "bin") + "\"\nc-standard = \"c17\"\n");
        create(".gitignore", "target/\n");
        if (lib) {
            create(fs::path("include") / (name + ".h"), "#pragma once\n\nint answer(void);\n");
            create(fs::path("src") / "lib.c",
                   "#include \"" + name + ".h\"\n\nint answer(void)\n{\n    return 42;\n}\n");
        } else {
            create(fs::path("src") / "main.c",
                   "#include <stdio.h>\n\nint main(void)\n{\n    puts(\"Hello from " + name +
                       "\");\n    return 0;\n}\n");
        }
    }

}
