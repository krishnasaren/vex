# VEX Toolchain — Complete Architecture and Implementation Requirements

## 1. Overall Goal 

Build a complete, production-quality VEX toolchain consisting of four executable programs:

1. **`vexc` — VEX Compiler**
2. **`vexl` — VEX Linker**
3. **`vexb` — VEX Project Builder**
4. **`vpm` — VEX Package Manager**

The toolchain must be implemented using proper C++ architecture, native APIs, reusable libraries, and a modular build system.

The objective is to build a self-contained VEX development ecosystem comparable to the capabilities of Clang/LLVM, LLD, and Cargo, but designed specifically for the VEX programming language.

All core compilation, optimization, linking, and project-building functionality must be implemented internally through libraries and APIs.

**Do not execute external compiler or linker programs through `system()`, `popen()`, shell commands, or subprocesses.** In particular, do not invoke `clang`, `opt`, `llc`, `ld.lld`, `lld-link`, `wasm-ld`, or the system linker to perform core toolchain operations.

---

# 2. Four Executables and Their Responsibilities

The current command contract is authoritative over older illustrative `vex`
commands in this document:

* `vexc` compiles explicitly named VEX source roots. Imports provide cached
  module interfaces for checking and name resolution; they do not create output
  objects. `vexc -c` emits only the requested roots.
* `vexl` links existing objects and libraries, creates executables/shared
  libraries, and creates static archives with `--archive`. It does not parse
  VEX source and does not launch external compiler/linker processes.
* `vexb --conf vexbuild.toml` executes explicit `<build>...</build>` blocks in
  order. Each block compiles only its `entry` and `scripts`, resolves imports
  transitively for checking, links the selected external-linking inputs, and
  stages the result. A failed block stops with its exact diagnostic.
* `vpm` creates, validates, packs, publishes, installs, and downloads package
  directories. Downloaded packages are placed under `packages/`; package
  source is selected by vexb, not inferred by a directory scan.

The obsolete single-command `vex build`, `vex run`, and `vex test` examples in
the historical rules are not implemented commands. Use `vexb --conf`, `vexc`,
`vexl`, and `vpm` as defined above.

The three executables must have a clear capability hierarchy.

## 2.1 `vexl` — Standalone Linker

`vexl` is responsible exclusively for linking based on lld.

It must handle all operations from the linker stage through final executable or library generation.

### Responsibilities

- Read and process object files.
- Read static and dynamic libraries.
- Resolve symbols and external references.
- Resolve library dependencies.
- Handle library search paths.
- Handle target-specific linking.
- Handle platform ABI requirements.
- Handle CRT and startup objects.
- Handle system libraries and runtime libraries.
- Handle dynamic loader configuration.
- Generate executable files.
- Generate shared libraries.
- Support appropriate static and dynamic linking modes.
- Handle linker scripts where supported.
- Support debug information and stripping.
- Support link-time optimization where properly implemented.

### Supported input formats

At minimum, design support for:

- `.o`
- `.obj`
- `.a`
- `.lib`
- `.so`
- `.dylib`
- `.dll`
- `.dll.a`
- `.bc`
- `.ll`
- `.vxa`
- `.vxd`

Additional formats should be supported when compatible with the selected target and linker backend.

Do not select a linker backend based only on a filename extension. Inspect the actual file format, architecture, object type, and target compatibility.

LLVM IR and bitcode inputs must be compiled into compatible native object files through LLVM APIs before native linking when necessary.

### VEX library formats

Support:

- `.vxa` — VEX static library.
- `.vxd` — VEX shared/dynamic library.

Also support compatible conventional library formats.

Static archive creation should use LLVM Archive or an appropriate in-process archive implementation. LLD is responsible for executable and shared-library linking, not static archive creation.

### Restrictions

`vexl` must not:

- Compile VEX source code.
- Parse VEX programs.
- Perform VEX semantic analysis.
- Manage VEX projects.
- Resolve project dependencies through a project manifest.
- Run the VEX compiler.

Its responsibility is linking only.

---

## 2.2 `vexc` — Complete VEX Compiler

`vexc` is the source compiler and object-file driver. It owns parsing, semantic
analysis, module resolution, IR generation, optimization, and native object
generation. For the convenient single-command executable flow it may call the
shared linker library directly; it never launches `vexl` as a subprocess.

### Compiler pipeline

Implement the complete pipeline:

1. Source file loading.
2. Lexical analysis.
3. Parsing.
4. AST construction.
5. Semantic analysis.
6. Type checking.
7. Name and symbol resolution.
8. Module and import handling.
9. VEX IR generation.
10. LLVM IR generation.
11. LLVM IR verification.
12. LLVM optimization.
13. Optional Polly optimization.
14. Target-specific code generation.
15. Object-file generation.
16. Static/shared library generation.
17. Executable linking.

### LLVM integration

Integrate LLVM properly through its C++ APIs.

Use LLVM libraries and APIs for:

- LLVMContext.
- Module.
- IRBuilder.
- Type and Value management.
- IR verification.
- PassManager.
- Optimization pipelines.
- TargetMachine.
- Target triple handling.
- Target-specific code generation.
- Assembly generation.
- Object-file generation.
- Bitcode generation.
- Link-time optimization where supported.

Do not invoke external LLVM executables to perform these operations.

### LLD integration

`vexc` must be able to produce a complete executable without requiring users to run `vexl` separately.

For linking, `vexc` must call the shared internal linker library directly.

It must not execute `ld.lld` or any other external linker.

The compiler and standalone linker must share exactly the same linker implementation.

### Compiler output support

Support:

- LLVM IR: `.ll`
- LLVM bitcode: `.bc`
- Assembly: `.s`
- Object files: `.o`
- Static VEX libraries: `.vxa`
- Shared VEX libraries: `.vxd`
- Executables.

### Example commands

