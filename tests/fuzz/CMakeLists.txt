
# VEX compiler fuzz testing
# Requires Clang and LLVM libFuzzer.

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "VEX fuzzing requires Clang")
endif()

# ---------------------------------------------------------
# Fuzzer targets and source files
# ---------------------------------------------------------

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
    message(FATAL_ERROR "Fuzzer target/source count mismatch")
endif()

# ---------------------------------------------------------
# Build fuzz executables
# ---------------------------------------------------------

foreach(FUZZ_TARGET FUZZ_SOURCE IN ZIP_LISTS
        VEX_FUZZ_TARGETS VEX_FUZZ_SOURCES)

    add_executable(${FUZZ_TARGET} ${FUZZ_SOURCE})

    target_link_libraries(${FUZZ_TARGET} PRIVATE
        vexcompiler
        vexcore
    )

    target_compile_features(${FUZZ_TARGET} PRIVATE cxx_std_20)

    target_compile_options(${FUZZ_TARGET} PRIVATE
        -fsanitize=fuzzer-no-link,address,undefined
        -fno-omit-frame-pointer
    )

    target_link_options(${FUZZ_TARGET} PRIVATE
        -fsanitize=fuzzer,address,undefined
    )

endforeach()
