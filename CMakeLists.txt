# =============================================================================
# VEX Compiler — Production Build System
# =============================================================================
cmake_minimum_required(VERSION 3.20)
project(VEX VERSION 1.0.0 LANGUAGES C CXX ASM)

# ── C++ standard ──────────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ── CMake module path ─────────────────────────────────────────────────────────
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ── Options ───────────────────────────────────────────────────────────────────
option(VEX_BUILD_TESTS       "Build test suite" ON)
option(VEX_BUILD_TOOLS       "Build auxiliary tools" OFF)
option(VEX_BUILD_VEXC        "Build the VEX compiler executable" ON)
option(VEX_BUILD_VEXL        "Build the standalone VEX linker executable" ON)
option(VEX_BUILD_VEXB        "Build the VEX project builder executable" ON)
option(VEX_BUILD_VPM        "Build the VEX package manager executable" ON)
option(VEX_BUILD_CORE        "Build libvexcore" ON)
option(VEX_BUILD_COMPILER    "Build libvexcompiler" ON)
option(VEX_BUILD_LINKER      "Build libvexlinker" ON)
option(VEX_BUILD_BUILDER     "Build libvexbuild" ON)
option(VEX_BUILD_RUNTIME     "Build VEX C runtime" ON)
option(VEX_ENABLE_POLLY      "Enable Polly optimizer" ON)
option(VEX_ENABLE_LTO        "Enable link-time optimization" OFF)
if(VEX_ENABLE_LTO)
  message(FATAL_ERROR "VEX LTO is not implemented: the current object pipeline emits native objects, not LTO bitcode")