```bash
# Compile and link
vexc main.vex -o app

# Compile only
vexc main.vex -c -o main.o

# Generate LLVM IR
vexc main.vex -S --emit-llvm -o main.ll

# Generate bitcode
vexc main.vex --emit-bc -o main.bc

# Generate assembly
vexc main.vex -S -o main.s

# Create a static VEX library from explicitly generated objects
vexc -c math.vex util.vex
vexl --archive math.o util.o -o libmath.vxa

# Link existing objects and libraries with the standalone linker
vexl main.o math.o -L./lib -lmath -o app

# Create a shared library with the standalone linker
vexl math.o util.o --shared -o libmath.vxd
```

For an executable, `vexc main.vex -o app` uses standalone linking by default.
The direct driver passes `--static` to the integrated LLD API and supplies the
target VEX runtime archive, Compiler-RT builtins, Linux CRT startup objects,
and the static C/POSIX libraries. Reachable standard-library VEX modules are
compiled into the object graph rather than loaded as a runtime shared library.
Use `-nostdlib` or `--no-runtime` only when supplying a custom startup/runtime
link plan. Shared-library outputs remain dynamic and do not receive executable
CRT startup objects.

Every documented option must have a real implementation. Unsupported legacy
aliases must not be advertised as current commands.

---

## 2.3 `vexb` — Complete VEX Project Builder

`vexb` is the highest-level tool in the VEX ecosystem. It orchestrates the
shared compiler and linker libraries, while direct compiler and linker
operations remain the responsibility of `vexc` and `vexl`.

It should provide an integrated project-building experience comparable to Cargo and CMake, with a dedicated VEX-oriented TOML configuration system.

### Project management

Support:

- Creating new projects.
- Initializing existing directories.
- Project metadata.
- Project versioning.
- Project descriptions.
- Authors and licensing.
- VEX language edition.
- Entry-point configuration.
- Source directories.
- Module organization.
- Executable projects.
- Static library projects.
- Shared library projects.
- Multiple targets within a project.
- Workspace and multi-project support.

### Package and external-linking management

There is no dependency graph or dependency-version section in `vexbuild.toml`.
VPM installs package directories below the project root, VEXB reads each
package manifest, and `[external-linking.<name>]` supplies only unresolved
native or precompiled link inputs.

### Build management

Implement:

- Debug and release profiles.
- Optimization levels.
- Debug information.
- Link-time optimization.
- Static and dynamic linking.
- Target selection.
- Feature configuration.
- Conditional compilation.
- Incremental compilation.
- Build caching.
- Parallel compilation.
- Dependency-aware build scheduling.
- Reproducible builds.
- Build artifact management.
- Clean builds.
- Installation and packaging.

### Additional project features

Support:

- Tests.
- Examples.
- Benchmarks.
- Documentation generation.
- Formatting integration.
- Compiler diagnostics.
- Build reports.
- Verbose build output.
- Build configuration validation.
- Cross-compilation configuration.

### Example commands

```bash
# Create a project
vexb new my-project

# Initialize an existing project
vexb init

# Build
vexb build

# Release build
vexb build --release

# Specify target
vexb build --target=x86_64-unknown-linux-gnu

# Run
vexb run

# Test
vexb test

# Clean
vexb clean

# Update dependencies
vexb update

# Install
vexb install
```

### Critical implementation rule

`vexb` must not execute `vexc` or `vexl` as subprocesses for its core functionality.

It must call the shared compiler and linker libraries directly.

The executables are separate user-facing interfaces, not separate implementations of the underlying functionality.

---

# 3. Capability Hierarchy

The capability relationship must be:

```text
                 vexb
                  |
        Project Builder + Compiler
                  |
                vexc
                  |
       Compiler + Complete Linker
                  |
                vexl
                  |
             Linker Only
```

The intended behavior is:

| Capability | vexl | vexc | vexb |
|---|---:|---:|---:|
| Link object files | Yes | Yes | Yes |
| Link static libraries | Yes | Yes | Yes |
| Link shared libraries | Yes | Yes | Yes |
| Generate executables | Yes | Yes | Yes |
| Generate shared libraries | Yes | Yes | Yes |
| Compile VEX source | No | Yes | Yes |
| Parse and analyze VEX | No | Yes | Yes |
| Generate LLVM IR | No | Yes | Yes |
| LLVM optimization | No | Yes | Yes |
| Polly integration | No | Yes | Yes |
| Object generation | No | Yes | Yes |
| Project configuration | No | No | Yes |
| TOML manifest processing | No | No | Yes |
| Dependency management | No | No | Yes |
| Incremental project builds | No | No | Yes |
| Project tests and examples | No | No | Yes |

---

# 4. Internal Library Architecture

Build the toolchain as reusable modular libraries.

Suggested architecture:

```text
VEX/
│
├── bin/
│   ├── vexc
│   ├── vexl
│   └── vexb
│
├── lib/
│   ├── libvexcore.so
│   ├── libvexcompiler.so
│   ├── libvexlinker.so
│   ├── libvexbuild.so
│   ├── libvexruntime.so
│   │
│   ├── libLLVM-18.so
│   ├── libPolly.so
│   └── required supporting libraries
│
├── include/
│   └── vex/
│       ├── Core/
│       ├── Compiler/
│       ├── Linker/
│       ├── Build/
│       └── Runtime/
│
├── src/
│   ├── Core/
│   ├── Compiler/
│   ├── Linker/
│   ├── Build/
│   ├── Runtime/
│   └── Driver/ and so on

│
├── std/
├── runtime/
├── cmake/
├── tests/
├── examples/
└── docs/ and so on
```

### `libvexcore`

Contains common infrastructure:

- Diagnostics.
- Error handling.
- Logging.
- Target configuration.
- Common data structures.
- File handling.
- Configuration utilities.
- Shared compiler and linker interfaces.

### `libvexcompiler`

Contains:

- Lexer.
- Parser.
- AST.
- Semantic analysis.
- Type system.
- Symbol tables.
- Module system.
- VEX IR.
- LLVM IR generation.
- LLVM optimization.
- Target code generation.
- Object emission.
- Compiler driver APIs.

