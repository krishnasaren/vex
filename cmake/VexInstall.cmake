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
# Bundle the monolithic LLVM shared library used by this build.
find_library(_llvm_so
  NAMES "LLVM-${LLVM_VERSION_MAJOR}" "LLVM-${LLVM_VERSION}" LLVM
  PATHS "${LLVM_LIBRARY_DIR}" NO_DEFAULT_PATH)
if(_llvm_so)
  install(FILES "${_llvm_so}"
    DESTINATION "lib"
    RENAME "libLLVM-${LLVM_VERSION_MAJOR}.so.${LLVM_VERSION}"
  )
  install(CODE "file(CREATE_LINK libLLVM-${LLVM_VERSION_MAJOR}.so.${LLVM_VERSION} \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/libLLVM-${LLVM_VERSION_MAJOR}.so\" SYMBOLIC)")
endif()

# ── Polly shared library bundling ─────────────────────────────────────────────
if(VEX_HAS_POLLY AND _polly_lib)
  install(FILES "${_polly_lib}"
    DESTINATION "lib"
  )
endif()

if(VEX_LLVM_ROOT)
  file(GLOB _vex_llvm_shared_libraries
    "${VEX_LLVM_ROOT}/lib/libLLVM*.so*"
    "${VEX_LLVM_ROOT}/lib/libPolly*.so*"
    "${VEX_LLVM_ROOT}/lib/liblld*.so*"
    "${VEX_LLVM_ROOT}/lib/libLLD*.so*")
  if(_vex_llvm_shared_libraries)
    install(FILES ${_vex_llvm_shared_libraries} DESTINATION "lib")
  endif()
endif()

# ── Compiler-RT builtins ──────────────────────────────────────────────────────
if(VEX_COMPILER_RT_BUILTINS AND VEX_COMPILER_RT_INSTALL_NAME)
  install(FILES "${VEX_COMPILER_RT_BUILTINS}"
    DESTINATION "runtime/builtins"
    RENAME "${VEX_COMPILER_RT_INSTALL_NAME}"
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

if(VEX_LLVM_SOURCE_DIR AND EXISTS "${VEX_LLVM_SOURCE_DIR}/LICENSE.TXT")
  set(_vex_llvm_license "${VEX_LLVM_SOURCE_DIR}/LICENSE.TXT")
else()
  get_filename_component(_vex_llvm_prefix "${LLVM_LIBRARY_DIR}" DIRECTORY)
  find_file(_vex_llvm_license
    NAMES LICENSE.TXT copyright
    PATHS
      "${_vex_llvm_prefix}/share/llvm"
      "${_vex_llvm_prefix}/share/doc/llvm-${LLVM_VERSION_MAJOR}"
      "/usr/share/doc/llvm-${LLVM_VERSION_MAJOR}"
    NO_DEFAULT_PATH)
endif()

if(_vex_llvm_license)
  install(FILES "${_vex_llvm_license}"
    DESTINATION "licenses" RENAME "LLVM-LICENSE.txt")
else()
  message(WARNING "VEX release: LLVM license text was not found; set VEX_LLVM_SOURCE_DIR to provide it")
endif()
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/"
  DESTINATION "share/vex/stdlib"
  FILES_MATCHING PATTERN "*.vex")

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/VERSION"
  "VEX ${PROJECT_VERSION}\nLLVM ${LLVM_VERSION}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/VERSION" DESTINATION ".")

string(REPLACE ";" "," _vex_lld_component_names "${VEX_LLD_LIBS}")
if(VEX_TARGET_TRIPLE)
  set(_vex_release_target "${VEX_TARGET_TRIPLE}")
else()
  set(_vex_release_target "${CMAKE_SYSTEM_PROCESSOR}-unknown-${CMAKE_SYSTEM_NAME}")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/BUILD-INFO"
  "VEX_VERSION=${PROJECT_VERSION}\n"
  "LLVM_VERSION=${LLVM_VERSION}\n"
  "LLD_COMPONENTS=${_vex_lld_component_names}\n"
  "POLLY_ENABLED=${VEX_HAS_POLLY}\n"
  "COMPILER_RT_ARCHIVE=${VEX_COMPILER_RT_INSTALL_NAME}\n"
  "TARGET=${_vex_release_target}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/BUILD-INFO" DESTINATION ".")

# ── CPack for tarball creation ────────────────────────────────────────────────
set(CPACK_PACKAGE_NAME        "VEX")
set(CPACK_PACKAGE_VERSION     "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION "VEX Programming Language Compiler")
set(CPACK_GENERATOR           "TGZ")
set(CPACK_PACKAGE_FILE_NAME   "VEX-${PROJECT_VERSION}-linux-x86_64")
include(CPack)
