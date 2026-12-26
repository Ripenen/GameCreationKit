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
set(gck_post_shader "${CMAKE_CURRENT_SOURCE_DIR}/PostProcess.hlsl")
set(gck_smaa_shader "${CMAKE_CURRENT_SOURCE_DIR}/SmaaPost.hlsl")
set(gck_smaa_dep "${PROJECT_SOURCE_DIR}/deps/smaa/SMAA.hlsl")
set(gck_smaa_include_dir "${PROJECT_SOURCE_DIR}/deps/smaa")
set(gck_ibl_shader "${CMAKE_CURRENT_SOURCE_DIR}/IblBake.hlsl")
set(gck_skinning_shader "${CMAKE_CURRENT_SOURCE_DIR}/Skinning.hlsl")
set(gck_light_cull_shader "${CMAKE_CURRENT_SOURCE_DIR}/LightCull.hlsl")
set(gck_ssao_shader "${CMAKE_CURRENT_SOURCE_DIR}/Ssao.hlsl")
set(gck_temporal_shadow_shader "${CMAKE_CURRENT_SOURCE_DIR}/TemporalShadow.hlsl")
set(gck_particle_shader "${CMAKE_CURRENT_SOURCE_DIR}/Particle.hlsl")
set(gck_ui_shader "${CMAKE_CURRENT_SOURCE_DIR}/Ui.hlsl")
set(gck_debug_line_shader "${CMAKE_CURRENT_SOURCE_DIR}/DebugLine.hlsl")
set(gck_common_shader_deps
    "${CMAKE_CURRENT_SOURCE_DIR}/CommonMath.hlsli"
    "${CMAKE_CURRENT_SOURCE_DIR}/FogCommon.hlsli"
)

set(gck_shader_dir "${CMAKE_BINARY_DIR}/shaders")
set(gck_config_shader_dir "${gck_shader_dir}/$<CONFIG>")
file(MAKE_DIRECTORY "${gck_shader_dir}")

set(gck_all_shader_outputs)

function(gck_add_shader_batch)
    cmake_parse_arguments(ARG "" "SOURCE;OUTPUT_DIR" "ENTRIES;INCLUDE_DIRS;DEPENDS" ${ARGN})
    set(out_dir "${gck_shader_dir}")
    if(ARG_OUTPUT_DIR)
        set(out_dir "${ARG_OUTPUT_DIR}")
    endif()

    set(batch_outputs)
    set(batch_commands COMMAND ${CMAKE_COMMAND} -E make_directory "${out_dir}")
    set(inc_args -I "${CMAKE_CURRENT_SOURCE_DIR}")
    foreach(inc IN LISTS ARG_INCLUDE_DIRS)
        list(APPEND inc_args -I "${inc}")
    endforeach()

    # Each entry formatted as "VarName|Profile|EntryPoint|ExtraFlagsSpaceSep"
    foreach(entry IN LISTS ARG_ENTRIES)
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 var_name)
        list(GET parts 1 profile)
        list(GET parts 2 func_name)
        set(extra_flags)
        list(LENGTH parts part_count)
        if(part_count GREATER 3)
            list(GET parts 3 raw_flags)
            if(NOT raw_flags STREQUAL "")
                string(REPLACE " " ";" extra_flags "${raw_flags}")
            endif()
        endif()

        set(out_file "${out_dir}/${var_name}.hpp")
        list(APPEND batch_outputs "${out_file}")
        list(APPEND batch_commands
            COMMAND "${GCK_DXC}" ${inc_args} ${extra_flags} -Qstrip_reflect -Qstrip_debug
                -T "${profile}" -E "${func_name}" -Vn "${var_name}" -Fh "${out_file}" "${ARG_SOURCE}"
        )
    endforeach()

    add_custom_command(
        OUTPUT ${batch_outputs}
        ${batch_commands}
        DEPENDS "${ARG_SOURCE}" ${ARG_DEPENDS}
        COMMAND_EXPAND_LISTS
        VERBATIM
    )
    set(gck_all_shader_outputs ${gck_all_shader_outputs} ${batch_outputs} PARENT_SCOPE)
endfunction()

gck_add_shader_batch(
    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/RayTracing.hlsl"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/CommonMath.hlsli"
    ENTRIES "RayTracingPS|ps_6_5|PixelMain" "DenoisePS|ps_6_5|DenoiseMain"
)

