add_executable(vpm
  src/main.cpp
  src/Cache.cpp
  src/HttpClient.cpp
  src/Installer.cpp
  src/Lockfile.cpp
  src/Manifest.cpp
  src/Registry.cpp
  src/Resolver.cpp
  src/VersionSpec.cpp
)

target_include_directories(vpm PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_BINARY_DIR}/include
)
target_compile_features(vpm PRIVATE cxx_std_20)
