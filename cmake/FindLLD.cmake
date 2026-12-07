# Find the LLD libraries used by VEX's in-process linker.
#
# The ELF backend is mandatory for the current Linux release. Other drivers
# are optional and are exposed only when their imported CMake targets exist.

if(NOT LLVM_FOUND)
  find_package(LLVM QUIET CONFIG)
endif()

find_package(LLD QUIET CONFIG)

set(LLD_LIBRARIES)
set(LLD_FOUND FALSE)

if(TARGET lldCommon AND TARGET lldELF)
  set(LLD_FOUND TRUE)
  list(APPEND LLD_LIBRARIES lldCommon lldELF)

  foreach(_driver lldCOFF lldMachO lldWasm lldMinGW)
    if(TARGET ${_driver})
      list(APPEND LLD_LIBRARIES ${_driver})
    endif()
  endforeach()
endif()

find_path(LLD_INCLUDE_DIR
  NAMES lld/Common/Driver.h
  HINTS ${LLVM_INCLUDE_DIRS}
)

if(LLD_INCLUDE_DIR)
  set(LLD_INCLUDE_DIRS "${LLD_INCLUDE_DIR}")
else()
  set(LLD_FOUND FALSE)
endif()

if(LLD_FOUND)
  message(STATUS "VEX: LLD in-process libraries found: ${LLD_LIBRARIES}")
elseif(FindLLD_FIND_REQUIRED)
  message(FATAL_ERROR
    "VEX requires LLD CMake targets lldCommon and lldELF plus lld/Common/Driver.h")
else()
  message(STATUS "VEX: required in-process LLD libraries were not found")
endif()

mark_as_advanced(LLD_INCLUDE_DIR)
