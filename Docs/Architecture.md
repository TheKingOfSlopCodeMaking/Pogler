# NOVA Voxel Engine — Technical Architecture

Status: **Phase 4 (Destruction) complete.** This document describes what exists and
the rules future phases build on. Sections marked *(planned)* describe intent, not code.

## 1. Goals and non-goals

NOVA is a destructible-voxel engine for Windows, built on Direct3D 12, in C++23 with Rust
for isolated data-processing systems.

Priorities, in order: correctness and stability → predictable performance → modularity →
features. Experimental rendering (DXR, GI) never becomes a hard requirement: the engine must
run on any feature-level 12_0 GPU with Shader Model 6.0.

## 2. World scale and coordinate system

| Convention | Value |
|---|---|
| World unit | 1 unit = 1 meter |
| **Voxel size** | **Fixed default of 2.5 cm × 2.5 cm × 2.5 cm** (`nova::voxel::kDefaultVoxelSize = 0.025f`) |
| Handedness | Left-handed, **+Y up**, +Z forward, +X right (Direct3D convention) |
| Matrices | DirectXMath row-vector convention: `clip = p * View * Projection`; transposed on upload to HLSL |
| Depth | **Reversed-Z, infinite far plane**: depth 1 at the near plane, 0 at infinity; clear to 0, test `GREATER` |
| Near plane | 1 cm (less than half a voxel) |
| Voxel layout in a chunk | **XZY**: `index = x + sizeX * (z + sizeZ * y)` (horizontal slices contiguous) |
| Chunk size | **32³ voxels = 0.8 m** (`kChunkEdge`, compile-time; ≤ 62 so local positions fit 6 bits) |
| Voxel | 2 bytes: a `MaterialId` (`u16`); material 0 is air |
| Coordinates | `VoxelCoord` (global voxels), `ChunkCoord`, `LocalCoord`; floor division, so voxel −1 is chunk −1, local 31 |
| Rendering space | **Camera-relative**: chunk origins minus camera position are computed in double precision on the CPU; the GPU only sees small offsets |

The voxel size is defined once in [Engine/Voxel/VoxelConstants.h](../Engine/Voxel/VoxelConstants.h)
and mirrored in Rust (`voxel_processing::VOXEL_SIZE_METERS`) and in `nova_ffi.h`
(`NOVA_VOXEL_SIZE_METERS`). A `static_assert` checks the C header against the C++ constant,
and the engine checks the linked Rust library at startup, refusing to run on a mismatch.
No system may hard-code a voxel size.

**Scale consequences.** 2.5 cm voxels mean 40 voxels per meter and 64,000 per cubic meter.
A 32³ chunk covers only 0.8 m. A 100 m × 100 m × 20 m area is 12.8 *billion* voxel cells
if stored densely. Phase 2–3 designs therefore must assume:

- sparse storage (empty/uniform chunks stored as a single value; palette compression for
  mixed chunks), never dense world arrays;
- larger logical chunks or a two-level hierarchy (bricks inside regions) to keep chunk
  counts and draw counts manageable;
- greedy meshing as a baseline, with GPU-driven or ray-marched rendering (Phase 7) likely
  required for large view distances;
- physics collision built from simplified shapes per region, never per voxel.

Reversed-Z with an infinite far plane is what makes centimeter voxels near the camera and
kilometer view distances coexist without z-fighting.

## 3. Layering and module map

```
                 ┌───────────────────────────────┐
                 │ Samples/Sandbox (NovaSandbox) │
                 └───────────────┬───────────────┘
                                 │
                       ┌─────────▼─────────┐
                       │   nova_runtime    │  Application loop, WorldSystem, CommandLine
                       └─┬─────┬─────┬─────┘
          ┌──────────────┘     │     └──────────────┐
 ┌────────▼──────┐   ┌─────────▼──────┐   ┌─────────▼──────┐
 │ nova_platform │   │ nova_renderer  │   │  nova_interop  │──► nova_rust (Cargo staticlib)
 │ SDL3 window,  │   │ D3D12 backend, │   │ C++ side of    │      nova_ffi ─► voxel_processing,
                                                                                world_generation, world_format
 │ input         │   │ ChunkRenderer  │   │ the Rust ABI   │
 └────────┬──────┘   └──┬──────────┬──┘   └─────────┬──────┘
          │   ┌─────────▼────┐ ┌───▼──────────┐     │
          │   │ nova_graphics│ │  nova_voxel  │     │
          │   │ camera,      │ │ chunks, world│     │
          │   │ frustum      │ │ mesher, mats │     │
          │   └──────┬───────┘ └───┬──────────┘     │
          └──────────┴─────────────▼────────────────┘
                         ┌────────────────┐
                         │   nova_core    │  log, assert, Result, time, paths, strings
                         └────────────────┘
```

| Module | Directory | Depends on | Responsibility |
|---|---|---|---|
| `nova_core` | `Engine/Core` | spdlog | Logging, assertions, `Result<T>`, time, paths, UTF-8 conversion, `RangeAllocator` |
| `nova_jobs` | `Engine/Jobs` | core | Worker threads, dependency-aware jobs (`JobSystem`) |
| `nova_platform` | `Engine/Platform` | core, SDL3 (private) | SDL lifetime, window, input (public headers do not include SDL) |
| `nova_voxel` | `Engine/Voxel` | core | Palette chunks, `VoxelWorld`, materials, chunk mesher, demo structures (no GPU code) |
| `nova_graphics` | `Engine/Graphics` | core, DirectXMath | Camera, frustum, fly-camera controller, time of day (no GPU code) |
| `nova_renderer` | `Engine/Renderer` | core, graphics, voxel, DirectX-Headers | D3D12 device, queues, heaps, swap chain, upload ring, chunk rendering |
| `nova_interop` | `Engine/Interop` | core, voxel, nova_rust (private) | Validated C++ wrappers over the Rust C ABI: module check, `TerrainGenerator`, `WorldArchive` (save/load), `StructureAnalyzer`, `ModelFile` (scripts and `.nvm`) |
| `nova_destruction` | `Engine/Destruction` | core, voxel | `DestructionSystem`: explosions, cuts, builds, destruction events |
| `nova_net` | `Engine/Net` | core, Winsock (private) | Packets and TCP connections |
| `nova_runtime` | `Engine/Runtime` | all of the above | Main loop, `WorldSystem` (streaming, generation + meshing jobs), `ModelStudio` (workshop), `PlacedModels`, tools, command line |

Rules:

- Dependencies point downward only. Platform, renderer and interop never include each other.
- `Renderer.h` exposes no D3D12 types (pImpl); `Input.h` and `Window.h` expose no SDL types.
  Gameplay and editor code will depend on engine interfaces, not on SDL or D3D12.
- Each module is a static library so it can be linked alone into tests.

## 4. Frame lifecycle

Single main thread:

1. `Input::BeginFrame()` clears per-frame edges and deltas.
2. Pump SDL events → input, resize, minimize, quit.
3. `Update(dt)`: build a device-independent `CameraControlInput` from input; the
   `FlyCameraController` updates the `Camera`. `dt` is clamped to 250 ms.
4. `WorldSystem::Update(cameraPos, 4 ms)`: apply finished generation/meshing jobs (insert
   chunks into the world, hand meshes to `Renderer::UploadChunkMesh`), then dispatch new jobs
   nearest-first: generation for queued chunks, meshing for dirty chunks whose six neighbours
   are settled. The 4 ms budget bounds only main-thread work (gathering mesh inputs).
5. `Render()`: the runtime builds a `FrameView` (camera-relative view-projection, camera
   position, sky/fog, sun) and hands it to `Renderer::RenderFrame`. The renderer holds no
   references to game state.
6. Present.

## 4a. Voxel data, generation, streaming and meshing

- `Chunk`: **palette-compressed** 32³ voxels: a palette of distinct voxels plus bit-packed
  indices of 0 (uniform), 1, 2, 4, 8 or 16 bits; indices never straddle a 64-bit word. Uniform
  chunks cost 2 bytes, typical surface chunks 4–16 KiB instead of 64 KiB dense. `Set()` grows
  the width as needed; `Compact()` rebuilds a minimal palette. Generators fill a dense
  `MaterialId` buffer and build the chunk once with `Chunk::FromMaterials` (O(voxels), using a
  per-thread lookup table). Same XZY layout as the Rust crates; a test checks the indices agree.
  Measured: a 12.8 m streaming radius holds 2,744 non-empty chunks (73 M solid voxels) in
  **9.1 MiB** — dense storage would need ~171 MiB.
- **Terrain** (Rust, `world_generation`): heightfield from three layers of seeded gradient-noise
  fBm (~24 m, ~6 m and ~1.5 m features), evaluated per column; sand below 30 cm, grass/dirt,
  snow above 2.75 m, stone below 7 voxels of soil. Pure function of (seed, coordinates);
  the generator is immutable and shared by all worker threads through the C ABI.
  No third-party noise crate, so a seed's terrain never changes with a dependency update.
- **Demo structures** (`DemoStructures`): house, tower, fence and crates near the origin,
  stamped into generated chunks and anchored to the terrain height (sampled once), so they
  work with any seed.
