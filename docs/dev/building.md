# Building VEX

## Supported build environment

The supported release build is Linux x86-64 using C++20, CMake 3.20 or newer,
Ninja, and a mutually compatible LLVM/LLD/Polly/Compiler-RT toolchain. VEX
requires LLVM 22 or newer. The LLVM, LLD, Polly, and Compiler-RT components
must come from the same LLVM installation and version.

On Ubuntu 24.04, install the toolchain packages:

```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build git \
  llvm-22 llvm-22-dev lld-22 liblld-22-dev \
  libpolly-22-dev libclang-rt-22-dev
```

## Configure and build

Find the package configuration files and target builtins archive:

```sh
LLVM_DIR=/usr/lib/llvm-22/lib/cmake/llvm
LLD_DIR=/usr/lib/llvm-22/lib/cmake/lld
Polly_DIR=/usr/lib/llvm-22/lib/cmake/polly
COMPILER_RT=/usr/lib/llvm-22/lib/clang/22/lib/linux/libclang_rt.builtins-x86_64.a

test -f "$LLVM_DIR/LLVMConfig.cmake"
test -f "$LLD_DIR/LLDConfig.cmake"
test -f "$Polly_DIR/PollyConfig.cmake"
test -f "$COMPILER_RT"

cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_DIR="$LLVM_DIR" \
  -DLLD_DIR="$LLD_DIR" \
  -DPolly_DIR="$Polly_DIR" \
  -DVEX_COMPILER_RT_BUILTINS="$COMPILER_RT" \
  -DVEX_ENABLE_POLLY=ON \
  -DVEX_BUILD_RUNTIME=ON \
  -DVEX_BUILD_TESTS=ON

cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Compiler-RT auto-discovery is architecture-aware. If the archive is installed
in a non-standard location, set `VEX_COMPILER_RT_BUILTINS` explicitly. VEX
does not substitute x86-64 builtins for another target.

## Build and install layout

The build tree stages the standard library and Compiler-RT archive beside the
build outputs. Installed tools resolve their resources relative to the
executable, so the installed distribution can be moved without rewriting
embedded build paths.

```sh
cmake --install build --prefix "$PWD/stage"
"$PWD/stage/bin/vexc" --resource-dir "$PWD/stage" --version
```

The `--resource-dir` option accepts the root of an installed VEX distribution.
Normally it is discovered automatically from the executable location.

## Target support

An LLVM backend alone does not make a target linkable. A target is usable for
final linking only when the matching LLD driver, VEX runtime, startup/CRT
objects, Compiler-RT builtins, sysroot, ABI libraries, and system libraries
are available. The current Linux release supplies the VEX x86-64 Linux startup
archive. Other targets must provide their own complete target resource set;
they must not reuse the host CRT or Compiler-RT archive.

## Polly

Polly is built as part of the LLVM toolchain and linked into the VEX compiler.
Use an optimizing level and the VEX option to enable it:

```sh
vexc -O3 --polly source.vex -o program
```

Project builds can enable the same pass through `[build]`:

```toml
[build]
optimization = "O3"
polly = true
```
