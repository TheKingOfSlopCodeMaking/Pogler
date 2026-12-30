# Engine modules. Each is a static library with a narrow dependency set so it can be
# tested on its own (see Docs/Architecture.md, "Module map").
#
#   nova_core      logging, assertions, errors, time, paths, range allocator (spdlog)
#   nova_jobs      worker threads, dependency-aware jobs      (core)
#   nova_platform  SDL3 window + input                        (core, SDL3)
#   nova_voxel     voxels, chunks, world container, meshing, raycast, chunk store (core)
#   nova_destruction  explosions, cuts, builds, destruction events (core, voxel)
#   nova_physics   rigid bodies (NVIDIA PhysX 5 behind our own interface) (core)
#   nova_graphics  camera, frustum, camera controller         (core, DirectXMath)
#   nova_renderer  Direct3D 12 backend + chunk rendering      (core, graphics, voxel, DirectX-Headers)
#   nova_interop   C++ side of the Rust C ABI                 (core, nova_rust)
#   nova_runtime   application loop tying it all together     (all of the above)

function(nova_engine_module target)
    add_library(${target} STATIC ${ARGN})
    target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${target} PUBLIC nova_build_options)
    nova_enable_warnings(${target})
    set_target_properties(${target} PROPERTIES FOLDER "Engine")
endfunction()

nova_engine_module(nova_core
    Core/Assert.cpp
    Core/FrameProfiler.cpp
    Core/Log.cpp
    Core/Paths.cpp
    Core/RangeAllocator.cpp
    Core/StringUtils.cpp
    Core/Time.cpp)
target_link_libraries(nova_core PUBLIC spdlog::spdlog)
if(NOVA_TRACY)
    target_link_libraries(nova_core PUBLIC Tracy::TracyClient)
    target_compile_definitions(nova_core PUBLIC NOVA_TRACY)
endif()

nova_engine_module(nova_jobs
    Jobs/JobSystem.cpp)
target_link_libraries(nova_jobs PUBLIC nova_core)

nova_engine_module(nova_platform
    Platform/AudioFile.cpp
    Platform/Image.cpp
    Platform/Input.cpp
    Platform/Music.cpp
    Platform/Platform.cpp
    Platform/VideoFile.cpp
    Platform/VideoPlayer.cpp
    Platform/Window.cpp)
target_link_libraries(nova_platform PUBLIC nova_core PRIVATE SDL3::SDL3-static mfplat mfreadwrite mfuuid propsys ole32)

nova_engine_module(nova_voxel
    Voxel/BoxDecomposition.cpp
    Voxel/Chunk.cpp
    Voxel/ChunkMesher.cpp
    Voxel/ChunkStore.cpp
    Voxel/Connectivity.cpp
    Voxel/DemoScene.cpp
    Voxel/Fracture.cpp
    Voxel/StructuralAnalysis.cpp
    Voxel/Hills.cpp
    Voxel/LightCells.cpp
    Voxel/Materials.cpp
    Voxel/Model.cpp
    Voxel/ModelEdit.cpp
    Voxel/ModelTools.cpp
    Voxel/SupportGraph.cpp
    Voxel/VoxelRaycast.cpp
    Voxel/VoxelWorld.cpp
    Voxel/WorldShape.cpp)
target_link_libraries(nova_voxel PUBLIC nova_core)

nova_engine_module(nova_water
    Water/BoatHull.cpp
    Water/Buoyancy.cpp
    Water/WaterMesher.cpp
    Water/WaterSimulation.cpp)
target_link_libraries(nova_water PUBLIC nova_core nova_voxel)

nova_engine_module(nova_physics
    Physics/CarDynamics.cpp
    Physics/PhysicsWorld.cpp)
target_link_libraries(nova_physics PUBLIC nova_core PRIVATE physx_lib)

nova_engine_module(nova_destruction
    Destruction/Crush.cpp
    Destruction/DestructionSystem.cpp
    Destruction/PieceDamage.cpp
    Destruction/Rubble.cpp)
target_link_libraries(nova_destruction PUBLIC nova_core nova_voxel)

