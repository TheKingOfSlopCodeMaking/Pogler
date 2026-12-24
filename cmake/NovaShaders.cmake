# HLSL compilation with DXC (DXIL, Shader Model 6.x).
#
# Compiled shaders (.cso) are written to <build>/bin/shaders, next to the executables,
# and loaded at runtime. That keeps the door open for shader hot reload later.

set(NOVA_SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin/shaders")

# Locate dxc.exe: prefer the Windows SDK the compiler environment points at.
set(_nova_dxc_hints "")
if(DEFINED ENV{WindowsSdkVerBinPath})
    file(TO_CMAKE_PATH "$ENV{WindowsSdkVerBinPath}" _nova_sdk_bin)
    list(APPEND _nova_dxc_hints "${_nova_sdk_bin}/x64")
endif()
file(GLOB _nova_sdk_bins LIST_DIRECTORIES TRUE "C:/Program Files (x86)/Windows Kits/10/bin/10.*/x64")
list(SORT _nova_sdk_bins COMPARE NATURAL ORDER DESCENDING)
list(APPEND _nova_dxc_hints ${_nova_sdk_bins})

find_program(NOVA_DXC_EXECUTABLE dxc HINTS ${_nova_dxc_hints} NO_DEFAULT_PATH)
if(NOT NOVA_DXC_EXECUTABLE)
    find_program(NOVA_DXC_EXECUTABLE dxc REQUIRED)
endif()
message(STATUS "NOVA: using DXC at ${NOVA_DXC_EXECUTABLE}")

# nova_compile_shader(<out_var> SOURCE <file> ENTRY <name> PROFILE <vs_6_0|ps_6_0|...>
#                     OUTPUT <name-without-extension> [DEPENDS <files...>] [DEFINES <NAME=VALUE...>])
# Appends the produced .cso path to <out_var>.
function(nova_compile_shader out_var)
    cmake_parse_arguments(ARG "" "SOURCE;ENTRY;PROFILE;OUTPUT" "DEPENDS;DEFINES" ${ARGN})
    set(define_flags "")
    foreach(define IN LISTS ARG_DEFINES)
        list(APPEND define_flags -D "${define}")
    endforeach()
    foreach(required SOURCE ENTRY PROFILE OUTPUT)
        if(NOT ARG_${required})
            message(FATAL_ERROR "nova_compile_shader: ${required} is required")
        endif()
    endforeach()

    set(output "${NOVA_SHADER_OUTPUT_DIR}/${ARG_OUTPUT}.cso")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${NOVA_SHADER_OUTPUT_DIR}"
        COMMAND "${NOVA_DXC_EXECUTABLE}"
                -nologo
                -T "${ARG_PROFILE}"
                -E "${ARG_ENTRY}"
                -HV 2021
                -WX
                "$<IF:$<CONFIG:Debug>,-Od,-O3>"
                "$<IF:$<CONFIG:Debug>,-Zi,-Qstrip_debug>"
                "$<IF:$<CONFIG:Debug>,-Qembed_debug,-Qstrip_reflect>"
                -I "${PROJECT_SOURCE_DIR}/Shaders/HLSL"
                ${define_flags}
                -Fo "${output}"
                "${ARG_SOURCE}"
        DEPENDS "${ARG_SOURCE}" ${ARG_DEPENDS}
        COMMENT "HLSL ${ARG_OUTPUT} (${ARG_PROFILE})"
        VERBATIM)

    set(${out_var} ${${out_var}} "${output}" PARENT_SCOPE)
endfunction()
