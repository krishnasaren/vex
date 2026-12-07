# VEX Runtime Library
project(vex_rt C CXX)

set(VEX_RUNTIME_SOURCES
  src/vex_alloc.c
  src/vex_panic.c
  src/vex_io.c
  src/vex_string.c
  src/vex_array.c
  src/vex_map.c
  src/vex_result.c
  src/vex_option.c
  src/vex_thread.c
  src/vex_time.c
  src/vex_math.c
  src/vex_process.c
  src/vex_fs.c
  src/vex_net.c
  src/vex_init.c
  src/vex_crt.c
)

# The VEX runtime is linked into generated executables by default. Keep it as
# an archive so vexc/vexb can produce self-contained Linux executables without
# a runtime libvexruntime.so dependency.
add_library(vex_rt STATIC ${VEX_RUNTIME_SOURCES})

if(VEX_BUILD_SHARED_LIBS)
# Shared runtime for dynamically linked VEX programs. The process CRT shim is
# intentionally excluded: it defines the executable entry wrapper, not a
# reusable shared-library ABI.
set(VEX_RUNTIME_SHARED_SOURCES ${VEX_RUNTIME_SOURCES})
list(REMOVE_ITEM VEX_RUNTIME_SHARED_SOURCES src/vex_crt.c)
add_library(vexruntime SHARED ${VEX_RUNTIME_SHARED_SOURCES})
target_include_directories(vexruntime
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
set_target_properties(vexruntime PROPERTIES
  VERSION 1.0.0
  SOVERSION 1
  OUTPUT_NAME vexruntime
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
)
target_compile_options(vexruntime PRIVATE
  -Wall -Wextra -Wno-unused-parameter
  $<$<CONFIG:Release>:-O2 -DNDEBUG>
  $<$<CONFIG:Debug>:-O0 -g3 -DVEX_DEBUG>
)
target_link_libraries(vexruntime PUBLIC pthread dl m)

endif()

# VEX-owned Linux x86-64 CRT archive. Keep this target platform-gated because
# the source uses ELF assembly and is intentionally not a Windows CRT.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
  add_library(vex_crt_start STATIC crt/linux_x86_64_start.S)
  set_target_properties(vex_crt_start PROPERTIES OUTPUT_NAME vexcrt_start)
endif()

target_include_directories(vex_rt
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

set_target_properties(vex_rt PROPERTIES
  OUTPUT_NAME vexruntime
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
)

target_compile_options(vex_rt PRIVATE
  -Wall -Wextra -Wno-unused-parameter
  $<$<CONFIG:Release>:-O2 -DNDEBUG>
  $<$<CONFIG:Debug>:-O0 -g3 -DVEX_DEBUG>
)

# Link pthread and dl for threading / dynamic loading
target_link_libraries(vex_rt PRIVATE pthread dl m)