### `libvexlinker`

Contains:

- Linker driver.
- Symbol resolution.
- Library search.
- Object-file processing.
- Archive handling.
- CRT selection.
- Target-specific link configuration.
- LLD integration.
- Executable generation.
- Shared-library generation.

This must contain the single authoritative VEX linker implementation.

### `libvexbuild`

Contains:

- TOML parser and schema validation.
- Project model.
- Dependency resolver.
- Lockfile management.
- Build graph.
- Incremental build engine.
- Cache management.
- Parallel build scheduler.
- Build profiles.
- Test and example orchestration.
- Package and installation management.

### `libvexruntime`

Contains the language-specific VEX runtime.

Keep the VEX runtime separate from the standard library, LLVM Compiler-RT, and platform CRT.

### `Own startup Object`
The executable link plan supplies a VEX-owned Linux x86-64 CRT startup archive
with `_start` and the VEX `main` wrapper. It does not use GCC `crt1.o`,
`crti.o`, `crtbeginT.o`, `crtend.o`, or `crtn.o`. The startup archive, static
VEX runtime, Compiler-RT builtins, and static platform libraries are included
for the default standalone executable link.


---

# 5. LLVM, LLD, Polly and Compiler-RT Integration

Use a consistent LLVM toolchain version. The current development environment uses LLVM 18.1.3, so the initial implementation should target LLVM/LLD 18 and verify compatibility against the actual installed headers, libraries, and CMake targets.

## LLVM

Use LLVM's native C++ APIs for the complete compiler backend.

Keep LLVM integration centralized and avoid loading or linking duplicate LLVM copies into multiple VEX components.

## LLD

Integrate LLD through its available native in-process APIs.

Support the relevant backends:

- ELF.
- COFF.
- Mach-O.
- WebAssembly.

Use only backends that are actually built and available in the selected LLVM/LLD distribution.

Do not assume LLD API compatibility across versions. Inspect the actual LLVM 18 LLD headers and exported CMake targets before implementing the integration.

## Polly

Integrate Polly as an optional optimization component within the LLVM optimization pipeline.

It must be selectable through build configuration and compiler options.

Do not silently accept Polly options when Polly is unavailable.

## Compiler-RT

Integrate the correct target-specific compiler runtime builtins.

Do not confuse Compiler-RT with the VEX runtime.

Select the correct builtins for the target architecture and include only what is required.

Do not hardcode x86-64 builtins for every target.

## Platform CRT

Handle platform startup files and runtime requirements correctly.

For Linux ELF, this may include:

- `crt1.o` or `Scrt1.o`.
- `crti.o`.
- `crtn.o`.
- Appropriate compiler runtime startup objects where required.
- libc.
- Dynamic loader configuration.

The exact startup files and libraries must depend on the target ABI, sysroot, and linking mode.

LLD does not automatically replace the responsibilities of a compiler driver. VEX must provide the correct target-specific linking configuration.

---

# 6. Target and Cross-Compilation Architecture

Design target handling centrally.

Complete target ambitions:

```text
# Linux
i386-unknown-linux-gnu
x86_64-unknown-linux-gnu
armv7-unknown-linux-gnueabihf
aarch64-unknown-linux-gnu
riscv32-unknown-linux-gnu
riscv64-unknown-linux-gnu
mips-unknown-linux-gnu
mips64el-unknown-linux-gnuabi64
powerpc-unknown-linux-gnu
powerpc64le-unknown-linux-gnu
s390x-unknown-linux-gnu
sparcv9-unknown-linux-gnu
loongarch64-unknown-linux-gnu

# Windows
i686-pc-windows-msvc
x86_64-pc-windows-msvc
armv7-pc-windows-msvc
aarch64-pc-windows-msvc

# Apple
x86_64-apple-darwin
aarch64-apple-darwin

# WebAssembly
wasm32-unknown-wasi
wasm64-unknown-unknown

# Embedded / bare metal
arm-none-eabi
thumbv7m-none-eabi
avr-unknown-unknown
msp430-unknown-unknown

# GPU / accelerator
nvptx64-nvidia-cuda
amdgcn-amd-amdhsa
spirv64-unknown-unknown

# Other LLVM targets
bpfel-unknown-none
bpfeb-unknown-none
hexagon-unknown-linux-musl
ve-unknown-linux-gnu
```

Only advertise a target as supported when the complete required toolchain components are available:

- LLVM backend.
- LLD backend.
- Target ABI.
- Sysroot.
- CRT.
- System libraries.
- Compiler runtime.
- VEX runtime implementation, where required.

Support target triples, sysroots, architecture selection, ABI configuration, and target-specific runtime selection.

---

# 7. TOML Project Configuration

Use a dedicated `vex.toml` manifest.

It should provide a complete project configuration system rather than simply copying CMake syntax.

Illustrative configuration:

```toml
[project]
name = "my-project"
version = "1.0.0"
description = "Example VEX application"
authors = ["Developer"]
license = "MIT"
edition = "4.0"

[build]
entry = "src/main.vex"
output = "my-project"
type = "executable"
target = "x86_64-unknown-linux-gnu"
sysroot = "."
sysroot = "."                    # project root for modules and link paths
build_dir = "build"

[profile.debug]
optimization = "O0"
debug_info = true
strip = false

[profile.release]
optimization = "O3"
debug_info = false
strip = true
lto = false

[compiler]
standard = "vex4"
warnings = true
position_independent = false

[linker]
mode = "dynamic"
static_executable = false

[runtime]
use_std = true
use_runtime = true

[features]
default = ["std"]
std = true
networking = false

[tests]
enabled = true
directory = "tests"

[examples]
enabled = true
directory = "examples"

[install]
enabled = true
prefix = "install"
```

The package and external-linking tables above are the authoritative schema.
Relative paths are resolved from the manifest's project root.

---

# 8. Complete CMake Build-System Redesign