gck_add_shader_batch(
    SOURCE "${gck_sprite_shader}"
    ENTRIES
        "SpriteVS|vs_6_0|VertexMain"
        "SpritePS|ps_6_0|PixelMain"
)
gck_add_shader_batch(
    SOURCE "${gck_text_shader}"
    ENTRIES
        "TextVS|vs_6_0|VertexMain"
        "TextPS|ps_6_0|PixelMain"
)
gck_add_shader_batch(
    SOURCE "${gck_scene3d_shader}"
    DEPENDS "${gck_scene3d_common}" ${gck_common_shader_deps}
    ENTRIES
        "Scene3DShadowVS|vs_6_0|ShadowVertexMain"
        "Scene3DLocalShadowVS|vs_6_0|LocalShadowVertexMain"
        "Scene3DDepthVS|vs_6_0|DepthOnlyVertexMain"
        "Scene3DVS|vs_6_0|VertexMain"
        "Scene3DSkyboxVS|vs_6_0|SkyboxVertexMain"
        "Scene3DSkyboxPS|ps_6_0|SkyboxPixelMain"
)
gck_add_shader_batch(
    SOURCE "${gck_scene3d_shader}"
    OUTPUT_DIR "${gck_config_shader_dir}"
    DEPENDS "${gck_scene3d_common}" ${gck_common_shader_deps}
    ENTRIES
        "Scene3DPS|ps_6_0|PixelMain|-DGCK_DEBUG_VIEW=$<IF:$<CONFIG:Debug>,1,0>"
)
gck_add_shader_batch(
    SOURCE "${gck_post_shader}"
    ENTRIES
        "FullscreenVS|vs_6_0|FullscreenVertexMain"
        "HdrResolvePS|ps_6_0|HdrResolvePixelMain"
        "BloomPrefilterPS|ps_6_0|BloomPrefilterPixelMain"
        "BloomDownsamplePS|ps_6_0|BloomDownsamplePixelMain"
        "BloomUpsamplePS|ps_6_0|BloomUpsamplePixelMain"
        "CompositeResolvedPS|ps_6_0|CompositePixelMain"
        "CompositeMsaaPS|ps_6_0|CompositePixelMain|-DGCK_DIRECT_MSAA=1"
        "CompositeSinglePS|ps_6_0|CompositePixelMain|-DGCK_DIRECT_MSAA=1 -DGCK_SINGLE_SAMPLE=1"
        "CompositeSingleResolvedPS|ps_6_0|CompositePixelMain|-DGCK_SINGLE_SAMPLE=1"
        "FxaaPS|ps_6_0|FxaaPixelMain"
        "DepthResolveMsaaPS|ps_6_0|DepthResolvePixelMain|-DGCK_DEPTH_RESOLVE=1"
        "DepthResolveSinglePS|ps_6_0|DepthResolvePixelMain|-DGCK_DEPTH_RESOLVE=1 -DGCK_SINGLE_SAMPLE=1"
)
gck_add_shader_batch(
    SOURCE "${gck_ibl_shader}"
    DEPENDS ${gck_common_shader_deps}
    ENTRIES
        "BrdfLutCS|cs_6_0|BrdfLutMain"
        "IrradianceCubeCS|cs_6_0|IrradianceCubeMain"
        "PrefilterCubeCS|cs_6_0|PrefilterCubeMain"
)
gck_add_shader_batch(
    SOURCE "${gck_smaa_shader}"
    INCLUDE_DIRS "${gck_smaa_include_dir}"
    DEPENDS "${gck_smaa_dep}"
    ENTRIES
        "SmaaEdgeVS|vs_6_0|SmaaEdgeVertexMain"
        "SmaaEdgePS|ps_6_0|SmaaEdgePixelMain"
        "SmaaBlendWeightVS|vs_6_0|SmaaBlendWeightVertexMain"
        "SmaaBlendWeightPS|ps_6_0|SmaaBlendWeightPixelMain"
        "SmaaNeighborhoodVS|vs_6_0|SmaaNeighborhoodVertexMain"
        "SmaaNeighborhoodPS|ps_6_0|SmaaNeighborhoodPixelMain"
)
gck_add_shader_batch(
    SOURCE "${gck_skinning_shader}"
    ENTRIES "SkinningCS|cs_6_0|SkinningMain"
)
gck_add_shader_batch(
    SOURCE "${gck_light_cull_shader}"
    ENTRIES
        "LightCullMsaaCS|cs_6_0|LightCullMain"
        "LightCullSingleCS|cs_6_0|LightCullMain|-DGCK_SINGLE_SAMPLE=1"
)
gck_add_shader_batch(
    SOURCE "${gck_ssao_shader}"
    DEPENDS ${gck_common_shader_deps}
    ENTRIES
        "SsaoPS|ps_6_0|SsaoPixelMain"
        "SsaoBlurPS|ps_6_0|SsaoBlurPixelMain"
        "SsaoSinglePS|ps_6_0|SsaoPixelMain|-DGCK_SINGLE_SAMPLE=1"
        "SsaoBlurSinglePS|ps_6_0|SsaoBlurPixelMain|-DGCK_SINGLE_SAMPLE=1"
)
gck_add_shader_batch(
    SOURCE "${gck_temporal_shadow_shader}"
    DEPENDS ${gck_common_shader_deps}
    ENTRIES
        "TemporalShadowRawPS|ps_6_0|TemporalShadowRawPixelMain"
        "TemporalShadowRawSinglePS|ps_6_0|TemporalShadowRawPixelMain|-DGCK_SINGLE_SAMPLE=1"
        "TemporalShadowResolvePS|ps_6_0|TemporalShadowResolvePixelMain|-DGCK_RESOLVE_PASS=1"
)
gck_add_shader_batch(
    SOURCE "${gck_particle_shader}"
    DEPENDS ${gck_common_shader_deps}
    ENTRIES
        "ParticleVS|vs_6_0|VertexMain"
        "ParticlePS|ps_6_0|PixelMain"
)
gck_add_shader_batch(
    SOURCE "${gck_ui_shader}"
    ENTRIES
        "UiVS|vs_6_0|VertexMain"
        "UiPS|ps_6_0|PixelMain"
)

