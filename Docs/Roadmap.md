# NOVA Voxel Engine — Development Roadmap

Each phase ends with: a clean Debug and Release build, all tests passing, the sandbox running
on real hardware, and updated docs. Each phase is split into milestones that can be built
and tested on their own.

Legend: ✅ done · 🔜 next · ⬜ planned

## Phase 1 — Foundation ✅

| Milestone | Status | Verified by |
|---|---|---|
| CMake (presets, Ninja, MSVC) + Cargo workspace, Cargo driven from CMake | ✅ | `Tools/build.ps1` Debug + Release |
| Core: logging, assertions, `Result<T>`, time, paths | ✅ | `TimeTests` |
| SDL3 window + input | ✅ | `InputTests`, manual run |
| D3D12 device (adapter selection, feature detection, debug layer, info-queue logging) | ✅ | `DeviceSmokeTests` (WARP), sandbox log |
| Command queue + fence, descriptor heap, flip-model swap chain, resize, vsync/tearing | ✅ | `DeviceSmokeTests`, sandbox |
| Clear color + reversed-Z depth buffer | ✅ | sandbox screenshot |
| Camera (reversed-Z infinite projection) + fly controller | ✅ | `CameraTests`, `FlyCameraControllerTests` |
| Offline HLSL compilation (DXC, SM 6.0) + debug voxel field at 2.5 cm | ✅ | sandbox screenshot |
| Rust C ABI v1, engine/Rust voxel-size agreement check | ✅ | `RustFfiTests`, `cargo test` |

## Phase 2 — First voxel renderer ✅

| Milestone | Status | Verified by |
|---|---|---|
| Voxel storage: 2-byte `Voxel`, dense 32³ `Chunk` (XZY), coordinates with floor division | ✅ | `ChunkTests` (incl. C++/Rust layout agreement), `CoordinatesTests` |
| `VoxelWorld`: hash map of chunks, on-demand creation, empty-chunk release, dirty tracking incl. boundary neighbours | ✅ | `VoxelWorldTests` |
| Naive mesher with chunk-neighbour awareness (26-neighbour shell) | ✅ | `ChunkMesherTests` |
| Greedy meshing (same-material maximal rectangles per slice) | ✅ | `ChunkMesherTests`: quad counts, surface area preserved, winding, worst case |
| GPU upload path: upload ring, default-heap vertex buffers, shared quad index buffer, deferred release, per-frame byte budget | ✅ | `UploadRingTests` (WARP), sandbox |
| Chunk rendering, front-to-back, CPU frustum culling, camera-relative positions | ✅ | `FrustumTests`, sandbox screenshot |
| Materials v0: registry + GPU color table | ✅ | `MaterialsTests`, sandbox screenshot |
| Demo scene (terrain, brick house with blasted roof, tower, fence, crates) + time-budgeted `WorldSystem` | ✅ | `DemoSceneTests`, sandbox log |
| Chunk size decision | ✅ | 32³ (0.8 m): 0.30 ms greedy mesh / 0.14 ms generation per chunk in Release on an mid-range laptop CPU; see Architecture decision 10 |

Measured on the demo scene (Release): 1,792 chunks processed, 385 stored, 5.3 M solid voxels,
78k quads, 2.4 MiB vertex data; whole scene ready ~0.5 s after startup; 144 FPS with vsync.
Debug: ~3.2 s of generation + meshing work, spread over frames.

## Phase 3 — World system ✅

| Milestone | Status | Verified by |
|---|---|---|
| Job system: workers, priorities, dependencies, helping waits | ✅ | `JobSystemTests` (diamond, 500-long chain, nested submits, single worker) |
| Generation + meshing as jobs (snapshot hand-off, nearest first, capped in flight) | ✅ | Load benchmark: Release 1.06 s → 0.15 s (1 → 11 workers), Debug 3.81 s → 0.58 s |
| GPU mesh suballocation (`GpuMeshPool` + `RangeAllocator`) | ✅ | `RangeAllocatorTests`, sandbox screenshot |
| Sparse chunk storage: palette compression (0–16-bit indices; uniform chunks = 2 bytes) | ✅ | `ChunkTests`; 9.1 MiB for 2,744 chunks / 73 M voxels (~171 MiB dense) |
| Streaming around the camera (radius, hysteresis, nearest first, edge closing) | ✅ | sandbox log + screenshot |
| Procedural terrain in Rust (`world_generation`, C ABI v2, thread-safe handle) | ✅ | 11 Rust tests, `TerrainGeneratorTests` (concurrent use) |
| World save/load (Rust `world_format`, C ABI v3, checksums, atomic write) | ✅ | 4 Rust + 1 FFI + 2 C++ tests; end-to-end: save 2,828 chunks (8.93 MiB, 186 ms), reload (257 ms), identical screenshots, corrupt file refused |
| In-engine screenshots (`--screenshot`) for automated visual checks | ✅ | used for the checks above |