Improve the entire VEX build system.

CMake must build and install each component independently.

Create proper targets for:

- `vexcore`
- `vexcompiler`
- `vexlinker`
- `vexbuild`
- `vexruntime`
- `vexc`
- `vexl`
- `vexb`

### Requirements

- Proper LLVM package discovery.
- Explicit LLVM version checking.
- Proper LLD discovery and linking.
- Proper Polly discovery.
- Compiler-RT discovery per target.
- Correct shared and static library configuration.
- Position-independent code where required.
- Correct symbol visibility.
- Correct SONAME and versioning.
- Correct install and export rules.
- Correct RPATH/RUNPATH.
- No accidental duplicate LLVM libraries.
- No silent fallback to an incompatible linking configuration.
- Optional backend configuration.
- Optional component configuration.
- Proper build and installation tests.

Use real CMake targets and dependencies instead of manually guessing library names.

If the user requests shared LLVM, do not silently fall back to static LLVM components.

Every exposed CMake option must either work correctly or produce a clear configuration error.

---

# 9. Small and Efficient Distribution

A major objective is to keep the VEX distribution as small as reasonably possible without sacrificing correctness or functionality.

Optimize the distribution through:

1. One shared LLVM installation inside the VEX distribution where practical.
2. No duplicated LLVM libraries.
3. LLD integrated into the linker component without embedding separate copies into multiple VEX libraries.
4. Optional Polly support.
5. Only required target-specific Compiler-RT builtins.
6. Only supported LLVM backends.
7. Release optimization and stripping.
8. Removal of unnecessary development files.
9. Proper shared-library dependency management.
10. Minimal runtime dependencies.

Do not promise an unrealistically tiny LLVM/LLD distribution. Measure actual library sizes and dependencies.

Prefer a modular architecture where `vexl` can be distributed with the linker components it needs, while `vexc` and `vexb` include their additional compiler and build components.

The installed toolchain must work without requiring LLVM development packages or LLD executables to be installed separately.

Use appropriate RPATH configuration, such as:

```text
$ORIGIN/../lib
$ORIGIN
```

Verify the installed distribution on a clean environment.

---

# 10. Implementation Quality and Rules

This is an implementation requirement, not merely an architectural proposal.

Follow these rules:

- Implement real functionality, not placeholders or empty stubs.
- Do not leave TODO implementations for required features.
- Do not duplicate compiler or linker pipelines.
- Do not create multiple independent linker implementations.
- Do not invoke external compiler/linker programs for core operations.
- Do not silently ignore unsupported command-line options.
- Do not claim unsupported targets are working.
- Do not hardcode architecture-specific libraries globally.
- Do not mix VEX runtime, Compiler-RT, and CRT responsibilities.
- Use proper C++ ownership, RAII, error handling, and diagnostics.
- Keep public APIs clean and modular.
- Keep implementation details private where possible.
- Maintain ABI and versioning discipline.
- Provide unit tests and integration tests.
- Test actual generated executables, not only successful compilation.
- Verify symbols, runtime dependencies, and installed RPATH.
- Test static and dynamic library linking.
- Test each supported target independently.

Every CLI option, CMake option, project configuration option, and build feature must be connected to a real implementation and verified by tests.

---

# 11. Acceptance Criteria

The implementation is complete only when all of the following work:

### Linker

- `vexl` links compatible object files into executables.
- `vexl` links static and shared libraries.
- `vexl` creates shared libraries.
- `vexl` resolves external symbols correctly.
- `vexl` handles CRT and target configuration correctly.
- `vexl` performs linking without executing an external linker.

### Compiler

- `vexc` compiles VEX source.
- LLVM IR generation works.
- LLVM optimization works.
- Polly works when enabled.
- Object generation works.
- Static and shared VEX libraries can be generated.
- `vexc` can generate executables without requiring a separate `vexl` command.
- `vexc` can link existing objects and libraries.
- `vexc` uses the same linker library as `vexl`.

### Project builder

- `vexb` creates and initializes projects.
- `vexb` reads and validates `vex.toml`.
- Dependencies are resolved correctly.
- Lockfiles work.
- Debug and release builds work.
- Incremental builds work.
- Parallel builds work.
- Tests and examples can be built and run.
- `vexb` can compile and link without launching `vexc` or `vexl` subprocesses.

### Distribution

- All three executables install correctly.
- Shared-library SONAME symlinks are correct.
- Runtime dependencies are available.
- RPATH works.
- No unexpected dependency on system `ld.lld` or external compiler executables exists.
- The installed distribution works in a clean environment.

---

# 12. Final Architectural Principle

The most important requirement is that the three executables are different interfaces to one integrated toolchain.

```text
                         VEX TOOLCHAIN
                               |
             +-----------------+-----------------+
             |                 |                 |
           vexl              vexc              vexb
             |                 |                 |
             |          Complete Compiler   Project Builder
             |                 |                 |
             +-----------------+-----------------+
                               |
                       Shared VEX Libraries
                               |
             +-----------------+-----------------+
             |                 |                 |
          vexcore          vexcompiler        vexlinker
             |                 |                 |
             |              LLVM API          LLD API
             |                 |                 |
             |            Polly (optional)         |
             |                 |                 |
             |          Compiler-RT               |
             |                                   |
             +-----------------------------------+

                         vexbuild
                   Orchestrates compiler
                       and linker APIs
```

The exact library dependency graph should be designed so that:

- `vexl` uses `libvexlinker`.
- `vexc` uses `libvexcompiler` and `libvexlinker`.
- `vexb` uses `libvexbuild`, `libvexcompiler`, and `libvexlinker`.
- All shared functionality is implemented once.
- No executable needs to launch another VEX executable to access its core functionality.

**Final objective:** Deliver a complete, modular, efficient, production-quality VEX toolchain with three executables, proper LLVM and LLD C++ API integration, a complete TOML-based project builder, correct platform and runtime handling, and the smallest practical distribution without sacrificing functionality or correctness.