add_custom_command(
    OUTPUT
        "${gck_config_shader_dir}/SpriteWireframePS.hpp"
        "${gck_config_shader_dir}/TextWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframeVS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DOverdrawPS.hpp"
        "${gck_config_shader_dir}/DebugLineVS.hpp"
        "${gck_config_shader_dir}/DebugLinePS.hpp"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${gck_config_shader_dir}"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-Qstrip_reflect;-Qstrip_debug;-T;ps_6_0;-E;WireframePixelMain;-Vn;SpriteWireframePS;-Fh;${gck_config_shader_dir}/SpriteWireframePS.hpp;${gck_sprite_shader},-E;touch;${gck_config_shader_dir}/SpriteWireframePS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-Qstrip_reflect;-Qstrip_debug;-T;ps_6_0;-E;WireframePixelMain;-Vn;TextWireframePS;-Fh;${gck_config_shader_dir}/TextWireframePS.hpp;${gck_text_shader},-E;touch;${gck_config_shader_dir}/TextWireframePS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-I;${CMAKE_CURRENT_SOURCE_DIR};-Qstrip_reflect;-Qstrip_debug;-T;vs_6_0;-E;WireframeVertexMain;-Vn;Scene3DWireframeVS;-Fh;${gck_config_shader_dir}/Scene3DWireframeVS.hpp;${gck_scene3d_shader},-E;touch;${gck_config_shader_dir}/Scene3DWireframeVS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-I;${CMAKE_CURRENT_SOURCE_DIR};-Qstrip_reflect;-Qstrip_debug;-T;ps_6_0;-E;WireframePixelMain;-Vn;Scene3DWireframePS;-Fh;${gck_config_shader_dir}/Scene3DWireframePS.hpp;${gck_scene3d_shader},-E;touch;${gck_config_shader_dir}/Scene3DWireframePS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-I;${CMAKE_CURRENT_SOURCE_DIR};-Qstrip_reflect;-Qstrip_debug;-T;ps_6_0;-E;OverdrawPixelMain;-Vn;Scene3DOverdrawPS;-Fh;${gck_config_shader_dir}/Scene3DOverdrawPS.hpp;${gck_scene3d_shader},-E;touch;${gck_config_shader_dir}/Scene3DOverdrawPS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-Qstrip_reflect;-Qstrip_debug;-T;vs_6_0;-E;VertexMain;-Vn;DebugLineVS;-Fh;${gck_config_shader_dir}/DebugLineVS.hpp;${gck_debug_line_shader},-E;touch;${gck_config_shader_dir}/DebugLineVS.hpp>"
    COMMAND "$<IF:$<CONFIG:Debug>,${GCK_DXC},${CMAKE_COMMAND}>"
        "$<IF:$<CONFIG:Debug>,-Qstrip_reflect;-Qstrip_debug;-T;ps_6_0;-E;PixelMain;-Vn;DebugLinePS;-Fh;${gck_config_shader_dir}/DebugLinePS.hpp;${gck_debug_line_shader},-E;touch;${gck_config_shader_dir}/DebugLinePS.hpp>"
    DEPENDS "${gck_sprite_shader}" "${gck_text_shader}" "${gck_scene3d_shader}" "${gck_scene3d_common}" "${gck_debug_line_shader}" ${gck_common_shader_deps}
    COMMAND_EXPAND_LISTS
    VERBATIM
)

add_custom_target(EngineShadersBuild
    DEPENDS
        ${gck_all_shader_outputs}
        "${gck_config_shader_dir}/SpriteWireframePS.hpp"
        "${gck_config_shader_dir}/TextWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframeVS.hpp"
        "${gck_config_shader_dir}/Scene3DWireframePS.hpp"
        "${gck_config_shader_dir}/Scene3DOverdrawPS.hpp"
        "${gck_config_shader_dir}/DebugLineVS.hpp"
        "${gck_config_shader_dir}/DebugLinePS.hpp"
)

add_library(EngineShaders INTERFACE)
add_dependencies(EngineShaders EngineShadersBuild)
target_include_directories(EngineShaders INTERFACE
    "${gck_shader_dir}"
    "${gck_config_shader_dir}"
)