## Phase 4 — Destruction ✅

| Milestone | Status | Verified by |
|---|---|---|
| Bulk region edit API (`VoxelWorld::EditBox`), per-chunk dirty + boundary-neighbour tracking | ✅ | `VoxelEditTests` |
| Modified-chunk tracking (survives emptied chunks; cleared on reinsertion) | ✅ | `VoxelEditTests` |
| Voxel raycast (DDA) for aiming | ✅ | `VoxelEditTests` (axis, diagonal, negative coords, from inside) |
| Material strength + destruction model (explosion falloff, sharp cut, build) | ✅ | `DestructionTests` (crater size, sand > concrete > metal, determinism, refill) |
| Destruction events (removed/resisted voxels per material, timing) | ✅ | `DestructionTests`, sandbox log |
| Incremental re-meshing of only affected chunks on workers | ✅ | existing dirty → job pipeline; sandbox |
| Edits persist through streaming (`ChunkStore`) and saving (only edited chunks) | ✅ | end-to-end: 1 m blast removes 9,015 voxels in 0.86 ms; save = 8 chunks / 49 KB; reload gives exactly 76,016,658 voxels (= before − 9,015) and a byte-identical screenshot |
| Player tools: explosion, laser, builder; crosshair overlay | ✅ | manual (playtest build) |
| Reproducible scripted runs (`--blast`, no input/dialogs when unattended) | ✅ | the end-to-end check above |

## Phase 5 — Physics: collapse, debris, water 🔜 (mostly done)

Goal: when something is broken, what is no longer held up falls and breaks apart like in real
life, and water flows.

| Milestone | Status | Verified by |
|---|---|---|
| NVIDIA PhysX 5.9.1 (CPU) built from source, behind `physics::PhysicsWorld` | ✅ | `PhysicsWorldTests` (fall + rest within 5 mm, per-box density mass, impulses, repeated init) |
| Structural integrity: exposed survivors of a blast seed a flood fill; unanchored components detach | ✅ | `StructureTests` (cut pillar falls, beam on one post stays, floating fragment regression) |
| Rigid-body debris: one body per cluster, box-compound shape, density mass, own mesh + transform, blast impulses | ✅ | tower test below |
| Static collision from chunks near debris, rebuilt on change, wakes resting pieces | ✅ | tower test below |
| Fixed 60 Hz step, render interpolation | ✅ | sandbox |
| Stress / overhang collapse: per-material span limit (brick 1 m, concrete 2 m, wood 1.6 m, metal 4 m) from the nearest support on natural ground | ✅ | `StressTests` (short cantilever holds, long one breaks at exactly 40 voxels, concrete reaches further, slab loses its far end when a post goes, ground never breaks); house corner blast: 4 overhangs broke off, the largest a 1,311-voxel / 38.9 kg wall section under the roof |
| Water: cellular automaton (fall, level out, evaporate films), sparse per-chunk levels, wakes when the world changes | ✅ | `WaterTests` (falls, levels out and is conserved, pours through a knocked-out wall, unknown chunks block); tank test below |
| Transparent water rendering (sorted, alpha-blended, no depth writes, ripples, Fresnel, fog) | ✅ | screenshots |
| Demo water tank (2,646 litres) + water tool (4) | ✅ | sandbox |
| Fracture on impact: sudden velocity change (linear + rotation at half radius) above a break speed from material strength and size shatters a piece into Voronoi fragments that inherit its motion; up to 3 generations | ✅ | `FractureTests` (every voxel kept exactly once, fragments connected, deterministic, hollow pieces split per component, materials kept); tower test below |
| Piles settle: PhysX stabilization, damping, forced sleep after 1 s below 15 cm/s; CCD only for small pieces | ✅ | tower test: all 48 pieces at rest 5.7 s after the blast (before: 20+ s, and 3 s per physics step with CCD on large fragments) |
| Water pressure: connected vessels level out, holes are fed from the top of the water body (no compression, no water created) | ✅ | `WaterTests` (U-tube levels within one voxel: 7.65 vs 7.0, a full tank stays still, a low hole drains the tank from the top, conserved); tank blast: 2,646 → 2,644 litres, the tank empties down to the hole and floods the field |
| Buoyancy and water drag for debris (64 samples per piece, Archimedes lift + drag at each sample) | ✅ | `BuoyancyTests` on real PhysX (wood floats 14.25 cm deep in 20 cm = 71 %, stone sinks at 3.5 m/s instead of 4.9 m/s free fall, nothing above water); a 60 cm wooden raft floats in the demo tank |
| Water in world saves; water simulation on worker threads | ⬜ | |

