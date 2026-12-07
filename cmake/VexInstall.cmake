# cmake/VexInstall.cmake — Install rules and release packaging
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(VEX_INSTALL_PREFIX "")

# ── Binaries ──────────────────────────────────────────────────────────────────
set(_vex_runtime_targets)
foreach(_target vexc vexl vexb vpm)
  if(TARGET ${_target})
    list(APPEND _vex_runtime_targets ${_target})
  endif()
endforeach()
if(_vex_runtime_targets)
  install(TARGETS ${_vex_runtime_targets}
    RUNTIME DESTINATION "bin")
endif()

set(_vex_library_targets)
foreach(_target vexcore vexcompiler vexlinker vexbuild vexruntime vpm_lib)
  if(TARGET ${_target})
    list(APPEND _vex_library_targets ${_target})
  endif()
endforeach()
if(_vex_library_targets)
  install(TARGETS ${_vex_library_targets}
    LIBRARY DESTINATION "lib"
    ARCHIVE DESTINATION "lib"
    RUNTIME DESTINATION "bin")
endif()

if(VEX_BUILD_RUNTIME)
  set(_vex_runtime_targets vex_rt)
  if(TARGET vex_crt_start)
    list(APPEND _vex_runtime_targets vex_crt_start)
  endif()
  install(TARGETS ${_vex_runtime_targets}
    LIBRARY DESTINATION "runtime"
    ARCHIVE DESTINATION "runtime")
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include/"
    DESTINATION "include/vex/rt")
endif()

# ── LLVM shared library bundling ──────────────────────────────────────────────
# Preserve the real SONAME symlink chain. ELF DT_NEEDED entries may refer to
# libLLVM-<major>.so.<abi>, not the unversioned development symlink.
if(_llvm_dylib)
  get_filename_component(_vex_llvm_lib_dir "${_llvm_dylib}" DIRECTORY)
  get_filename_component(_vex_llvm_lib_name "${_llvm_dylib}" NAME)
  # DIRECTORY installation preserves the unversioned and SONAME symlinks
  # alongside the real versioned shared object.
  install(DIRECTORY "${_vex_llvm_lib_dir}/" DESTINATION "lib"
    FILES_MATCHING PATTERN "${_vex_llvm_lib_name}*")
else()
  message(FATAL_ERROR "Cannot package LLVM: monolithic libLLVM was not found")
endif()

# ── Polly shared library bundling ─────────────────────────────────────────────
if(VEX_HAS_POLLY AND _polly_lib AND _polly_lib MATCHES "\\.a$")
  install(FILES "${_polly_lib}" DESTINATION "lib")
elseif(VEX_HAS_POLLY AND TARGET Polly)
  get_target_property(_vex_polly_type Polly TYPE)
  if(_vex_polly_type STREQUAL "SHARED_LIBRARY" OR
     _vex_polly_type STREQUAL "MODULE_LIBRARY")
    install(FILES "$<TARGET_FILE:Polly>" DESTINATION "lib")
  endif()
endif()

# Bundle LLVM/Polly shared-library dependencies shipped by the selected LLVM
# distribution. LLD itself is linked statically into libvexlinker.
if(VEX_LLVM_ROOT)
  set(_vex_llvm_lib_dir "${VEX_LLVM_ROOT}/lib")
else()
  set(_vex_llvm_lib_dir "${LLVM_LIBRARY_DIR}")
endif()
install(DIRECTORY "${_vex_llvm_lib_dir}/" DESTINATION "lib"
  FILES_MATCHING
    PATTERN "libPolly*.so*"
    PATTERN "libisl*.so*")

# ── Compiler-RT builtins ──────────────────────────────────────────────────────
if(VEX_COMPILER_RT_BUILTINS)
  install(FILES "${VEX_COMPILER_RT_BUILTINS}"
    DESTINATION "runtime/builtins"
  )