- **Streaming** (`WorldSystem`): loads every chunk column within `radiusChunks` (default 16 =
  12.8 m, XZ circle) in a vertical band (chunk Y −2…6), nearest first; unloads beyond
  radius + 2 (hysteresis). Results for chunks the camera has left are dropped. Chunks outside
  the loaded band count as air, so the edge of the loaded area gets closing walls; unloading
  a chunk dirties its loaded neighbours to close the new edge. Fog (0.06/m) hides the edge.
- **Saving/loading** (Rust, `world_format`; see [WorldFormat.md](WorldFormat.md)): F5 writes
  the seed and every loaded chunk (plus previously saved chunks that are streamed out) to
  `saves/world.nova`; at startup saved chunks replace generated ones. Measured: 2,828 chunks →
  8.93 MiB file in 186 ms; loaded back in 257 ms; screenshots before and after are identical.
- `VoxelWorld`: hash map `ChunkCoord → Chunk`. All-air chunks are never stored. Every edit
  marks the chunk dirty, plus any neighbour whose faces it touches (edits on a boundary).
  `TakeDirtyChunks()` hands the dirty set to the mesher.
- `ChunkNeighborhood`: copies a chunk plus a one-voxel shell from its 26 neighbours (34³),
  so meshing reads one flat array and border faces are culled correctly.
- `MeshChunk(…, Greedy)`: for each of the 6 face directions and each of 32 slices, finds the
  visible faces (solid voxel next to air) and covers them with maximal same-material rectangles.
  Works on bit masks: one 64-bit word per row of voxels, faces by shifting and masking, empty
  slices skipped. `Naive` emits one quad per face. The simple mesher this replaced is kept in
  `Tests/Voxel/ReferenceMesher.h`; a test compares the two vertex for vertex on random scenes.
- Vertex format: 8 bytes (`ChunkVertex`): 6-bit x/y/z chunk-local corner, 3-bit face, 16-bit
  material, 16 bits reserved (ambient occlusion). Quads are 4 vertices; every chunk shares
  one quad index buffer, sized for the worst case (3D checkerboard: 98,304 quads).
- Face winding: corners are emitted so `cross(p1 − p0, p2 − p0)` points along the face normal,
  i.e. clockwise from outside, which Direct3D's default rasterizer treats as front-facing.
  A unit test checks this for all six faces.
- `MaterialRegistry`: `MaterialId → {name, linear base color}`; id 0 = air. The table is
  copied into the upload ring every frame (bound as a root SRV) — it is a few hundred bytes.
- `WorldSystem` (runtime): runs generation and meshing as jobs, nearest chunks first, with at
  most 2 × workers jobs of each kind in flight so newly urgent chunks are not stuck behind a
  long queue. A chunk is meshed only when it and its six neighbours are settled (generated or
  outside the loaded band), so each chunk is meshed once at load. Measured load of the Phase 2
  demo scene (mid-range laptop GPU, 12 hardware threads): **Release 1.06 s on 1 worker → 0.15 s
  on 11**; Debug 3.81 s → 0.58 s. The streamed 12.8 m radius (7,173 chunk slots) loads in
  0.9–2.3 s in Release, depending on machine load.

*(planned, Phase 5)* Physics runs on a fixed-step accumulator independent of frame rate;
rendering interpolates between physics states.

## 4b. Destruction (Phase 4)

- **Editing**: `VoxelWorld::EditBox(min, max, visitMissing, fn)` visits a box chunk by chunk
  with direct chunk access and updates tracking once per chunk: the chunk is marked dirty, plus
  each neighbour whose shared face had a voxel change. Emptied chunks are released.
- **Modified tracking**: `VoxelWorld` remembers which chunks differ from what was generated or
  loaded (including chunks edited down to air). When streaming unloads a modified chunk,
  `WorldSystem` copies it into the thread-safe `ChunkStore`; the generator consults the store
  first, so edits survive leaving and coming back. F5 saves only modified chunks plus the store.
- **Aiming**: `RaycastVoxels` walks the grid in voxel space (double precision) with the
  Amanatides & Woo DDA and returns the hit voxel, entry face and exact point.
- **Material model**: each material has a strength in [0, 1] (sand 0.15, dirt 0.25, wood 0.35,
  brick 0.55, stone/concrete 0.70, metal 0.92). A voxel is removed when
  `power * falloff(d) + jitter > strength`, with `falloff = 1 − (d/r)²` for explosions and 1
  for cuts, and a deterministic per-voxel jitter (±0.08 / ±0.02) that roughens crater edges.
- **Events**: each operation returns and queues a `DestructionEvent` (voxels removed/resisted,
  per-material counts, timing). Logged now; consumed by physics in Phase 5.
- **Rendering stays separate**: destruction only edits voxels; the dirty set feeds the existing
  meshing jobs (High priority), so only affected chunks are re-meshed, off the main thread.
- **Tools** (runtime): explosion (click), laser (hold; power 0.95, cannot cut metal), builder
  (places concrete); R/F change the radius; a crosshair overlay (`OverlayPass`) shows the aim.
- Measured: a 1 m explosion in the brick house removes 9,015 voxels (11,677 resisted) in
  0.86 ms on the main thread.

## 4c. Physics, collapse and debris (Phase 5)

- **Physics engine**: NVIDIA PhysX 5.9.1, CPU simulation, built from source as static libraries
  (no packman, no CUDA). Hidden behind `physics::PhysicsWorld` (Engine/Physics): no PhysX type
  appears in any other header, so the engine could switch engines without touching gameplay
  code (Jolt Physics was integrated first and swapped for PhysX by replacing one .cpp file).
- **Scale tuning**: PhysX's defaults are for meter-scale objects; contact offset is 5 mm and rest
  offset 0 (a box rests within 5 mm of the ground), and debris uses speculative continuous
  collision detection so 2.5 cm pieces cannot tunnel through thin walls. (Swept CCD was dropped:
  in big collapses it occasionally gave a small fragment a NaN pose, which spread through its
  contacts until all rubble was gone. A piece whose pose is not finite is now removed at once.)
- **Fixed timestep**: 60 Hz, at most 4 steps per frame, rendering interpolates between the last
  two poses (lerp + slerp).
- **Structural check runs in Rust on a worker** (Phase 6, `DebrisSystem` + `interop::StructureAnalyzer`):
  on a destruction event the main thread takes a snapshot of the chunks around the damage (damage ± 96
  voxels horizontally, the whole loaded band vertically, at most 24 x 24 chunks) and records their
  versions. Nothing is copied: chunks are shared (`VoxelWorld::ShareChunk`), and an edit replaces a
  chunk that somebody still reads by a copy first. The snapshot is taken in slices of 1.5 ms per
  physics step; voxels removed in between only make loose parts looser. A high-priority job decodes them into voxel
  classes (air / natural ground / structural class with span / unknown), runs the Rust analysis
  (`voxel_processing::structure`: seeds, connectivity, stress — the same rules as the C++
  functions below, which remain as the reference for tests) and also prepares the pieces
  (collision boxes, meshes, buoyancy samples). The main thread then only removes the voxels,
  creates bodies and uploads meshes, about 2 ms per step until all are done. Everything small or crushed
  is taken out together, chunk by chunk (`VoxelWorld::ClearVoxels`), and becomes rubble.
  **Two lines of checks** (`StructureChecks`) run side by side, one check at a time each: a quick one
  (`max_structure_voxels = 0`: only connectivity, about 10 ms) lets what is cut loose fall at once and
  then hands its events to the full one, which also looks for overhangs and loads (about 200 ms for a
  million voxels). Events arriving while a line is busy wait for its next check; each line is a strict
  state machine (idle, capturing, analysing, applying), so that none can be lost. Voxel classes of chunks
  are kept between checks by chunk version (`StructureBlockCache`). Before applying, each part is compared
  with the world where chunk versions changed: the same → use the prepared piece; less of it → a worker
  makes it again from what is left (removals only make loose parts looser); after a Build → the
  whole check is repeated. Rubble that came to rest on a falling part gets a small check of its own. Chunks outside the snapshot count as unknown (anchoring), so a
  structure reaching more than ~2.4 m beyond the damage is treated as held (conservative).
  Measured (Release, same scenes, same results):

  | Blast | Before: main thread (C++ check + piece creation) | After: main thread | After: worker (decode + Rust + prepare) |
  |---|---|---|---|
  | Tower base, 1.6 m (1,133 pieces cut loose) | ~36 ms + ~38 ms | 0.7 + 5.0 ms | 10 + 24 + 21 ms |
  | House corner, 1.9 m (455 loose, 4 overhangs) | ~100 ms + spawn | 0.9 + 2.1 ms | 15 + 50 + 6 ms |

  The Rust analysis started slower than the C++ one (41 / 221 ms) and became faster after
  replacing hash maps by per-block arrays, collecting seeds block by block (only the faces of
  uniformly solid blocks can be exposed) and using shifts for power-of-two block indexing.
- **Structural integrity** (`voxel::FindDetachedClusters`): after a destruction event, every
  *exposed* solid voxel within r + 2 of the damage seeds a 6-connected flood fill. A component is
  anchored if it reaches below the loaded band (+16 voxels), a fully solid chunk, an unknown chunk,
  or exceeds 150,000 voxels (large masses count as ground); everything else is detached.
  Seeding exposed voxels inside the blast sphere matters: strong materials and the per-voxel
  jitter leave isolated fragments there, and seeding only the outer shell once left them floating
  in mid-air, where they held a falling tower up (regression test in `StructureTests`).
