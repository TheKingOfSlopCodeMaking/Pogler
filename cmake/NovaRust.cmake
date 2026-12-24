# Builds the Rust workspace (Rust/) with Cargo and exposes it to CMake as `nova_rust`.
#
# The only crate that crosses into C++ is `nova_ffi` (a staticlib). Linking `nova_rust`
# gives a target the C header (nova_ffi.h), the static library and the Windows system
# libraries the Rust standard library needs.
#
# Cargo runs on every build; it is incremental, so a no-op build costs well under a second,
# and Ninja's restat keeps the C++ link step from re-running when the library is unchanged.

find_program(NOVA_CARGO_EXECUTABLE cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{USERPROFILE}/.cargo/bin"
    REQUIRED)

set(NOVA_RUST_DIR "${PROJECT_SOURCE_DIR}/Rust")
set(NOVA_RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/cargo")

# Debug -> Cargo "dev" profile (target/debug); every other configuration -> "release".
set(NOVA_RUST_PROFILE "$<IF:$<CONFIG:Debug>,dev,release>")
set(NOVA_RUST_PROFILE_DIR "$<IF:$<CONFIG:Debug>,debug,release>")
set(NOVA_RUST_FFI_LIB "${NOVA_RUST_TARGET_DIR}/${NOVA_RUST_PROFILE_DIR}/nova_ffi.lib")

# Panic messages name source files; without this they would carry the builder's home folder.
if(DEFINED ENV{CARGO_HOME})
    file(TO_NATIVE_PATH "$ENV{CARGO_HOME}" NOVA_CARGO_HOME)
else()
    file(TO_NATIVE_PATH "$ENV{USERPROFILE}/.cargo" NOVA_CARGO_HOME)
endif()
file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}" NOVA_RUST_SOURCE_ROOT)
string(ASCII 31 NOVA_FLAG_SEPARATOR) # CARGO_ENCODED_RUSTFLAGS: folders may contain spaces
set(NOVA_RUST_FLAGS
    "--remap-path-prefix=${NOVA_CARGO_HOME}=cargo${NOVA_FLAG_SEPARATOR}--remap-path-prefix=${NOVA_RUST_SOURCE_ROOT}=nova")

add_custom_target(nova_rust_build
    COMMAND "${CMAKE_COMMAND}" -E env "CARGO_ENCODED_RUSTFLAGS=${NOVA_RUST_FLAGS}"
            "${NOVA_CARGO_EXECUTABLE}" build
            --manifest-path "${NOVA_RUST_DIR}/Cargo.toml"
            --package nova_ffi
            --profile "${NOVA_RUST_PROFILE}"
            --target-dir "${NOVA_RUST_TARGET_DIR}"
    BYPRODUCTS "${NOVA_RUST_FFI_LIB}"
    WORKING_DIRECTORY "${NOVA_RUST_DIR}"
    COMMENT "Building Rust crates with Cargo"
    USES_TERMINAL
    VERBATIM)

add_library(nova_rust INTERFACE)
add_dependencies(nova_rust nova_rust_build)
target_include_directories(nova_rust INTERFACE "${NOVA_RUST_DIR}/nova_ffi/include")

# System libraries required by the Rust std staticlib on x86_64-pc-windows-msvc
# Regenerate this list after a toolchain upgrade with:
#   cargo rustc -p nova_ffi --crate-type staticlib -- --print native-static-libs
# (last checked with Rust 1.100.1).
target_link_libraries(nova_rust INTERFACE
    "${NOVA_RUST_FFI_LIB}"
    kernel32 ntdll userenv ws2_32 dbghelp synchronization)

# Rust always links the release CRT (msvcrt). Debug C++ builds use msvcrtd, so drop the
# conflicting default library there; the debug CRT provides every symbol Rust's std needs.
target_link_options(nova_rust INTERFACE $<$<CONFIG:Debug>:/NODEFAULTLIB:msvcrt.lib>)
