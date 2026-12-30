# NOVA Voxel Engine

A destructible-voxel game engine for Windows: C++23, Rust and Direct3D 12.

**Status: Phase 9 (optimization) in progress; Phases 1-5 done, 6, 7 and 8 partly.** Press **F1** for the
in-engine editor (Dear ImGui). Build detailed models from 2.5 cm voxels with scripts or by clicking
in the **model workshop** ([Docs/Modeling.md](Modeling.md)), and stand them in the game. Blow holes in anything (explosion, laser, builder
tools; material-aware: sand craters easily, metal barely). Whatever loses its support breaks off
and falls as a rigid body (NVIDIA PhysX 5) — blast the base of the tower and it topples; walls
and roofs that reach too far from their supports break off under their own weight, and what is too
heavy for the base left under it comes down. Water flows:
blow a hole in the water tank and it pours out and spreads over the ground. Falling debris shatters
when it lands hard, heavy pieces sooner and into more parts, and can be blasted and cut further like
anything else. Water has pressure (connected vessels level out, a holed tank empties from
the top) and debris floats or sinks by its density: a wooden raft floats in the tank. The structural
check (what falls after a blast) runs in Rust on a worker thread, so blasts no longer stall the
game. Rendering has sun shadows (ray traced with DXR on capable GPUs, shadow map otherwise), voxel
and screen-space ambient occlusion, temporal anti-aliasing, bloom, day and night (**N**), an HDR sky and filmic tone
mapping. Edits survive streaming and are saved with F5. Voxels are **2.5 cm** (the engine's fixed
default size), stored in palette-compressed 32³ chunks (0.8 m). An endless Rust-generated terrain
streams in around the camera on worker threads, and worlds save/load with F5 in a checksummed format. Chunks are greedy-meshed and
uploaded to the GPU through an upload ring, then drawn with Direct3D 12 using camera-relative
coordinates, frustum culling, and a per-material color table. Test structures (a brick house with a
blasted roof, a stone tower, a fence, crates, a water tank) sit at the origin. What is
done and what is not: see the [roadmap](Roadmap.md).

## Quick start

Requirements and installation: [Docs/Building.md](Building.md).

```powershell
.\Tools\build.ps1 -Test -Run
```

Controls: hold right mouse button to look, WASD to move, Q/E for down/up, Shift to boost, mouse
wheel to change speed, V to toggle vsync, F5 to save, F11 for full screen, Esc for the menu. Tools: left mouse to use,
1 explosion, 2 laser, 3 builder, 4 water, R/F radius.

**Esc** opens the game's menu, with the mouse or the arrow keys and Enter; the game stands still meanwhile, unless
you are playing together. *Display*: window or full screen, resolution, V-Sync, frame limit, HDR. *Graphics*: NVIDIA
DLSS, frame generation, render scale, ray tracing, contact shadows, bounced light, glow. *Game*: field of view, mouse,
music. What the computer cannot do is grey and says why. The settings are kept in `settings.ini` next to the program.

Started without options (or with `--menu`), the game opens in its main menu: PLAY or Enter starts, Esc quits. The
background is `UI/Menu.png`; a video (`UI/video_backround.mp4`) and a song (`UI/backround_song.mp3`) are used if you put them there.

In a scene with a character (`--scene Scenes\hills.scene`; a playtest folder starts with it): WASD to run, Shift to sprint, mouse to
look, Space to jump and climb, left mouse to swing the hammer, E to board or leave the boat (W/S
throttle, A/D steer), wheel to zoom, Tab for the free camera with the tools above. A rocket launcher
lies near the start (in the Danube scene on the landing stage beside the boat): E picks it up, left mouse fires (hold to keep firing, the
rockets never run out), 1 takes the hammer, 2 the launcher. A car stands near the start (in the Danube scene at
the start of the motorway): E gets in or out, W gas, S brake and reverse, A/D steer, Space handbrake, R a new car.

### Chat, in-game editor, multiplayer

T opens the chat. Commands start with `-`; `-help` lists them (`-help NAME` explains one).

- `-editor`: the in-game editor. Pick a model, a hilly platform or a motorway on the right and click into the world.
  Wheel turns it, Shift/Ctrl + wheel tilt it, R/F raise and lower it, Esc lets go. Click something placed to
  change it: drag it, type numbers, copy, Del. A motorway bends by dragging its points (Shift: up and down).
  Right mouse looks around, WASD and Q/E fly. Undo and redo are in the panel.
- `-time 21`, `-tp X Z`, `-where`, `-camera X Y Z YAW PITCH`, `-shadows`, `-save`, `-clear`, `-models`, `-put MODEL`, `-undo`, `-redo`
- `-host` lets others join, `-join ADDRESS` joins, `-leave`, `-players`, `-name NAME`. Port 27315 (TCP). Everybody
  needs the same version and scene. Over the internet the host's router must forward the port.

## Repository layout

```
CMakeLists.txt, CMakePresets.json   build entry points
cmake/                              compiler options, dependencies, Cargo + DXC integration
Engine/
  Core/        logging, assertions, Result<T>, time, paths
  Platform/    SDL3 window and input, pictures (PNG), music, video
  Graphics/    camera, frustum, camera controller, time of day (pure math)
  Renderer/    Direct3D 12 backend (DX12/), upload ring, chunk renderer
  Interop/     C++ side of the Rust ABI
  Net/         packets and TCP connections
  Jobs/        job system (worker threads, dependency-aware jobs)
  Runtime/     application loop, world system (generation/meshing jobs), command line
  Voxel/       voxel size, chunks, VoxelWorld, materials, greedy mesher, raycast, chunk store
  Destruction/ explosions, cuts, builds, hammer blows, falling rubble, destruction events
Rust/
  nova_ffi/          the only crate C++ links (staticlib + nova_ffi.h)
  voxel_processing/  safe voxel data code (chunk layout, voxel size)
  world_generation/  procedural terrain (noise, heightfield)
  world_format/      .nova world files (palette encoding, checksums, validation)
  voxel_model/       modelling scripts (Rhai) and .nvm model files
Models/              models: cathedral.rhai, bus_stop.rhai, example.rhai
UI/                  the main menu: background picture and PLAY button (a video and a song are optional)
Shaders/HLSL/        HLSL sources, compiled by DXC at build time
Samples/Sandbox/     NovaSandbox executable
Tests/               Catch2 tests (unit + WARP GPU integration)
Tools/build.ps1      one-command build/test/run
Docs/                architecture, roadmap, dependencies, building, troubleshooting
ThirdParty/          reserved for non-FetchContent dependencies
```

## Documentation

- [Architecture](Architecture.md): modules, conventions, GPU sync, error handling, Rust boundary
- [Roadmap](Roadmap.md): phases, milestones, known limitations
- [Dependencies](Dependencies.md): exact versions
- [World file format](WorldFormat.md)
- [Modeling](Modeling.md): the workshop, the modelling language, models in the game
- [Building](Building.md) and [Troubleshooting](Troubleshooting.md)