endif()
option(VEX_BUILD_SHARED_LIBS "Build VEX libraries as shared libraries" ON)
option(VEX_BUILD_STATIC_LIBS "Build VEX libraries as static libraries" OFF)
option(VEX_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(VEX_USE_PREBUILT_LLVM "Use prebuilt LLVM from llvm-prebuilt/" OFF)
set(VEX_LLVM_ROOT "" CACHE PATH "LLVM installation root containing lib/cmake/llvm")
set(VEX_LLVM_SOURCE_DIR "" CACHE PATH "LLVM source root for license files and toolchain provenance")
set(VEX_COMPILER_RT_BUILTINS "" CACHE FILEPATH "Target-specific Compiler-RT builtins archive")
set(VEX_LIBUNWIND_ARCHIVE "" CACHE FILEPATH "Target-specific static LLVM libunwind archive")
set(VEX_TARGET_TRIPLE "" CACHE STRING "Target triple; empty means the host target")

if(NOT VEX_BUILD_SHARED_LIBS OR VEX_BUILD_STATIC_LIBS)
  message(FATAL_ERROR "VEX toolchain libraries must be shared; only the generated-program runtime is static")
endif()
set(VEX_LIBRARY_TYPE SHARED)

# ── Build-option dependency checks ────────────────────────────────────────────
if(VEX_BUILD_COMPILER AND NOT VEX_BUILD_CORE)
  message(FATAL_ERROR "VEX_BUILD_COMPILER requires VEX_BUILD_CORE=ON")
endif()
if(VEX_BUILD_LINKER AND NOT VEX_BUILD_CORE)
  message(FATAL_ERROR "VEX_BUILD_LINKER requires VEX_BUILD_CORE=ON")
endif()
if(VEX_BUILD_BUILDER AND (NOT VEX_BUILD_COMPILER OR NOT VEX_BUILD_LINKER))
  message(FATAL_ERROR "VEX_BUILD_BUILDER requires VEX_BUILD_COMPILER=ON and VEX_BUILD_LINKER=ON")
endif()
if(VEX_BUILD_VEXC AND NOT VEX_BUILD_COMPILER)
  message(FATAL_ERROR "VEX_BUILD_VEXC requires VEX_BUILD_COMPILER=ON")
endif()
if(VEX_BUILD_VEXL AND NOT VEX_BUILD_LINKER)
  message(FATAL_ERROR "VEX_BUILD_VEXL requires VEX_BUILD_LINKER=ON")
endif()
if(VEX_BUILD_VEXB AND NOT VEX_BUILD_BUILDER)
  message(FATAL_ERROR "VEX_BUILD_VEXB requires VEX_BUILD_BUILDER=ON")
endif()
if((VEX_BUILD_VEXC OR VEX_BUILD_VEXB) AND NOT VEX_BUILD_RUNTIME)
  message(FATAL_ERROR "vexc/vexb executable linking requires VEX_BUILD_RUNTIME=ON and its matching CRT")
endif()

if(VEX_BUILD_VEXC OR VEX_BUILD_VEXB)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
     NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    message(FATAL_ERROR
      "The current vexc/vexb release runtime is provisioned only for Linux x86-64")
  endif()
  if(VEX_TARGET_TRIPLE AND
     NOT VEX_TARGET_TRIPLE MATCHES "^(x86_64|amd64|AMD64).*-linux-gnu")
    message(FATAL_ERROR
      "The current bundled VEX CRT/runtime/Compiler-RT set supports only x86-64 Linux targets")
  endif()
endif()
if(NOT VEX_TARGET_TRIPLE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  set(VEX_TARGET_TRIPLE "x86_64-unknown-linux-gnu")
endif()

# ── LLVM discovery ────────────────────────────────────────────────────────────
# Priority: 1) caller-provided LLVM_DIR, 2) VEX_LLVM_ROOT, 3) repository prebuilt dir, 4) system LLVM.
if(NOT LLVM_DIR AND VEX_LLVM_ROOT)
  set(LLVM_DIR "${VEX_LLVM_ROOT}/lib/cmake/llvm")
elseif(NOT LLVM_DIR AND VEX_USE_PREBUILT_LLVM)
  set(_prebuilt "${CMAKE_CURRENT_SOURCE_DIR}/../llvm-prebuilt")
  if(EXISTS "${_prebuilt}/lib/cmake/llvm")
    set(LLVM_DIR "${_prebuilt}/lib/cmake/llvm")
  endif()
endif()

if(VEX_LLVM_ROOT)
  if(NOT LLD_DIR AND EXISTS "${VEX_LLVM_ROOT}/lib/cmake/lld")
    set(LLD_DIR "${VEX_LLVM_ROOT}/lib/cmake/lld")
  endif()
  if(NOT Polly_DIR AND EXISTS "${VEX_LLVM_ROOT}/lib/cmake/polly")
    set(Polly_DIR "${VEX_LLVM_ROOT}/lib/cmake/polly")
  endif()
endif()

# Some official LLVM binary archives export optional compression/XML link
# interfaces even when those third-party libraries were not shipped beside the
# archive.  Keep discovery self-contained: use the real packages when present,
# otherwise provide empty imported interfaces.  This is valid when VEX links
# the monolithic LLVM shared library and avoids making a build depend on a
# host package manager.
find_package(ZLIB QUIET)
if(NOT TARGET ZLIB::ZLIB)
  add_library(ZLIB::ZLIB INTERFACE IMPORTED)
endif()
find_package(LibXml2 QUIET)
if(NOT TARGET LibXml2::LibXml2)
  add_library(LibXml2::LibXml2 INTERFACE IMPORTED)
endif()
find_package(zstd QUIET)
if(NOT TARGET zstd::libzstd_shared)
  add_library(zstd::libzstd_shared INTERFACE IMPORTED)
endif()
if(NOT TARGET zstd::libzstd_static)
  add_library(zstd::libzstd_static INTERFACE IMPORTED)
endif()
find_library(VEX_TERMINFO_LIBRARY NAMES tinfo ncursesw ncurses)

find_package(LLVM REQUIRED CONFIG)
message(STATUS "VEX: Using LLVM ${LLVM_VERSION} from ${LLVM_DIR}")

# Verify LLVM ≥ 22
if(LLVM_VERSION_MAJOR LESS 22)
  message(FATAL_ERROR "VEX requires LLVM 22 or newer (found ${LLVM_VERSION})")
endif()

include(AddLLVM)
include(HandleLLVMOptions)

if(VEX_BUILD_LINKER OR VEX_BUILD_VEXL OR VEX_BUILD_VEXC OR VEX_BUILD_VEXB)
  find_package(LLD CONFIG REQUIRED)
endif()


# ── LLVM shared library strategy ──────────────────────────────────────────────
# VEX uses the monolithic LLVM shared library. Do not map LLVM components to
# static archives here: mixing those archives with libLLVM can register LLVM
# command-line options more than once.
find_library(_llvm_dylib
  NAMES "LLVM-${LLVM_VERSION_MAJOR}" "LLVM-${LLVM_VERSION}" LLVM
  PATHS "${LLVM_LIBRARY_DIR}"
  NO_DEFAULT_PATH
)

if(NOT _llvm_dylib)
  message(FATAL_ERROR
    "VEX requires the monolithic LLVM shared library (libLLVM). "
    "Build LLVM with LLVM_BUILD_LLVM_DYLIB=ON or provide a shared LLVM installation."
  )
endif()

set(VEX_LLVM_LIBS "${_llvm_dylib}")
if(VEX_TERMINFO_LIBRARY)
  list(APPEND VEX_LLVM_LIBS "${VEX_TERMINFO_LIBRARY}")
endif()

message(STATUS "VEX: Using monolithic LLVM shared library: ${_llvm_dylib}")

# LLD publishes static component targets. They are linked once into the shared
# libvexlinker; VEX executables then use that shared library and never launch
# an external linker process.
if(NOT TARGET lldCommon)
  message(FATAL_ERROR "LLD package was found, but target lldCommon is unavailable")
endif()

set(VEX_LLD_LIBS lldCommon)
set(VEX_LLD_DRIVER_DEFINITIONS)
foreach(_lld lldELF lldCOFF lldMachO lldWasm lldMinGW)
  if(TARGET ${_lld})
    list(APPEND VEX_LLD_LIBS ${_lld})
    if(_lld STREQUAL "lldELF")
      list(APPEND VEX_LLD_DRIVER_DEFINITIONS VEX_LLD_HAS_ELF=1)
    elseif(_lld STREQUAL "lldCOFF")
      list(APPEND VEX_LLD_DRIVER_DEFINITIONS VEX_LLD_HAS_COFF=1)
    elseif(_lld STREQUAL "lldMachO")
      list(APPEND VEX_LLD_DRIVER_DEFINITIONS VEX_LLD_HAS_MACHO=1)
    elseif(_lld STREQUAL "lldWasm")
      list(APPEND VEX_LLD_DRIVER_DEFINITIONS VEX_LLD_HAS_WASM=1)
    elseif(_lld STREQUAL "lldMinGW")
      list(APPEND VEX_LLD_DRIVER_DEFINITIONS VEX_LLD_HAS_MINGW=1)
    endif()
  endif()
endforeach()

if(NOT TARGET lldELF)
  message(FATAL_ERROR
    "LLD ELF backend target lldELF is required for the in-process VEX linker"
  )
endif()

message(STATUS "VEX: LLD targets: ${VEX_LLD_LIBS}")

# ── Polly ─────────────────────────────────────────────────────────────────────
set(VEX_HAS_POLLY OFF)
if(VEX_ENABLE_POLLY)
  find_package(Polly CONFIG REQUIRED)
  find_library(_polly_lib NAMES Polly LLVMPolly PATHS "${LLVM_LIBRARY_DIR}" NO_DEFAULT_PATH)
  if(TARGET Polly OR _polly_lib)
    set(VEX_HAS_POLLY ON)
    if(TARGET Polly)
      list(APPEND VEX_LLVM_LIBS Polly)
    elseif(_polly_lib)
      list(APPEND VEX_LLVM_LIBS "${_polly_lib}")
    endif()
    message(STATUS "VEX: Polly enabled")
  else()
    message(FATAL_ERROR "Polly was requested but LLVMPolly was not found")
  endif()
endif()

# ── Compiler-RT builtins ──────────────────────────────────────────────────────
if(NOT VEX_COMPILER_RT_BUILTINS)
  set(_rt_path "${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}/lib/linux")
  if(VEX_TARGET_TRIPLE)
    set(_vex_rt_target_hint "${VEX_TARGET_TRIPLE}")
  else()
    set(_vex_rt_target_hint "${CMAKE_SYSTEM_PROCESSOR}")
  endif()
  if(_vex_rt_target_hint MATCHES "aarch64|arm64")
    set(_rt_names clang_rt.builtins-aarch64)
  elseif(_vex_rt_target_hint MATCHES "riscv64")
    set(_rt_names clang_rt.builtins-riscv64)
  elseif(_vex_rt_target_hint MATCHES "x86_64|amd64|AMD64")
    set(_rt_names clang_rt.builtins-x86_64)
  else()
    set(_rt_names)
  endif()
  if(_rt_names)
    find_file(VEX_COMPILER_RT_BUILTINS NAMES ${_rt_names}
      PATHS "${_rt_path}" NO_DEFAULT_PATH)
  endif()
endif()
if(VEX_COMPILER_RT_BUILTINS)
  if(NOT EXISTS "${VEX_COMPILER_RT_BUILTINS}")
    message(FATAL_ERROR "VEX_COMPILER_RT_BUILTINS does not exist: ${VEX_COMPILER_RT_BUILTINS}")
  endif()
  get_filename_component(_vex_compiler_rt_name "${VEX_COMPILER_RT_BUILTINS}" NAME)
  set(_vex_compiler_rt_copy "${CMAKE_CURRENT_BINARY_DIR}/runtime/builtins/${_vex_compiler_rt_name}")
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime/builtins")
  configure_file("${VEX_COMPILER_RT_BUILTINS}" "${_vex_compiler_rt_copy}" COPYONLY)
  set(VEX_COMPILER_RT_RELATIVE_PATH "runtime/builtins/${_vex_compiler_rt_name}")
  message(STATUS "VEX: Compiler-RT builtins: ${VEX_COMPILER_RT_BUILTINS}")
else()
  if(VEX_BUILD_VEXC OR VEX_BUILD_VEXB)
    message(FATAL_ERROR
      "VEX: standalone vexc/vexb requires target Compiler-RT builtins; "
      "set -DVEX_COMPILER_RT_BUILTINS=/path/to/libclang_rt.builtins.a")
  endif()
  message(WARNING "VEX: target Compiler-RT builtins were not found")
endif()

# ── Static unwinder for fully static Linux executables ────────────────────────
if(VEX_BUILD_VEXC OR VEX_BUILD_VEXB)
  if(NOT VEX_LIBUNWIND_ARCHIVE)
    find_file(VEX_LIBUNWIND_ARCHIVE NAMES libunwind.a
      PATHS "${VEX_LLVM_ROOT}/lib" "${LLVM_LIBRARY_DIR}"
      NO_DEFAULT_PATH)
  endif()
  if(NOT VEX_LIBUNWIND_ARCHIVE OR NOT EXISTS "${VEX_LIBUNWIND_ARCHIVE}")
    message(FATAL_ERROR
      "VEX: static executable linking requires LLVM libunwind (libunwind.a); "
      "install the LLVM libunwind development package or set VEX_LIBUNWIND_ARCHIVE.")
  endif()
  set(_vex_libunwind_copy "${CMAKE_CURRENT_BINARY_DIR}/runtime/unwind/libunwind.a")
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime/unwind")
  configure_file("${VEX_LIBUNWIND_ARCHIVE}" "${_vex_libunwind_copy}" COPYONLY)
  set(VEX_LIBUNWIND_RELATIVE_PATH "runtime/unwind/libunwind.a")
endif()

# ── Version header ────────────────────────────────────────────────────────────
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VexVersion.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/include/vex/Core/VexVersion.h"
  @ONLY)

# ── RPATH configuration ───────────────────────────────────────────────────────
# Installed binaries find bundled libraries under <prefix>/lib.

# Installed binaries: locate bundled libraries.
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib;$ORIGIN")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH OFF)

# Build-tree binaries: locate libraries in the build tree.
set(CMAKE_BUILD_WITH_INSTALL_RPATH OFF)
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

# ── Source file lists ─────────────────────────────────────────────────────────

set(VEX_CORE_SOURCES
  src/Core/Assert.cpp
  src/Core/Platform.cpp
  src/Core/MemoryBuffer.cpp
  src/Core/SourceManager.cpp
  src/Core/DiagnosticIDs.cpp
  src/Core/DiagnosticEngine.cpp
  src/Core/DiagnosticConsumer.cpp
  src/Core/VexContext.cpp
)

set(VEX_LEXER_SOURCES
  src/Lexer/TokenKind.cpp
  src/Lexer/Lexer.cpp
)

set(VEX_PARSER_SOURCES
  src/Parser/Precedence.cpp
  src/Parser/Parser.cpp
  src/Parser/ParseDecl.cpp
  src/Parser/ParseStmt.cpp
  src/Parser/ParseExpr.cpp
  src/Parser/ParseType.cpp
  src/Parser/ParsePattern.cpp
  src/Parser/ParseImport.cpp
)

set(VEX_AST_SOURCES
  src/AST/ASTNode.cpp
  src/AST/Decl.cpp
  src/AST/Expr.cpp
  src/AST/Stmt.cpp
  src/AST/Type.cpp
  src/AST/TypeRepr.cpp
  src/AST/Pattern.cpp
  src/AST/Attribute.cpp
  src/AST/Decorator.cpp
  src/AST/ASTContext.cpp
  src/AST/ASTSerializer.cpp
  src/AST/Visibility.cpp
  src/AST/ASTDumper.cpp
  src/AST/ASTVisitor.cpp
)

set(VEX_SEMA_SOURCES
  src/Sema/Symbol.cpp
  src/Sema/SymbolTable.cpp
  src/Sema/SemaContext.cpp
  src/Sema/NameResolver.cpp
  src/Sema/NameLookup.cpp
  src/Sema/TypeChecker.cpp
  src/Sema/Types.cpp
  src/Sema/Check/Checker.cpp
  src/Sema/Check/CheckExpr.cpp
  src/Sema/Check/CheckCall.cpp
  src/Sema/Check/CheckStmt.cpp
  src/Sema/Check/CheckBuiltin.cpp
  src/Sema/Check/MoveCheck.cpp
  src/Sema/Check/CheckGeneric.cpp
  src/Sema/Check/CheckErr.cpp
  src/Sema/Check/CheckLambda.cpp
  src/Sema/TypeInference.cpp
  src/Sema/BorrowChecker.cpp
  src/Sema/MoveChecker.cpp
  src/Sema/LifetimeAnalysis.cpp
  src/Sema/LivenessAnalysis.cpp
  src/Sema/ControlFlowGraph.cpp
  src/Sema/OverloadResolver.cpp
  src/Sema/VisibilityChecker.cpp
  src/Sema/ExhaustivenessChecker.cpp
  src/Sema/MROResolver.cpp
  src/Sema/ComptimeEvaluator.cpp
  src/Sema/ConstantFolder.cpp
  src/Sema/DecoratorProcessor.cpp
  src/Sema/DeriveExpander.cpp
  src/Sema/FormatStringChecker.cpp
  src/Sema/OverflowChecker.cpp
  src/Sema/OrphanChecker.cpp
  src/Sema/OwnershipRegion.cpp
  src/Sema/ImplResolver.cpp
  src/Sema/TraitSolver.cpp
  src/Sema/Sema.cpp
)

set(VEX_IR_SOURCES
  src/IR/VexIR.cpp
  src/IR/IRType.cpp
  src/IR/IRBuilder.cpp
  src/IR/IRPassManager.cpp
  src/IR/IRVerifier.cpp
  src/IR/IRGen.cpp
  src/IR/LoweringContext.cpp
  src/IR/MatchLowering.cpp
  src/IR/AsyncLowering.cpp
  src/IR/ClosureLowering.cpp
  src/IR/DeferLowering.cpp
  src/IR/DropInserter.cpp
  src/IR/ErrorPropLowering.cpp
  src/IR/GeneratorLowering.cpp
  src/IR/MoveInserter.cpp
  src/IR/IRBlock.cpp
  src/IR/IRDumper.cpp
  src/IR/IRFunction.cpp
  src/IR/IRInstr.cpp
  src/IR/IRModule.cpp
  src/IR/IRValue.cpp
)

set(VEX_CODEGEN_SOURCES
  src/CodeGen/CodeGen.cpp
  src/CodeGen/Gen/Gen.cpp
  src/CodeGen/LLVMEmitter.cpp
  src/CodeGen/LLVMContext.cpp
  src/CodeGen/LLVMTypeMapper.cpp
  src/CodeGen/LLVMDebugInfo.cpp
  src/CodeGen/ExprEmitter.cpp
  src/CodeGen/StmtEmitter.cpp
  src/CodeGen/DeclEmitter.cpp
  src/CodeGen/TypeEmitter.cpp
  src/CodeGen/ConstantEmitter.cpp
  src/CodeGen/AtomicEmitter.cpp
  src/CodeGen/IntrinsicEmitter.cpp
  src/CodeGen/SIMDEmitter.cpp
  src/CodeGen/RTTIEmitter.cpp
  src/CodeGen/VTableEmitter.cpp
  src/CodeGen/Monomorphizer.cpp
  src/CodeGen/SpecRegistry.cpp
  src/CodeGen/StringPool.cpp
  src/CodeGen/TailCallOptimizer.cpp
  src/CodeGen/ABI.cpp
  src/CodeGen/SysVABI.cpp
  src/CodeGen/AAPCS64ABI.cpp
  src/CodeGen/Win64ABI.cpp
  src/CodeGen/WasmABI.cpp
)

set(VEX_MODULE_SOURCES
  src/Module/ImportResolver.cpp
  src/Module/ModuleLoader.cpp
  src/Module/ModuleCache.cpp
  src/Module/DependencyGraph.cpp
  src/Module/TopologicalSort.cpp
  src/Module/SelectiveImport.cpp
  src/Module/PackageResolver.cpp
  src/Module/TomlParser.cpp
  src/Module/VxlReader.cpp
  src/Module/VxlWriter.cpp
)

set(VEX_OPTIMIZER_SOURCES
  src/Optimizer/OptLevel.cpp
  src/Optimizer/Optimizer.cpp
  src/Optimizer/PassPipeline.cpp
  src/Optimizer/DeadCodeElim.cpp
  src/Optimizer/EscapeAnalysis.cpp
  src/Optimizer/InlinerPolicy.cpp
  src/Optimizer/LTOManager.cpp
  src/Optimizer/PGOInstrumentation.cpp
  src/Optimizer/PollyIntegration.cpp
)

set(VEX_LINKER_SOURCES
  src/Linker/VexLinker.cpp
  src/Linker/SymbolResolver.cpp
  src/Linker/ExportTable.cpp
  src/Linker/LibraryManager.cpp
  src/Linker/ObjectEmitter.cpp
  src/Linker/SharedLibEmitter.cpp
  src/Linker/WasmEmitter.cpp
)

set(VEX_BUILD_SOURCES
  src/Build/BuildDriver.cpp
)

set(VEX_DRIVER_SOURCES
  src/Driver/main.cpp
  src/Driver/Driver.cpp
  src/Driver/Compilation.cpp
  src/Driver/CompilationUnit.cpp
  src/Driver/Options.cpp
  src/Driver/TargetInfo.cpp
  src/Driver/IncrementalCache.cpp
)

# ── Library sources ───────────────────────────────────────────────────────────
set(VEX_COMPILER_SOURCES
  ${VEX_LEXER_SOURCES}
  ${VEX_PARSER_SOURCES}
  ${VEX_AST_SOURCES}
  ${VEX_SEMA_SOURCES}
  ${VEX_IR_SOURCES}
  ${VEX_CODEGEN_SOURCES}
  ${VEX_MODULE_SOURCES}
  ${VEX_OPTIMIZER_SOURCES}
  src/Driver/Driver.cpp
  src/Driver/Compilation.cpp
  src/Driver/CompilationUnit.cpp
  src/Driver/Options.cpp
  src/Driver/TargetInfo.cpp
  src/Driver/IncrementalCache.cpp
)

# ── Core library ──────────────────────────────────────────────────────────────
if(VEX_BUILD_CORE)
  add_library(vexcore ${VEX_LIBRARY_TYPE} ${VEX_CORE_SOURCES})
  set_target_properties(vexcore PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    OUTPUT_NAME vexcore
  )
  target_include_directories(vexcore PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
  )
  target_compile_features(vexcore PUBLIC cxx_std_20)
endif()

# ── In-process linker library ─────────────────────────────────────────────────
if(VEX_BUILD_LINKER)
  add_library(vexlinker ${VEX_LIBRARY_TYPE} ${VEX_LINKER_SOURCES})
  set_target_properties(vexlinker PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    OUTPUT_NAME vexlinker
  )
  target_include_directories(vexlinker PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
    ${LLVM_INCLUDE_DIRS}
  )
  target_link_libraries(vexlinker
    PUBLIC vexcore ${VEX_LLVM_LIBS} ${VEX_LLD_LIBS}
    PRIVATE ZLIB::ZLIB
  )
  target_compile_definitions(vexlinker PRIVATE VEX_HAS_LLD=1 ${VEX_LLD_DRIVER_DEFINITIONS})
  target_compile_features(vexlinker PUBLIC cxx_std_20)
endif()

# ── Compiler library ──────────────────────────────────────────────────────────
if(VEX_BUILD_COMPILER)
  add_library(vexcompiler ${VEX_LIBRARY_TYPE} ${VEX_COMPILER_SOURCES})
  set_target_properties(vexcompiler PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    OUTPUT_NAME vexcompiler
  )

  target_include_directories(vexcompiler PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
    ${LLVM_INCLUDE_DIRS}
  )

  target_compile_definitions(vexcompiler
    PUBLIC
      ${LLVM_DEFINITIONS}
      VEX_LLVM_VERSION_STRING="${LLVM_VERSION_MAJOR}"
    PRIVATE
      VEX_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
      VEX_VERSION_MINOR=${PROJECT_VERSION_MINOR}
      VEX_VERSION_PATCH=${PROJECT_VERSION_PATCH}
      $<$<BOOL:${VEX_HAS_POLLY}>:VEX_HAS_POLLY=1>
  )

  target_link_libraries(vexcompiler PUBLIC vexcore ${VEX_LLVM_LIBS})
  if(VEX_BUILD_LINKER)
    target_link_libraries(vexcompiler PUBLIC vexlinker)
  endif()

  target_compile_features(vexcompiler PUBLIC cxx_std_20)

  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vexcompiler PRIVATE
      -Wall -Wextra -Wshadow
      -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable
      -Wno-comment
      $<$<CONFIG:Release>:-O3 -DNDEBUG>
      $<$<CONFIG:Debug>:-O0 -g3>
    )
    if(VEX_WARNINGS_AS_ERRORS)
      target_compile_options(vexcompiler PRIVATE -Werror)
    endif()
  endif()
