# VEX release packaging

## Release contents

The Linux x86-64 release archive is a relocatable toolchain distribution:

- `bin/`: `vexc`, `vexl`, `vexb`, and `vpm`.
- `lib/`: VEX shared libraries (including `libvexruntime.so.1`), the monolithic LLVM shared library, and
  non-glibc shared-library dependencies required by the bundled LLVM/Polly
  toolchain.
- `runtime/`: the VEX static runtime, VEX Linux x86-64 CRT/startup archive,
  and the matching Compiler-RT builtins archive under `runtime/builtins/`.
- `std/`: VEX standard-library source modules.
- `include/`: public VEX and runtime headers.
- `docs/`, `licenses/`, and release metadata.

LLD is embedded in `libvexlinker` through the LLD component libraries. The
release does not require a separately installed `ld.lld` executable for VEX
linking. Polly is linked into the compiler toolchain and is activated by VEX's
`--polly` / manifest setting. Compiler-RT builtins are distributed as a
target-specific static archive.

## Host ABI boundary

The release bundles LLVM, LLD, Polly, Compiler-RT, VEX libraries, and the
non-glibc shared dependencies discovered by the release packaging step. It
does not redistribute glibc, the ELF dynamic loader, or the host kernel ABI.
The published Linux archive is built on Ubuntu 24.04 x86-64 and requires a
compatible Linux x86-64 userspace ABI. A portable static application still
depends on the target sysroot providing the required static system libraries.

Cross-compilation resources are target-specific. Never place host startup
objects or host Compiler-RT builtins in a cross-target package.

## Required release checks

The release workflow must:

1. Build against one consistent LLVM version, including LLD, Polly, and
   Compiler-RT.
2. Run the unit and integration test suites.
3. Install to a staging directory and bundle the non-glibc shared-library
   dependency closure.
4. Verify the presence of LLVM, embedded LLD, Polly, Compiler-RT, the VEX
   runtime, and the CRT/startup archive.
5. Inspect dynamic dependencies for unresolved libraries.
6. Extract the final archive into a different directory and run
   `vexc --version`, `vexl --version`, a compile/link/run smoke test, and a
   `vexb` project build/run smoke test.
7. Publish the archive with its SHA-256 checksum only after all checks pass.

A successful CMake build alone is not sufficient evidence that a release is
relocatable or complete.
