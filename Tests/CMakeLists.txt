include(Catch)

add_executable(NovaTests
    Core/TimeTests.cpp
    Core/RangeAllocatorTests.cpp
    Core/FrameProfilerTests.cpp
    Jobs/JobSystemTests.cpp
    Platform/InputTests.cpp
    Platform/AudioFileTests.cpp
    Platform/VideoFileTests.cpp
    Graphics/CameraTests.cpp
    Graphics/DayCycleTests.cpp
    Graphics/FlyCameraControllerTests.cpp
    Graphics/FrustumTests.cpp
    Voxel/CoordinatesTests.cpp
    Voxel/ChunkTests.cpp
    Voxel/VoxelWorldTests.cpp
    Voxel/WorldShapeTests.cpp
    Voxel/ChunkMesherTests.cpp
    Voxel/HillsTests.cpp
    Voxel/LightCellsTests.cpp
    Voxel/MaterialsTests.cpp
    Voxel/ModelEditTests.cpp
    Voxel/ModelToolsTests.cpp
    Voxel/DemoSceneTests.cpp
    Voxel/VoxelEditTests.cpp
    Voxel/StructureTests.cpp
    Voxel/StressTests.cpp
    Voxel/FractureTests.cpp
    Voxel/SupportGraphTests.cpp
    Water/WaterTests.cpp
    Water/BoatHullTests.cpp
    Physics/CarDynamicsTests.cpp
    Destruction/CrushTests.cpp
    Destruction/DestructionTests.cpp
    Destruction/PieceDamageTests.cpp
    Destruction/RubbleTests.cpp
    Physics/PhysicsWorldTests.cpp
    Physics/BuoyancyTests.cpp
    Net/ConnectionTests.cpp
    Runtime/CarTests.cpp
    Runtime/CharacterMotionTests.cpp
    Runtime/ChatTests.cpp
    Runtime/CommandLineTests.cpp
    Runtime/MainMenuTests.cpp
    Runtime/PauseMenuTests.cpp
    Runtime/SettingsTests.cpp
    Runtime/MultiplayerTests.cpp
    Runtime/PlacedModelsTests.cpp
    Runtime/HeroTests.cpp
    Runtime/RocketLauncherTests.cpp
    Runtime/SceneTests.cpp
    Runtime/WorldEditorTests.cpp
    Runtime/WorldObjectsTests.cpp
    Runtime/MassChecksTests.cpp
    Runtime/StructureChecksTests.cpp
    Interop/RustFfiTests.cpp
    Interop/TerrainGeneratorTests.cpp
    Interop/ModelFileTests.cpp
    Interop/WorldArchiveTests.cpp
    Interop/StructureAnalyzerTests.cpp
    Renderer/DeviceSmokeTests.cpp
    Renderer/UploadRingTests.cpp)

target_link_libraries(NovaTests PRIVATE
    nova_core nova_jobs nova_platform nova_graphics nova_voxel nova_water nova_destruction nova_physics nova_renderer nova_interop nova_runtime nova_rust
    Catch2::Catch2WithMain)
nova_enable_warnings(NovaTests)
target_compile_definitions(NovaTests PRIVATE NOVA_PROJECT_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(NovaTests PROPERTIES FOLDER "Tests")

# PRE_TEST: discover test cases when ctest runs, not as a post-build step.
catch_discover_tests(NovaTests DISCOVERY_MODE PRE_TEST)

# The Rust crates' own unit tests run through ctest as well.
add_test(NAME rust.cargo_test
    COMMAND "${NOVA_CARGO_EXECUTABLE}" test
            --manifest-path "${NOVA_RUST_DIR}/Cargo.toml"
            --workspace
            --target-dir "${CMAKE_BINARY_DIR}/cargo-test"
    WORKING_DIRECTORY "${NOVA_RUST_DIR}")
