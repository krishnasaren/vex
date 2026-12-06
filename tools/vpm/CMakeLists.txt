set(VPM_LIBRARY_SOURCES
  src/Cache.cpp
  src/HttpClient.cpp
  src/Installer.cpp
  src/Lockfile.cpp
  src/Manifest.cpp
  src/Registry.cpp
  src/Resolver.cpp
  src/VersionSpec.cpp
)

add_library(vpm_lib SHARED ${VPM_LIBRARY_SOURCES})
set_target_properties(vpm_lib PROPERTIES OUTPUT_NAME vpm VERSION ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR})
target_include_directories(vpm_lib PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(vpm_lib PUBLIC cxx_std_20)

add_executable(vpm src/main.cpp)
target_link_libraries(vpm PRIVATE vpm_lib)

target_include_directories(vpm PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_BINARY_DIR}/include
)
target_compile_features(vpm PRIVATE cxx_std_20)
