add_executable(GckCooker
    Main.cpp
    CookerCommon.cpp
    CookCache.cpp
    TextureCooker.cpp
    MeshCooking.cpp
    AnimationCooking.cpp
    ModelImporters.cpp
    ModelCooker.cpp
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

set_target_properties(GckCooker PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