- **Debris** (`DebrisSystem`): clusters under 32 voxels become rubble (see below); the rest become one rigid
  body each, shaped as a compound of up to 16 boxes (`voxel::CoverWithBoxes`: starts from one box and keeps
  splitting the one with the most air in it, so every voxel is covered). Each box weighs what is in it, so
  `updateMassAndInertia` gives real mass and center of mass from material densities (stone
  2,600 kg/m³, brick 1,900, metal 7,800, ...). The number of boxes matters: a step costs about 1 ms per
  1,000 pairs of boxes near one another, and exact shapes of jagged pieces had up to 1,800 boxes. Each piece is rendered from its own voxel meshes
  (`RenderObjectId`), placed by an `ObjectTransform`; per-voxel color variation keeps the
  original world coordinates, so a piece looks identical after it breaks off.
- **World collision**: only near debris. Chunks within a piece's reach get a static box-compound
  collider (greedy boxes, materials ignored; a cover of 64 boxes where it would take more), rebuilt when `VoxelWorld::Version` changes. Boxes and
  PhysX shapes are made by jobs (`PhysicsWorld::PrepareStatic`); the main thread only swaps the finished
  body in, at most 1.5 ms per step. Until then the old one stays. A piece that touches a chunk which never
  had one is held where it is (`PhysicsWorld::SetHeld`) until it does; everything else goes on. Where only rubble was added, 40 steps lie between rebuilds. Sleeping
  pieces in a changed chunk are woken so they fall if their ground was blown away. Unused
  colliders are dropped after 2 s. While no piece reaches other chunks and `VoxelWorld::Revision`
  is the same, the search is skipped.
- **Fracture** (`voxel::SplitIntoFragments`, `BreakSpeed`, `FragmentCount`): a velocity change
  above a piece's break speed within one step is an impact. **Heavier pieces break sooner and into
  more parts**: break speed = (1.5 + 5 x mean material strength) m/s x (10 kg / mass)^0.15 (factor
  0.35-1.3), and the number of Voronoi cells grows with the impact energy (2-16). In the cathedral a
  6 kg candle ring breaks at 5.8 m/s, a 5.2 t pillar with its piece of vault at 1.8 m/s. Cells crowd around the point of impact
  (small rubble there, larger parts farther away), have jagged boundaries and are split into
  connected parts; fragments keep their voxels and colours and inherit the motion. They are
  prepared by a worker job, at most 6 at a time; at most 3 generations, pieces under 48 voxels
  never break.
- **Impacts on the world**: where a piece loses more than 400 J hitting the voxel world, that
  energy digs a crater (`DestructionSystem::Impact`), which can bring down what it fell on.
- **Shooting debris** (`destruction::DamagePiece`, `DebrisSystem::Raycast`): the tools aim at whatever
  the crosshair meets first, world or debris. Explosions and cuts are transformed into the grid of
  every piece they reach and remove voxels by the rule the world uses (`VoxelDamage`), on a worker;
  what still hangs together becomes the new pieces, with the old motion. The builder only builds on
  the world.
- **Settling**: PhysX stabilization, linear/angular damping 0.05/0.4 and a sleep threshold of
  0.01 J/kg; a piece whose fastest point stays under 15 cm/s for 1 s is put to sleep (PhysX only
  sleeps a touching group at once, and jagged fragments in a pile kept each other awake).
- **Stress** (`voxel::FindOverstressedParts`, after the connectivity check): materials are either
  natural ground (stone, dirt, grass, sand, snow: carry anything, never analysed) or structural
  (brick, concrete, wood, metal) with a span limit `maxSpanVoxels`. The structure touched by the
  damage is collected; voxels touching natural ground (or an unknown chunk, or the band bottom)
  are supports. A 0-1 BFS gives every voxel its horizontal distance to support (vertical steps
  free, horizontal steps cost 1); voxels beyond their material's limit, or unreachable, form
  clusters that drop as debris without a blast impulse. So a wall section hanging over a wide
  hole falls, and a roof loses the part that reaches too far from its last wall. The house
  foundation is stone (natural ground) so the house stands on it. Hanging is not free: every voxel
  downwards from what holds it costs reach too (2, or 1 for materials spanning 3.2 m or more, i.e.
  metal), so a pillar that lost its foot does not dangle from the vault, while a chain does.
- **Load** (`voxel_processing::loads`, Rust only, after the span check): the structure is cut into
  horizontal slices; for every cut, the weight above rests on the contact area at the cut, taken as
  one stiff section: stress = W / A plus bending from the distance between the load and the
  section's center. Where that exceeds the material's bearing strength (`Materials.cpp`: brick
  300 kPa, masonry 400, wood 600, concrete 800, metal 4,000) a thin layer is crushed and everything
  above falls as one piece; the rest is checked again (at most 12 rounds). So the heavier the part
  above, the sooner a weakened base gives way.
- **Whole world** (`voxel::SupportGraph`, `MassChecks`): the checks above only see what is around the
  damage and take larger things for held. So a second system keeps a graph of the whole world, one node
  per connected part of each chunk, brought up to date from the changed chunks only. After every loss,
  and 2 s after rubble settled, a look on a worker finds what does not reach the ground, reaches too far
  or is too heavy for what is under it, however large it is. A falling mass is divided into blocks of
  several chunks; where the load was too much its feet are crushed into rubble. The blocks start in one
  PhysX group, so that they do not jam against each other like an arch, and a block that does not hang
  together becomes several bodies. A mass nobody touched since loading is left alone. (Before, the
  middle of the Parliament hung in the air without its ground floor.)
- **Rest**: a piece that moved less than 4 cm in 45 steps is held, and let go when it is hit, or
  the ground or a neighbour changes. A piece that only creeps gets more damping
  (`PhysicsWorld::SetCalm`). Before, one moving piece kept a pile of 400 awake.
- **Crumbs**: small bits (up to 4,096 voxels) that touch a falling part only along an edge or corner
  fall with it instead of floating.
- **Budget**: 1,000,000 voxels per structure. In a larger one (the cathedral) the million voxels
  nearest to the damage are analysed breadth-first. What lies beyond holds them only where it
  reaches the ground by itself (depth-first search, downwards first); a free end beyond the budget
  joins the analysed part. (Without that check the front of the bus stop's canopy counted as
  support for its own rear and the canopy hung in the air with its wall gone.) Measured on the
  cathedral and the bus stop: 0.4-1.1 s on the worker, with a game using the machine at the same
  time, so a huge building starts to fall up to a second after the blast; the frame rate is not affected.

## 4c-2. Rubble (Phase 9)

What the hammer, an explosion or the laser knocks out does not vanish: it breaks into grains that
fall, bounce, come to rest and become voxels of the world again.

- **Breaking** (`destruction::MakeRubble`): the removed voxels are cut into boxes of irregular size and
  one material, up to 6 voxels long (10 when so much breaks at once that they have to be coarse). A
  hammer blow keeps everything; explosions turn part of it to dust, the laser more. Done by jobs.
- **Falling** (`destruction::RubbleSimulation`): not PhysX. A grain is a point with a size that moves
  through a bit grid of the voxels around it, collides, and settles into free cells next to its place.
  It runs on a worker, one job per batch of steps; at most 40,000 grains move at once.
- **Placing** (`RubbleSystem`): settled grains are written into the world with `VoxelWorld::FillBoxes`
  (air only), a chunk at a time once nothing moves in it anymore or after 1.2 s, because every changed
  chunk needs a new mesh and ray tracing structure. From then on it is ordinary world: it can be stood on,
  knocked out again, and is saved. Nothing is placed inside the character.
- **Drawing**: instanced boxes in the chunk renderer (`VSGrain`), interpolated between steps. While they
  move they cast no ray-traced shadows (they do with the shadow map).
- **Limit**: when more than 40,000 grains would have to move at once, the rest of the material is lost.
  At most `kMaxHeld` grains lie on debris; the rest shrinks away. (Their timer once started at a
  million, where a 32-bit float swallows steps of 1/60 s, so thousands of them hung in the air forever.)

## 4d. Water (Phase 5, moved to a worker in Phase 9)

- **Threading** (`WaterSystem`): simulation and meshing run as one job at a time on a worker, so the
  frame rate does not depend on how much water moves. Between jobs the main thread publishes the
  result (an immutable `WaterView` for buoyancy), hands over pours, and lets the simulation look at
  changed voxels (`PrepareStep`), which wakes the water beside them.
- **Simulation** (`water::WaterSimulation`, Engine/Water; rewritten, the cell automaton is gone):
  every open vertical run of a voxel column (a *span*) holds one body of water with a continuous
  surface height. Neighbouring spans are joined by *faces* with their own flow velocity, so water
  has momentum: it accelerates toward the lower surface, is slowed by friction, and never leaves a
  span faster than its content allows. Volume only moves between spans, so none is created or lost.
