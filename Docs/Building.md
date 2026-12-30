# Building NOVA

## Requirements

- Windows 10 (21H2+) or Windows 11, x64.
- A GPU with Direct3D 12 feature level 12_0 and Shader Model 6.0 (any DX12 GPU from roughly
  2016 on, with a current driver). Without one, run with `--warp` (software, slow).

## Install the tools

1. **Visual Studio 2022 (17.10 or newer) or 2026**, any edition, or the free **Build Tools**,
   with the workload **Desktop development with C++**, including:
   - MSVC v143+ x64/x86 build tools
   - Windows 11 SDK (10.0.22621 or newer; developed with 10.0.26100)
   - C++ CMake tools for Windows (provides CMake and Ninja)
2. **Rust** from <https://rustup.rs>, default toolchain `stable-x86_64-pc-windows-msvc`:
   ```powershell
   rustup default stable
   ```
3. **Git** (FetchContent clones dependencies with it).
4. Optional, recommended for development: the D3D12 debug layer. Settings → System →
   Optional features → Add a feature → **Graphics Tools**. Or, from an elevated PowerShell:
   ```powershell
   Add-WindowsCapability -Online -Name Tools.Graphics.DirectX~~~~0.0.1.0
   ```

## Build

From any PowerShell window in the repository root (the script loads the MSVC environment):

```powershell
.\Tools\build.ps1
```

| Command | Effect |
|---|---|
| `.\Tools\build.ps1` | Configure + build Debug into `build\debug` |
| `.\Tools\build.ps1 -Config Release` | Release into `build\release` |
| `.\Tools\build.ps1 -Test` | Build, then run every test (C++ and `cargo test`) |
| `.\Tools\build.ps1 -Run -RunArgs '--no-vsync'` | Build, then start the sandbox |
| `.\Tools\build.ps1 -Clean` | Delete `build\<config>` first |

The first configure downloads the dependencies, including the `physx/` folder of NVIDIA PhysX
(about 32 MB), and NVIDIA's DLSS SDK (about 75 MB), and the first build compiles PhysX from source (several
minutes). Later builds are incremental. Without DLSS: `cmake --preset release -DNOVA_DLSS=OFF`.

Manual equivalent, from a *Developer PowerShell for VS* (x64):

```powershell
cmake --preset debug
```
```powershell
cmake --build --preset debug
```
```powershell
ctest --preset debug
```

Visual Studio users can also open the folder directly; the IDE picks up `CMakePresets.json`.

## Output layout

```
build/<config>/
  bin/NovaSandbox.exe     sample application
  bin/NovaTests.exe       C++ tests (Catch2)
  bin/shaders/*.cso       compiled shaders, loaded at runtime
  bin/nova.log            log of the last sandbox run
  bin/settings.ini        what the player set in the game's menu (delete it for the defaults)
  bin/nvngx_dlss*.dll     NVIDIA DLSS; belong next to the program when it is passed on
  cargo/                  Cargo target directory for the engine build
```

## Running the sandbox

```powershell
.\build\debug\bin\NovaSandbox.exe --help
```

Controls: hold **right mouse button** to look · **W A S D** move · **Q / E** down / up ·
**Shift** boost · **mouse wheel** change speed · **V** toggle vsync · **T** ray-traced / shadow-map
shadows (DXR GPUs) · **N** day / night (the time runs there in about 5 seconds) · **F1** editor · **F5** save the world ·
**F11** or **Alt+Enter** full screen · **Esc** the menu (settings, quit).

Tools (aim with the crosshair in the middle of the screen): **left mouse** use the tool ·
**1** explosion · **2** laser (hold) · **3** builder (places concrete) · **4** water (hold, pours
water) · **R / F** bigger /
smaller radius. The window title shows the current tool, its radius and voxels destroyed.