endif()

# ── Compiler executable ───────────────────────────────────────────────────────
if(VEX_BUILD_VEXC)
  add_executable(vexc src/Driver/main.cpp)
  target_link_libraries(vexc PRIVATE vexcompiler)
  target_include_directories(vexc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_BINARY_DIR}/include
    ${LLVM_INCLUDE_DIRS})
  target_compile_features(vexc PRIVATE cxx_std_20)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vexc PRIVATE -Wno-unused-parameter)
  endif()
endif()

# ── Standalone linker executable ──────────────────────────────────────────────
if(VEX_BUILD_VEXL)
  add_executable(vexl tools/vexl/src/main.cpp)
  target_link_libraries(vexl PRIVATE vexlinker)
  target_compile_features(vexl PRIVATE cxx_std_20)
endif()

# ── Project builder library and executable ────────────────────────────────────
if(VEX_BUILD_BUILDER)
  add_library(vexbuild ${VEX_LIBRARY_TYPE} ${VEX_BUILD_SOURCES})
  set_target_properties(vexbuild PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    OUTPUT_NAME vexbuild
  )
  target_include_directories(vexbuild PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
  )
  target_link_libraries(vexbuild PUBLIC vexcompiler vexlinker)
  target_compile_features(vexbuild PUBLIC cxx_std_20)
