# Developer setup

VEX is developed in C++20 and uses LLVM 22 or newer. Keep LLVM, LLD, Polly, and
Compiler-RT from the same toolchain installation.

For the supported Linux release build, follow [building.md](building.md).
Configure with explicit `LLVM_DIR`, `LLD_DIR`, `Polly_DIR`, and
`VEX_COMPILER_RT_BUILTINS` values when the toolchain is not installed in the
standard LLVM prefix.

Use a separate build directory for each LLVM version, target triple, and
build configuration. Do not reuse a CMake cache after changing LLVM versions
or target toolchains.

Before proposing a release, run the complete CTest suite and the relocated
distribution checks documented in [release.md](release.md).