---

# 13. Implemented Linux Build Contract

This section is normative for the current implementation.

The VEX libraries are built as shared libraries by default. `vexc`, `vexl`,
and `vexb` are thin executables that consume those libraries. LLD is linked
through its in-process C++ API (`lldMain`); no VEX executable may launch
`ld.lld`, `clang`, `cc`, or another compiler/linker subprocess.

The `ld.lld`, `ld64.lld`, `wasm-ld`, and `lld-link` strings passed as the
first argument to `lldMain` are only LLD driver-selection labels required by
the LLD API. They are not executable paths and are never passed to the OS as
a process launch request.

The CMake component options are:

```text
VEX_BUILD_VEXC        vexc executable
VEX_BUILD_VEXL        vexl executable
VEX_BUILD_VEXB        vexb executable
VEX_BUILD_CORE        libvexcore
VEX_BUILD_COMPILER    libvexcompiler
VEX_BUILD_LINKER      libvexlinker
VEX_BUILD_BUILDER     libvexbuild
VEX_BUILD_RUNTIME     libvexruntime
VEX_BUILD_SHARED_LIBS shared VEX libraries
VEX_BUILD_STATIC_LIBS static VEX libraries
```

Exactly one of `VEX_BUILD_SHARED_LIBS` and `VEX_BUILD_STATIC_LIBS` must be
enabled. The recommended Linux release configuration is shared-only:

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=20 \
  -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm \
  -DVEX_BUILD_VEXC=ON \
  -DVEX_BUILD_VEXL=ON \
  -DVEX_BUILD_VEXB=ON \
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
```

LLVM, LLD, and Polly must be from the same installation and version. CMake
finds them from `LLVM_DIR`, or from `VEX_LLVM_ROOT` using:

```text
<VEX_LLVM_ROOT>/lib/cmake/llvm
<VEX_LLVM_ROOT>/lib/cmake/lld
<VEX_LLVM_ROOT>/lib/cmake/polly
```

Compiler-RT builtins are selected per target. They may be supplied explicitly
with `VEX_COMPILER_RT_BUILTINS`; otherwise CMake searches the target-specific
Clang resource directory. A missing target runtime is reported during
configuration and must not be silently replaced with a different architecture.

`vexb` accepts a manifest explicitly:

```bash
vexb --conf vexbuild.toml
```

It parses and validates the TOML manifest, resolves the configured entry
point, invokes the compiler library directly, and invokes `libvexlinker`
directly. It must not invoke `vexc` or `vexl` as subprocesses.

# 14. VEXB Project Builder Architecture and Rules

This section is the authoritative contract for `vexb`. If an earlier
illustrative section conflicts with this section, this section takes
precedence.

## 14.1 Responsibility boundaries

`vexb` is the project build orchestrator. It owns project configuration,
external-linking resolution, source discovery, module-graph construction,
caching, artifact selection, and the final build plan.

`vexc` is the compiler frontend for direct source compilation. `vexl` is the
standalone linker frontend. `vexb` may call the compiler and linker libraries,
but it must not launch `vexc`, `vexl`, `clang`, `opt`, `llc`, `ld.lld`,
`lld-link`, `wasm-ld`, or any other compiler/linker process.

All compilation and linking performed by `vexb` is in-process:

```text
vexb -> libvexbuild -> libvexcompiler -> LLVM libraries
                    -> libvexlinker -> LLD libraries
```

The linker library invokes LLD through its C++ driver API. Shell commands,
`system`, `popen`, process spawning, and platform process APIs are forbidden
for core toolchain operations.

## 14.2 Command-line contract

The primary interface is:

```text
vexb --conf <path-to-vexbuild.toml>
```

`--conf` is required. The configuration path is resolved relative to the
current working directory, then canonicalized before the project root is
computed. Source files are not accepted as positional inputs by `vexb`.
Optional flags may select a profile, target, verbosity, or clean/rebuild mode,
but they must modify the manifest build plan rather than bypass it.

## 14.3 Manifest model

The manifest is TOML and has one project root. A manifest uses one or more
sequential `<build>...</build>` blocks. Every active TOML table and key for a
build belongs inside that build's block. Blank lines and comments may appear
between blocks, but active TOML outside the blocks is an error.

```toml
<build>
[project]
name = "app"
version = "0.1.0"

[build]
type = "executable" # executable | static | shared
entry = "src/main.vex" # required only for executable
scripts = ["src/main.vex", "src/app/extra.vex"]
output = "build/bin/app"
build_dir = "build"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[profile.release]
optimization = "O2"
debug = false
lto = false

[external-linking.image]
type = "shared"
artifact = "vendor/libimage.vxd"

[external-linking.ssl]
type = "native-shared"
library = "ssl"
library_paths = ["/opt/lib"]
</build>
```

One `<build>...</build>` block describes one output. A project may place
multiple sequential build blocks in the same `vexbuild.toml`. Blocks use the
same project root because they are in the same manifest, but their TOML tables
are independent: runtime, packages, profiles, and external-linking entries
must be repeated inside every block that needs them. No table is inherited
from another block.

```text
project/
  vexbuild.toml                 # executable and shared blocks
  src/app/main.vex
  src/core/math.vex
```

The shared-library block is:

```toml
<build>
[project]
name = "app"
version = "0.1.0"
[build]
type = "shared"
scripts = ["src/core/math.vex", "src/core/util.vex"]
output = "build/lib/libapp_core.so"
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

The executable block keeps `type = "executable"`, uses
`entry = "src/app/main.vex"`, and links the shared output explicitly. The
external-linking table is inside the same executable block:

```toml
<build>
[project]
name = "app"
version = "0.1.0"
[build]
type = "executable"
entry = "src/app/main.vex"
scripts = ["src/app/main.vex"]
output = "build/bin/app"
sysroot = "."
[runtime]
use_runtime = true
[packages]
directory = "packages"
dist = "dist"
[external-linking.app_core]
type = "shared"
artifact = "build/lib/libapp_core.so"
</build>
```

