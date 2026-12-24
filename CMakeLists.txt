cmake_minimum_required(VERSION 3.28)

project(NovaVoxelEngine
    VERSION 0.1.0
    DESCRIPTION "NOVA Voxel Engine - C++23 / Rust / Direct3D 12"
    LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "NOVA currently targets Windows 10/11 (Direct3D 12) only.")
endif()
if(NOT MSVC)
    message(FATAL_ERROR "NOVA requires the MSVC toolchain (Visual Studio 2022 17.10+ or Visual Studio 2026).")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Every executable lands in <build>/bin so shaders and the Rust library sit next to it.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

option(NOVA_BUILD_TESTS "Build the NOVA unit and integration tests" ON)
option(NOVA_BUILD_SAMPLES "Build the NOVA sample applications" ON)
option(NOVA_TRACY "Build with the Tracy profiler client (on demand: no cost until a viewer connects)" OFF)

# Release builds are handed out: keep the builder's folders (and so the Windows user name) out of
# them. __FILE__ and std::source_location in our code and the dependencies start at the project folder.
file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" NOVA_NATIVE_SOURCE_DIR)
add_compile_options("$<$<CONFIG:Release>:/d1trimfile:${NOVA_NATIVE_SOURCE_DIR}>")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(NovaCompilerOptions)
include(NovaDependencies)
include(NovaRust)
include(NovaShaders)

add_subdirectory(Shaders)
add_subdirectory(Engine)

if(NOVA_BUILD_SAMPLES)
    add_subdirectory(Samples/Sandbox)
endif()

if(NOVA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(Tests)
endif()
