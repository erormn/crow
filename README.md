# Crow

[![CI](https://img.shields.io/github/actions/workflow/status/erorndev/crow/ci.yml?branch=main&style=for-the-badge&logo=githubactions&logoColor=white)](https://github.com/erorndev/crow/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/erorndev/crow?style=for-the-badge&logo=github&logoColor=white)](https://github.com/erorndev/crow/releases/latest)
[![OpenSSF Scorecard](https://img.shields.io/ossf-scorecard/github.com/erorndev/crow?style=for-the-badge&label=scorecard)](https://scorecard.dev/viewer/?uri=github.com/erorndev/crow)
[![License](https://img.shields.io/badge/License-BSD_3--Clause-blue.svg?style=for-the-badge)](LICENSE)

![C](https://img.shields.io/badge/c-%2300599C.svg?style=for-the-badge&logo=c&logoColor=white)
![C++](https://img.shields.io/badge/c++-%2300599C.svg?style=for-the-badge&logo=c%2B%2B&logoColor=white)
![CMake](https://img.shields.io/badge/CMake-%23008FBA.svg?style=for-the-badge&logo=cmake&logoColor=white)
![Windows](https://img.shields.io/badge/Windows-0078D6?style=for-the-badge&logo=windows&logoColor=white)
![Linux](https://img.shields.io/badge/Linux-FCC624?style=for-the-badge&logo=linux&logoColor=black)
![macOS](https://img.shields.io/badge/mac%20os-000000?style=for-the-badge&logo=macos&logoColor=F0F0F0)

A package manager and build tool for C, with no central registry required!

## Prerequisites

- **LLVM** (`clang`, `clang-cl`, `lld-link`, `llvm-ar`, `llvm-lib`, `llvm-ranlib`)
- **CMake** (3.24+) and **Ninja**
- **Git**
- **MSYS2** (`C:\msys64` or `%CROW_MSYS2%`) for Make and Autotools dependencies
- **Meson** (optional, for Meson dependencies)
- **Doxygen** (optional, for `crow doc`)

## Install

**Windows (PowerShell):**

```powershell
irm https://raw.githubusercontent.com/erorndev/crow/main/install.ps1 | iex
```

**Linux / macOS:**

```sh
curl -fsSL https://raw.githubusercontent.com/erorndev/crow/main/install.sh | sh
```

## Quickstart

```sh
crow init hello
cd hello
crow add https://github.com/madler/zlib
crow build
crow check
crow run
crow test
crow tree
crow doc
crow --version
```

`crow build` automatically generates `compile_commands.json` in the project root for `clangd` / IDE integration.

## `crow.toml`

```toml
[package]
name = "hello"
type = "bin"            # bin | lib | static | shared | custom
c-standard = "c17"
cpp-standard = "c++17"  # used when .cpp/.cc/.cxx sources are present

# Optional custom/freestanding build settings:
# [build]
# cc = "clang"
# cxx = "clang++"
# sources = ["src/**/*.c", "!src/platform/*.c", "src/platform/win32.c", "src/app.rc"]
# include-dirs = ["vendor/include"]
# defines = ["MY_DEFINE=1"]
# libs = ["user32", "shlwapi"]
# cflags = ["-ffreestanding", "-nostdlib"]
# cxxflags = ["-fno-exceptions"]
# ldflags = ["-Wl,/entry:start"]
# linker-script = "linker.ld"
# toolchain-file = "tc.cmake"
# output = "kernel.elf"
# pre-build = ["python", "gen.py"]
# post-build = ["llvm-objcopy", "-O", "binary", "{output}", "kernel.bin"]
#
# [[bin]]
# name = "tool"
# path = "src/bin/tool.c"
#
# [features]
# default = ["fast"]
# fast = []
# extra = ["dep:mylib"]
#
# [feature.fast]
# defines = ["FAST=1"]
#
# [target.windows]
# defines = ["WIN32_LEAN_AND_MEAN"]
# libs = ["winmm"]
#
# [profile.release]
# opt-level = "3"
# lto = true
#
# [dependencies.mylib]
# path = "../mylib"

[dependencies.zlib]
git = "https://github.com/madler/zlib"
tag = "v1.3.1"
# optional overrides:
# build-system = "cmake"        # cmake | meson | autotools | make | sources | none
# configure-args = []
# depends-on = ["other-dep"]
# build-args = []
# libs = ["z"]
# include-dirs = ["include"]
```

## Supported Dependency Build Systems

- **CMake:** Out-of-source Ninja builds, `clang-cl`, static library preference (`BUILD_STATIC_LIBS=ON`, `*_SHARED`/`*_STATIC` pairs), automatic disabling of tests/examples/docs/missing optional packages, `codemodel-v2` File API link order & defines, and build-tree harvesting if `install` is missing.
- **Meson:** Static builds with `introspect --buildoptions` auto-disabling of extras.
- **Autotools & Make:** Parallel builds (`-j`), debug/release `CFLAGS`/`CXXFLAGS`, `PKG_CONFIG_PATH`, and build-tree/source fallbacks.
- **Zero-build-system C sources (`sources`) & Header-only (`none`):** Direct Ninja compilation of `.c` files (skipping `main()`) or header installation.

## Building & Testing Crow

```sh
cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build
ctest --test-dir build --output-on-failure -j
```
