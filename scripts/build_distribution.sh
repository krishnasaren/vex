#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LLVM_SOURCE="${VEX_LLVM_SOURCE_DIR:-/home/kali/Desktop/llvm-src/llvm}"
LLVM_BUILD="${VEX_LLVM_BUILD_DIR:-${ROOT}/toolchain/llvm-build}"
LLVM_PREFIX="${VEX_LLVM_PREFIX:-${ROOT}/toolchain/llvm}"
VEX_BUILD="${VEX_BUILD_DIR:-${ROOT}/toolchain/vex-build}"
DIST_DIR="${VEX_DIST_DIR:-${ROOT}/dist}"
JOBS="${VEX_BUILD_JOBS:-1}"

if [[ ! -f "${LLVM_SOURCE}/CMakeLists.txt" ]]; then
  printf 'LLVM source tree not found: %s\n' "${LLVM_SOURCE}" >&2
  exit 1
fi

cmake -S "${LLVM_SOURCE}" -B "${LLVM_BUILD}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="${LLVM_PREFIX}" \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DBUILD_SHARED_LIBS=ON \
  -DLLVM_BUILD_LLVM_DYLIB=ON \
  -DLLVM_LINK_LLVM_DYLIB=OFF \
  -DLLVM_ENABLE_PROJECTS='clang;lld;polly' \
  -DLLVM_ENABLE_RUNTIMES=compiler-rt \
  -DLLVM_TARGETS_TO_BUILD=all \
  -DLLVM_BUILD_TESTS=OFF \
  -DLLVM_INCLUDE_TESTS=OFF \
  -DLLVM_INCLUDE_EXAMPLES=OFF \
  -DLLVM_INCLUDE_BENCHMARKS=OFF \
  -DLLVM_ENABLE_ASSERTIONS=OFF \
  -DLLVM_ENABLE_TERMINFO=ON \
  -DCOMPILER_RT_BUILD_BUILTINS=ON \
  -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON \
  -DCOMPILER_RT_BUILD_SANITIZERS=OFF \
  -DCOMPILER_RT_BUILD_XRAY=OFF \
  -DCOMPILER_RT_BUILD_LIBFUZZER=OFF \
  -DCOMPILER_RT_BUILD_PROFILE=OFF

cmake --build "${LLVM_BUILD}" --parallel "${JOBS}"
cmake --install "${LLVM_BUILD}"

LLVM_VERSION="$(sed -n 's/^set(LLVM_PACKAGE_VERSION \([0-9.]*\)).*/\1/p' "${LLVM_PREFIX}/lib/cmake/llvm/LLVMConfig.cmake" | head -1)"
if [[ -z "${LLVM_VERSION}" ]]; then
  LLVM_VERSION="17.0.6"
fi
LLVM_MAJOR="${LLVM_VERSION%%.*}"
BUILTINS="${LLVM_PREFIX}/lib/clang/${LLVM_MAJOR}/lib/x86_64-unknown-linux-gnu/libclang_rt.builtins.a"
if [[ ! -f "${BUILTINS}" ]]; then
  BUILTINS="$(find "${LLVM_PREFIX}/lib/clang/${LLVM_MAJOR}" -name libclang_rt.builtins.a -print -quit)"
fi
if [[ -z "${BUILTINS}" || ! -f "${BUILTINS}" ]]; then
  printf 'Compiler-RT builtins archive was not installed for the host target\n' >&2
  exit 1
fi

cmake -S "${ROOT}" -B "${VEX_BUILD}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DVEX_LLVM_ROOT="${LLVM_PREFIX}" \
  -DVEX_LLVM_SOURCE_DIR="$(dirname "${LLVM_SOURCE}")" \
  -DVEX_COMPILER_RT_BUILTINS="${BUILTINS}" \
  -DVEX_BUILD_SHARED_LIBS=ON \
  -DVEX_BUILD_STATIC_LIBS=OFF \
  -DVEX_ENABLE_POLLY=ON \
  -DVEX_BUILD_TESTS=ON \
  -DVEX_BUILD_TOOLS=ON

cmake --build "${VEX_BUILD}" --parallel "${JOBS}"
ctest --test-dir "${VEX_BUILD}" --output-on-failure --parallel "${JOBS}"
cmake --install "${VEX_BUILD}" --prefix "${DIST_DIR}"

printf '\nVEX distribution installed at %s\n' "${DIST_DIR}"
