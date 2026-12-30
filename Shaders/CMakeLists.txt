# Offline HLSL compilation. Every shader the engine loads at runtime is listed here.

file(GLOB NOVA_SHADER_INCLUDES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/*.hlsli")

set(NOVA_SHADER_OUTPUTS "")

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelChunk.hlsl"
    ENTRY   VSMain
    PROFILE vs_6_0
    OUTPUT  VoxelChunk.vs
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelChunk.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_0
    OUTPUT  VoxelChunk.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelChunk.hlsl"
    ENTRY   VSGrain
    PROFILE vs_6_0
    OUTPUT  VoxelGrain.vs
    DEPENDS ${NOVA_SHADER_INCLUDES})

# Ray-traced variant of the chunk pixel shader (DXR inline ray tracing needs Shader Model 6.5).
nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelChunk.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_5
    OUTPUT  VoxelChunkRT.ps
    DEFINES NOVA_RAYTRACING=1
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelMotion.hlsl"
    ENTRY   VSMotion
    PROFILE vs_6_0
    OUTPUT  VoxelMotion.vs
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelMotion.hlsl"
    ENTRY   VSGrainMotion
    PROFILE vs_6_0
    OUTPUT  VoxelGrainMotion.vs
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/VoxelMotion.hlsl"
    ENTRY   PSMotion
    PROFILE ps_6_0
    OUTPUT  VoxelMotion.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Overlay.hlsl"
    ENTRY   VSMain
    PROFILE vs_6_0
    OUTPUT  Overlay.vs)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Overlay.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_0
    OUTPUT  Overlay.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Image.hlsl"
    ENTRY   VSMain
    PROFILE vs_6_0
    OUTPUT  Image.vs)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Image.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_0
    OUTPUT  Image.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Image.hlsl"
    ENTRY   PSVideo
    PROFILE ps_6_0
    OUTPUT  ImageVideo.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Water.hlsl"
    ENTRY   VSMain
    PROFILE vs_6_0
    OUTPUT  Water.vs)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Water.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_0
    OUTPUT  Water.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/River.hlsl"
    ENTRY   VSMain
    PROFILE vs_6_0
    OUTPUT  River.vs
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/River.hlsl"
    ENTRY   PSMain
    PROFILE ps_6_0
    OUTPUT  River.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   VSFullscreen
    PROFILE vs_6_0
    OUTPUT  Post.vs)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSSky
    PROFILE ps_6_0
    OUTPUT  PostSky.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSTonemap
    PROFILE ps_6_0
    OUTPUT  PostTonemap.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSTonemapHdr
    PROFILE ps_6_0
    OUTPUT  PostTonemapHdr.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSComposite
    PROFILE ps_6_0
    OUTPUT  PostComposite.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSVelocity
    PROFILE ps_6_0
    OUTPUT  PostVelocity.ps
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSSsao
    PROFILE ps_6_0
    OUTPUT  PostSsao.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSSsaoBlur
    PROFILE ps_6_0
    OUTPUT  PostSsaoBlur.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSTaa
    PROFILE ps_6_0
    OUTPUT  PostTaa.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSBloomDownsample
    PROFILE ps_6_0
    OUTPUT  PostBloomDown.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/Post.hlsl"
    ENTRY   PSBloomUpsample
    PROFILE ps_6_0
    OUTPUT  PostBloomUp.ps)

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/LightVolume.hlsl"
    ENTRY   CSUpload
    PROFILE cs_6_0
    OUTPUT  LightUpload.cs
    DEPENDS ${NOVA_SHADER_INCLUDES})

nova_compile_shader(NOVA_SHADER_OUTPUTS
    SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/LightVolume.hlsl"
    ENTRY   CSTrace
    PROFILE cs_6_0
    OUTPUT  LightTrace.cs
    DEPENDS ${NOVA_SHADER_INCLUDES})

foreach(step First Second Pyramid)
    nova_compile_shader(NOVA_SHADER_OUTPUTS
        SOURCE  "${CMAKE_CURRENT_SOURCE_DIR}/HLSL/ChunkCull.hlsl"
        ENTRY   CS${step}
        PROFILE cs_6_0
        OUTPUT  ChunkCull${step}.cs)
endforeach()

add_custom_target(nova_shaders ALL DEPENDS ${NOVA_SHADER_OUTPUTS})
set_target_properties(nova_shaders PROPERTIES FOLDER "Engine")
