
# =============================================================================
# VEX compiler fuzz testing
#
# Build dedicated sanitizer-instrumented STATIC libraries.
# Never instrument or link the production shared libraries for fuzzing.
# =============================================================================

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "VEX fuzzing requires Clang. Configure with clang/clang++."
    )
endif()

if(NOT VEX_CORE_SOURCES OR NOT VEX_COMPILER_SOURCES OR NOT VEX_LINKER_SOURCES)
    message(FATAL_ERROR
        "VEX fuzzing requires VEX_CORE_SOURCES, VEX_COMPILER_SOURCES "
        "and VEX_LINKER_SOURCES from the root CMakeLists.txt."
    )
endif()

# Root CMakeLists.txt defines these paths relative to the repository root.
# This directory is tests/fuzz, so convert them before using add_library().
function(vex_make_absolute_sources output_var)
    set(_absolute_sources)

    foreach(_source IN LISTS ARGN)
        if(IS_ABSOLUTE "${_source}")
            list(APPEND _absolute_sources "${_source}")
        else()
            list(APPEND _absolute_sources
                "${PROJECT_SOURCE_DIR}/${_source}"
            )
        endif()

        if(NOT EXISTS "${PROJECT_SOURCE_DIR}/${_source}" AND
           NOT IS_ABSOLUTE "${_source}")
            message(FATAL_ERROR
                "VEX fuzz source does not exist: ${PROJECT_SOURCE_DIR}/${_source}"
            )
        endif()
    endforeach()

    set(${output_var} "${_absolute_sources}" PARENT_SCOPE)
endfunction()

vex_make_absolute_sources(VEX_FUZZ_CORE_SOURCES
    ${VEX_CORE_SOURCES}
)

vex_make_absolute_sources(VEX_FUZZ_COMPILER_SOURCES
    ${VEX_COMPILER_SOURCES}
)

vex_make_absolute_sources(VEX_FUZZ_LINKER_SOURCES
    ${VEX_LINKER_SOURCES}
)

set(VEX_FUZZ_COMPILE_OPTIONS
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-omit-frame-pointer
)

set(VEX_FUZZ_INCLUDE_DIRS
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_BINARY_DIR}/include"
    ${LLVM_INCLUDE_DIRS}
)

# -----------------------------------------------------------------------------
# Instrumented Core library
# -----------------------------------------------------------------------------

add_library(vexfuzzcore STATIC
    ${VEX_FUZZ_CORE_SOURCES}
)

target_include_directories(vexfuzzcore PUBLIC
    ${VEX_FUZZ_INCLUDE_DIRS}
)

target_compile_features(vexfuzzcore PUBLIC cxx_std_20)

target_compile_options(vexfuzzcore PRIVATE
    ${VEX_FUZZ_COMPILE_OPTIONS}
)

set_target_properties(vexfuzzcore PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# -----------------------------------------------------------------------------
# Instrumented Linker library
# -----------------------------------------------------------------------------

add_library(vexfuzzlinker STATIC
    ${VEX_FUZZ_LINKER_SOURCES}
)

target_include_directories(vexfuzzlinker PUBLIC
    ${VEX_FUZZ_INCLUDE_DIRS}
)

target_compile_features(vexfuzzlinker PUBLIC cxx_std_20)

target_compile_definitions(vexfuzzlinker PRIVATE
    VEX_HAS_LLD=1
    $<$<BOOL:${VEX_LLD_HAS_ELF}>:VEX_LLD_HAS_ELF=1>
    $<$<BOOL:${VEX_LLD_HAS_COFF}>:VEX_LLD_HAS_COFF=1>
    $<$<BOOL:${VEX_LLD_HAS_MACHO}>:VEX_LLD_HAS_MACHO=1>
    $<$<BOOL:${VEX_LLD_HAS_WASM}>:VEX_LLD_HAS_WASM=1>
    $<$<BOOL:${VEX_LLD_HAS_MINGW}>:VEX_LLD_HAS_MINGW=1>
)

target_compile_options(vexfuzzlinker PRIVATE
    ${VEX_FUZZ_COMPILE_OPTIONS}
)

target_link_libraries(vexfuzzlinker PUBLIC
    vexfuzzcore
    ${VEX_LLVM_LIBS}
    ${VEX_LLD_LIBS}
)

set_target_properties(vexfuzzlinker PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# -----------------------------------------------------------------------------
# Instrumented Compiler library
# -----------------------------------------------------------------------------

add_library(vexfuzzcompiler STATIC
    ${VEX_FUZZ_COMPILER_SOURCES}
)

target_include_directories(vexfuzzcompiler PUBLIC
    ${VEX_FUZZ_INCLUDE_DIRS}
)

target_compile_features(vexfuzzcompiler PUBLIC cxx_std_20)

target_compile_definitions(vexfuzzcompiler
    PUBLIC
        ${LLVM_DEFINITIONS}
        VEX_LLVM_VERSION_STRING="${LLVM_VERSION_MAJOR}"
    PRIVATE
        VEX_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        VEX_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        VEX_VERSION_PATCH=${PROJECT_VERSION_PATCH}
        $<$<BOOL:${VEX_HAS_POLLY}>:VEX_HAS_POLLY=1>
)

target_compile_options(vexfuzzcompiler PRIVATE
    ${VEX_FUZZ_COMPILE_OPTIONS}
)

target_link_libraries(vexfuzzcompiler PUBLIC
    vexfuzzcore
    vexfuzzlinker
    ${VEX_LLVM_LIBS}
)

set_target_properties(vexfuzzcompiler PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# -----------------------------------------------------------------------------
# Fuzzer targets
# -----------------------------------------------------------------------------

set(VEX_FUZZ_TARGETS
    VexLexerFuzz
    VexParserFuzz
    VexSemaFuzz
    VexCodeGenFuzz
)

set(VEX_FUZZ_SOURCES
    FuzzLexer.cpp
    FuzzParser.cpp
    FuzzSema.cpp
    FuzzCodeGen.cpp
)

list(LENGTH VEX_FUZZ_TARGETS TARGET_COUNT)
list(LENGTH VEX_FUZZ_SOURCES SOURCE_COUNT)

if(NOT TARGET_COUNT EQUAL SOURCE_COUNT)
    message(FATAL_ERROR "VEX fuzz target/source count mismatch.")
endif()

foreach(FUZZ_TARGET FUZZ_SOURCE IN ZIP_LISTS
        VEX_FUZZ_TARGETS VEX_FUZZ_SOURCES)

    add_executable(${FUZZ_TARGET}
        "${CMAKE_CURRENT_SOURCE_DIR}/${FUZZ_SOURCE}"
    )

    target_compile_features(${FUZZ_TARGET} PRIVATE cxx_std_20)

    target_compile_options(${FUZZ_TARGET} PRIVATE
        ${VEX_FUZZ_COMPILE_OPTIONS}
    )

    target_link_libraries(${FUZZ_TARGET} PRIVATE
        vexfuzzcompiler
    )

    target_link_options(${FUZZ_TARGET} PRIVATE
        -fsanitize=fuzzer,address,undefined
    )
endforeach()

message(STATUS
    "VEX fuzzing: dedicated instrumented static libraries enabled."
)
