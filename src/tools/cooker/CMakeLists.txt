add_executable(GckCooker
    Main.cpp
    CookerCommon.cpp
    CookCache.cpp
    TextureCooker.cpp
    MeshCooking.cpp
    AnimationCooking.cpp
    BlenderExporter.cpp
    ModelImporters.cpp
    ModelCooker.cpp
    ../../engine/core/ConfigCodec.cpp
)

target_compile_features(GckCooker PRIVATE cxx_std_20)
target_compile_options(GckCooker PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8;/W4>")
target_compile_definitions(GckCooker PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

target_include_directories(GckCooker PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../engine"
)

target_link_libraries(GckCooker PRIVATE
    bc7enc_rdo
    meshoptimizer
    stb
    cgltf
    tinyobjloader
    ufbx
    ozz_animation_offline
)

set(GCK_COOKER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/tools" CACHE PATH "Output directory for the standalone global GckCooker tool")

set_target_properties(GckCooker PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${GCK_COOKER_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${GCK_COOKER_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${GCK_COOKER_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${GCK_COOKER_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${GCK_COOKER_OUTPUT_DIR}"
)