Options: `--warp`, `--no-vsync`, `--debug-layer`, `--no-debug-layer`, `--gpu-validation`,
`--width N`, `--height N`, `--frames N` (exit after N frames, for smoke tests),
`--exit-after-load` (exit once the world is generated, meshed and uploaded; logs the load
time), `--workers N` (job system threads; 0 = hardware threads − 1), `--seed N` (world seed,
default 1337), `--view-radius N` (streaming radius in 0.8 m chunks, default 16),
`--model FILE` (open a model script or `.nvm` in the workshop, see [Modeling.md](Modeling.md)),
`--view NAME` (start at one of the model's views), `--place FILE X Z` (stand a model in the game
world, meters; may be given several times), `--time H` (time of day in the game world, 0 to 24,
default 12; it is not stored in the world file),
`--scene FILE` (a scene file, see [Modeling.md](Modeling.md); with a character it is played in third person),
`--menu` (the main menu first, from the files in `UI\` next to the executable; without them the game starts directly),
`--terrain` (the generated terrain world; started without any option, the program shows the menu and plays
`Scenes\hills.scene` if that file lies next to the executable, as in the playtest folders),
`--play "STEPS"` (scripted play in such a scene, then exit: `W+Shift 1.5` holds keys for seconds, keys are
`W A S D Shift Space LMB E wait` and, for the game's menu, `Esc Up Down Left Right Enter`, `look YAW PITCH` turns, `T` opens the chat, `say TEXT` says something there (also commands), `shot` saves a numbered picture beside `--screenshot`),
`--no-water` (leave the demo tank empty), `--no-rt` (never use DXR ray tracing), `--editor` (start with the editor visible), `--debug-view ssao|bloom|notaa` (show the SSAO or the
bloom alone, or turn TAA off), `--world FILE` (load if present, F5 saves there; default `saves\world.nova` next to the
executable), `--save-on-exit`, `--camera X Y Z YAW PITCH` (start camera; meters, degrees), `--blast X Y Z R` (explode at a point, meters, once the world has loaded; may be given several times), `--pour X Y Z R` (pour water at a point for 3 s), `--shoot-debris N` (3 s after the scripted explosions, N shots at the debris in view, every third with the laser), `--stress N` (N explosions on the demo structures, or all over the Parliament in that scene, 4 per second), `--stress-radius M` (their largest radius in meters, 0.1-3, default 0.6; with `--exit-after-load` the run ends with a frame profile: CPU time per system and GPU time per render pass, average / p50 / p99 / max),
`--screenshot FILE.bmp` (capture the last frame when exiting
via `--frames` / `--exit-after-load`). Runs with `--frames` or `--exit-after-load` never show
dialogs, so they are safe to script.

Visual check without a window grabbing focus:
`.\build\release\bin\NovaSandbox.exe --exit-after-load --screenshot shot.bmp`

Load benchmark: `.\build\release\bin\NovaSandbox.exe --exit-after-load --no-vsync --workers 1`
versus the same without `--workers 1`.

## Tests

| Suite | Command | What it covers |
|---|---|---|
| C++ unit + integration | `ctest --preset debug` | Core, input, camera, frustum, controller, CLI, voxel coordinates/palette chunks/world, greedy mesher, materials, demo structures, job system, range allocator, Rust terrain (incl. concurrent), world save/load, Rust FFI (through the real static library), D3D12 device/queue/heap/upload ring on WARP |
| Rust | `cargo test` in `Rust/` (also run by ctest) | Chunk indexing, noise, terrain, world file format (round trip, corruption, versions), structure and load analysis, modelling language and model files, every FFI function |

Run a subset: `.\build\debug\bin\NovaTests.exe "[camera]"`.

## Profiling

- Every run logs a frame profile at exit (CPU time per system, GPU time per render pass); the
  editor (F1) shows the same breakdown live under Performance → Frame breakdown.
- Stress test: `NovaSandbox.exe --terrain --exit-after-load --no-vsync --stress 40`; in the Parliament:
  `NovaSandbox.exe --scene Scenes/hills.scene --exit-after-load --no-vsync --stress 40 --stress-radius 1.5`.
- Tracy: configure with `-DNOVA_TRACY=ON` (fetches Tracy 0.15.1), build, start the game and
  connect a Tracy 0.15.x viewer. Without a viewer the client collects nothing.

## Trying multiplayer on one computer

Start the game twice. In the first: `-host local` in the chat (`local`: no firewall question). In the second:
`-join 127.0.0.1`. Two large worlds need about 8 GB of memory and share the graphics card.
