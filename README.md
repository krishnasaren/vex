# VEX

VEX is a Linux-oriented programming language and in-process toolchain. It
provides a compiler, linker integration, project builder, package manager,
runtime, and LLVM-based optimization pipeline.

The project is developed and configured from Windows in this workspace, but
the produced toolchain is intended to be built and tested on Linux.

## Toolchain

- `vexc` — compiles VEX source and performs parsing, semantic analysis, module
  resolution, and LLVM IR/object generation.
- `vexl` — standalone VEX linker interface.
- `vexb` — project builder. It reads a project manifest with
  `vexb --conf vexbuild.toml` and builds executables, static libraries, and
  shared libraries.
- `vpm` — package manager for downloading and publishing packages.
- `libvexcore`, `libvexcompiler`, `libvexlinker`, and `libvexbuild` — reusable
  implementation libraries.

Compilation and linking are performed in-process. VEX does not launch
`clang`, `opt`, `llc`, `ld.lld`, `lld-link`, `wasm-ld`, or a system linker as
subprocesses for core toolchain operations. LLVM is integrated through its C++
libraries and LLD is integrated through its library APIs.

## Requirements

Linux is the supported build and test platform.

- CMake 3.20 or newer
- A C++20 compiler
- LLVM, LLD, Polly, and target Compiler-RT builtins
- Git

LLVM components must come from compatible builds. LLVM, LLD, Polly, and
Compiler-RT must use the same LLVM version and target configuration.

The current production release target is **x86_64-unknown-linux-gnu** on
Ubuntu 24.04 or a compatible Linux distribution. Other targets are not
advertised as supported until the matching LLVM backend, LLD driver, sysroot,
system libraries, VEX CRT/runtime, and Compiler-RT builtins are available.
The project builder rejects ABI-incompatible target triples rather than
silently linking host runtime objects into a cross-target executable.

## Building VEX

Configure with an LLVM installation that contains the LLVM and LLD CMake
packages. For example:

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=20 \
  -DLLVM_DIR=/usr/lib/llvm-22/lib/cmake/llvm \
  -DVEX_LLVM_ROOT=/usr/lib/llvm-22 \
  -DLLD_DIR=/usr/lib/llvm-22/lib/cmake/lld \
  -DPolly_DIR=/usr/lib/llvm-22/lib/cmake/polly \
  -DVEX_BUILD_VEXC=ON \
  -DVEX_BUILD_VEXL=ON \
  -DVEX_BUILD_VEXB=ON \
  -DVEX_BUILD_VPM=ON \
  -DVEX_BUILD_CORE=ON \
  -DVEX_BUILD_COMPILER=ON \
  -DVEX_BUILD_LINKER=ON \
  -DVEX_BUILD_BUILDER=ON \
  -DVEX_BUILD_RUNTIME=ON \
  -DVEX_BUILD_TESTS=ON \
  -DVEX_ENABLE_POLLY=ON \
  -DVEX_ENABLE_LTO=OFF \
  -DVEX_BUILD_SHARED_LIBS=ON \
  -DVEX_BUILD_STATIC_LIBS=OFF
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

`VEX_BUILD_SHARED_LIBS=ON` builds the VEX implementation libraries as shared
libraries. This keeps the VEX executables smaller. The output type selected by
an individual VEX project is controlled separately by its `vexbuild.toml`.

If Compiler-RT builtins are not found automatically, provide the target archive:

```sh
cmake -S . -B build \
  -DVEX_COMPILER_RT_BUILTINS=/path/to/libclang_rt.builtins-x86_64.a
```

## Release layout

The Linux release archive extracts into a versioned directory:

```text
VEX-1.0.0-linux-x86_64/
├── bin/          # vexc, vexl, vexb, vpm
├── lib/          # VEX shared runtime/compiler/linker, monolithic LLVM, Polly dependencies
├── runtime/      # Static VEX runtime, CRT startup archive, Compiler-RT builtins
├── std/          # VEX standard library sources
├── include/      # VEX public and runtime headers
├── docs/
├── examples/
└── licenses/
```

LLD's selected static driver libraries are embedded in `libvexlinker`; the
release does not require an external `ld.lld` executable. Compiler-RT builtins
are shipped as target-specific static archives. Toolchain resource archives
are resolved relative to the extracted installation prefix, not the original
build directory. Set `VEX_RESOURCE_DIR` only when deliberately overriding
that resource root.

Polly is linked into the compiler toolchain and enabled in the LLVM
optimization pipeline when `--polly` is requested. LTO and PGO requests are
rejected until the VEX object pipeline implements the corresponding
bitcode/profile flow; they are not silently treated as successful features.

## Project layout

A VEX project commonly looks like this:

```text
project/
├── vexbuild.toml
├── src/
│   ├── main.vex
│   └── module.vex
├── stdlib/
│   └── std/
│       └── io.vex
├── packages/
│   └── graphics/
│       ├── vexbuild.toml
│       ├── src/
│       └── lib/
└── dist/
```

The project root is the manifest directory. It is the default sysroot for
module resolution, package discovery, relative artifacts, and relative native
library search paths.

`stdlib/` contains VEX standard-library source and does not require a
`vexbuild.toml`. The runtime is linked by default; a project may explicitly
disable it with `[runtime] use_runtime = false`.

## VEX imports

VEX imports are resolved automatically. Imported VEX files do not need to be
listed individually in the build manifest.

```vex
import std::io
```

The resolver searches the project sysroot and maps this import to a matching
module such as:

```text
stdlib/std/io.vex
packages/std/io.vex
```

