set(NRI_STATIC_LIBRARY ON CACHE BOOL "" FORCE)
set(NRI_ENABLE_D3D12_SUPPORT ON CACHE BOOL "" FORCE)
set(NRI_ENABLE_D3D11_SUPPORT OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_VK_SUPPORT OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_WGPU_SUPPORT OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_NONE_SUPPORT OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_NVTX_SUPPORT OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_NVAPI OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_AMDAGS OFF CACHE BOOL "" FORCE)
set(NRI_ENABLE_AGILITY_SDK_SUPPORT ON CACHE BOOL "" FORCE)
add_subdirectory(NRI)

add_library(NRIHeaders INTERFACE)
target_include_directories(NRIHeaders SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/NRI/Include")

set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
add_subdirectory(JoltPhysics/Build)

set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(meshoptimizer SYSTEM)

add_library(stb INTERFACE)
target_include_directories(stb SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/stb")

add_library(earcut INTERFACE)
target_include_directories(earcut SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/earcut")

add_library(cgltf INTERFACE)
target_include_directories(cgltf SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/cgltf")

add_library(tinyobjloader INTERFACE)
target_include_directories(tinyobjloader SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/tinyobjloader")
# Embedded fast_float shim lacks constexpr on tinyobj_ff helpers under MSVC C++20 (/std:c++20).
target_compile_definitions(tinyobjloader INTERFACE TINYOBJLOADER_DISABLE_FAST_FLOAT)

add_library(ufbx STATIC ufbx/ufbx.c)
target_include_directories(ufbx SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/ufbx")
target_compile_options(ufbx PRIVATE "$<$<C_COMPILER_ID:MSVC>:/W0>")

add_library(bc7enc_rdo STATIC
    bc7enc_rdo/bc7enc.cpp
    bc7enc_rdo/rgbcx.cpp
)
target_compile_features(bc7enc_rdo PUBLIC cxx_std_20)
target_include_directories(bc7enc_rdo SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/bc7enc_rdo")
target_compile_definitions(bc7enc_rdo
    PUBLIC "$<$<PLATFORM_ID:Windows>:NOMINMAX>"
    PRIVATE _CRT_SECURE_NO_WARNINGS
)
target_compile_options(bc7enc_rdo PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/W0>")

add_library(miniaudio INTERFACE)
target_include_directories(miniaudio SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/miniaudio")

add_library(smaa INTERFACE)
target_include_directories(smaa SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/smaa")

add_library(flecs_headers INTERFACE)
target_include_directories(flecs_headers SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/flecs")
target_compile_definitions(flecs_headers INTERFACE FLECS_NO_HTTP FLECS_NO_REST)

add_subdirectory(ozz-animation)

add_library(RecastNav STATIC
    recastnavigation/Recast/Source/Recast.cpp
    recastnavigation/Recast/Source/RecastAlloc.cpp
    recastnavigation/Recast/Source/RecastArea.cpp
    recastnavigation/Recast/Source/RecastAssert.cpp
    recastnavigation/Recast/Source/RecastContour.cpp
    recastnavigation/Recast/Source/RecastFilter.cpp
    recastnavigation/Recast/Source/RecastLayers.cpp
    recastnavigation/Recast/Source/RecastMesh.cpp
    recastnavigation/Recast/Source/RecastMeshDetail.cpp
    recastnavigation/Recast/Source/RecastRasterization.cpp
    recastnavigation/Recast/Source/RecastRegion.cpp
    recastnavigation/Detour/Source/DetourAlloc.cpp
    recastnavigation/Detour/Source/DetourAssert.cpp
    recastnavigation/Detour/Source/DetourCommon.cpp
    recastnavigation/Detour/Source/DetourNavMesh.cpp
    recastnavigation/Detour/Source/DetourNavMeshBuilder.cpp
    recastnavigation/Detour/Source/DetourNavMeshQuery.cpp
    recastnavigation/Detour/Source/DetourNode.cpp
    recastnavigation/DetourCrowd/Source/DetourCrowd.cpp
    recastnavigation/DetourCrowd/Source/DetourLocalBoundary.cpp
    recastnavigation/DetourCrowd/Source/DetourObstacleAvoidance.cpp
    recastnavigation/DetourCrowd/Source/DetourPathCorridor.cpp
    recastnavigation/DetourCrowd/Source/DetourPathQueue.cpp
    recastnavigation/DetourCrowd/Source/DetourProximityGrid.cpp
    recastnavigation/DetourTileCache/Source/DetourTileCache.cpp
    recastnavigation/DetourTileCache/Source/DetourTileCacheBuilder.cpp
)
target_include_directories(RecastNav SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation/Recast/Include"
    "${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation/Detour/Include"
    "${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation/DetourCrowd/Include"
    "${CMAKE_CURRENT_SOURCE_DIR}/recastnavigation/DetourTileCache/Include"
)
target_compile_options(RecastNav PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/W0>")

string(TOUPPER "${CMAKE_BUILD_TYPE}" gck_build_type)
if(GCK_ENABLE_MCP AND (CMAKE_CONFIGURATION_TYPES OR gck_build_type STREQUAL "DEBUG"))
    include(FetchContent)
    FetchContent_Declare(nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()