nova_engine_module(nova_graphics
    Graphics/Camera.cpp
    Graphics/DayCycle.cpp
    Graphics/FlyCameraController.cpp
    Graphics/Frustum.cpp)
target_link_libraries(nova_graphics PUBLIC nova_core)

nova_engine_module(nova_renderer
    Renderer/GpuTimer.cpp
    Renderer/DX12/CommandQueue.cpp
    Renderer/DX12/D3D12Common.cpp
    Renderer/DX12/DescriptorHeap.cpp
    Renderer/DX12/Device.cpp
    Renderer/DX12/ShaderBytecode.cpp
    Renderer/DX12/SwapChain.cpp
    Renderer/DX12/UploadRing.cpp
    Renderer/ChunkRenderer.cpp
    Renderer/GpuMeshPool.cpp
    Renderer/ImagePass.cpp
    Renderer/OverlayPass.cpp
    Renderer/ChunkCuller.cpp
    Renderer/Dlss.cpp
    Renderer/FramePresenter.cpp
    Renderer/LightVolume.cpp
    Renderer/PostProcess.cpp
    Renderer/RayTracingScene.cpp
    Renderer/RiverRenderer.cpp
    Renderer/WaterRenderer.cpp
    Renderer/Renderer.cpp)
target_link_libraries(nova_renderer
    PUBLIC  nova_core nova_graphics nova_voxel nova_water Microsoft::DirectX-Headers
    PRIVATE Microsoft::DirectX-Guids d3d12 dxgi dxguid nova_dlss)

nova_engine_module(nova_interop
    Interop/ModelFile.cpp
    Interop/RustBridge.cpp
    Interop/StructureAnalyzer.cpp
    Interop/TerrainGenerator.cpp
    Interop/WorldArchive.cpp)
target_link_libraries(nova_interop PUBLIC nova_core nova_voxel PRIVATE nova_rust)

nova_engine_module(nova_editor
    Editor/Editor.cpp
    Editor/GamePanels.cpp
    Editor/MenuPainter.cpp)
target_link_libraries(nova_editor PUBLIC nova_core nova_graphics nova_voxel nova_renderer nova_platform PRIVATE nova_imgui)

nova_engine_module(nova_net
    Net/Connection.cpp)
target_link_libraries(nova_net PUBLIC nova_core PRIVATE ws2_32)

nova_engine_module(nova_runtime
    Runtime/Application.cpp
    Runtime/ApplicationBuild.cpp
    Runtime/ApplicationMenu.cpp
    Runtime/ApplicationNet.cpp
    Runtime/Car.cpp
    Runtime/CharacterMotion.cpp
    Runtime/Chat.cpp
    Runtime/ChunkSync.cpp
    Runtime/CommandLine.cpp
    Runtime/DebrisCar.cpp
    Runtime/DebrisPiece.cpp
    Runtime/DebrisSystem.cpp
    Runtime/RubbleSystem.cpp
    Runtime/MassChecks.cpp
    Runtime/StructureChecks.cpp
    Runtime/FireEffects.cpp
    Runtime/HeroRig.cpp
    Runtime/MainMenu.cpp
    Runtime/ModelStudio.cpp
    Runtime/Multiplayer.cpp
    Runtime/ObjectLibrary.cpp
    Runtime/ObjectSpec.cpp
    Runtime/PauseMenu.cpp
    Runtime/PlacedModels.cpp
    Runtime/PlayScript.cpp
    Runtime/Player.cpp
    Runtime/RemotePlayers.cpp
    Runtime/RocketLauncher.cpp
    Runtime/Scene.cpp
    Runtime/Settings.cpp
    Runtime/WaterSystem.cpp
    Runtime/WorldEditor.cpp
    Runtime/WorldObjects.cpp
    Runtime/WorldSystem.cpp)
target_link_libraries(nova_runtime
    PUBLIC  nova_core nova_jobs nova_platform nova_graphics nova_voxel nova_water nova_destruction nova_physics nova_renderer nova_interop nova_editor nova_net
    PRIVATE SDL3::SDL3-static)
target_compile_definitions(nova_runtime PRIVATE NOVA_VERSION_STRING="${PROJECT_VERSION}")