endif()

if(VEX_BUILD_VEXB)
  add_executable(vexb tools/vexb/src/main.cpp)
  target_link_libraries(vexb PRIVATE vexbuild)
  target_compile_features(vexb PRIVATE cxx_std_20)
endif()

# ── Package manager executable ───────────────────────────────────────────────
if(VEX_BUILD_VPM)
  add_subdirectory(tools/vpm)
endif()

# ── Runtime library ───────────────────────────────────────────────────────────
if(VEX_BUILD_RUNTIME)
  add_subdirectory(runtime)

  if((VEX_BUILD_VEXC OR VEX_BUILD_VEXB) AND NOT TARGET vex_crt_start)
    message(FATAL_ERROR
      "This build has no VEX CRT startup object for the selected host. "
      "vexc/vexb executable linking is currently supported only on Linux x86-64; "
      "disable those executables or add a target-matched CRT implementation.")
  endif()

  # Runtime resources are resolved relative to the executable's installation
  # prefix. Never bake build-machine absolute paths into released binaries.
  if(TARGET vexc AND TARGET vex_rt)
    target_compile_definitions(vexc PRIVATE
      VEX_DEFAULT_RUNTIME_ARCHIVE="runtime/libvexruntime.a"
    )
  endif()
  if(TARGET vexbuild AND TARGET vex_rt)
    target_compile_definitions(vexbuild PRIVATE
      VEX_DEFAULT_RUNTIME_ARCHIVE="runtime/libvexruntime.a"
    )
  endif()
  if(TARGET vexc AND TARGET vex_crt_start)
    target_compile_definitions(vexc PRIVATE
      VEX_DEFAULT_STARTUP_ARCHIVE="runtime/libvexcrt_start.a"
    )
  endif()
  if(TARGET vexbuild AND TARGET vex_crt_start)
    target_compile_definitions(vexbuild PRIVATE
      VEX_DEFAULT_STARTUP_ARCHIVE="runtime/libvexcrt_start.a"
    )
  endif()
