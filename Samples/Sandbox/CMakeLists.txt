add_executable(NovaSandbox main.cpp NovaSandbox.manifest)
target_link_libraries(NovaSandbox PRIVATE nova_runtime)
nova_enable_warnings(NovaSandbox)

# The sandbox loads compiled shaders from <bin>/shaders at startup.
add_dependencies(NovaSandbox nova_shaders)

set_target_properties(NovaSandbox PROPERTIES
    FOLDER "Samples"
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")

# DLSS (cmake/NovaDlss.cmake), if the build has it.
if(NOVA_DLSS_RUNTIME_FILES)
    add_custom_command(TARGET NovaSandbox POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${NOVA_DLSS_RUNTIME_FILES} "$<TARGET_FILE_DIR:NovaSandbox>"
        VERBATIM COMMAND_EXPAND_LISTS)
endif()

# The main menu's pictures, next to the executable like the shaders.
add_custom_command(TARGET NovaSandbox POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_SOURCE_DIR}/UI" "$<TARGET_FILE_DIR:NovaSandbox>/UI"
    VERBATIM)
