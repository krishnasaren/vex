
# VEX parser fuzzing with LLVM libFuzzer

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "VEX fuzz targets require Clang and libFuzzer")
endif()

add_executable(VexParserFuzz
    FuzzParser.cpp
)

target_link_libraries(VexParserFuzz PRIVATE
    vexcompiler
    vexcore
)

target_compile_features(VexParserFuzz PRIVATE cxx_std_20)

target_compile_options(VexParserFuzz PRIVATE
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-omit-frame-pointer
)

target_link_options(VexParserFuzz PRIVATE
    -fsanitize=fuzzer,address,undefined
)
