# Shared compiler settings for every NOVA target.
#
# nova_build_options is an INTERFACE target: linking it gives a target the C++23 standard,
# the Windows header hygiene defines and the NOVA configuration macros. Third-party code does
# not link it, so our /W4 /WX policy never applies to dependencies.

add_library(nova_build_options INTERFACE)

target_compile_features(nova_build_options INTERFACE cxx_std_23)

target_compile_definitions(nova_build_options INTERFACE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    UNICODE
    _UNICODE
    NOVA_DEBUG=$<IF:$<CONFIG:Debug>,1,0>
    NOVA_ENABLE_ASSERTS=$<IF:$<CONFIG:Release>,0,1>)

target_compile_options(nova_build_options INTERFACE
    /permissive-          # strict standard conformance
    /utf-8                # source and execution charset
    /Zc:__cplusplus       # report the real language version in __cplusplus
    /EHsc                 # standard C++ exception model (exceptions never cross the Rust ABI)
    /external:anglebrackets
    /external:W0)         # headers included with <> (SDK, third party) do not trip our warnings

# Strict warnings for first-party targets only.
function(nova_enable_warnings target)
    target_compile_options(${target} PRIVATE /W4 /WX)
endfunction()