Tower test (scripted, Release): a 1.6 m blast at the base of the stone tower removes 104,999
voxels; the structure check (35 ms) detaches the 100,017-voxel top (1,222 collision boxes,
4,063 kg = 1.5627 m³ of stone at 2,600 kg/m³), 27 small fragments and 1,105 bits of dust; the top
falls into the crater, topples over and comes to rest about 4 s later. With fracture (same test):
the top shatters when it lands at 5.1 m/s (its break speed is 4.6 m/s), and two of its fragments
shatter again on their own impacts at 5.9-8.0 m/s; 48 pieces of curved wall lie in and around
the crater, all at rest 5.7 s after the blast.

Tank test (scripted, Release): the demo tank fills with 2,646 litres once its chunks are loaded
and settles in a few steps; a 35 cm blast in its wall opens a hole, the water pours out, runs down
the slope and spreads into a pool (2,642 litres still present after 20 s; thin films evaporate).

Remaining milestones:

7. **Water, next steps** — simulation on worker threads (it runs on the main thread with a
   60,000-cell budget per step; while the demo tank drains, a Release build drops to ~75 FPS,
   13 ms per frame); water in world saves;
   debris displacing water.

## Phase 6 — Rust integration (expanded) 🔜 (first milestone done)

Move voxel processing into Rust where measurements justify it; opaque-handle APIs with explicit
create/destroy; FFI property and differential tests.

| Milestone | Status | Verified by |
|---|---|---|
| Structural analysis (seeds, connectivity, stress) in Rust on a region snapshot of voxel classes (`voxel_processing::structure`) | ✅ | 12 Rust tests incl. a 40-scene property test |
| C ABI v4: opaque `NovaStructureAnalyzer` handle, region/settings/damage structs, cluster queries; C++ RAII wrapper `interop::StructureAnalyzer` | ✅ | Rust FFI tests (null/invalid arguments, a cluster through the ABI); `StructureAnalyzerTests` |
| Differential tests: Rust vs the C++ reference on 30 random damaged scenes, identical clusters | ✅ | `StructureAnalyzerTests` (both collapse kinds occur) |
| Structural check off the main thread: snapshot → job (decode, Rust analysis, piece preparation) → apply with version checks | ✅ | tower blast: main thread 5.7 ms (was ~74 ms), house blast: 3 ms; same pieces as before |
| Greedy meshing in Rust | ⬜ | to be decided by measurement: meshing already runs on workers in C++ and writes GPU-ready vertices; moving it would only pay off with a measured speed-up |
| Fuzzing the C ABI (cargo-fuzz) | ⬜ | needs a nightly toolchain |

Limitations: one structural check in flight at a time (fast blasts are batched); structures
reaching more than ~2.4 m beyond the damage are treated as held; after a big blast the pieces
appear ~50-70 ms later (the worker time).

## Phase 7 — Advanced rendering 🔜 (first milestone done)

