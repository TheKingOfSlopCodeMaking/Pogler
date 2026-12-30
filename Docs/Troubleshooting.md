# Troubleshooting

### "D3D12 debug layer requested but unavailable"
The Windows **Graphics Tools** optional feature is not installed. The engine keeps running
without validation. Install it (see [Building.md](Building.md)) to get D3D12 validation messages
in the log.

### "No GPU supporting Direct3D 12 feature level 12_0 was found"
Update the graphics driver. On laptops with two GPUs NOVA already asks DXGI for the
high-performance GPU. To run anyway, use `--warp` (CPU rendering; slow).

### DLSS or frame generation is grey in the menu
The menu says why. DLSS needs a GeForce RTX card and a current driver; frame generation an RTX 40 or 50 and
*Settings → System → Display → Graphics → Hardware-accelerated GPU scheduling* switched on (restart Windows).
"This build of the game was made without DLSS": the SDK was not downloaded, run `Tools\build.ps1` again with network
access. `nvngx_dlss.dll` and `nvngx_dlssg.dll` must lie next to the program. `nova.log` has a line "DLSS: ..." with
NVIDIA's result codes.

### HDR is grey in the menu
Windows must show HDR on that screen: *Settings → System → Display → Use HDR*, or Win+Alt+B. The menu notices it at once.

### "Cannot open shader '...\shaders\DebugScene.vs.cso'"
The executable was copied without its `shaders` folder, or the `nova_shaders` target was not
built. Rebuild with `.\Tools\build.ps1` and run the executable from `build\<config>\bin`.

### "Rust library ABI version X does not match" / "voxel size ... does not match"
The C++ code and the Rust library were built from different sources. Rebuild everything:
`.\Tools\build.ps1 -Clean`. If you changed an FFI signature, update both
`Rust/nova_ffi/src/lib.rs` and `Rust/nova_ffi/include/nova_ffi.h` and bump
`NOVA_FFI_ABI_VERSION`.

### Linker errors `unresolved external symbol __imp_...` from `nova_ffi.lib`
A Rust toolchain upgrade added a system library to `std`'s requirements. Print the current
list and update `cmake/NovaRust.cmake`:
```powershell
cargo rustc --manifest-path Rust\Cargo.toml -p nova_ffi --crate-type staticlib -- --print native-static-libs
```

### `cl.exe`, `cmake`, `ninja` or `cargo` not found
Use `.\Tools\build.ps1`, which loads the MSVC environment itself, or open a
*Developer PowerShell for VS*. `cargo` is expected in `%USERPROFILE%\.cargo\bin`.

### CMake cannot download dependencies
Check network access to github.com, or point CMake at local checkouts
(`-DFETCHCONTENT_SOURCE_DIR_<NAME>=...`, see [Dependencies.md](Dependencies.md)).

### Changing presets or compilers gives odd CMake errors
Delete the build directory for that configuration (`.\Tools\build.ps1 -Clean`).

### "Loading world ... failed: NOVA_STATUS_CORRUPT_DATA" (or IO_ERROR / UNSUPPORTED_VERSION)
The world file failed validation (see [WorldFormat.md](WorldFormat.md)) and was not loaded. Move or
delete it to start fresh, or point `--world` at another file. Saves are written atomically, so a
crash during F5 leaves the previous save intact (a stray `world.nova.tmp` can be deleted).

### Where are the logs?
Console output, the debugger output window, and `build\<config>\bin\nova.log` (overwritten
on each run).