endif()

if(VEX_LIBUNWIND_RELATIVE_PATH)
  if(TARGET vexc)
    target_compile_definitions(vexc PRIVATE
      VEX_DEFAULT_LIBUNWIND_ARCHIVE="${VEX_LIBUNWIND_RELATIVE_PATH}"
    )
  endif()
  if(TARGET vexbuild)
    target_compile_definitions(vexbuild PRIVATE
      VEX_DEFAULT_LIBUNWIND_ARCHIVE="${VEX_LIBUNWIND_RELATIVE_PATH}"
    )
  endif()
endif()

if(VEX_COMPILER_RT_RELATIVE_PATH)
  if(TARGET vexc)
    target_compile_definitions(vexc PRIVATE
      VEX_DEFAULT_COMPILER_RT_BUILTINS="${VEX_COMPILER_RT_RELATIVE_PATH}"
    )
  endif()
  if(TARGET vexbuild)
    target_compile_definitions(vexbuild PRIVATE
      VEX_DEFAULT_COMPILER_RT_BUILTINS="${VEX_COMPILER_RT_RELATIVE_PATH}"
    )
  endif()
endif()

# ── Tools ─────────────────────────────────────────────────────────────────────
if(VEX_BUILD_TOOLS)
  add_subdirectory(tools/vex-fmt)
  add_subdirectory(tools/vex-doc)
  add_subdirectory(tools/vex-lsp)