| Milestone | Status | Verified by |
|---|---|---|
| Per-corner voxel ambient occlusion in the greedy mesher | ✅ | `ChunkMesherTests` (lone cube unoccluded, wall foot occluded, surface area unchanged) |
| Sun shadow map: 4096², camera-following, texel-snapped, normal-offset + slope bias, 3x3 PCF; debris casts too | ✅ | screenshots (house, tower and tank shadows, no acne) |
| HDR scene target, sky pass (gradient, sun disc, glow), ACES tone mapping | ✅ | screenshots; 948 FPS at 1600x900 (0.4 ms more than Phase 6) |
| Cascaded shadows (longer view distances) | ⬜ | |
| Depth prepass (read-only depth for the main pass and screen-space effects) | ✅ | tests; screenshots |
| SSAO (12 samples, 0.5 m, depth-aware blur), applied to ambient light | ✅ | `--debug-view ssao` screenshot (corners, wall feet, terrain steps) |
| TAA (jitter, depth reprojection, YCoCg clamp) | ✅ | screenshots (smooth edges); `--debug-view notaa` to compare |
| Bloom (5-level down/upsample chain, soft threshold) | ✅ | sun screenshot (glow around the disc), `--debug-view bloom` |
| Auto exposure, motion vectors for moving debris, sharper history filtering | ⬜ | |
| GPU-driven culling (compute), indirect drawing, Hi-Z occlusion | ⬜ | |
| DXR: BLAS per chunk mesh, per-frame TLAS (world + moving debris), inline RayQuery sun shadows with soft penumbrae; shadow map as fallback (`--no-rt`, **T** toggles) | ✅ | screenshots (traced vs shadow map nearly identical, crisper; debris rubble casts traced shadows); 706 vs 575 FPS; the fallback path checked with `--no-rt` (WARP also supports DXR 1.1 and runs the traced path) |
| DXR: ray-traced reflections (water), ambient occlusion | ⬜ | BLAS compaction: done in Phase 9 |

## Phase 8 — Editor 🔜 (first milestone done)

