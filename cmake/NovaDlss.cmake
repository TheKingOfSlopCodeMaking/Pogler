# NVIDIA DLSS (NGX SDK): the upscaler and frame generation. Closed source, under NVIDIA's own license
# (LICENSE.txt in the download); it is not part of this repository. Like PhysX, only the needed files of the
# official repository are fetched into the build tree, at a pinned tag (about 75 MB).
#
# Without it (-DNOVA_DLSS=OFF, or no network) the game builds and runs the same; its menu then says that DLSS
# is not available. Use a copy of your own with -DNOVA_DLSS_SOURCE_DIR=<path to a checkout of NVIDIA/DLSS>.

option(NOVA_DLSS "Build with NVIDIA DLSS (downloads NVIDIA's NGX SDK)" ON)

set(NOVA_DLSS_TAG "v310.9.16")
set(NOVA_DLSS_REPOSITORY "https://github.com/NVIDIA/DLSS.git")
set(NOVA_DLSS_CHECKOUT "${CMAKE_BINARY_DIR}/_deps/dlss-${NOVA_DLSS_TAG}")
set(NOVA_DLSS_SOURCE_DIR "${NOVA_DLSS_CHECKOUT}" CACHE PATH "Checkout of NVIDIA/DLSS")

# Everything the build uses; the last one is what an interrupted download would miss.
set(_nova_dlss_libs lib/Windows_x86_64/x64)
set(_nova_dlss_dlls lib/Windows_x86_64/rel)
set(_nova_dlss_files
    LICENSE.txt
    include/nvsdk_ngx.h
    ${_nova_dlss_libs}/nvsdk_ngx_d.lib
    ${_nova_dlss_libs}/nvsdk_ngx_d_dbg.lib
    ${_nova_dlss_dlls}/nvngx_dlssg.dll
    ${_nova_dlss_dlls}/nvngx_dlss.dll)

function(_nova_dlss_complete out_var)
    set(${out_var} TRUE PARENT_SCOPE)
    foreach(file IN LISTS _nova_dlss_files)
        if(NOT EXISTS "${NOVA_DLSS_SOURCE_DIR}/${file}")
            set(${out_var} FALSE PARENT_SCOPE)
        endif()
    endforeach()
endfunction()

add_library(nova_dlss INTERFACE)
set(NOVA_DLSS_RUNTIME_FILES "")
if(NOVA_DLSS)
    _nova_dlss_complete(_nova_dlss_there)
    if(NOT _nova_dlss_there AND NOVA_DLSS_SOURCE_DIR STREQUAL NOVA_DLSS_CHECKOUT)
        find_package(Git REQUIRED)
        message(STATUS "NOVA: fetching NVIDIA DLSS ${NOVA_DLSS_TAG}")
        file(REMOVE_RECURSE "${NOVA_DLSS_CHECKOUT}")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" clone --quiet --filter=blob:none --no-checkout --depth 1
                    --branch "${NOVA_DLSS_TAG}" "${NOVA_DLSS_REPOSITORY}" "${NOVA_DLSS_CHECKOUT}"
            RESULT_VARIABLE _nova_dlss_result)
        if(_nova_dlss_result EQUAL 0)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" -C "${NOVA_DLSS_CHECKOUT}" -c advice.detachedHead=false checkout --quiet HEAD --
                        include LICENSE.txt
                        ${_nova_dlss_libs}/nvsdk_ngx_d.lib ${_nova_dlss_libs}/nvsdk_ngx_d_dbg.lib
                        ${_nova_dlss_dlls}/nvngx_dlssg.dll ${_nova_dlss_dlls}/nvngx_dlss.dll)
        endif()
        _nova_dlss_complete(_nova_dlss_there)
    endif()

    if(_nova_dlss_there)
        message(STATUS "NOVA: with NVIDIA DLSS (${NOVA_DLSS_SOURCE_DIR})")
        target_compile_definitions(nova_dlss INTERFACE NOVA_DLSS=1)
        target_include_directories(nova_dlss SYSTEM INTERFACE "${NOVA_DLSS_SOURCE_DIR}/include")
        target_link_libraries(nova_dlss INTERFACE
            "${NOVA_DLSS_SOURCE_DIR}/${_nova_dlss_libs}/$<IF:$<CONFIG:Debug>,nvsdk_ngx_d_dbg.lib,nvsdk_ngx_d.lib>")
        set(NOVA_DLSS_RUNTIME_FILES
            "${NOVA_DLSS_SOURCE_DIR}/${_nova_dlss_dlls}/nvngx_dlss.dll"
            "${NOVA_DLSS_SOURCE_DIR}/${_nova_dlss_dlls}/nvngx_dlssg.dll")
        # NVIDIA's license goes where the libraries go.
        configure_file("${NOVA_DLSS_SOURCE_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/_deps/nvngx_LICENSE.txt" COPYONLY)
        list(APPEND NOVA_DLSS_RUNTIME_FILES "${CMAKE_BINARY_DIR}/_deps/nvngx_LICENSE.txt")
    else()
        message(WARNING "NVIDIA DLSS could not be fetched: building without it. "
                        "Configure again with network access to github.com, or see NOVA_DLSS_SOURCE_DIR.")
    endif()
endif()
if(NOT NOVA_DLSS_RUNTIME_FILES)
    target_compile_definitions(nova_dlss INTERFACE NOVA_DLSS=0)
endif()
