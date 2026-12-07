add_library(ozz_base STATIC
    src/base/containers/string_archive.cc
    src/base/encode/group_varint.cc
    src/base/io/archive.cc
    src/base/io/stream.cc
    src/base/log.cc
    src/base/maths/box.cc
    src/base/maths/math_archive.cc
    src/base/maths/simd_math.cc
    src/base/maths/simd_math_archive.cc
    src/base/maths/soa_math_archive.cc
    src/base/memory/allocator.cc
    src/base/platform.cc
)
target_compile_features(ozz_base PUBLIC cxx_std_20)
target_include_directories(ozz_base SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(ozz_base PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ozz_base PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(ozz_base PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/W0>")
target_compile_options(ozz_base PUBLIC "$<$<CXX_COMPILER_ID:MSVC>:/wd4251>")

add_library(ozz_animation STATIC
    src/animation/runtime/animation.cc
    src/animation/runtime/animation_utils.cc
    src/animation/runtime/blending_job.cc
    src/animation/runtime/ik_aim_job.cc
    src/animation/runtime/ik_two_bone_job.cc
    src/animation/runtime/local_to_model_job.cc
    src/animation/runtime/motion_blending_job.cc
    src/animation/runtime/sampling_job.cc
    src/animation/runtime/skeleton.cc
    src/animation/runtime/skeleton_utils.cc
    src/animation/runtime/track.cc
    src/animation/runtime/track_sampling_job.cc
    src/animation/runtime/track_triggering_job.cc
)
target_link_libraries(ozz_animation PUBLIC ozz_base)
target_include_directories(ozz_animation PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ozz_animation PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(ozz_animation PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/W0>")

add_library(ozz_animation_offline STATIC
    src/animation/offline/additive_animation_builder.cc
    src/animation/offline/animation_builder.cc
    src/animation/offline/animation_optimizer.cc
    src/animation/offline/motion_extractor.cc
    src/animation/offline/raw_animation.cc
    src/animation/offline/raw_animation_archive.cc
    src/animation/offline/raw_animation_utils.cc
    src/animation/offline/raw_skeleton.cc
    src/animation/offline/raw_skeleton_archive.cc
    src/animation/offline/raw_track.cc
    src/animation/offline/raw_track_utils.cc
    src/animation/offline/skeleton_builder.cc
    src/animation/offline/track_builder.cc
    src/animation/offline/track_optimizer.cc
)
target_link_libraries(ozz_animation_offline PUBLIC ozz_animation)
target_include_directories(ozz_animation_offline PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ozz_animation_offline PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(ozz_animation_offline PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/W0>")