| Milestone | Status | Verified by |
|---|---|---|
| Dear ImGui 1.93.1 (docking) built from source with the SDL3 and DX12 backends; separate `nova_editor` module; F1 / `--editor` | ✅ | screenshot of the docked editor over the game |
| Panels: Performance (frame-time graph, render / world / physics / water stats), GPU, Camera (position, angles, speed), Rendering (exposure, sun, fog, SSAO, bloom, debug view, DXR, VSync), World & tools (save, tool, radius), Materials (live colour / strength / density / span editing), Debris (piece list, selection marker), Console (log ring buffer, warnings and errors coloured) | ✅ | screenshot; `CommandLineTests` |
| Debug drawing: chunk borders, debris bounds, selected piece marker (projected lines in ImGui's background draw list) | ✅ | screenshot (debris bounds) |
| Model workshop (`--model`): scripted models (Rhai, `Rust/voxel_model`) with hot reload, `.nvm` files, click editor (pencil, erase, box, line, sphere, paint, fill, pick, mirror, undo, palette), physics test on the model | ✅ | Rust and C++ tests (`[model]`); screenshots of `Models/cathedral.rhai`, `bus_stop.rhai` and `example.rhai`. The click editor is covered by unit tests and screenshots, not yet by a hands-on session |
| Models in the game (`--place`), saved with the world (`<world>.models`) | ✅ | tests; blast, save and reload run |
| Indirect light from glowing materials and sky (compute, no DXR needed), gloss, grain | ✅ | screenshots with DXR, `--no-rt` and `--warp` |
| Separate viewport window (scene rendered into a texture), scene hierarchy / inspector for placed objects, gizmos | ⬜ | waits for a scene object model |

## Phase 9 — Optimization 🔜

Goal: measure first, then optimise what the measurements show.

| Milestone | Status | Verified by |
|---|---|---|
| Water fixed after the Phase 8 optimisation broke it: incremental whole-body pressure pass (walks the body across steps, ~1 ms per step), pressure pushed on through filled receivers and downstream full water, only supported cells receive, lowest-first processing restored (linear counting sort) | ✅ | `WaterTests` (14, incl. new: a falling block stays above its footprint, water runs down a slope into a basin, a holed tank drains to the hole); tank blast: floods the field like Phase 5, 422 FPS (Phase 5: 17) |
| `FrameProfiler` (Core): CPU time per system per frame (tools, physics + debris, water, world, editor, render wait, render record), averages / p50 / p99 / max over the run, smoothed values for display | ✅ | `FrameProfilerTests`; frame profile logged at exit |
| GPU timestamp queries per render pass (`GpuTimer`: uploads + BVH, shadow map, prepass, SSAO, scene, TAA, bloom, tonemap, overlay), read back without stalls | ✅ | stress run log (GPU frame 1.2 ms, SSAO the largest pass at 0.40 ms) |
| Editor Performance panel: "Frame breakdown" (CPU by system, GPU by pass) | ✅ | builds; panel fed from the profilers |
| Optional Tracy 0.15.1 client (`-DNOVA_TRACY=ON`, on demand): zones around the systems and the renderer, frame marks | ✅ | Tracy variant builds and runs (`--frames 300`); not viewed in the Tracy GUI |
| `--stress N` destruction stress test (explosions on the house, tower and tank, 4 per second, deterministic) | ✅ | 40-blast run, frame profile below |
| Measured fix: one 3.5 ms water budget per frame shared by stepping, pressure and meshing (the separate budgets added up to 7-8 ms in frames with a step) | ✅ | 40-blast stress: water p99 7.07 → 4.49 ms, max 8.16 → 5.92 ms; frame p99 8.46 → 5.58 ms |
| Measured fix: the hidden editor no longer gathers panel data | ✅ | editor 0.17 → 0.03 ms per frame |
| BLAS compaction and 8 MiB releasable pages | ✅ | demo scene: 51.8 → 18.7 MiB used, 64 → 24 MiB reserved; 40-blast stress stays at 24 MiB; traced shadows unchanged in screenshots |
| Half-resolution SSAO with a depth-aware upsampling blur | ✅ | GPU pass 0.50 → 0.21 ms, GPU frame 1.36 → 1.04 ms (two runs each); AO and final screenshots compared |
| Fix: screenshots at window widths whose rows need padding (e.g. 1281) | ✅ | 1281×721 screenshot |
| Water simulation and meshing on a worker thread; under load all water slows down together (fixes water left floating in mid-air when its tank was destroyed) | ✅ | `WaterTests` (incl. a new regression test that failed before) |
| Load-bearing check (weight above against the section below), hanging costs reach, crumbs fall with what they touch, structures over the budget are analysed near the damage | ✅ | Rust tests, `StructureAnalyzerTests`; cathedral, tower and house collapse runs |
| Fix: in a structure over the analysis budget, a free end beyond the budget no longer counts as support (a canopy hung in the air with its wall gone) | ✅ | Rust test that failed before; bus stop canopy collapse (0.72 s of analysis, against 5.3 s with an unlimited budget) |
| Day and night in the game world: sun, moon, stars, dusk; `N`, `--time`, editor slider, optional running clock | ✅ | `DayCycleTests`, CLI test; screenshots at noon, sunset, dusk, midnight; the N key tried in a running window |
| Fix: bright dots on the ground at night and blotches on lit walls (stale direction in filled light cells) | ✅ | dots counted in the same view: 9-16 before, 0 after |
| Heavier pieces break sooner and into more parts, crowded around the impact; heavy hits damage the world | ✅ | `FractureTests`; collapse runs |
| Speculative CCD and a guard against non-finite poses (rubble used to vanish in big collapses) | ✅ | physics test; five cathedral collapses without a lost piece |
| Water rewritten: columns with momentum, pressure, jets and breaking waves instead of cells; drains through several holes, nothing floats when the tank is gone | ✅ | 24 `[water]` tests (with regression tests for what went wrong in the game); game runs with several holes, tank gone, 30-blast stress, pouring: 144 FPS (display limit), main thread 0.03-0.1 ms per frame |
| Water tool pours a jet by time (it filled a ball every frame and built a tower of water) | ✅ | `WaterTests` "Poured water falls as a jet"; screenshots |
| Fallen debris can be destroyed by the tools like the world (same strength rule, splits into connected parts) | ✅ | `PieceDamageTests` (voxel for voxel equal to the world); `--shoot-debris` runs on the fallen tower |
| Scenes (`--scene`): Parliament on the Danube at dusk; river that mirrors the lights and floods holes in its bank | ✅ | scene and river tests; screenshots. Flooding through a blasted quay only tested, not tried in the game |
| Boat that floats by its hull, driven with propeller and rudder, foam trail | ✅ | `BoatHullTests`; `--play` runs: board, drive, turn, reverse, bump into the quay, leave |
| Third-person character: run, sprint, jump, climb, swim, hammer | ✅ | `CharacterMotionTests`, `HeroTests`; `--play` runs for running, swimming, hammering. Climbing and jumping only tested |
| Fix: character and boat were placed before the world was loaded (the character ended up inside the promenade) | ✅ | `--play` runs: stands on the pavement |
| Parliament faster: bit-mask greedy mesher, one indirect draw list per frame, back-facing sides left out, separate TLAS for what moves, 24 times as many world jobs in flight | ✅ | mesher compared with the old one in tests; fixed route 8.86 → 4.50 ms per frame, load 10.1 → 5.3 s |
| Rubble: what is knocked out breaks into grains that fall and become part of the world again | ✅ | `RubbleTests`, `VoxelEditTests`; hammer and explosion runs in the Parliament with screenshots |
| Large destruction without hitches: collision shapes on workers, shared chunks instead of copies, structural results applied in slices, rubble placed chunk by chunk, upload ring reserve | ✅ | stress table below; `StructureAnalyzerTests` (snapshot in parts) |
| Rocket launcher: voxel model on the landing stage, picked up with E, endless rockets, firing, flight and explosion animation | ✅ | `RocketLauncherTests`; `--play` runs in the Parliament. 19 rockets in 20 s: 5.35 ms average, p99 12.0 ms (1280×720, Release) |
| Fix: hollow under the quay of the Danube scene, which the river filled after a blast (visible band in the water) | ✅ | `SceneTests`; same blast before and after: water worker 40 → 1.7 ms per job |
| Fix: in a long destruction things fell only about once a second, and some never did: a quick and a full line of structural checks, no damage lost while a check runs, changed parts made again on workers | ✅ | `StructureChecksTests` (one event before every single call: all come out exactly once), Rust test; table below |
| Fix: physics fell behind real time in large collapses: at most 40 boxes per piece and 160 per chunk, single pieces wait for their ground instead of the whole simulation, workers below normal priority, 5 PhysX threads | ✅ | `FractureTests` (`CoverWithBoxes`), physics test (`SetHeld`); table below |
| Fix: thousands of PhysX errors while the editor was open during destruction (body states asked for during a step) | ✅ | 40 explosions with the editor open: 98,521 errors before, none after |
| Fix: large parts of a building hung in the air: support check of the whole world, masses fall in blocks, resting pieces are held, fewer collision boxes | ✅ | `SupportGraphTests`, `MassChecksTests`, `StructureChecksTests`, physics tests; the Parliament's middle without its ground floor, with screenshots |
| Fix: thousands of grains of rubble hung in the air for good (timer lost in float rounding) | ✅ | `RubbleTests` (failed before) |
| Fix: blotchy lamp light during destruction, hard edge of the lit area: exact sum over lamps, local forgetting, second coarse light volume | ✅ | `LightCellsTests`; same view during 60 explosions before and after. GPU 1.36 → 1.54 ms |
| Sound | ⬜ | the engine has none yet |
| Rare hang on exit (once in about 20 runs, not reproduced) | ⬜ | each shutdown step is logged now to show where it happens |
| Character, boat, debris and water in the save file | ⬜ | |
| Extreme collapses: 40,000 grains and 400 pieces at once, what is more is lost or falls apart; physics below real time (252 explosions of 2.4 m at once: 74-87 %) | 🔜 | was 47 %; about 90 % of the rubble of that run is still lost |
| Structure analysis latency on huge buildings (cathedral: 0.7-1.1 s on a worker before it starts to fall) | 🔜 | about twice as fast now, and what is cut loose no longer waits for it; cathedral not measured again |
| Memory budgets, scalability settings | ⬜ | |

Stress runs in the Parliament (Release, mid-range laptop GPU, 1600×900, no vsync; frame times in ms).
"Before" is the first version with rubble. The extreme run was not measured before the first fixes;
its "before" is the version with background collision shapes only.

| Run | | avg | p50 | p99 | max |
|---|---|---|---|---|---|
| 40 explosions, up to 1.5 m | before | 23.1 | 19.6 | 68.9 | 96.2 |
| | after | 5.8 | 5.6 | 12.5 | 24.7 |
| 80 explosions, up to 2.5 m | before | 13.1 | 9.6 | 45.7 | 119.8 |
| | after | 11.5 | 9.8 | 32.4 | 71.1 |

In the extreme run about half of the 3.6 million voxels knocked out were lost to the grain limit; in the
1.5 m run none were.

From damage until things fall, and physics speed, in long runs (explosions 4 per second, then time to
settle; "before" is the version with the rocket launcher; `-` = not measured):

| Run | | cut loose: p50 / p95 / max | too heavy: p50 / p95 / max | physics speed |
|---|---|---|---|---|
| 140 explosions, up to 1.2 m | before | 1.05 / 2.75 / 3.45 s | the same check | 99 % (slowest second 83 %) |
| | after | 0.03 / 0.05 / 0.07 s | 0.26 / 0.32 / 0.38 s | 100 % (99 %) |
| 120 explosions, up to 1.5 m | after | 0.03 / 0.07 / 0.08 s | 0.33 / 0.51 / 0.58 s | 100 % (99 %) |
| 160 explosions, up to 2.5 m | quick checks only | 0.11 / 0.33 / 0.60 s | 0.57 / 1.06 / 1.68 s | 18 % (0 %) |
| | after | 0.07 / 0.22 / 0.34 s | 0.65 / 1.20 / 1.48 s | 90 % (63 %) |
| 140 explosions, up to 1.2 m | whole-world check | 0.03 / 0.06 / 0.07 s | 0.27 / 0.53 / 0.56 s | 100 % (99 %) |
| 120 explosions, up to 1.5 m | whole-world check | 0.04 / 0.06 / 0.09 s | 0.27 / 0.55 / 0.56 s | 100 % (99 %) |
| 160 explosions, up to 2.5 m | whole-world check | 0.07 / 0.15 / 0.19 s | 0.68 / 1.04 / 1.28 s | 99 % (93 %) |

In the first run only 88 of 140 explosions were ever checked before; now all that hit something are. The
two rows of the last run have different times to settle (48 s and 20 s).

40-blast stress run on the terrain, before the rubble (Release, mid-range laptop GPU, 1600×900, no vsync, after the fixes): 14,196
frames, frame avg 2.10 ms, p50 1.69, p99 5.58, max 9.41. CPU per frame (avg / p99): water 0.75 /
4.49, render record 0.67 / 0.94, render wait 0.45 / 2.15, physics + debris 0.03 / 0.25 (max
6.13 at a fracture). GPU 1.24 ms average.

### Frame rate during collapses

Same scenarios in the version before (playtest-phase13) and after GPU-driven drawing, parallel edits and
spreading the rest over frames (Release, mid-range laptop GPU, ms per frame):

| Run | | avg | p50 | p99 |
|---|---|---|---|---|
| 120 explosions, up to 1.5 m, 1600x900 | before | 7.16 - 7.40 | 6.4 - 6.8 | 14.5 - 17.8 |
| | after | 5.25 - 5.32 | 5.0 - 5.1 | 9.5 - 9.7 |
| 160 explosions, up to 2.5 m, 1600x900 | before | 8.79 | - | 26.8 |
| | after | 7.21 | 6.98 | 13.7 |
| Middle of the Parliament (252 explosions in one frame), 1280x720 | before | 16.24 | 12.63 | 49.1 |
| | after | 11.22 | 10.80 | 18.4 |

"Before" leaves out the explosions' own time (up to 40 ms each on the main thread; now up to 6 ms), "after"
includes it. Pictures count as frames of 20 - 35 ms; without them the slowest frame of the 160-explosion
run was 21.7 ms. The 252 explosions at once take one frame of 0.35 s, and what is too heavy then
takes seconds to be found (p50 9 s, 26 s before). Loading still has single frames of up to 0.2 s.

## Motorway, car and crashes ✅

- 300 m of motorway on piers over the river (`Models/highway`), an iron wall at its end.
- A red car of 1,434 kg, drivable, with suspension, tyres, gears and drag; see Architecture 4g.
- Crash tests against the iron wall (`Tests/Destruction/CrushTests.cpp`): 56 km/h folds 0.49 m of the front (35 g), 100 km/h
  0.72 m (78 g), 190 km/h 1.14 m (266 g). A brick wall of 12 cm breaks out at 100 km/h, 75 cm of concrete does not.
- Fixed on the way: the whole-world support check passed weight on sideways between parts equally far from a
  support, so half a bridge could gather in one of them.
- Known: rubble that lands on parts that were made stronger than their material makes them count as ordinary
  again (`MassChecks`).

## Main menu and music ✅

- `UI/video_backround.mp4` (in reserve: `UI/Menu.png`), `UI/Play_button.png` and `UI/backround_song.mp3`; see Architecture 4h.
- Known: no way back to the main menu from the game, no other sounds yet.

## Game menu, settings, DLSS, HDR ✅ (DLSS and HDR not yet seen on real hardware)

| What | Checked by |
|---|---|
| Menu in big pixels (Esc), for mouse and keyboard; the game pauses | `PauseMenuTests`; `--play` runs with pictures of every page |
| Settings kept in `settings.ini`; full screen, resolution, frame limit, field of view, mouse, music | `SettingsTests`; runs that switch between window and full screen |
| Render scale, SSAO / indirect light / bloom can be switched off (and cost nothing then) | runs, pictures compared |
| DLSS upscaling, DLAA and frame generation (up to 4x), with a presenting thread | every path run against a stand-in for NVIDIA's library: sizes, formats, resource states, motion vectors, failure in the middle of a game. **The real library needs an RTX card and was not run** |
| HDR10 output with its own brightness for menus | run with a screen that only claims to be HDR, pictures converted back and compared with SDR |

Known: no NVIDIA Reflex, so frame generation adds about a frame of delay; fire and smoke have no motion vectors.

## Hills, chat, in-game editor, multiplayer ✅ (first version)

| What | Checked by |
|---|---|
| `Scenes/hills.scene`, 200 x 200 m, the default scene | `SceneTests`, `HillsTests`; ready in 12-13 s; 120 explosions of 1.5 m: 145 FPS on average, slowest frame 25 ms (1280x720) |
| Flickering in the distance: 0.64-0.78 % of the pixels changed from frame to frame, now 0.02 % | pictures of a still camera compared |
| Chat with commands (T) | `ChatTests` |
| In-game editor: place, turn, tilt, move, copy, delete, undo; motorway bent by its points; hilly platforms | `WorldObjectsTests`, `WorldEditorTests`; pictures |
| Multiplayer, up to 8: positions, chat, destruction, objects, cars | `ConnectionTests`, `MultiplayerTests`; two games on one computer |
| Fix: the car vanished when it hit something placed in the editor (materials newer than its list) | `CrushTests` |

Known: not tried between two computers yet; no collisions with other players or their cars; others do not see how
a car is dented, nor the boat; loose pieces fall a little differently on each computer (the still world of the host
counts); only the host can save the world.

## Known limitations after Phase 5

- Debris and water are not saved.
- One of two identical cathedral collapse runs had a single 0.58 s physics hitch while another game
  was running (the other run: 14 ms at most); the cause is not known.
  PhysX uses its own thread pool (3 threads) next to our job system.

## Known limitations after Phase 4

- Builder spheres that reach into chunks that are not yet generated (or outside the loaded
  vertical band) can be overwritten by generation or not rendered.

## Known limitations after Phase 3

- No device-removed recovery: the engine logs the reason and exits.
- The D3D12 debug layer was **not** exercised on the development machine because the
  Windows "Graphics Tools" optional feature is not installed there; validation-clean status
  is therefore unverified. See Troubleshooting.
- Mesh pool pages are never returned to the driver, even if they become empty.
- Rust terrain costs ~1 ms per chunk (three fBm layers per column); fine on 11 workers, but
  a candidate for caching column heights per chunk column.
- Saving runs on the main thread (~0.2 s for 2,800 chunks); it should snapshot and save on a
  job once edits make frequent saves useful.
- Streaming is horizontal only; the vertical band is fixed (chunk Y −2…6, −1.6 m to 5.6 m).
- The streaming edge is hidden by fog rather than by level of detail.
- Shading is flat color per material with a sun and fog: no shadows, ambient occlusion or
  textures. All voxels are opaque.
- No in-engine way to edit voxels yet (the `VoxelWorld::SetVoxel` API exists and is tested;
  interactive editing arrives with destruction in Phase 4).
