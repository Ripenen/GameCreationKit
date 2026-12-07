cmake_host_system_information(RESULT gck_windows_kits QUERY WINDOWS_REGISTRY
    "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots" VALUE KitsRoot10 VIEW 32)
find_program(GCK_DXC NAMES dxc HINTS
    "$ENV{WindowsSdkVerBinPath}/x64"
    "${gck_windows_kits}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    REQUIRED)

set(gck_sprite_shader "${CMAKE_CURRENT_SOURCE_DIR}/Sprite.hlsl")
set(gck_text_shader "${CMAKE_CURRENT_SOURCE_DIR}/Text.hlsl")
set(gck_scene3d_common "${CMAKE_CURRENT_SOURCE_DIR}/Scene3DCommon.hlsli")
set(gck_scene3d_shader "${CMAKE_CURRENT_SOURCE_DIR}/Scene3D.hlsl")
set(gck_stylized_cel_shader "${CMAKE_CURRENT_SOURCE_DIR}/StylizedCel.hlsl")
set(gck_stylized_outline "${CMAKE_CURRENT_SOURCE_DIR}/StylizedOutline.hlsli")
set(gck_post_shader "${CMAKE_CURRENT_SOURCE_DIR}/PostProcess.hlsl")
set(gck_smaa_shader "${CMAKE_CURRENT_SOURCE_DIR}/SmaaPost.hlsl")
set(gck_smaa_dep "${PROJECT_SOURCE_DIR}/deps/smaa/SMAA.hlsl")
set(gck_smaa_include_dir "${PROJECT_SOURCE_DIR}/deps/smaa")
set(gck_ibl_shader "${CMAKE_CURRENT_SOURCE_DIR}/IblBake.hlsl")
set(gck_skinning_shader "${CMAKE_CURRENT_SOURCE_DIR}/Skinning.hlsl")
set(gck_ssao_shader "${CMAKE_CURRENT_SOURCE_DIR}/Ssao.hlsl")
set(gck_temporal_shadow_shader "${CMAKE_CURRENT_SOURCE_DIR}/TemporalShadow.hlsl")
set(gck_particle_shader "${CMAKE_CURRENT_SOURCE_DIR}/Particle.hlsl")
set(gck_ui_shader "${CMAKE_CURRENT_SOURCE_DIR}/Ui.hlsl")

set(gck_shader_dir "${CMAKE_BINARY_DIR}/shaders")
set(gck_config_shader_dir "${gck_shader_dir}/$<CONFIG>")
file(MAKE_DIRECTORY "${gck_shader_dir}")

add_custom_command(
    OUTPUT
        "${gck_shader_dir}/SpriteVS.hpp"
        "${gck_shader_dir}/SpritePS.hpp"
    COMMAND "${GCK_DXC}" -T vs_6_0 -E VertexMain -Vn SpriteVS -Fh "${gck_shader_dir}/SpriteVS.hpp" "${gck_sprite_shader}"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E PixelMain -Vn SpritePS -Fh "${gck_shader_dir}/SpritePS.hpp" "${gck_sprite_shader}"
    DEPENDS "${gck_sprite_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/TextVS.hpp"
        "${gck_shader_dir}/TextPS.hpp"
    COMMAND "${GCK_DXC}" -T vs_6_0 -E VertexMain -Vn TextVS -Fh "${gck_shader_dir}/TextVS.hpp" "${gck_text_shader}"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E PixelMain -Vn TextPS -Fh "${gck_shader_dir}/TextPS.hpp" "${gck_text_shader}"
    DEPENDS "${gck_text_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/Scene3DShadowVS.hpp"
        "${gck_shader_dir}/Scene3DDepthVS.hpp"
        "${gck_shader_dir}/Scene3DDepthNormalVS.hpp"
        "${gck_shader_dir}/Scene3DDepthNormalPS.hpp"
        "${gck_shader_dir}/Scene3DVS.hpp"
        "${gck_shader_dir}/Scene3DPS.hpp"
        "${gck_shader_dir}/Scene3DSkyboxVS.hpp"
        "${gck_shader_dir}/Scene3DSkyboxPS.hpp"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E ShadowVertexMain -Vn Scene3DShadowVS -Fh "${gck_shader_dir}/Scene3DShadowVS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E DepthOnlyVertexMain -Vn Scene3DDepthVS -Fh "${gck_shader_dir}/Scene3DDepthVS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E DepthNormalVertexMain -Vn Scene3DDepthNormalVS -Fh "${gck_shader_dir}/Scene3DDepthNormalVS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E DepthNormalPixelMain -Vn Scene3DDepthNormalPS -Fh "${gck_shader_dir}/Scene3DDepthNormalPS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E VertexMain -Vn Scene3DVS -Fh "${gck_shader_dir}/Scene3DVS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E PixelMain -Vn Scene3DPS -Fh "${gck_shader_dir}/Scene3DPS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E SkyboxVertexMain -Vn Scene3DSkyboxVS -Fh "${gck_shader_dir}/Scene3DSkyboxVS.hpp" "${gck_scene3d_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E SkyboxPixelMain -Vn Scene3DSkyboxPS -Fh "${gck_shader_dir}/Scene3DSkyboxPS.hpp" "${gck_scene3d_shader}"
    DEPENDS "${gck_scene3d_shader}" "${gck_scene3d_common}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/StylizedCelPS.hpp"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E CelPixelMain -Vn StylizedCelPS -Fh "${gck_shader_dir}/StylizedCelPS.hpp" "${gck_stylized_cel_shader}"
    DEPENDS "${gck_stylized_cel_shader}" "${gck_scene3d_common}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/FullscreenVS.hpp"
        "${gck_shader_dir}/HdrResolvePS.hpp"
        "${gck_shader_dir}/BloomPrefilterPS.hpp"
        "${gck_shader_dir}/BloomDownsamplePS.hpp"
        "${gck_shader_dir}/BloomUpsamplePS.hpp"
        "${gck_shader_dir}/CompositeResolvedPS.hpp"
        "${gck_shader_dir}/CompositeMsaaPS.hpp"
        "${gck_shader_dir}/CompositeSinglePS.hpp"
        "${gck_shader_dir}/CompositeSingleResolvedPS.hpp"
        "${gck_shader_dir}/StylizedCompositeResolvedPS.hpp"
        "${gck_shader_dir}/StylizedCompositeMsaaPS.hpp"
        "${gck_shader_dir}/StylizedCompositeSinglePS.hpp"
        "${gck_shader_dir}/StylizedCompositeSingleResolvedPS.hpp"
        "${gck_shader_dir}/FxaaPS.hpp"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T vs_6_0 -E FullscreenVertexMain -Vn FullscreenVS -Fh "${gck_shader_dir}/FullscreenVS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E HdrResolvePixelMain -Vn HdrResolvePS -Fh "${gck_shader_dir}/HdrResolvePS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E BloomPrefilterPixelMain -Vn BloomPrefilterPS -Fh "${gck_shader_dir}/BloomPrefilterPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E BloomDownsamplePixelMain -Vn BloomDownsamplePS -Fh "${gck_shader_dir}/BloomDownsamplePS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E BloomUpsamplePixelMain -Vn BloomUpsamplePS -Fh "${gck_shader_dir}/BloomUpsamplePS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E CompositePixelMain -Vn CompositeResolvedPS -Fh "${gck_shader_dir}/CompositeResolvedPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_DIRECT_MSAA=1 -T ps_6_0 -E CompositePixelMain -Vn CompositeMsaaPS -Fh "${gck_shader_dir}/CompositeMsaaPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_DIRECT_MSAA=1 -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E CompositePixelMain -Vn CompositeSinglePS -Fh "${gck_shader_dir}/CompositeSinglePS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E CompositePixelMain -Vn CompositeSingleResolvedPS -Fh "${gck_shader_dir}/CompositeSingleResolvedPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_STYLIZED_OUTLINE=1 -T ps_6_0 -E CompositePixelMain -Vn StylizedCompositeResolvedPS -Fh "${gck_shader_dir}/StylizedCompositeResolvedPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_DIRECT_MSAA=1 -DGCK_STYLIZED_OUTLINE=1 -T ps_6_0 -E CompositePixelMain -Vn StylizedCompositeMsaaPS -Fh "${gck_shader_dir}/StylizedCompositeMsaaPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_DIRECT_MSAA=1 -DGCK_STYLIZED_OUTLINE=1 -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E CompositePixelMain -Vn StylizedCompositeSinglePS -Fh "${gck_shader_dir}/StylizedCompositeSinglePS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -DGCK_STYLIZED_OUTLINE=1 -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E CompositePixelMain -Vn StylizedCompositeSingleResolvedPS -Fh "${gck_shader_dir}/StylizedCompositeSingleResolvedPS.hpp" "${gck_post_shader}"
    COMMAND "${GCK_DXC}" -I "${CMAKE_CURRENT_SOURCE_DIR}" -T ps_6_0 -E FxaaPixelMain -Vn FxaaPS -Fh "${gck_shader_dir}/FxaaPS.hpp" "${gck_post_shader}"
    DEPENDS "${gck_post_shader}" "${gck_stylized_outline}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/BrdfLutCS.hpp"
        "${gck_shader_dir}/IrradianceCubeCS.hpp"
        "${gck_shader_dir}/PrefilterCubeCS.hpp"
    COMMAND "${GCK_DXC}" -T cs_6_0 -E BrdfLutMain -Vn BrdfLutCS -Fh "${gck_shader_dir}/BrdfLutCS.hpp" "${gck_ibl_shader}"
    COMMAND "${GCK_DXC}" -T cs_6_0 -E IrradianceCubeMain -Vn IrradianceCubeCS -Fh "${gck_shader_dir}/IrradianceCubeCS.hpp" "${gck_ibl_shader}"
    COMMAND "${GCK_DXC}" -T cs_6_0 -E PrefilterCubeMain -Vn PrefilterCubeCS -Fh "${gck_shader_dir}/PrefilterCubeCS.hpp" "${gck_ibl_shader}"
    DEPENDS "${gck_ibl_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/SmaaEdgeVS.hpp"
        "${gck_shader_dir}/SmaaEdgePS.hpp"
        "${gck_shader_dir}/SmaaBlendWeightVS.hpp"
        "${gck_shader_dir}/SmaaBlendWeightPS.hpp"
        "${gck_shader_dir}/SmaaNeighborhoodVS.hpp"
        "${gck_shader_dir}/SmaaNeighborhoodPS.hpp"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T vs_6_0 -E SmaaEdgeVertexMain -Vn SmaaEdgeVS -Fh "${gck_shader_dir}/SmaaEdgeVS.hpp" "${gck_smaa_shader}"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T ps_6_0 -E SmaaEdgePixelMain -Vn SmaaEdgePS -Fh "${gck_shader_dir}/SmaaEdgePS.hpp" "${gck_smaa_shader}"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T vs_6_0 -E SmaaBlendWeightVertexMain -Vn SmaaBlendWeightVS -Fh "${gck_shader_dir}/SmaaBlendWeightVS.hpp" "${gck_smaa_shader}"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T ps_6_0 -E SmaaBlendWeightPixelMain -Vn SmaaBlendWeightPS -Fh "${gck_shader_dir}/SmaaBlendWeightPS.hpp" "${gck_smaa_shader}"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T vs_6_0 -E SmaaNeighborhoodVertexMain -Vn SmaaNeighborhoodVS -Fh "${gck_shader_dir}/SmaaNeighborhoodVS.hpp" "${gck_smaa_shader}"
    COMMAND "${GCK_DXC}" -I "${gck_smaa_include_dir}" -T ps_6_0 -E SmaaNeighborhoodPixelMain -Vn SmaaNeighborhoodPS -Fh "${gck_shader_dir}/SmaaNeighborhoodPS.hpp" "${gck_smaa_shader}"
    DEPENDS "${gck_smaa_shader}" "${gck_smaa_dep}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/SkinningCS.hpp"
    COMMAND "${GCK_DXC}" -T cs_6_0 -E SkinningMain -Vn SkinningCS -Fh "${gck_shader_dir}/SkinningCS.hpp" "${gck_skinning_shader}"
    DEPENDS "${gck_skinning_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/SsaoPS.hpp"
        "${gck_shader_dir}/SsaoBlurPS.hpp"
        "${gck_shader_dir}/SsaoSinglePS.hpp"
        "${gck_shader_dir}/SsaoBlurSinglePS.hpp"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E SsaoPixelMain -Vn SsaoPS -Fh "${gck_shader_dir}/SsaoPS.hpp" "${gck_ssao_shader}"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E SsaoBlurPixelMain -Vn SsaoBlurPS -Fh "${gck_shader_dir}/SsaoBlurPS.hpp" "${gck_ssao_shader}"
    COMMAND "${GCK_DXC}" -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E SsaoPixelMain -Vn SsaoSinglePS -Fh "${gck_shader_dir}/SsaoSinglePS.hpp" "${gck_ssao_shader}"
    COMMAND "${GCK_DXC}" -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E SsaoBlurPixelMain -Vn SsaoBlurSinglePS -Fh "${gck_shader_dir}/SsaoBlurSinglePS.hpp" "${gck_ssao_shader}"
    DEPENDS "${gck_ssao_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/TemporalShadowRawPS.hpp"
        "${gck_shader_dir}/TemporalShadowRawSinglePS.hpp"
        "${gck_shader_dir}/TemporalShadowResolvePS.hpp"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E TemporalShadowRawPixelMain -Vn TemporalShadowRawPS -Fh "${gck_shader_dir}/TemporalShadowRawPS.hpp" "${gck_temporal_shadow_shader}"
    COMMAND "${GCK_DXC}" -DGCK_SINGLE_SAMPLE=1 -T ps_6_0 -E TemporalShadowRawPixelMain -Vn TemporalShadowRawSinglePS -Fh "${gck_shader_dir}/TemporalShadowRawSinglePS.hpp" "${gck_temporal_shadow_shader}"
    COMMAND "${GCK_DXC}" -DGCK_RESOLVE_PASS=1 -T ps_6_0 -E TemporalShadowResolvePixelMain -Vn TemporalShadowResolvePS -Fh "${gck_shader_dir}/TemporalShadowResolvePS.hpp" "${gck_temporal_shadow_shader}"
    DEPENDS "${gck_temporal_shadow_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/ParticleVS.hpp"
        "${gck_shader_dir}/ParticlePS.hpp"
    COMMAND "${GCK_DXC}" -T vs_6_0 -E VertexMain -Vn ParticleVS -Fh "${gck_shader_dir}/ParticleVS.hpp" "${gck_particle_shader}"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E PixelMain -Vn ParticlePS -Fh "${gck_shader_dir}/ParticlePS.hpp" "${gck_particle_shader}"
    DEPENDS "${gck_particle_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_shader_dir}/UiVS.hpp"
        "${gck_shader_dir}/UiPS.hpp"
    COMMAND "${GCK_DXC}" -T vs_6_0 -E VertexMain -Vn UiVS -Fh "${gck_shader_dir}/UiVS.hpp" "${gck_ui_shader}"
    COMMAND "${GCK_DXC}" -T ps_6_0 -E PixelMain -Vn UiPS -Fh "${gck_shader_dir}/UiPS.hpp" "${gck_ui_shader}"
    DEPENDS "${gck_ui_shader}"
    VERBATIM
)
add_custom_command(
    OUTPUT
        "${gck_config_shader_dir}/SpriteWireframePS.hpp"
        "${gck_config_shader_dir}/TextWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframeVS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframePS.hpp"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${gck_config_shader_dir}"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-T;ps_6_0;-E;WireframePixelMain;-Vn;SpriteWireframePS;-Fh;${gck_config_shader_dir}/SpriteWireframePS.hpp;${gck_sprite_shader},-E;touch;${gck_config_shader_dir}/SpriteWireframePS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-T;ps_6_0;-E;WireframePixelMain;-Vn;TextWireframePS;-Fh;${gck_config_shader_dir}/TextWireframePS.hpp;${gck_text_shader},-E;touch;${gck_config_shader_dir}/TextWireframePS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-I;${CMAKE_CURRENT_SOURCE_DIR};-T;vs_6_0;-E;WireframeVertexMain;-Vn;Scene3DWireframeVS;-Fh;${gck_config_shader_dir}/Scene3DWireframeVS.hpp;${gck_scene3d_shader},-E;touch;${gck_config_shader_dir}/Scene3DWireframeVS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-I;${CMAKE_CURRENT_SOURCE_DIR};-T;ps_6_0;-E;WireframePixelMain;-Vn;Scene3DWireframePS;-Fh;${gck_config_shader_dir}/Scene3DWireframePS.hpp;${gck_scene3d_shader},-E;touch;${gck_config_shader_dir}/Scene3DWireframePS.hpp>"
    DEPENDS "${gck_sprite_shader}" "${gck_text_shader}" "${gck_scene3d_shader}" "${gck_scene3d_common}"
    COMMAND_EXPAND_LISTS
    VERBATIM
)

add_custom_target(EngineShadersBuild
    DEPENDS
        "${gck_shader_dir}/SpriteVS.hpp"
        "${gck_shader_dir}/SpritePS.hpp"
        "${gck_shader_dir}/TextVS.hpp"
        "${gck_shader_dir}/TextPS.hpp"
        "${gck_shader_dir}/Scene3DShadowVS.hpp"
        "${gck_shader_dir}/Scene3DDepthVS.hpp"
        "${gck_shader_dir}/Scene3DDepthNormalVS.hpp"
        "${gck_shader_dir}/Scene3DDepthNormalPS.hpp"
        "${gck_shader_dir}/Scene3DVS.hpp"
        "${gck_shader_dir}/Scene3DPS.hpp"
        "${gck_shader_dir}/Scene3DSkyboxVS.hpp"
        "${gck_shader_dir}/Scene3DSkyboxPS.hpp"
        "${gck_shader_dir}/StylizedCelPS.hpp"
        "${gck_shader_dir}/FullscreenVS.hpp"
        "${gck_shader_dir}/HdrResolvePS.hpp"
        "${gck_shader_dir}/BloomPrefilterPS.hpp"
        "${gck_shader_dir}/BloomDownsamplePS.hpp"
        "${gck_shader_dir}/BloomUpsamplePS.hpp"
        "${gck_shader_dir}/CompositeResolvedPS.hpp"
        "${gck_shader_dir}/CompositeMsaaPS.hpp"
        "${gck_shader_dir}/CompositeSinglePS.hpp"
        "${gck_shader_dir}/CompositeSingleResolvedPS.hpp"
        "${gck_shader_dir}/StylizedCompositeResolvedPS.hpp"
        "${gck_shader_dir}/StylizedCompositeMsaaPS.hpp"
        "${gck_shader_dir}/StylizedCompositeSinglePS.hpp"
        "${gck_shader_dir}/StylizedCompositeSingleResolvedPS.hpp"
        "${gck_shader_dir}/FxaaPS.hpp"
        "${gck_shader_dir}/SmaaEdgeVS.hpp"
        "${gck_shader_dir}/SmaaEdgePS.hpp"
        "${gck_shader_dir}/SmaaBlendWeightVS.hpp"
        "${gck_shader_dir}/SmaaBlendWeightPS.hpp"
        "${gck_shader_dir}/SmaaNeighborhoodVS.hpp"
        "${gck_shader_dir}/SmaaNeighborhoodPS.hpp"
        "${gck_shader_dir}/BrdfLutCS.hpp"
        "${gck_shader_dir}/IrradianceCubeCS.hpp"
        "${gck_shader_dir}/PrefilterCubeCS.hpp"
        "${gck_shader_dir}/SkinningCS.hpp"
        "${gck_shader_dir}/SsaoPS.hpp"
        "${gck_shader_dir}/SsaoBlurPS.hpp"
        "${gck_shader_dir}/SsaoSinglePS.hpp"
        "${gck_shader_dir}/SsaoBlurSinglePS.hpp"
        "${gck_shader_dir}/TemporalShadowRawPS.hpp"
        "${gck_shader_dir}/TemporalShadowRawSinglePS.hpp"
        "${gck_shader_dir}/TemporalShadowResolvePS.hpp"
        "${gck_shader_dir}/ParticleVS.hpp"
        "${gck_shader_dir}/ParticlePS.hpp"
        "${gck_shader_dir}/UiVS.hpp"
        "${gck_shader_dir}/UiPS.hpp"
        "${gck_config_shader_dir}/SpriteWireframePS.hpp"
        "${gck_config_shader_dir}/TextWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframeVS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframePS.hpp"
)

add_library(EngineShaders INTERFACE)
add_dependencies(EngineShaders EngineShadersBuild)
target_include_directories(EngineShaders INTERFACE
    "${gck_shader_dir}"
    "$<$<CONFIG:Debug>:${gck_config_shader_dir}>"
)