- **Pressure**: a span that is full to its ceiling stores the head above it as a 5 % overfill (a
  Preissmann slot), so connected vessels and deep holes follow the same rule as open water.
  `fedLevel` caps that pressure at the level of the water feeding it, and the limiter counts what
  really leaves a span before it accepts more; without both, water shot up out of ragged holes.
- **Falling water**: over an edge it leaves the columns as ballistic parcels (v = sqrt(2 g h) out of
  a hole) and brings its momentum along where it lands. A body without a floor falls as a whole, so
  water cannot hang in the air. A surface step above one voxel per column breaks like a wave, which
  keeps jets from pushing ragged walls of water ahead of them.
- **Cost** is per column, not per voxel: the full demo tank is 3,136 columns instead of 169,000
  cells. Tiles (32 x 32 columns) take 1, 2 or 4 substeps as their water needs, large floods use up
  to 3 helper threads (`jobs::ParallelTeam`), still tiles sleep and cost nothing. Under load all
  water slows down together; the frame rate does not.
- **World coupling** (`WaterSystem`): `PrepareStep` compares the versions of the chunks water
  touches and rebuilds the spans of changed tiles around their water, whatever made the change.
  Unloaded chunks block water. It fills the demo tank when its chunks are loaded. The water tool is
  a jet (3 m/s, at most 625 litres/s) whose volume follows the time, not the frame rate.
- **Rendering** (`water::MeshWaterTile`, `WaterRenderer`): per tile a smooth surface with heights
  shared at the corners of neighbouring columns, sides where the water ends in the open, undersides
  of falling bodies, and droplets for the parcels. 16-byte vertices in a separate mesh pool; drawn
  after the opaque pass, alpha-blended, depth-tested without depth writes, with ripples, foam,
  Fresnel, sun glint and fog in `Water.hlsl`. Meshed on the worker, uploaded by the main thread.
- **Buoyancy** (`water::ComputeBuoyancy`, applied by `DebrisSystem` before each physics step):
  every piece has up to 64 sample points spread over its voxels, each standing for an equal share
  of its volume. A submerged sample (`WaterSimulation::SubmergedFraction`, smooth over half a
  voxel at the surface) gets the lift of the water it displaces and a linear drag against its own
  velocity (4 /s per displaced mass), applied at the sample point, so pieces float at the depth
  their density gives (wood 70 %), turn to a stable orientation, and sink slowly (stone ~4 m/s
  terminal speed). Sleeping pieces stay asleep unless how deep they sit changes by 5 %. The demo
  drops a 60 x 15 x 40 cm wooden raft into the tank once it is filled.
- **Not yet**: water in save files, debris displacing water.

## 4e. Models

How to use it: [Modeling.md](Modeling.md).

- **`voxel_model` (Rust)** runs modelling scripts (Rhai) and reads and writes `.nvm` files. The
  result is a dense grid of palette indices (0 = air, at most 255 colours) plus palette, light and
  views. Scripts can only read scripts beside them; operations, tested voxels and copies are limited.
- **`voxel::VoxelModel`, `ModelEditor`** (C++): the same model for the engine; clicked edits with undo
  and mirroring. Palette colours become materials that take strength, span and density from the
  material they are based on (`base`, default `masonry`).
- **`ModelStudio`** (`--model`): the model on an empty floor; scripts are rebuilt on a worker when a
  file in their folder is saved. Chunks known to be empty take no generation job.
- **`PlacedModels`** (`--place`): models are stamped into chunks as they are generated, so a save
  still holds only changed chunks. `<world>.models` lists the models and their materials in order,
  because saved chunks refer to materials by number.

## 4f. Scenes, character and boat

- **`Scene`** parses the text file; its models are stamped like `--place`. `StartActors` waits until the
  columns around the character and the boat are loaded, not for the whole world.
- **`CharacterMotion`** is a box moved through voxels, without the renderer or PhysX, so it is unit tested.
  Loose objects are found with rays (`objectDistance`).
- **`HeroRig`** cuts `Models/hero.rhai` into 11 parts and places them each frame from a `HeroPose`.
- **`Player`** joins both with the camera (kept out of walls and the boat by five rays, a ball of 12 cm)
  and the hammer, a small explosion at what the swing meets first, within 24 degrees of the aim.
- **`RocketLauncher`** is the thing itself: it lies on the ground (falls or floats if that goes), then
  hangs on the character's shoulder or back, reloads in 0.95 s, never runs out. `RocketFlight` moves the
  rockets (14 to 48 m/s) without renderer or physics; what they hit comes from a callback, so it is unit
  tested. A hit is `DestructionSystem::Explode` with 1.5 m. `HeroRig` bends the arms to the grips with
  two-bone IK.
- **`FireEffects`**: flames, smoke, sparks, dust and spray are up to 5,000 cubes drawn like rubble, only for
  show. Up to four flash lights (muzzle, explosions) are added in the chunk shader, without shadows.
- **Boat**: a debris piece that never shatters from bumps. `ComputeBoatForces` gives lift per hull column,
  drag, propeller and rudder; sideways forces act at the height of the center of mass, or it would tip over
  in turns.

## 4g. Car and crashes

Nothing about a crash is set anywhere; it follows from mass, speed and the strength of the materials.

- **`Car`** (`MakeCarKit`) takes the model apart into body and wheels. Mass, center of mass and inertia are
  summed over every voxel and handed to PhysX (`PhysicsWorld::SetMass`): what the few collision boxes would
  give is slightly off the middle, and the car pulled to one side.
