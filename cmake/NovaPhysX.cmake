# NVIDIA PhysX 5 (CPU simulation only), built from source as part of the engine build.
#
# PhysX's GitHub repository also contains Omniverse, Blast and Flow; we only need its physx/
# folder (~32 MB), so instead of FetchContent cloning everything, a sparse, shallow clone of
# that folder at a pinned tag is made once into the build tree. PhysX 5.9's own CMake supports
# being used as a subproject: no packman, no CUDA, no Python needed for the libraries.
#
# Override the location with -DNOVA_PHYSX_SOURCE_DIR=<path to a PhysX checkout's physx folder>.

set(NOVA_PHYSX_TAG "110.3-omni-and-physx-5.9.1")
set(NOVA_PHYSX_REPOSITORY "https://github.com/NVIDIA-Omniverse/PhysX.git")
set(NOVA_PHYSX_CHECKOUT "${CMAKE_BINARY_DIR}/_deps/physx-${NOVA_PHYSX_TAG}")
set(NOVA_PHYSX_SOURCE_DIR "${NOVA_PHYSX_CHECKOUT}/physx" CACHE PATH "PhysX SDK 'physx' folder")

if(NOT EXISTS "${NOVA_PHYSX_SOURCE_DIR}/CMakeLists.txt")
    find_package(Git REQUIRED)
    message(STATUS "NOVA: fetching PhysX ${NOVA_PHYSX_TAG} (physx/ folder only)")
    file(REMOVE_RECURSE "${NOVA_PHYSX_CHECKOUT}")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" clone --quiet --filter=blob:none --sparse --depth 1
                --branch "${NOVA_PHYSX_TAG}" "${NOVA_PHYSX_REPOSITORY}" "${NOVA_PHYSX_CHECKOUT}"
        RESULT_VARIABLE clone_result)
    if(NOT clone_result EQUAL 0)
        message(FATAL_ERROR "Cloning PhysX failed (${clone_result}). Check network access to github.com.")
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${NOVA_PHYSX_CHECKOUT}" sparse-checkout set physx
        RESULT_VARIABLE sparse_result)
    if(NOT sparse_result EQUAL 0 OR NOT EXISTS "${NOVA_PHYSX_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "Checking out PhysX's physx/ folder failed (${sparse_result}).")
    endif()
endif()

# CPU-only static libraries with the dynamic CRT (/MD, /MDd), matching the rest of NOVA.
set(PX_GENERATE_GPU_PROJECTS OFF CACHE BOOL "" FORCE)
set(PX_GENERATE_STATIC_LIBRARIES ON CACHE BOOL "" FORCE)
set(PX_GENERATE_GPU_STATIC_LIBRARIES OFF CACHE BOOL "" FORCE)
set(NV_USE_STATIC_WINCRT OFF CACHE BOOL "" FORCE)
set(NV_USE_DEBUG_WINCRT ON CACHE BOOL "" FORCE)
set(PX_FLOAT_POINT_PRECISE_MATH OFF CACHE BOOL "" FORCE)
set(PX_BUILDSNIPPETS OFF CACHE BOOL "" FORCE)
set(PX_BUILDPVDRUNTIME OFF CACHE BOOL "" FORCE)

# PhysX is written for C++17 and builds with /WX; under our C++23 default, its enum arithmetic
# trips C++20 deprecation warnings (C5054/C5055). Compile it as NVIDIA does: C++17.
set(_nova_cxx_standard "${CMAKE_CXX_STANDARD}")
set(CMAKE_CXX_STANDARD 17)
add_subdirectory("${NOVA_PHYSX_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/physx-build" EXCLUDE_FROM_ALL SYSTEM)
set(CMAKE_CXX_STANDARD "${_nova_cxx_standard}")

if(NOT TARGET physx_lib)
    message(FATAL_ERROR "PhysX did not define the physx_lib target")
endif()

# Consumers of the static PhysX libraries must see PX_PHYSX_STATIC_LIB, or the PhysX headers
# declare the API as __declspec(dllimport). PhysX sets it only on its own targets.
target_compile_definitions(physx_lib INTERFACE PX_PHYSX_STATIC_LIB)