endif()
if(VEX_LIBUNWIND_ARCHIVE)
  # Install the normalized build-tree copy, not the original toolchain path.
  # This guarantees the distribution contains a real archive file even when
  # the system LLVM package exposes libunwind.a through a symlink.
  if(NOT EXISTS "${_vex_libunwind_copy}")
    message(FATAL_ERROR "VEX: staged LLVM libunwind archive is missing: ${_vex_libunwind_copy}")
  endif()
  install(FILES "${_vex_libunwind_copy}"
    DESTINATION "runtime/unwind"
    RENAME "libunwind.a"
  )
endif()

# ── Standard library (VEX source files) ──────────────────────────────────────
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/"
  DESTINATION "std"
  FILES_MATCHING PATTERN "*.vex"
)

# ── Headers ───────────────────────────────────────────────────────────────────
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/vex"
  DESTINATION "include"
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include/"
  DESTINATION "include"
)

# ── Docs ──────────────────────────────────────────────────────────────────────
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/"
  DESTINATION "docs"
  OPTIONAL
)

# ── Examples ──────────────────────────────────────────────────────────────────
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/examples/"
  DESTINATION "examples"
  OPTIONAL
)

# ── Metadata files ────────────────────────────────────────────────────────────
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
  "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
  "${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md"
  DESTINATION "."
)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
  DESTINATION "licenses" RENAME "VEX-LICENSE.txt")
install(FILES "${VEX_LLVM_ROOT}/share/llvm/LICENSE.TXT"
  DESTINATION "licenses" RENAME "LLVM-LICENSE.txt" OPTIONAL)
install(FILES
  "/usr/share/doc/llvm-22/copyright"
  DESTINATION "licenses" RENAME "LLVM-PACKAGE-COPYRIGHT.txt" OPTIONAL)
install(FILES
  "/usr/share/doc/liblld-22-dev/copyright"
  DESTINATION "licenses" RENAME "LLD-PACKAGE-COPYRIGHT.txt" OPTIONAL)
install(FILES
  "/usr/share/doc/libpolly-22-dev/copyright"
  DESTINATION "licenses" RENAME "POLLY-PACKAGE-COPYRIGHT.txt" OPTIONAL)
install(FILES
  "/usr/share/doc/libclang-rt-22-dev/copyright"
  DESTINATION "licenses" RENAME "COMPILER-RT-PACKAGE-COPYRIGHT.txt" OPTIONAL)
if(VEX_LLVM_SOURCE_DIR AND EXISTS "${VEX_LLVM_SOURCE_DIR}/LICENSE.TXT")
  install(FILES "${VEX_LLVM_SOURCE_DIR}/LICENSE.TXT"
    DESTINATION "licenses" RENAME "LLVM-LICENSE.txt")
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/VERSION"
  "VEX ${PROJECT_VERSION}\nLLVM ${LLVM_VERSION}\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/BUILD-INFO"
  "VEX_VERSION=${PROJECT_VERSION}\nLLVM_VERSION=${LLVM_VERSION}\n"
  "LLD_IN_PROCESS=ON\nPOLLY_ENABLED=${VEX_HAS_POLLY}\n"
  "VEX_RUNTIME_STATIC=runtime/libvexruntime.a\nVEX_RUNTIME_SHARED=lib/libvexruntime.so.1\n"
  "COMPILER_RT_BUILTINS=${VEX_COMPILER_RT_RELATIVE_PATH}\n"
  "LIBUNWIND_ARCHIVE=${VEX_LIBUNWIND_RELATIVE_PATH}\n"
  "TARGET=${VEX_TARGET_TRIPLE}\n")
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/VERSION"
  "${CMAKE_CURRENT_BINARY_DIR}/BUILD-INFO"
  DESTINATION ".")

# ── CPack for tarball creation ────────────────────────────────────────────────
set(CPACK_PACKAGE_NAME        "VEX")
set(CPACK_PACKAGE_VERSION     "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION "VEX Programming Language Compiler")
set(CPACK_GENERATOR           "TGZ")
set(CPACK_PACKAGE_FILE_NAME   "VEX-${PROJECT_VERSION}-linux-x86_64")
include(CPack)