VEXB executes blocks in file order. Put the shared block before the executable
block when the executable consumes its artifact. VEXB stages the shared
artifact beside the executable and adds its runtime search path. Source
files belonging to the shared library must not also be reachable as ordinary
implementation imports from the executable; expose the library API through
the language's external declarations or package interface rules so the
implementation is not compiled into both outputs.

Each block is an independent build transaction. If parsing, source discovery,
package rebuilding, runtime discovery, artifact staging, archive creation, or
LLD linking fails, VEXB stops immediately. The diagnostic reports the block
number, manifest path, output, and underlying failure; later blocks are not
executed. If active TOML appears outside a block, VEXB reports the exact
manifest line and refuses to start any block.

Required and optional fields:

- `[project] name` identifies the package and is required.
- `[build] type` selects `executable`, `static`, or `shared` and is required.
- `[build] entry` is required for an executable and is invalid for a library.
- `[build] scripts` lists the explicit VEX compilation roots. `source_dir` is
  not a compilation selector. Unlisted and unreachable `.vex` files are not
  compiled.
- `[build] sysroot` defaults to `.` and is resolved from the manifest's
  project root. This root is also the base for module resolution, package
  discovery, relative artifacts, and relative library search paths.
- `[build] output` is the final artifact path; it must remain inside the build
  directory unless an explicit install/output policy permits otherwise.
- `[build] target` selects the ABI and target runtime. It must not silently
  fall back to the host target.
- `[profile.*]` contains compiler, linker, debug, optimization, and LTO
  settings. The active profile is `debug` unless explicitly selected.
- `[external-linking.<name>]` declares only link inputs for symbols that the VEX
  compiler cannot resolve from the project source graph, for example symbols
  declared with `@extern`. It is not used for ordinary VEX imports.

There is intentionally no `[dependencies]` or `[dependencies.local]` table in
this model. Packages are discovered from `<project-root>/packages/`, and each
package's own `vexbuild.toml` declares whether its artifact is source, static,
shared, or external-linking material.

Unknown keys, invalid enum values, duplicate external-linking names, and malformed
paths are manifest errors. `vexb` must report the manifest file and key that
caused the error.

## 14.4 Executables, static libraries, and shared libraries

### Executable

An executable has exactly one entry module. The entry module must provide the
program entry point. Additional compilation roots may be listed in
`[build].scripts`. Imports reachable from the entry and scripts are discovered
automatically, but unrelated VEX files are never selected.

### Static library

A static library has no entry point. `entry` must be absent. Its implementation
roots must be listed in `[build].scripts`; `vexb` follows imports from those
roots and creates a VEX static archive. A later executable or shared-library
build links that archive and supplies the final entry point itself.

### Shared library

A shared library has no executable entry point. `entry` must be absent. Its
implementation roots are listed in `[build].scripts`; it compiles those roots
and their imports, links a shared artifact, and records its ABI,
target, exported symbols, and runtime requirements. A shared library must not
be treated as an executable simply because it contains a function named
`main`.

### Executable with shared packages

An executable may use shared packages in the same build. The root manifest
remains an executable manifest, while each shared package has its own manifest:

```text
project/
  vexbuild.toml                 # type = executable
  src/main.vex
  packages/
    graphics/
      vexbuild.toml             # type = shared
      graphics.vex
      lib/libgraphics.vxd       # optional prebuilt artifact
```

The build sequence is:

1. VEXB reads the root project manifest and all package manifests below the
   project-root `packages/` directory.
2. A package with `type = "shared"` uses its precompiled artifact, or rebuilds
   its source into that shared artifact when requested.
3. The root executable is linked against the shared package through in-process
   LLD; its implementation is not copied into the executable as a static
   archive.
4. The shared package is copied to `dist/packages/<name>/lib/`, and the root
   executable receives an `$ORIGIN/packages/<name>/lib` runtime path.
5. The default VEX runtime is handled separately and is staged under
   `dist/runtime/lib/` when it is shared.

This keeps package implementation code out of the executable. The package's
VEX source must still provide the import-visible declarations required by the
compiler; the package build artifact supplies the linked definitions. A
package that is intended to be compiled directly into the executable should
use `type = "source"` instead.

## 14.5 Source and import rules

VEX imports are handled by the compiler and are not manifest external-linking
entries.
`vexb` gives the compiler the project entry or source roots. The compiler
resolves imports, follows the reachable VEX source graph, and emits one object
per implementation module when a final link is requested. Import processing is
Java-style name/module resolution: it parses and validates declarations and
stores a module symbol view in a per-invocation cache; it never copies imported
declarations into the importing AST.

The source graph rules are:

1. An executable starts at its single `entry` and may add explicit roots in
   `[build].scripts`. A static or shared library has no entry and must list its
   implementation roots in `[build].scripts`. No directory scan selects VEX
   files, and imported source files are not listed manually merely because they
   are reachable.
2. Every canonical source file is resolved at most once per compilation
   session and compiled at most once per build plan.
3. Import resolution, visibility, and imported-module validation remain the
   compiler's responsibility and must use the existing VEX import rules.
4. An import cycle or unresolved VEX import is a compiler diagnostic, not an
   external-linking entry.
5. Generated source is compiled only when the compiler/project rules select it
   and it is placed under the build directory.
6. File and object ordering is deterministic for diagnostics and cache keys.

Therefore, this is valid without any manifest external-linking entry:

```text
main.vex -> import math.vex -> import vectors.vex
```

`vexb` resolves `main.vex`, `math.vex`, and `vectors.vex` through one cache,
then compiles each implementation module to a separate object and passes all
resulting objects to the in-process linker. `vexc -c main.vex` emits only
`main.o`; `vexc main.vex other.vex -o app` emits and links only the explicitly
requested roots. An imported implementation is not silently compiled by
`vexc`; `vexb` is the mode that expands an entry point into its reachable
implementation graph.