The compiler follows reachable imports and resolves each module once per
compilation session. Imports are not textual inclusion and do not cause the
imported declarations to be emitted into the importing object. For a normal
executable or library link, each reachable implementation module is compiled
to its own temporary object and all those objects are linked. `vexc` always
produces objects only for explicitly supplied source files; imported modules
provide cached declarations for checking only. Pass an imported implementation
file explicitly when using `vexc` for a final link. `[external-linking.*]` is only for symbols that remain unresolved,
including symbols declared with `@extern`; it is not a replacement for normal
VEX imports.

`vexb` selects compilation roots only from `[build].entry` and
`[build].scripts`. It does not recursively scan the project for unrelated
`.vex` files. Imports reachable from those roots are added automatically.
Libraries must use `scripts` because they do not have an entry point.

## Standalone `vexc` executables

For executable output, this command uses standalone linking by default:

```sh
vexc main.vex -o app
```

The integrated LLD link includes the static VEX runtime, reachable VEX
standard-library source, target Compiler-RT builtins, and the VEX-owned Linux
CRT startup archive. It then links static C/POSIX libraries, so no GCC
`crt1.o`/`crti.o`/`crtn.o` or VEX runtime `.so` is required for the generated
executable. `-shared` is reserved for shared-library output.

Use `-nostdlib` or `--no-runtime` only when providing a custom startup and
runtime link plan. A truly portable single-file Linux binary still depends on
the target platform's ability to provide static libc and other requested
system archives; the compiler reports missing startup or archive files through
the integrated linker.

## `vexb` manifest

Run the builder with:

```sh
vexb --conf vexbuild.toml
```

Every active TOML setting belongs inside a `<build>...</build>` block. A
manifest may contain multiple blocks. Each block is complete and independent;
configuration is not inherited from another block. Blocks execute in file
order and the builder stops at the first failure with the block number and the
underlying reason.

Only comments and blank lines may appear outside build blocks.

### Executable

```toml
<build>
[project]
name = "hello"
version = "0.1.0"

[build]
type = "executable"
entry = "src/main.vex"
source_dir = "src"
output = "build/bin/hello"
build_dir = "build"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[runtime]
use_runtime = true

[packages]
directory = "packages"
dist = "dist"
</build>
```

An executable requires exactly one `entry`. Reachable imports are compiled
automatically.

### Static library

```toml
<build>
[project]
name = "math"
version = "0.1.0"

[build]
type = "static"
source_dir = "src"
output = "build/lib/libmath.a"
build_dir = "build"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[runtime]
use_runtime = true
</build>
```

A static library has no entry point. Omit `entry`. VEXB compiles its selected
source graph and creates an archive that can be used by another build block or
package.

### Shared library

```toml
<build>
[project]
name = "graphics"
version = "0.1.0"

[build]
type = "shared"
source_dir = "src"
output = "build/lib/libgraphics.so"
build_dir = "build"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[runtime]
use_runtime = true
</build>
```

A shared library also has no entry point. VEXB stages shared artifacts into
the distribution output and configures the runtime search path for consuming
outputs.

### External linking

External link inputs belong inside the build block that uses them:

```toml
<build>
[project]
name = "native_app"
version = "0.1.0"

[build]
type = "executable"
entry = "src/main.vex"
source_dir = "src"
output = "build/bin/native_app"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[external-linking.math]
type = "shared"
artifact = "/usr/lib/x86_64-linux-gnu/libm.so"
target = "x86_64-unknown-linux-gnu"
</build>
```

Supported external-linking forms include VEX static/shared artifacts and
native static/shared libraries. Relative artifact and library paths are
resolved from the project sysroot.

## Packages

Packages are placed under the project `packages/` directory. A package may
contain VEX source, a precompiled static artifact, a precompiled shared
artifact, or native external-linking material. Its own manifest records its
source and artifact information.

VEXB can use an existing precompiled package or rebuild a source package when
the package manifest requests rebuilding. Static package artifacts are
combined into the consuming static output when appropriate. Shared package
artifacts are staged under the distribution directory and linked with the
consumer.

There is intentionally no ordinary dependency table. VEX source dependencies
are handled by imports; unresolved native symbols are handled by explicit
`[external-linking.<name>]` tables.

## `vpm`

`vpm` manages packages used by VEX projects. Its responsibilities include:

- creating package metadata;
- uploading package artifacts and source to the configured package server;
- downloading packages into the project's `packages/` directory;
- preserving package manifests and precompiled artifacts for VEXB.

The exact server and authentication options are configured by the VPM command
implementation and should be checked with:

```sh
vpm --help
```

## Architecture

```text
vexc / vexb
        │
        ├── libvexcore
        ├── libvexcompiler ─── LLVM libraries
        ├── libvexlinker   ─── LLD libraries
        └── libvexbuild
```

Polly is available as an optional LLVM optimization integration. LTO can be
enabled with `VEX_ENABLE_LTO=ON` when the selected LLVM installation supports
the required target and linker configuration.

## Documentation

- [Architecture](architecture.md) — toolchain, module, package, linker, and
  manifest design.
- [Language rules](vex_final_rules.vex) — VEX language rules and syntax.
- [Language specification](vex_spec_final.vex) — VEX specification.
- [Build manifest](vexbuild.toml) — working manifest template.

## Status

VEX is under active development. Linux is the target platform for compiler and
runtime validation. A Windows checkout can be used for editing and static
inspection, but Linux should be used for the authoritative CMake build, link,
test, and runtime checks.
