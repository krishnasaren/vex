```cmake
# VEX compiler fuzz testing
# Requires Clang and LLVM libFuzzer.

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "VEX fuzzing requires Clang")
endif()

# ---------------------------------------------------------
# Allow unresolved sanitizer symbols in instrumented shared
# libraries. The final fuzz executable supplies the runtimes.
# ---------------------------------------------------------

foreach(_target
    vexcore
    vexcompiler
    vexlinker
    vexbuild
    vexruntime
)
    if(TARGET ${_target})
        get_target_property(_target_type ${_target} TYPE)

        if(_target_type STREQUAL "SHARED_LIBRARY")
            target_link_options(${_target} PRIVATE
                "LINKER:--allow-shlib-undefined"
            )
        endif()
    endif()
endforeach()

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

foreach(TARGET SOURCE IN ZIP_LISTS
        VEX_FUZZ_TARGETS VEX_FUZZ_SOURCES)

    add_executable(${TARGET} ${SOURCE})

    target_link_libraries(${TARGET} PRIVATE
        vexcompiler
        vexcore
    )

    target_compile_features(${TARGET} PRIVATE cxx_std_20)

    target_compile_options(${TARGET} PRIVATE
        -fsanitize=fuzzer-no-link,address,undefined
        -fno-omit-frame-pointer
    )

    target_link_options(${TARGET} PRIVATE
        -fsanitize=fuzzer,address,undefined
    )

endforeach()
```