endif()

# ── Tests ─────────────────────────────────────────────────────────────────────
if(VEX_BUILD_TESTS)
  enable_testing()
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest
      GIT_REPOSITORY https://github.com/google/googletest.git
      GIT_TAG v1.14.0)
    FetchContent_MakeAvailable(googletest)
  endif()
  add_subdirectory(tests)
endif()

# ── Install rules ─────────────────────────────────────────────────────────────
include(GNUInstallDirs)
include(cmake/VexInstall.cmake)

# ── Summary ───────────────────────────────────────────────────────────────────
message(STATUS "")
message(STATUS "  ╔══════════════════════════════════════╗")
message(STATUS "  ║  VEX Compiler v${PROJECT_VERSION} build config  ║")
message(STATUS "  ╠══════════════════════════════════════╣")
message(STATUS "  ║  LLVM:       ${LLVM_VERSION}")
message(STATUS "  ║  LLD:        ${VEX_LLD_LIBS}")
message(STATUS "  ║  Polly:      ${VEX_HAS_POLLY}")
message(STATUS "  ║  Library:    ${VEX_LIBRARY_TYPE}")
message(STATUS "  ║  Runtime:    ${VEX_BUILD_RUNTIME}")
message(STATUS "  ║  Tests:      ${VEX_BUILD_TESTS}")
message(STATUS "  ║  Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "  ╚══════════════════════════════════════╝")
message(STATUS "")
