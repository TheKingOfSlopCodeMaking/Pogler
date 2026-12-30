# Third-party C/C++ dependencies, fetched from their official repositories at pinned tags.
#
# Versions are documented in Docs/Dependencies.md - update both places together.
# To build against a local checkout instead of downloading, set
#   -DFETCHCONTENT_SOURCE_DIR_<NAME>=<path>   (e.g. FETCHCONTENT_SOURCE_DIR_SDL3)
# To stop CMake from re-checking the remotes on every configure, set
#   -DFETCHCONTENT_UPDATES_DISCONNECTED=ON

include(FetchContent)

# --- SDL3: window creation and input -----------------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-3.4.22
    GIT_SHALLOW    TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)

# --- spdlog: logging (uses std::format, no bundled fmt) -----------------------------------
set(SPDLOG_USE_STD_FORMAT ON CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.17.0
    GIT_SHALLOW    TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)

# --- DirectX-Headers: current d3d12.h / d3dx12.h independent of the installed SDK ---------
set(DXHEADERS_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(DXHEADERS_BUILD_GOOGLE_TEST OFF CACHE BOOL "" FORCE)
set(DXHEADERS_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(DirectX-Headers
    GIT_REPOSITORY https://github.com/microsoft/DirectX-Headers.git
    GIT_TAG        v1.721.2
    GIT_SHALLOW    TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)

FetchContent_MakeAvailable(SDL3 spdlog DirectX-Headers)

# --- Dear ImGui (docking branch): the in-engine editor UI ------------------------------------
# No CMake project upstream: populate the sources and build the core plus the two backends we use.
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.93.1-docking
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui)
add_library(nova_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_demo.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp")
# DirectX-Headers' directx/ folder first, so the backend's <d3d12.h> is the same header the engine
# uses (both share the MIDL include guard; mixing versions in one program must not happen).
target_include_directories(nova_imgui SYSTEM PUBLIC
    "${directx-headers_SOURCE_DIR}/include/directx"
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends")
target_compile_definitions(nova_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(nova_imgui PUBLIC SDL3::SDL3-static d3d12 dxgi d3dcompiler)
set_target_properties(nova_imgui PROPERTIES FOLDER "ThirdParty")

# --- Tracy profiler (optional, -DNOVA_TRACY=ON): CPU zones and frame marks ----------------
# On demand: the client only collects data while a Tracy viewer (v0.15.x) is connected.
if(NOVA_TRACY)
    set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
    set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
    FetchContent_Declare(tracy
        GIT_REPOSITORY https://github.com/wolfpld/tracy.git
        GIT_TAG        v0.15.1
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(tracy)
    set_target_properties(TracyClient PROPERTIES FOLDER "ThirdParty")
endif()

# --- NVIDIA PhysX 5: rigid bodies, collision (see cmake/NovaPhysX.cmake) -------------------
include(NovaPhysX)

# --- NVIDIA DLSS: upscaling and frame generation, optional (see cmake/NovaDlss.cmake) ----------
include(NovaDlss)

# --- Catch2: unit tests --------------------------------------------------------------------
if(NOVA_BUILD_TESTS)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.16.1
        GIT_SHALLOW    TRUE
        SYSTEM
        EXCLUDE_FROM_ALL)

    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()
