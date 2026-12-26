add_subdirectory(shaders)

add_library(Engine SHARED
    EngineRunner.cpp
    core/AssetPack.cpp
    core/AssetPath.cpp
    core/ConfigAsset.cpp
    core/ConfigCodec.cpp
    core/ExtensionSet.cpp
    core/JobSystem.cpp
    core/PerfMonitor.cpp
    core/Random.cpp
    core/SimulationClock.cpp
    low/GpuContext.cpp
    mid/Animation.cpp
    mid/AsyncLoader.cpp
    mid/Audio.cpp
    mid/CharacterController.cpp
    mid/FontLoader.cpp
    mid/GraphicsSettings.cpp
    mid/Mesh3D.cpp
    mid/MiniaudioImpl.cpp
    mid/Model3D.cpp
    mid/Navigation.cpp
    mid/Particles.cpp
    mid/Physics.cpp
    mid/PhysicsCharacter.cpp
    mid/PhysicsRagdoll.cpp
    mid/PhysicsVehicle.cpp
    mid/PostProcessConfig.cpp
    mid/SceneRenderer3D.cpp
    mid/renderer3d/IblBaker.cpp
    mid/renderer3d/LightCullingPass3D.cpp
    mid/renderer3d/LocalShadowMap3D.cpp
    "$<$<CONFIG:Debug>:mid/renderer3d/DebugDraw3D.cpp>"
    mid/renderer3d/ParticleRenderer3D.cpp
    mid/renderer3d/PostProcess3D.cpp
    mid/renderer3d/ResourceStore3D.cpp
    "$<$<CONFIG:Debug>:mid/renderer3d/SceneDebugOverlay3D.cpp>"
    mid/renderer3d/SceneFrameBuilder3D.cpp
    mid/renderer3d/ScenePassExecutor3D.cpp
    mid/renderer3d/ScenePipelines3D.cpp
    mid/renderer3d/RayTracingPass3D.cpp
    mid/renderer3d/ShadowMap3D.cpp
    mid/renderer3d/ShadowSystem3D.cpp
    mid/renderer3d/SkinningPass3D.cpp
    mid/renderer3d/SmaaPass.cpp
    mid/renderer3d/StaticSceneBvh3D.cpp
    mid/renderer3d/TemporalShadowPass.cpp
    mid/SpriteMesh.cpp
    mid/SpriteRenderer.cpp
    mid/Terrain.cpp
    mid/TextRenderer.cpp
    mid/TextureLoader.cpp
    mid/Ui.cpp
    platform/Win32Window.cpp
)

target_compile_features(Engine PUBLIC cxx_std_20)
target_compile_options(Engine PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8;/W4>")
target_compile_definitions(Engine PRIVATE
    GCK_ENGINE_EXPORTS
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)
target_include_directories(Engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(Engine SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/deps/JoltPhysics")
target_link_libraries(Engine
    PUBLIC
        NRIHeaders
    PRIVATE
        EngineShaders
        NRI
        Jolt
        meshoptimizer
        stb
        earcut
        miniaudio
        smaa
        ozz_animation
        RecastNav
        user32
)

string(TOUPPER "${CMAKE_BUILD_TYPE}" gck_build_type)
if(GCK_ENABLE_MCP AND (CMAKE_CONFIGURATION_TYPES OR gck_build_type STREQUAL "DEBUG"))
    target_sources(Engine PRIVATE
        "$<$<CONFIG:Debug>:mid/mcp/McpServer.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpTransport.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpToolRegistry.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpMainThreadQueue.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpProfiler.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpSimulationControl.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpFrameCapture.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpVideoRecorder.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/McpSceneInspector.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/InputTools.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/CameraTools.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/SceneTools.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/RenderTools.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/ProfilerTools.cpp>"
        "$<$<CONFIG:Debug>:mid/mcp/tools/SimulationTools.cpp>"
    )
    target_compile_definitions(Engine PUBLIC "$<$<CONFIG:Debug>:GCK_ENABLE_MCP>")
    target_link_libraries(Engine
        PUBLIC
            "$<$<CONFIG:Debug>:nlohmann_json::nlohmann_json>"
        PRIVATE
            "$<$<CONFIG:Debug>:windowscodecs;ole32;crypt32;mfplat;mfreadwrite;mfuuid>"
    )
endif()

set_target_properties(Engine PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)
