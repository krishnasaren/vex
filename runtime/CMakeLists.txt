
# VEX Runtime
#
# vex_rt       — static runtime archive
# vexruntime   — optional shared runtime
# vex_crt_start — Linux x86-64 entry-point archive
#
# The runtime is not a libc implementation. Platform system libraries
# remain explicit link dependencies until a separate VEX libc exists.

find_package(Threads REQUIRED)

set(VEX_RUNTIME_SOURCES
    src/vex_alloc.c
    src/vex_panic.c
    src/vex_io.c
    src/vex_string.c
    src/vex_strrc.c
    src/vex_strops.c
    src/vex_closure.c
    src/vex_table.c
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

set(VEX_RUNTIME_INCLUDE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

function(vex_configure_runtime_target target)
    target_include_directories(${target}
        PUBLIC
            $<BUILD_INTERFACE:${VEX_RUNTIME_INCLUDE_DIR}>
            $<INSTALL_INTERFACE:include>
    )

    set_target_properties(${target} PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED YES
        C_EXTENSIONS YES
        POSITION_INDEPENDENT_CODE YES
    )

    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
        )
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wno-unused-parameter
            $<$<CONFIG:Release>:-O2>
            $<$<CONFIG:Debug>:-O0;-g3;-DVEX_DEBUG>
        )
    endif()

    target_link_libraries(${target}
        PUBLIC
            Threads::Threads
    )

    if(CMAKE_DL_LIBS)
        target_link_libraries(${target} PUBLIC ${CMAKE_DL_LIBS})
    endif()

    if(UNIX AND NOT APPLE)
        target_link_libraries(${target} PUBLIC m)
    endif()
endfunction()

# Static runtime archive.
add_library(vex_rt STATIC
    ${VEX_RUNTIME_SOURCES}
)

set_target_properties(vex_rt PROPERTIES
    OUTPUT_NAME vexruntime
)

vex_configure_runtime_target(vex_rt)

# Optional shared runtime.
if(VEX_BUILD_SHARED_LIBS)
    set(VEX_RUNTIME_SHARED_SOURCES
        ${VEX_RUNTIME_SOURCES}
    )

    # Executable CRT wrapper must not be part of a shared runtime.
    list(REMOVE_ITEM
        VEX_RUNTIME_SHARED_SOURCES
        src/vex_crt.c
    )

    add_library(vexruntime SHARED
        ${VEX_RUNTIME_SHARED_SOURCES}
    )

    set_target_properties(vexruntime PROPERTIES
        VERSION 1.0.0
        SOVERSION 1
        OUTPUT_NAME vexruntime
    )

    vex_configure_runtime_target(vexruntime)
endif()

# Linux x86-64 startup object archive.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")

    add_library(vex_crt_start STATIC
        crt/linux_x86_64_start.S
    )

    set_target_properties(vex_crt_start PROPERTIES
        OUTPUT_NAME vexcrt_start
        POSITION_INDEPENDENT_CODE OFF
    )

    target_include_directories(vex_crt_start
        PUBLIC
            $<BUILD_INTERFACE:${VEX_RUNTIME_INCLUDE_DIR}>
            $<INSTALL_INTERFACE:include>
    )
endif()