## 14.6 External-linking rules

`[external-linking.<name>]` is exclusively for symbols that remain unresolved after the
VEX source graph has been compiled, especially declarations marked `@extern`.
It is not a general package manager and must not be used to describe ordinary
VEX imports.

Each external-linking entry identifies a link artifact or native link input:

| Type | Build action | Link action |
| --- | --- | --- |
| `static` / `.vxa` | Do not compile | Add the archive to the LLD input plan |
| `shared` / `.vxd` | Do not compile | Link it and record runtime metadata |
| `native-static` | Do not compile | Add the native archive and search paths |
| `native-shared` | Do not compile | Add the shared library and runtime paths |

An entry may contain `artifact`, `library`, `library_paths`, `include`,
`symbols`, `target`, and `profile` constraints. Relative paths are resolved
relative to the manifest containing the entry. Include paths can help resolve
external declarations but never cause a source file to be compiled
automatically.

The external artifact must match the active target, ABI, profile constraints,
and library kind. Missing artifacts, incompatible architectures, and unresolved
symbols after linking are fatal errors. `vexb` must not silently search for an
unrelated system library or substitute a different target.

## 14.7 External-linking resolution

For every unresolved external symbol, `vexb` uses only the explicit
`[external-linking]` entries and the target runtime selected by the build
configuration:

1. Resolve the explicitly declared `artifact` or `library`.
2. Validate its target, ABI, kind, and profile metadata.
3. Add its search paths and link input to the in-process LLD plan.
4. Preserve runtime requirements for shared artifacts.
5. Report any remaining unresolved symbol with the source declaration and the
   external-linking entries that were considered.

There is no dependency graph or dependency-version resolution in this model.
VPM may download package directories, but VEXB only consumes package manifests
already present below the project root. If another VEX source file is
imported, the compiler compiles it; if a symbol is external, the manifest
explicitly supplies the artifact that defines it.

## 14.8 Build phases

Every invocation follows the same phases:

1. Load and parse the TOML manifest.
2. Validate the manifest and establish project root, target, profile, and
   output paths.
3. Ask `libvexcompiler` to resolve imports and compile the complete VEX source
   graph automatically.
4. Compute cache keys from source contents, compiler configuration, target,
   profile, external-linking identities, and VEX/LLVM versions.
5. Collect the generated object files and explicitly declared
   external-linking artifacts.
6. Assemble the link plan and link through `libvexlinker`.
7. Validate the output, write build metadata, and report every produced
   artifact and runtime requirement.

The phases are library operations inside the `vexb` process. A failed phase
must stop the build and preserve the diagnostic context; partial outputs must
not be reported as successful final artifacts.

## 14.9 Linking and runtime requirements

The linker input plan is explicit and inspectable:

```text
compiled objects
-> VEX static archives
-> native static archives
-> shared libraries
-> VEX runtime and compiler-rt builtins
-> target-required system libraries
```

The exact ordering is target-specific, but it is computed by
`libvexbuild`/`libvexlinker` and passed directly to LLD. A shared external
artifact is
not copied into an executable unless the manifest requests bundling. Its
runtime lookup policy, such as RPATH/RUNPATH or an install-relative location,
is recorded in build metadata and must be applied consistently for the target
platform.

`vexb` must distinguish compile-time include/module paths, link-time library
paths, and runtime library paths. Adding an include path must never implicitly
link a library, and adding a library path must never implicitly select an
unrelated system library.

## 14.10 Build directories, cache, and outputs

All intermediate files are under `[build].build_dir`:

```text
build/
  objects/<target>/<profile>/
  packages/<target>/<profile>/
  cache/
  metadata/
  bin/ or lib/
```

Object and artifact names are derived from canonical module/package identity,
not only the basename, so two modules with the same filename cannot collide.
The cache key includes the active target and profile. Changing an imported
source, external-linking entry, compiler option, target, or relevant LLVM/VEX
version invalidates
the affected cache entries.

The final output path is deterministic. `vexb` writes a build manifest beside
the output containing the target, profile, external-linking artifacts, link
inputs,
runtime requirements, and compiler/linker versions.

## 14.11 Required diagnostics and failure rules

`vexb` must fail clearly for:

- a missing `--conf`, unreadable TOML, or unknown manifest key;
- an executable without `entry`, or a library with an entry point;
- a missing source file, unresolved import, or import cycle;
- an undeclared external symbol or incompatible external-linking artifact;
- a missing target-specific artifact or compiler-rt runtime;
- duplicate outputs, conflicting package versions, or invalid ABI metadata;
- a link failure returned by the in-process LLD API.

Diagnostics must identify the project, manifest, module, target, and phase.
Successful output must never be claimed when compilation or linking was
skipped because an import or external symbol could not be resolved.

## 14.12 Implementation order for VEXB

The implementation should follow this order so each layer is testable:

1. Strict TOML schema and command-line validation.
2. Project root, profile, target, and output-path resolution.
3. Source discovery and deterministic import graph.
4. Explicit external-linking declarations and target validation.
5. Static/shared artifact selection and target validation.
6. Incremental compilation and cache keys.
7. In-process compiler and linker orchestration.
8. Runtime metadata, install layout, diagnostics, and integration tests.

The VEXB implementation now performs manifest loading, executable/static/shared
source selection, package artifact discovery, in-process linking, static
archive creation through LLVM, and `dist/` staging. Automatic import graph
compilation, incremental cache reuse, and complete external-symbol metadata
validation remain compiler/build-driver integration work and must be covered
by tests before the toolchain is considered production-complete.

# 15. VPM Package Manager and Project Packages

`vpm` is the VEX package manager. It manages package creation, package
metadata, local package installation, registry publication, and package
download into a project's `packages/` directory. It does not compile or link
VEX programs; that remains the responsibility of `vexb`.

## 15.1 Package directory layout

The project does not need a `packages/` directory before a package is
downloaded. VPM creates it automatically. After downloading packages, the
project layout is:

