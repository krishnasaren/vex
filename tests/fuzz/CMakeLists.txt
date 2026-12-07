
# =============================================================================
# VEX compiler fuzz testing
#
# Build dedicated sanitizer-instrumented STATIC libraries.
# Never instrument or link the production shared libraries for fuzzing.
# =============================================================================

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "VEX fuzzing requires Clang. "
        "Configure with clang/clang++."
    )
endif()

if(NOT VEX_CORE_SOURCES OR NOT VEX_COMPILER_SOURCES)
    message(FATAL_ERROR
        "VEX fuzzing requires VEX_CORE_SOURCES and VEX_COMPILER_SOURCES "
        "from the root CMakeLists.txt."
    )
endif()

if(NOT VEX_LINKER_SOURCES)
    message(FATAL_ERROR
        "VEX fuzzing requires VEX_LINKER_SOURCES."
    )
endif()

# -----------------------------------------------------------------------------
# Sanitizer configuration
# -----------------------------------------------------------------------------

set(VEX_FUZZ_COMPILE_OPTIONS
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-omit-frame-pointer
)

# -----------------------------------------------------------------------------
# Include directories
# -----------------------------------------------------------------------------

set(VEX_FUZZ_INCLUDE_DIRS
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_BINARY_DIR}/include"
    ${LLVM_INCLUDE_DIRS}
)

# -----------------------------------------------------------------------------
# Instrumented Core library
# -----------------------------------------------------------------------------

add_library(vexfuzzcore STATIC
    ${VEX_CORE_SOURCES}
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
    ${VEX_LINKER_SOURCES}
)

target_include_directories(vexfuzzlinker PUBLIC
    ${VEX_FUZZ_INCLUDE_DIRS}
)

target_compile_features(vexfuzzlinker PUBLIC cxx_std_20)

target_compile_definitions(vexfuzzlinker PRIVATE
    VEX_HAS_LLD=1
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
    ${VEX_COMPILER_SOURCES}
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
    message(FATAL_ERROR
        "VEX fuzz target/source count mismatch."
    )
endif()

foreach(FUZZ_TARGET FUZZ_SOURCE IN ZIP_LISTS
        VEX_FUZZ_TARGETS VEX_FUZZ_SOURCES)

    add_executable(${FUZZ_TARGET}
        ${FUZZ_SOURCE}
    )

    target_compile_features(${FUZZ_TARGET} PRIVATE
        cxx_std_20
    )

    target_compile_options(${FUZZ_TARGET} PRIVATE
        ${VEX_FUZZ_COMPILE_OPTIONS}
    )

    target_link_libraries(${FUZZ_TARGET} PRIVATE
        vexfuzzcompiler
    )

    # The fuzzer executable supplies the sanitizer runtimes.
    target_link_options(${FUZZ_TARGET} PRIVATE
        -fsanitize=fuzzer,address,undefined
    )

endforeach()

message(STATUS
    "VEX fuzzing: dedicated instrumented static libraries enabled."
)