- **`CarDynamics`**: per wheel a spring, a damper and a tyre (Pacejka's curve, less grip per kg under load),
  engine torque over rpm, gears, brakes, drag and downforce, in sub-steps. It only returns impulses, so it is
  unit tested without PhysX. The spring speed is measured away from the ground, not along the car's own
  upright: otherwise a squatting car seems to rise as it drives.
- **`CrushSolver`** replaces PhysX contacts with the world while the car is fast (a "ghost" for PhysX above
  2 m/s). The body moves in steps of half a voxel; where a voxel of it meets one of the world, the weaker one
  gives way at its crush stress, and force x way is taken from the motion. Pressed cells grow denser and pass
  the push on, so the front folds up. A wall breaks out if it is pressed harder than its shear strength holds.
- After a dent a worker makes new shape, meshes and mass (`Car::StartRefresh`). What lost its connection falls
  off, a wheel goes when its mount is pressed away, the engine dies when too much of it is gone.
- What the car knocks out of the world becomes rubble that keeps its speed (`DestructionSystem::Break`).
- Simplified: the tyre has no temperature or pressure, impacts with loose pieces dent by energy only, and how
  loose pieces shatter (`BreakSpeed`, `FragmentCount`) is still a rule of thumb.

## 4h. Main menu and music

- `MainMenu` (Runtime) is only the logic: layout in pixels and the PLAY button. A click counts when it begins and
  ends on the button, so the game never starts with the hammer button held down.
- The background keeps its proportions and covers the window; what does not fit is cut off evenly.
- The world loads behind the menu. Building a scene's models takes about 3 s, so `BuildSceneModels` runs on a thread of
  its own while the main thread draws the menu; it must not touch the window or the renderer. After PLAY the menu
  stays (the button pulses) until the world stands, 6 s at most.
- `FrameView::images` replaces the world with pictures (`ImagePass`, with mip levels): the GPU draws two quads and
  still takes in uploads, no scene passes.
- `Music` decodes the song on its own thread (`AudioFile`, Windows Media Foundation), one second ahead, into an
  SDL audio stream; it repeats and fades out when the game begins. No sound device or file: a warning, no music.
- The background is a video: `VideoPlayer` decodes it on its own thread (`VideoFile`, Media Foundation, on the processor)
  six pictures ahead and starts over at the end; its own sound is ignored. The main thread takes the picture of the moment
  and skips late ones, so the video never holds up a frame. It reaches the GPU as NV12 in two textures (brightness;
  color at half size), and `PSVideo` in `Image.hlsl` turns it into RGB (`ColorsOf`: BT.601/709, both ranges).
  Decoding stops when the game begins. If the video cannot be played, `UI/Menu.png` takes its place.
- Scripted runs click PLAY by themselves and are silent. `SDL_AUDIO_DRIVER=disk` with `SDL_AUDIO_DISK_OUTPUT_FILE` writes
  their sound to a file instead, for checks.

## 4i. Hills, chat, in-game editor, multiplayer

- **Hills** (`voxel::Hills`): a landscape from layered noise with flat clearings, 200 x 200 m in
  `Scenes/hills.scene`. Far chunks are meshed coarser. Steps of a distant slope are thinner than a pixel and
  flickered (each step's top and side has its own light); the shader fades to the average slope there (`SlopeNormal`).
- **`Chat`** knows lines and commands, not what they do or how they look: whoever owns something adds its command
  (`AddCommand`). `ChatPanel` draws it.
- **`ObjectSpec`** is what an object is and where, as one line of text: a model, a hilly platform (`relief`) or a
  road through points. The same line goes into scene files, saved worlds and to other players.
- **`WorldObjects`** builds objects into the voxel world with worker jobs (`WorldShape` says which voxels) and keeps
  what was there before, so an object can be moved or taken away. Afterwards its voxels are ordinary world: they
  break, fall and carry weight.
- **`WorldEditor`** is the mouse logic and undo, without UI or renderer, so it is unit tested; `BuildPanel` is the
  panel. A road is bent by dragging its points; its line is a smooth curve through them.
- **`nova_net`** (`Engine/Net`): packets and TCP connections (Winsock), nothing about the game.
- **`Multiplayer`**: up to 8 players; one of them is the host and passes everything on. Sent are positions
  (played back 120 ms late, blended), chat, blows and explosions, objects, the hour. Every computer works out
  the physics itself; the results drift apart, so chunks are compared by content hash once they have been
  still for 1.5 s, and the host's version replaces a different one (`ChunkSync`, by material name).
- Received data is checked: sizes, numbers and object lines have limits, and a scene that differs is refused.
- Whoever keeps a copy of the material list must hear of new ones (`Application::MaterialsChanged`): objects bring
  their own materials while the game runs.

## 4j. Game menu, settings, DLSS and HDR

- `Settings` (Runtime) is what the player sets, one list of names and ranges for reading and writing `settings.ini`.
  Scripted runs neither read nor write it. `PauseMenu` (Runtime) is only the logic: pages of rows, their layout in
  menu pixels, keyboard and mouse; it changes a `Settings` and says what else is to be done. `Editor::DrawMenu`
  paints its `MenuPanel` with ImGui's draw list. `ApplicationMenu.cpp` ties them to the window and the renderer.
- The menu pauses the game: only streaming goes on, and the clock of water and clouds stands. Playing together it does not.
- **Sizes**: the scene is drawn at `renderSize`, TAA or DLSS turns it into `resolvedSize`, tone mapping fits that into the
  window (Catmull-Rom if they differ). Without DLSS and at 100 % all three are the same and nothing is scaled.
- **DLSS** (`Dlss`, the only file that knows the NGX SDK) takes the place of TAA: jittered HDR color, depth and motion
  vectors in, the full-size HDR picture out, before bloom and tone mapping. More jitter phases the smaller the scene.
  `CreateFeature` is recorded into the first command list after a change. If DLSS fails, the frame is shown as it is and the
  next ones use TAA; the menu shows the reason.
- **Motion vectors** (only with DLSS): `PSVelocity` from depth and the camera for the still world; over it
  `VoxelMotion.hlsl` draws every object whose pose changed since the last frame, and the rubble (between its two poses),
  against the prepass depth. In pixels of the scene, from now to the last frame, without jitter.
- **Layers**: for HDR and frame generation the user interface is drawn into a target of its own and laid over the
  picture at the end. Otherwise it goes straight into the back buffer as before, at no cost.
- **Frame generation** (DLSS 3): the finished picture, the one without UI, depth and motion go in, 1-3 pictures between the
  last frame and this one come out. `FramePresenter` shows them: a thread of its own waits for the GPU, copies each to a back
  buffer and presents, spread over the smoothed time a frame takes (with V-Sync the screen sets the pace). It has a
  high-priority queue of its own, which the swap chain presents through meanwhile (`ResizeBuffers1`): on the render queue the
  copies would wait behind the next frame. At most two frames
  are on their way, then the render thread waits. Nothing is generated in the menu, after a jump of the camera or after
  a change of the targets.
- **HDR**: `R10G10B10A2` with the HDR10 color space. Up to white paper the picture is the one of an SDR screen (same ACES
  curve); what is brighter goes on up to the peak the screen reports instead of being cut off. Shaders for both kinds of
  screen are created at the start, so switching compiles nothing.

## 5. GPU synchronization model

- One direct queue with one fence (`dx12::CommandQueue`), and the presenter's while frames are generated. Fence values increase
  monotonically; `Signal()` returns the value that marks "everything submitted so far".
- `Renderer::kFramesInFlight = 2`. Each in-flight frame owns a command allocator and the
  fence value of its last submission. Before reusing a frame slot, the CPU waits for that
  value. One command list is reset each frame against the current slot's allocator.
- The swap chain (3 buffers, flip-discard) uses a **frame-latency waitable object**
  (`SetMaximumFrameLatency(2)`), waited on at the top of each frame, which bounds CPU run-ahead
  and keeps input latency low.
- Resize flushes the queue, resizes buffers, recreates the depth buffer and the render targets. So does a change
  of the display options that needs other targets (`Renderer::SetDisplayOptions`: DLSS, render scale, HDR).
- With frame generation `FramePresenter` presents instead: see 4j.
- Tearing (`DXGI_PRESENT_ALLOW_TEARING`) is used when vsync is off and supported.
- `Present` returning `DEVICE_REMOVED/RESET` logs `GetDeviceRemovedReason` and terminates
  (device recovery is a known limitation).

*(planned)* Async compute and copy queues each get their own `CommandQueue`; cross-queue
dependencies use fence waits, never CPU round trips.

### Resource lifetime and uploads (Phase 2)

- `UploadRing` (64 MiB, persistently mapped UPLOAD heap): per-frame constants, the material
  table and staging copies. Allocations are tagged with the frame's fence value at
  `FinishFrame()` and reclaimed by `Retire(completedFence)`. An allocation never straddles the
  end of the buffer; if there is no room, the caller defers to a later frame. Meshes and ray tracing
  input use `AllocateBulk`, which leaves a quarter of the ring free: they once filled it, and the world
  was not drawn for a frame.
- Chunk meshes are queued on the CPU (`QueueUpload`, newest data per chunk wins) and copied,
  up to **8 MiB per frame** (at least one mesh always goes through), into a `GpuMeshPool`:
  16 MiB DEFAULT-heap pages, suballocated with a `RangeAllocator` (first fit, coalescing,
  16-byte alignment). New pages are created on demand.
- Page states: buffers decay to `COMMON` after every `ExecuteCommandLists`; a copy implicitly
  promotes a page to `COPY_DEST`, and one explicit `COPY_DEST → VERTEX_AND_CONSTANT_BUFFER`
  barrier per touched page follows the frame's copies. Untouched pages are implicitly
  promoted to the vertex-buffer read state when drawn.
- Replaced or removed meshes are freed in the pool only after the GPU passes
  `CommandQueue::NextFenceValue()` as it was when they were retired (frames in flight may
  still read them).

## 6. Rendering

- Back buffers are `R8G8B8A8_UNORM`; render-target views are `_SRGB`, so shaders output
  linear color and the hardware applies sRGB encoding.
- Depth is `D32_FLOAT`, reversed-Z.
- HLSL is compiled **offline** by DXC (Shader Model 6.0, HLSL 2021, warnings as errors) into
  `<bin>/shaders/*.cso`. Debug builds embed debug info; Release strips it.
- Root signatures are authored in HLSL (`[RootSignature(...)]`) and extracted from the
  vertex shader blob, so a shader and its binding layout cannot drift apart.
- `ChunkRenderer` (`VoxelChunk.hlsl`): root signature = CBV b0 (frame constants, from the
  upload ring), SRV t0 (material table), 8 root constants b1 (chunk offset relative to the
  camera + chunk origin in voxels).
- **GPU-driven drawing** (`ChunkCuller`, `ChunkCull.hlsl`): meshes, objects and ray tracing instances
  live in tables on the GPU (`GpuArray`: only changed entries are copied), and compute shaders write
  the indirect draws, so CPU time hardly depends on how much there is to draw. Occlusion culling in
  two phases: what was visible in the last frame is drawn first (depth only) and becomes a depth
  pyramid; everything else is tested against that, and what turns out to be visible is added.
  Nothing is missing for a frame. Only the shadow map still gets its list from the CPU.
- **Frustum culling** per chunk mesh, against its tight bounds, in camera-relative space. Planes are extracted from the view-projection matrix (Gribb–Hartmann); with the
  infinite reversed-Z projection the far plane is degenerate and dropped — distance limits
  are a streaming concern, not a culling one.
- **Camera-relative rendering**: `Camera::ViewProjectionCameraRelative()` keeps the camera at
  the origin; per-chunk offsets `origin × voxelSize − cameraPos` are computed in double
  precision, so precision does not degrade far from the world origin.
- **Frame (Phase 7)**: upload copies → sun shadow map → depth prepass → SSAO + blur → HDR scene
  (sky, opaque chunks with depth read-only, water) → TAA resolve → bloom chain → tone map into
  the back buffer → crosshair → present. The camera projection is jittered every frame for TAA
  (Halton 2,3, 8 samples); the shadow pass is not.
- **Depth prepass**: all chunk meshes depth-only with the main vertex shader; the depth buffer
  (`R32_TYPELESS`: DSV `D32_FLOAT`, SRV `R32_FLOAT`) then goes to `DEPTH_READ |
  PIXEL_SHADER_RESOURCE` and is bound through a read-only DSV, so the main pass (`GREATER_EQUAL`,
  no depth writes, zero overdraw), water and the screen-space passes can use it at once.
- **SSAO**: computed at half resolution (a quarter of the pixels) from the full-resolution depth, 12 samples in a normal-oriented hemisphere of 0.5 m (golden-angle
  spiral, randomly rotated per pixel with interleaved gradient noise that changes every frame, so
  TAA averages the noise), normals rebuilt from neighbouring depths, a range check against far
  occluders, strength 2. One depth-aware pass then blurs it and upsamples it to full resolution
  (4x4 half-resolution texels, tent and relative-depth weights, so it does not bleed across
  silhouettes); the main pass multiplies only the ambient (sky) light by it. GPU time 0.50 ->
  0.21 ms (Release, mid-range laptop GPU, 1600x900), at the cost of slightly more grain in the raw AO.
- **TAA**: the history is reprojected with the camera motion (static world; positions from depth,
  previous unjittered view-projection, camera delta), clamped to the current 3x3 neighbourhood in
  YCoCg, and blended 10 % current / 90 % history with inverse-luminance weights; two history
  targets ping-pong. History is reset on resize. TAA does not use the motion vectors that DLSS gets (4j), so
  moving debris can trail slightly (the clamp limits it).
- **Bloom**: 13-tap downsampling from the TAA result through five `R11G11B10_FLOAT` levels
  (1/2 .. 1/32) with a soft threshold at HDR brightness 1.5 on the first, then 3x3-tent
  upsampling added back level by level; the tone mapper adds 6 % of it. In the demo view mostly the
  sun (disc and glow) exceeds the threshold.
- **Debug views**: `--debug-view ssao | bloom | notaa`.
- **Ray-traced sun shadows (DXR)**, when the device has ray tracing tier 1.1 and Shader Model
  6.5 (else the shadow map; `--no-rt` forces it, **T** toggles in game):
  - `RayTracingScene` keeps one BLAS per chunk mesh (world chunks and debris pieces). Positions
    are unpacked on the CPU into `R16G16B16A16_FLOAT` in the upload ring (exact for the integer
    corners 0..32) and indexed by a quad index buffer in an upload heap (always `GENERIC_READ`, a
    valid build input). BLAS memory is suballocated from 8 MiB pages (`RangeAllocator`, 256-byte
    alignment; pages that become empty are released, except one spare); a 64 MiB scratch buffer is bumped per frame, at most 96 builds, 90,000 quads (GPU time) and 2.5 ms of CPU time per frame (the
    rest wait). The next page is created ahead on another thread, as that takes milliseconds. Replaced and removed structures are freed after the release fence.
  - Compaction: BLAS are built with `ALLOW_COMPACTION` and report their compacted size (post-build
    info, read back once the build's frame has finished). They are then copied into a right-sized
    allocation and the original is freed after the fence. Demo scene, 2,001 BLAS: 51.8 -> 18.7 MiB
    used, 64 -> 24 MiB of video memory reserved.
  - Two TLAS. The world's holds all chunk meshes relative to a fixed anchor point and is rebuilt
    only when a chunk's structure changed or the camera is more than 200 m from the anchor. The
    moving one (debris, boat, character) is rebuilt every frame with camera-relative transforms
    (rotation × voxel size | translation, computed in double like the rasterizer), so debris moves
    without BLAS rebuilds. Rays go through both; the shader moves their origin by
    `g_CameraFromAnchor` for the first. The buffers are double-buffered and grow with headroom.
  - The main pass uses a Shader Model 6.5 variant of the chunk pixel shader
    (`VoxelChunkRT.ps`, `-D NOVA_RAYTRACING=1`): one inline `RayQuery` per pixel towards a random
    point of the sun disc (≈0.5°, varied per pixel and frame), `ACCEPT_FIRST_HIT_AND_END_SEARCH`,
    origin pushed 0.05 voxel off the face. TAA turns the per-frame noise into soft penumbrae. The
    TLAS are root SRVs (t3 world, t7 moving). The 4096² shadow-map pass is skipped while tracing.
  - Measured (Release, mid-range laptop GPU, 1600x900, demo scene, 20,000 frames): 1.42 ms per frame
    (706 FPS) traced vs 1.74 ms (575 FPS) with the shadow map. Demo scene then: 2,054 BLAS, 59.8 MiB (before compaction).
- **Shading**: per-material color with per-voxel brightness variation (hashed from the global
  voxel coordinate, so it is stable and also visible on merged greedy quads); HDR sun
  (intensity 2.6) times shadow visibility; hemispherical sky/ground ambient; per-corner voxel
  ambient occlusion; exponential distance fog towards the horizon color.
- **Voxel ambient occlusion** (`MeshChunk`): each face corner gets 0..3 from the three voxels
  around it in the layer in front of the face (2 bits in the vertex). Greedy merging compares
  material *and* the four corner values, so merged quads interpolate exactly; the quad is split
  along its darker diagonal. Cost: about twice the quads on the demo terrain (184k → 359k; each
  terrain step changes the AO of the cells next to it), still trivial for the GPU. At 2.5 cm
  voxels the effect is visible only close up.
- **Sun shadows**: one 4096² `D32` map (resource `R32_TYPELESS`, SRV `R32_FLOAT`) following the
  camera, 40 m across (≈1 cm per texel) and 80 m deep, snapped to whole texels in light space so
  edges do not shimmer. All chunk meshes (world and debris) are drawn depth-only from the sun
  (no culling, slope-scaled bias, depth clipping off), culled against the light's orthographic
  frustum. The chunk shader offsets the point by 0.75 voxel along the face normal and takes a
  3x3 PCF with a comparison sampler (static sampler in the HLSL root signature; the map is bound
  through a descriptor table in the shader-visible SRV heap). Water neither casts nor receives.
- **Indirect light** (`LightVolume`, `LightVolume.hlsl`): a window of 25.6 x 12.8 x 25.6 m around the
  camera is kept on the GPU as 10 cm cells (colour, coverage, glow). Compute shaders trace a few
  rays per frame from some of the cells and average over time, so glowing materials and sunlit
  surfaces light their surroundings and rooms are darker than the open air. Needs no ray tracing
  hardware. Moving debris receives this light but neither blocks nor gives it. A second instance with
  40 cm cells (102 x 26 x 102 m; `voxel::CoarsenLightCells`) takes over where the first one ends, faded
  over 3 m; before, everything out there had one constant light and the lit area ended in a hard line.
  **Lamps**: glowing cells close together are one lamp (`voxel::FindGlow`, at most 512, the closest in
  more detail). What each lamp would give without anything in between is summed up exactly; three rays
  per cell and visit only measure how much of it is blocked. (Picking lamps at random was so noisy that
  walls and pavement got blotches whenever little could be averaged.) Lamps that give a block of 8^3
  cells less than 1.2 % of its light are weighed once per block instead of per cell.
  **Changes**: only what is near a change (4.8 m) forgets its old light quickly; everything does when sun,
  sky or a lamp changes. Before, every settled grain of rubble shortened the average of the whole
  window from 160 to 16 visits, which made the blotches permanent during a long destruction. A chunk
  traced 100 times counts as settled and takes its turn among 48 chunks per frame. A cell that gets
  filled clears both its light and its direction: cells cut by a surface count only 0.02 when the
  shader interpolates, so a stale direction next to them multiplied the light there (bright dots on
  the ground at night, blotches on lit walls).
- **Time of day** (`DayCycle`, `nova_graphics`): a pure function from the hour to sun or moon
  position, light colour and brightness, sky colours, stars, exposure and bloom. The sun runs on a
  circle through its default position (exactly the default light at 12:00), the moon is opposite.
  There is one directional light: the two swap at the horizon, where both are faded out, so
  shadows, reflections and indirect light need no second path. The runtime writes the result into
  the editor's settings when the hour changes; values set by hand stay until then. Models in the
  workshop keep the light of their script.
- **Material surface**: glow, gloss (one reflected ray per pixel with DXR, else only the blurred
  indirect light from that direction) and grain (a brightness speckle per voxel).
- **UI**: drawn through a non-sRGB view of the back buffer, because ImGui's colours are already sRGB.
- **HDR and sky**: the scene renders into `R16G16B16A16_FLOAT`. The sky is a full-screen pass
  drawn first (view ray from the inverse camera-relative view-projection): horizon-to-zenith
  gradient, haze below the horizon, sun or moon disc and glow, procedural stars; geometry then covers
  it. Tone mapping: exposure (0.8 by day, 1.0 at night) and the ACES filmic fit, into the `_SRGB` back buffer view.
- Measured (Release, mid-range laptop GPU, 1600x900, demo scene, 20,000 frames): ~0.66 ms per frame
  before Phase 7; 1.06 ms (948 FPS) with shadows + HDR + sky + tone mapping; 1.74 ms (575 FPS)
  with the depth prepass, SSAO, TAA and bloom added.
- With the debug layer on, D3D12 validation messages are routed into the engine log via
  `ID3D12InfoQueue1` and the debugger breaks on errors when attached.

## 7. Error handling policy

| Situation | Mechanism |
|---|---|
| Recoverable failure (file missing, unsupported GPU, bad argument) | Return `nova::Result<T>` (`std::expected<T, Error>`) |
| Programmer invariant | `NOVA_ASSERT` / `NOVA_ASSERT_MSG` (Debug and development builds) |
| Must-hold condition in every build | `NOVA_VERIFY`, `Fatal()` |
| HRESULT in a `Result`-returning function | `NOVA_HR_TRY` |
| HRESULT that only fails on device loss or misuse | `NOVA_HR_VERIFY` (fatal) |

Engine code does not throw. Startup failures are shown to the user in a message box and
logged; the process exits with code 1.

## 8. C++ / Rust boundary

The only crate C++ links is `nova_ffi` (`staticlib`). The other crates
(`voxel_processing`, `world_generation`, `world_format`; `asset_pipeline` later) are plain
safe Rust libraries with no `unsafe`, which `nova_ffi` wraps. This keeps one copy of Rust `std` in the binary and keeps all `unsafe` in
one small crate.

Rules (enforced by review; violations are bugs):

1. Only `#[repr(C)]` plain data, fixed-width integers, floats and raw pointers cross.
   No Rust references, `String`, `Vec`, slices or trait objects; no C++ classes.
2. Errors are `NovaStatus` (`int32_t`) codes, not Rust enums, so C++ can never send an
   out-of-range enum value into Rust.
3. Panics never unwind into C++: `panic = "abort"` in both Cargo profiles, and `extern "C"`
   aborts on unwind (Rust ≥ 1.81). C++ exceptions never enter Rust (engine code does not throw).
4. Ownership is documented on every function. Strings returned by Rust are static unless
   stated otherwise. Rust-owned objects are opaque handles (`NovaTerrainGenerator`,
   `NovaWorldWriter`, `NovaWorldReader`, `NovaStructureAnalyzer`) released only by their
   matching `*_destroy`; C++ wraps each in an RAII owner. Buffers passed into Rust are read,
   copied or written in place during the call — Rust never keeps pointers to C++ memory.
5. Output parameters are written only on success.
6. `nova_ffi.h` is maintained by hand next to `lib.rs`. Changing a signature, layout or
   constant bumps `NOVA_FFI_ABI_VERSION`; the engine checks the version at startup.
7. `unsafe` is allowed only in `nova_ffi`, with a `// SAFETY:` comment and a `# Safety`
   doc section. `unsafe_op_in_unsafe_fn` is a hard error.

Build integration: CMake runs `cargo build -p nova_ffi --profile dev|release` into
`<build>/cargo`, then links `nova_ffi.lib` plus the system libraries Rust `std` needs
(`kernel32 ntdll userenv ws2_32 dbghelp synchronization`). Rust always uses the release
CRT, so Debug C++ links with `/NODEFAULTLIB:msvcrt.lib`.

Current ABI (**v6**):
- v1: `nova_ffi_abi_version`, `nova_ffi_build_info`, `nova_ffi_status_string`,
  `nova_voxel_size_meters`, `nova_voxel_linear_index`.
- v2: `nova_terrain_create/destroy/surface_height/generate_chunk` (thread-safe generator).
- v3: `nova_world_writer_*`, `nova_world_reader_*`; status codes `IO_ERROR`,
  `CORRUPT_DATA`, `UNSUPPORTED_VERSION`.
- v4: `nova_structure_create/destroy/analyze/cluster_count/cluster/cluster_voxels`
  (structural analysis on a region snapshot of voxel classes).
- v5: the load check: density and bearing strength per voxel class.
- v6: `nova_model_*`: load a script or `.nvm`, read size, palette, views and voxels, save. A failed
  load still returns a handle with a readable message (`nova_model_message`).

Testing the boundary: every exported function has Rust unit tests for its success and error
paths (null pointers, bad sizes, wrong lengths); C++ tests call the real library. The
structural analysis is additionally checked by **differential tests**: 30 random damaged scenes
(walls, slabs, posts, cantilevers, a carved blast) are analysed by the C++ reference
implementation and by Rust through the C ABI, and the sets of clusters must be identical
(`StructureAnalyzerTests`), plus a Rust property test (40 random scenes: clusters connected,
disjoint, detached ones touching neither ground nor other solids). Fuzzing with cargo-fuzz
needs a nightly toolchain and is not set up.

## 9. Memory policy

- RAII everywhere: `std::unique_ptr` for owned engine objects, `ComPtr` for COM objects.
  Raw pointers are non-owning.
- Factories return `Result<std::unique_ptr<T>>`; objects are never half-constructed.
- Destruction order is explicit (member declaration order; the renderer flushes the GPU
  before releasing anything; the D3D12 device is released last; DXGI live-object reporting
  runs in Debug when the debug layer is active).
- GPU per-frame data goes through the `UploadRing`; GPU objects that may still be in use are
  released through the `DeferredReleaseQueue`.
- Chunk meshes share 16 MiB pages (`GpuMeshPool`), so the demo scene's 2.4 MiB of vertex data
  occupies one page. (Phase 2 used one committed buffer per chunk: ~25 MiB for the same data.)
- The sandbox's manifest selects the Windows **segment heap**: the classic heap's one lock took about a
  quarter of the main thread's time in slow frames, while workers allocated.
- *(planned)* Transient descriptor allocator when
  textures arrive.

## 9a. Profiling (Phase 9)

- `FrameProfiler` (Core) records CPU time per named section per frame (a few stopwatch reads).
  The runtime profiles tools + destruction, physics + debris, water, world streaming, the
  editor, and the renderer's wait (swap chain / fence) and record + submit time. It keeps each
  frame's sample for a run summary (average, p50, p99, max) and a smoothed value for display. The exit
  log also breaks down the slowest frames, with the time the main thread was not running. Scripted
  explosions count towards the next frame.
- `GpuTimer` (Renderer) writes a timestamp query after each render pass into a per-frame slice
  of one query heap, resolves it into a readback buffer at the end of the frame, and reads it
  back when the frame slot comes round again (after its fence wait): no stalls, results lag
  kFramesInFlight frames.
- Both appear in the editor (Performance → Frame breakdown) and in the exit log; `--stress N`
  runs a deterministic destruction scenario for comparable numbers.
- `NOVA_PROFILE_ZONE` / `NOVA_PROFILE_FRAME` map to Tracy zones and frame marks when built with
  `-DNOVA_TRACY=ON`, otherwise to nothing.

## 10. Threading

- **Main thread**: input, camera, `VoxelWorld` (the only thread that reads or writes it, except inside
  `EditChunks`, see below),
  job dispatch and result collection, all D3D12 command recording and submission (but the presenter's copies).
- **Presenter** (`FramePresenter`): exists only while DLSS generates frames; copies finished pictures to the back buffers and
  presents them on time.
- **`JobSystem`** (`Engine/Jobs`): `hardware threads − 1` workers (override with
  `--workers N`), named "NOVA Worker N" for debuggers and profilers. Two priority queues
  (High: meshing; Normal: generation). Jobs may depend on other jobs; a job becomes runnable
  when its last dependency finishes. `Wait()` lets the waiting thread run queued jobs, so
  waiting never deadlocks and never idles a core. Jobs must not throw (an escaping exception
  is fatal). One mutex-protected queue is enough for chunk-sized jobs; work stealing can
  replace it if profiling shows contention.
- **Priority**: workers run below normal thread priority. There are as many as the processor has threads,
  and the frame and the PhysX threads, which something waits for, go first.
- **`ParallelFor`**: for work the frame needs at once (an explosion, taking out what broke off, placing
  rubble; all through `VoxelWorld::EditChunks`, one chunk per item). The caller takes part and never waits
  for a busy worker; helpers run at normal priority meanwhile.
- **Spreading**: what a collapse leaves for the main thread (loose voxels, uploads of a mass's meshes, new
  bodies, colliders) has a time budget per step, smaller for the further steps of a slow frame.
  Copying what an explosion took is left to the rubble job (`DestructionEvent::copyRemoved`).
- **Other jobs**: structure analysis, fragments, collision shapes of chunks, rubble, water (one job at a
  time), model scripts.
- **Ownership hand-off, no shared mutable state**: generation jobs build a new `Chunk` from
  coordinates alone; meshing jobs gather a `ChunkNeighborhood` from shared, immutable chunks
  (an edit copies a chunk that is still shared). Results are collected on the main thread by polling job handles.
- **Shutdown**: `WorldSystem` waits for its in-flight jobs before its task objects die; the
  `JobSystem` destructor waits for all remaining jobs, then joins the workers.
- Rust terrain generation runs inside generation jobs on all workers at once (the generator is
  immutable; Rust holds no global mutable state). A test generates 64 chunks concurrently
  and compares against a single-threaded run.

## 11. Architectural decisions

| # | Decision | Reason |
|---|---|---|
| 1 | SDL3 instead of raw Win32 for windowing/input | High-DPI, gamepads, text input and IME handled; small, maintained; HWND still available for DXGI |
| 2 | DirectX-Headers instead of SDK `d3d12.h` | Current API surface independent of the installed Windows SDK; prerequisite for the Agility SDK later |
| 3 | Reversed-Z infinite projection | Uniform depth precision for 2.5 cm voxels at long range |
| 4 | Offline DXC compilation to `.cso` files loaded at runtime | No runtime compiler dependency; files on disk allow hot reload later |
| 5 | HLSL-authored root signatures | Single source of truth for shader bindings |
| 6 | Single `nova_ffi` staticlib | One Rust `std`, one ABI surface, all `unsafe` in one place |
| 7 | `std::expected` errors, no exceptions | Explicit control flow; nothing to unwind across the Rust boundary |
| 8 | Fixed 2.5 cm default voxel size, one constant shared by C++, HLSL (via constants) and Rust | User requirement; a single source prevents unit mismatches between meshing, physics and generation |
| 9 | XZY voxel order | Contiguous horizontal slices suit heightmap generation and slice-based greedy meshing |
| 10 | 32³ chunks (0.8 m) | Re-meshing one chunk after an edit costs ~0.3 ms (Release), which keeps destruction responsive; larger draw/stream units come from grouping chunks into regions (Phase 3) |
| 11 | 2-byte voxels (material only) | 64,000 voxels per m³ at 2.5 cm; extras go in sparse side layers |
| 12 | Meshing in C++ for now | Mesh output feeds D3D12 buffers directly; moving it to Rust is reconsidered in Phase 6 with benchmarks, per the "measurable benefit" rule |
| 13 | Camera-relative rendering | Float precision near the camera independent of world position |
| 14 | Time-budgeted main-thread generation/meshing until Phase 3 | Never freezes the window, needs no threading infrastructure yet, and keeps the same queue-in/meshes-out interface the job system will use |
| 15 | Job system with ownership hand-off instead of locking the world | Workers never touch shared mutable state, so there are no data races to reason about; the main thread stays the single writer of VoxelWorld |
| 16 | Suballocated mesh pages | Committed buffers cost at least 64 KiB each; pages cut VRAM for the demo from ~25 MiB to one 16 MiB page and scale to thousands of chunks |
| 17 | Palette-compressed chunks (0/1/2/4/8/16-bit indices) | ~19x less memory than dense at 2.5 cm on real terrain; uniform chunks cost 2 bytes; same scheme on disk and in memory |
| 18 | Terrain and the save format in Rust | Matches the spec's split (Rust: generation, serialization, validation); both are pure data transforms with no engine dependencies, testable with cargo test |
| 19 | Own noise implementation, no crates.io dependency | A seed must produce identical terrain forever, or saved worlds would stop matching their seed |
| 20 | Whole-file validation before loading, atomic writes | A damaged save is rejected instead of half-loaded; an interrupted save never destroys the previous one |
| 21 | Strength-vs-power destruction with deterministic jitter | Material-aware craters without a physics solver; deterministic, so saves, tests and (later) networking reproduce the same holes |
| 22 | Save only modified chunks; keep streamed-out edits in a ChunkStore | Files stay tiny (8 chunks / 49 KB for a blast) and player changes are never regenerated away |
| 23 | Scripted runs ignore input and never show dialogs | Reproducible automated checks even while someone types in another window |
| 24 | NVIDIA PhysX 5 (CPU), built from source via its subproject CMake | The specification's choice; 5.9 builds as a plain CMake subproject (no packman/CUDA), static, /MD, compiled as C++17 because its enum arithmetic is deprecated under C++23 /WX |
| 25 | Physics behind our own PhysicsWorld interface | Engine code never sees PhysX types; switching from Jolt to PhysX changed one file |
| 26 | One rigid body per detached cluster, box-compound shapes | Thousands of voxels per piece stay cheap to simulate; per-material boxes give physical mass |
| 27 | Static world collision only around debris | The world has millions of voxels; colliders exist only where something can hit them |
| 28 | Span-limit stress model instead of a force solver | Cheap (one BFS per event), deterministic and intuitive per material; captures the main visual behaviour (overhangs break, buildings stand on walls) that a full FEM solve would cost milliseconds per thousand voxels to get |
| 29 | Water as a separate sparse level layer, not a voxel material | Water changes every step; keeping it out of the palette-compressed voxel chunks avoids re-compressing and re-meshing solid geometry while it flows |
| 30 | Water is mass-conserving apart from thin films | Prevents spreading forever over terrain; films below 1/128 of a voxel evaporate |
| 31 | Fracture from velocity change per step, not contact callbacks | Needs no PhysX contact-report plumbing, sees every kind of impact (ground, other debris), and is trivially deterministic per step |
| 32 | Speculative CCD for small debris, forced sleep for quiet pieces | Swept CCD cost seconds per step on compounds of hundreds of boxes and produced NaN poses in big collapses; piles never slept on their own |
| 33 | Water as columns with a surface height and face velocities, not an amount per voxel | Three cell-automaton versions were too slow (9-14 ms per step) and left water standing where the time ran out; columns cost per area, carry momentum and pressure by one rule, and cannot float |
| 34 | Buoyancy from up to 64 point samples per piece | Gives correct floating depth, righting torque and drag for any shape at a fixed cost per piece, independent of its voxel count |
| 35 | Structural analysis in Rust, on a snapshot, on a worker job | The check was the largest main-thread hitch (36-100 ms); it is pure data processing, which the spec assigns to Rust; a snapshot of compressed chunks is cheap to copy and lets the job run without locking the world. Measured: main thread down to 3-6 ms per blast |
| 36 | Voxel classes instead of materials across the boundary | The analysis only needs air / ground / structural span / unknown; one byte per voxel, uniform chunks as one byte, and no material table in Rust |
| 37 | Differential tests against the C++ implementation | The C++ functions stay as an executable specification; random scenes catch any divergence in rules or edge cases |
| 38 | One camera-following shadow map instead of cascades (for now) | The streamed view is only ~13 m deep; one 4096² map over 40 m already gives ≈1 cm texels, finer than a voxel. Cascades become worthwhile with longer view distances |
| 39 | AO as part of the greedy-merge key | Exact per-corner AO without a separate pass; doubles quads, which the GPU absorbs easily |
| 40 | HDR target + ACES tone mapping | Lets the sun and sky have real brightness ratios (shadowed vs lit) without clipping; a prerequisite for later bloom, auto-exposure and RT lighting |
| 41 | Depth prepass + forward shading instead of a G-buffer | Voxel geometry is cheap to draw twice; SSAO can then affect only ambient light in the main pass, with no G-buffer memory or bandwidth |
| 42 | TAA reprojection from depth and camera motion (no motion-vector target) | The world is static; only debris moves, and the neighbourhood clamp keeps its trails short. A velocity target can come with skinned or fast objects |
| 43 | Inline ray tracing (RayQuery in the pixel shader) instead of a DXR pipeline with shader tables | Shadows need one any-hit-free visibility ray per pixel; RayQuery keeps the existing forward pass and root signature, with no ray generation / hit group / shader table machinery |
| 44 | One BLAS per chunk mesh, TLAS rebuilt every frame with camera-relative instances | Edits re-mesh single chunks, so only their BLAS is rebuilt; debris only changes instance transforms; camera-relative instances keep float precision like the rasterizer |
| 45 | Shadow map kept as the fallback | The engine must run without hardware ray tracing (spec); the same scene and shader decide which path is used at run time |
| 46 | Editor as an overlay with docking over the running game, not a separate viewport texture | The game keeps its full-resolution swap-chain path (TAA, screenshots, timings unchanged); panels dock around it. A render-to-texture viewport comes with a scene object model |
| 47 | Editor reads plain stat structs, edits a settings struct | `nova_editor` depends only on core, graphics, voxel, renderer and platform; the runtime fills `EditorStats` and applies `EditorSettings`, so the editor never reaches into gameplay systems |
| 49 | Own frame profiler and GPU timestamps, Tracy optional | Numbers must be available in every build and in scripted runs (logs, stress tests) without a viewer; Tracy adds timelines when needed, on demand so it costs nothing otherwise |
| 50 | Water on a worker job, no per-frame budget | Budgets on the main thread only traded stutter for water that lagged behind; superseded the shared 3.5 ms budget |
| 51 | BLAS compaction together with small, releasable pages | Compaction alone only lowered the bytes in use: with 64 MiB pages the reserved video memory did not change |
| 52 | Half-resolution SSAO, blurred and upsampled in one pass | SSAO was the largest GPU pass (0.4-0.5 ms); AO is low-frequency and TAA hides the extra noise |
| 53 | One draw list per frame, drawn with `ExecuteIndirect` | The Parliament has 24,558 chunk meshes; culling and recording them separately for the prepass and the main pass cost the CPU twice. Faces that point away from the camera are left out of the list |
| 54 | Separate TLAS for the still world and for what moves (supersedes the TLAS part of 44) | Rebuilding one with every chunk mesh each frame costs GPU and CPU time in proportion to the world, although only a few pieces move |
| 55 | Rubble is a simulation of its own, not PhysX bodies | Tens of thousands of small bodies would stall PhysX; grains need no rotation or stacking forces, and end up as voxels anyway |
| 56 | Chunks are shared and copied on write | Copying the region for a structural check took up to 75 ms on the main thread in big destruction |
| 57 | Two lines of structural checks, quick and full | What is cut loose is found in 10 ms, but waited for the load analysis (200-450 ms), one check after another: in a long destruction things fell in steps of about a second |
| 58 | Collision shapes with a fixed maximum of boxes | PhysX's work grows with the pairs of boxes; with exact shapes a large collapse ran at 18-35 % of real time |
| 59 | DLSS through NGX itself, not through NVIDIA Streamline | Streamline takes over DXGI and the device for every player, also those without an RTX card, and brings a dozen DLLs; what we need of it is the pacing of the frames, about 200 lines |
| 60 | DLSS is fetched at configure time and optional at run time | Its license forbids passing the SDK on by itself; the game must build and run without it |
| 48 | (superseded by 33) Incremental whole-body pressure pass | Kept for the record: it belonged to the cell automaton |