```text
project/
  vexbuild.toml
  stdlib/                 # VEX source modules only; no vexbuild.toml
  src/
packages/
  graphics/
    vexbuild.toml
    net.vex
    math.vex
    lib/
      libgraphics.vxd
  ssl/
    vexbuild.toml
    crypto.vex
    lib/
      libssl.vxa
stdlib/
  io.vex
  net.vex
dist/
  app/                     # root project output, when applicable
  packages/
    graphics/
      lib/libgraphics.vxd
    ssl/
      lib/libssl.vxa
```

`stdlib/` is an existing source directory beside `packages/`. It never needs
and must not contain `vexbuild.toml`; VEXB never builds it as a package. When
an import references a standard-library module, the compiler resolves the VEX
source from `<project-root>/stdlib` and checks its cached interface. It does not
emit an object for that imported source unless it is also explicitly listed as
a build script.
The C runtime, startup support, and precompiled VEX runtime are separate from
these VEX source files.

Runtime linking is enabled by default. VEXB locates the precompiled runtime
artifact from `[runtime].artifact` or the project-root/sysroot runtime search
locations, links it through in-process LLD, and stages a shared runtime under
`dist/runtime/lib`. To deliberately omit it, set:

```toml
[runtime]
use_runtime = false
```

Each package directory under `packages/` must contain `vexbuild.toml`:

```toml
[package]
name = "graphics"
version = "1.2.0"
type = "source" # source | static | shared | external-linking

[build]
scripts = ["src/lib.vex"]
artifact = "lib/libgraphics.vxd"
target = "x86_64-unknown-linux-gnu"
sysroot = "."

[external-linking.system_graphics]
# Only needed when this package exposes unresolved @extern symbols.
type = "shared"
artifact = "lib/libsystem_graphics.so"
```

Package `type` rules:

- `source`: VEXB compiles the package source and all compiler-resolved imports,
  producing the package artifact described by its manifest.
- `static`: VEXB uses the precompiled static artifact when present, or rebuilds
  the package source when its artifact is absent or `rebuild = true`.
- `shared`: VEXB uses the precompiled shared artifact when present, or rebuilds
  the package source, then stages it into `dist/packages/<name>/lib`.
- `external-linking`: the package exists only to provide explicit static,
  shared, or native link inputs for unresolved symbols.

## 15.2 VEXB package build behavior

When VEXB reads the root `vexbuild.toml`, it checks whether `packages/` exists.
If it does not exist, the project simply has no downloaded packages. If it
exists, each consumed child directory must contain its own `vexbuild.toml`;
there is no root dependency list to maintain.
A VEX import selects a source package through the compiler's normal import
rules; the imported package's source files are compiled automatically. No
imported source file is listed manually in the root `vexbuild.toml`.

The package-to-module mapping follows the VEX module rules:

```text
import std::net       -> stdlib/std/net.vex, then packages/std/net.vex
import ssl::crypto    -> packages/ssl/crypto.vex
import graphics::math -> packages/graphics/math.vex
```

The special `std` import namespace is searched in this exact order:

1. `<project>/stdlib/std/<module>.vex` (or the configured `stdlibPath`)
2. `<project>/packages/std/<module>.vex`

The package directory name is the first import path component for all other
components identify `.vex` files below that package directory. VEXB does not
require a package to be downloaded before the root project can be configured;
the import simply fails with a compiler diagnostic when the requested module
does not exist.

For every package, VEXB either consumes its declared precompiled artifact or
rebuilds its source in-process. It never executes a package builder process.
During every build VEXB creates `dist/`. For every shared package required by
the final executable or shared library, VEXB copies the exact target-matching
shared artifact to:

```text
dist/packages/<name>/lib/
```

The root executable, shared library, or static library is written to `dist/`
according to its output type. The staged package list, source paths, artifact
paths, target, and runtime lookup policy are written to build metadata.

Static packages are linked into the final artifact and are copied to
`dist/packages/<name>/lib/` when included in the distribution. Shared packages
are always staged there when required at runtime.

## 15.3 VPM commands and registry flow

The VPM command surface is:

```text
vpm create <package-dir>
vpm pack <package-dir> <output-dir>
vpm install <package-dir> <project-packages-dir>
vpm publish <package-dir> <registry>
vpm download <package-name> <registry> [project-root]
```

The package lifecycle is:

```text
create -> validate packages/<name>/vexbuild.toml -> pack -> publish to registry
                                             |
project packages/ <- download <- registry ---+
```

`vpm download <name> <registry>` uses the current directory as the project
root. `vpm download <name> <registry> <project-root>` uses the supplied root.
In both cases VPM creates `<project-root>/packages/` if it does not exist and
installs the package at `<project-root>/packages/<name>/`.

The registry transport is a separate VPM adapter. A local filesystem registry
is required for offline development and testing. A server registry uses the
same `vexbuild.toml` package manifest and artifact layout over an authenticated upload/download
protocol; it must preserve package name, version, target, type, checksum, and
metadata. VPM must never execute a downloaded package or invoke a compiler or
linker process while installing it.

## 15.4 Package identity and safety

A package is identified by name, semantic version, target, artifact type, and
content checksum. Installation is atomic: VPM stages into a temporary package
directory, validates the manifest and checksum, then moves it into
`packages/<name>`; the package manifest is always `packages/<name>/vexbuild.toml`.

VPM rejects path traversal, duplicate package names, malformed manifests,
unsupported package types, checksum mismatches, target mismatches, and package
artifacts outside the package root. VEXB rejects a package when its manifest
does not match the active target or when its required external symbols remain
unresolved.

## 15.5 VPM and VEXB boundary

VPM owns package storage and registry transport. VEXB owns source compilation,
artifact selection, external-linking, final linking, and `dist/` staging.
VPM may prepare `packages/`; it must not call VEXB as a subprocess. VEXB may
read package manifests and artifacts; it must not perform package uploads or
downloads during a build.
