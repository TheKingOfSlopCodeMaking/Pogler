# Dependencies

Versions were checked against the projects' release tags on 2026-12-21. C/C++ libraries are
fetched by CMake `FetchContent` from their official GitHub repositories at the tags below
(see [cmake/NovaDependencies.cmake](../cmake/NovaDependencies.cmake)); update both files together.

## In use (Phase 1)

| Dependency | Version | Purpose | How it is obtained |
|---|---|---|---|
| MSVC (Visual Studio 2026 Build Tools 18.x) | 14.52 toolset | C++23 compiler | Installed by you |
| Windows SDK | 10.0.26100.0 | DXGI, DirectXMath, `dxc.exe`, `d3d12.lib` | Visual Studio installer |
| CMake | 4.3 (bundled with VS); minimum 3.28 | Build system | Visual Studio "C++ CMake tools" |
| Ninja | bundled with VS | Build backend | Visual Studio "C++ CMake tools" |
| Rust | stable 1.100.1; minimum 1.85 (edition 2024) | Rust crates | rustup |
| SDL3 | 3.4.22 (`release-3.4.22`) | Window, input | FetchContent, static |
| spdlog | 1.17.0 | Logging (uses `std::format`) | FetchContent |
| DirectX-Headers | 1.721.2 | `d3d12.h`, `d3dx12.h` | FetchContent |
| Catch2 | 3.16.1 | C++ unit tests | FetchContent (tests only) |
| Dear ImGui | 1.93.1-docking | Editor UI (core + SDL3 and DX12 backends, built by our CMake) | FetchContent |
| DirectXMath | ships with the Windows SDK | Vector/matrix math | Windows SDK |
| DXC | ships with the Windows SDK | HLSL → DXIL (SM 6.x) | Windows SDK |
| Tracy Profiler (optional) | 0.15.1 | CPU zones and frame marks when built with `-DNOVA_TRACY=ON` (on demand: collects only while a Tracy 0.15.x viewer is connected) | FetchContent, only with `NOVA_TRACY=ON` |
| NVIDIA PhysX | 5.9.1 (`110.3-omni-and-physx-5.9.1`) | Rigid-body physics, collision | Sparse git clone of the `physx/` folder at configure time (cmake/NovaPhysX.cmake); CPU-only static libraries, C++17, /MD |
| NVIDIA DLSS (NGX SDK), optional | 310.9.16 (`v310.9.16`) | Upscaling, DLAA, frame generation | Partial git clone at configure time (cmake/NovaDlss.cmake): headers, static library, `nvngx_dlss.dll`, `nvngx_dlssg.dll`. Closed source under the NVIDIA RTX SDKs License: passed on only as part of the game, never in this repository |

| Rhai | 1.27 (exact versions in `Rust/Cargo.lock`) | Modelling scripts (`voxel_model`), MIT or Apache-2.0 | crates.io, fetched by Cargo |

Rhai and what it depends on are the only crates from crates.io. Noise (`world_generation`) and checksums
(`world_format`, FNV-1a) are implemented in-tree on purpose: a seed must produce the same terrain,
and a file the same bytes, regardless of third-party updates.

## Planned (verify the version when the phase starts)

| Dependency | Phase | Notes |
|---|---|---|
| D3D12 Agility SDK | 7 | Newer D3D12 runtime features (enhanced barriers, newer shader models) |

## Overriding downloads

- Use a local checkout: `-DFETCHCONTENT_SOURCE_DIR_SDL3=C:/src/SDL` (similarly `SPDLOG`,
  `DIRECTX-HEADERS`, `CATCH2`).
- Work offline after the first configure: `-DFETCHCONTENT_UPDATES_DISCONNECTED=ON`.
