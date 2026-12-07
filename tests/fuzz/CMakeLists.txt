
# VEX compiler fuzz testing
# Requires Clang and LLVM libFuzzer.

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "VEX fuzzing requires Clang")
endif()

set(VEX_FUZZ_TARGETS
    VexLexerFuzz
    VexParserFuzz
    VexSemaFuzz
    VexCodeGenFuzz
)

set(VEX_FUZZ_SOURCES
    VexLexerFuzz
    FuzzLexer.cpp

    VexParserFuzz
    FuzzParser.cpp

    VexSemaFuzz
    FuzzSema.cpp

    VexCodeGenFuzz
    FuzzCodeGen.cpp
)

foreach(TARGET SOURCE IN ZIP_LISTS
        VEX_FUZZ_TARGETS VEX_FUZZ_SOURCES)

    add_executable(${TARGET} ${SOURCE})

    target_link_libraries(${TARGET} PRIVATE
        vexcompiler
        vexcore
    )

    target_compile_features(${TARGET} PRIVATE
        cxx_std_20
    )

    target_compile_options(${TARGET} PRIVATE
        -fsanitize=fuzzer-no-link,address,undefined
        -fno-omit-frame-pointer
    )

    target_link_options(${TARGET} PRIVATE
        -fsanitize=fuzzer,address,undefined
    )

endforeach()
