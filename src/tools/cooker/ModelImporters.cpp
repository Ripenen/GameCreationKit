#include "ModelImporters.hpp"
#include "BlenderExporter.hpp"

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#pragma warning(push, 0)
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#define TINYOBJLOADER_IMPLEMENTATION
#include <tiny_obj_loader.h>
#include <ufbx.h>
#pragma warning(pop)

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace gck::cooker {
namespace {

std::string MakeLogicalPathUnderRoot(const std::filesystem::path& filePath, const std::filesystem::path& srcRoot) {
    if (!IsSubpathSafe(filePath, srcRoot)) {
        return {};
    }
    const std::filesystem::path rel = filePath.lexically_normal().lexically_relative(srcRoot.lexically_normal());
    return NormalizeLogicalPath(WideToUtf8(rel.wstring()));
}

// ============================================================================
// glTF 2.0 / GLB (cgltf)
// ============================================================================

struct CgltfFileContext {
    std::filesystem::path allowedDir;
    std::filesystem::path modelFile;
    std::vector<std::filesystem::path>* dependencies = nullptr;
};

cgltf_result CgltfReadFile(const cgltf_memory_options* /*memoryOptions*/,
    const cgltf_file_options* fileOptions, const char* path, cgltf_size* size, void** data) {
    if (!path || !size || !data || !fileOptions || !fileOptions->user_data) {
        return cgltf_result_invalid_options;
    }

    const auto* ctx = static_cast<const CgltfFileContext*>(fileOptions->user_data);
    std::filesystem::path fsPath;
    try {
        fsPath = std::filesystem::path(Utf8ToWide(path)).lexically_normal();
    } catch (...) {
        return cgltf_result_io_error;
    }

    if (fsPath != ctx->modelFile && !IsSubpathSafe(fsPath, ctx->allowedDir)) {
        return cgltf_result_io_error;
    }

    if (ctx->dependencies && fsPath != ctx->modelFile) {
        ctx->dependencies->push_back(fsPath);
    }

    std::FILE* rawFile = nullptr;
    if (_wfopen_s(&rawFile, fsPath.c_str(), L"rb") != 0 || !rawFile) {
        return cgltf_result_file_not_found;
    }
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(rawFile, &std::fclose);

    if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
        return cgltf_result_io_error;
    }
    const __int64 fileSize = _ftelli64(file.get());
    if (fileSize < 0) {
        return cgltf_result_io_error;
    }
    if (_fseeki64(file.get(), 0, SEEK_SET) != 0) {
        return cgltf_result_io_error;
    }

    const auto byteCount = static_cast<std::size_t>(fileSize);
    void* buffer = std::malloc(std::max<std::size_t>(byteCount, 1));
    if (!buffer) {
        return cgltf_result_out_of_memory;
    }

    if (byteCount > 0 && std::fread(buffer, 1, byteCount, file.get()) != byteCount) {
        std::free(buffer);
        return cgltf_result_io_error;
    }

    *size = byteCount;
    *data = buffer;
    return cgltf_result_success;
}

void CgltfReleaseFile(const cgltf_memory_options* /*memoryOptions*/,
    const cgltf_file_options* /*fileOptions*/, void* data, cgltf_size /*size*/) {
    std::free(data);
}

void DecodeMeshoptCompressionViews(cgltf_data& data, std::vector<std::vector<std::uint8_t>>& decodedStorage) {
    for (cgltf_size i = 0; i < data.buffer_views_count; ++i) {
        cgltf_buffer_view& bv = data.buffer_views[i];
        if (!bv.has_meshopt_compression) {
            continue;
        }

        const cgltf_meshopt_compression& mc = bv.meshopt_compression;
        if (!mc.buffer || !mc.buffer->data || mc.offset + mc.size > mc.buffer->size ||
            mc.count == 0 || mc.stride == 0) {
            throw std::runtime_error("Invalid EXT_meshopt_compression buffer view in glTF asset");
        }

        const auto* src = static_cast<const unsigned char*>(mc.buffer->data) + mc.offset;
        decodedStorage.emplace_back(mc.count * mc.stride);
        std::vector<std::uint8_t>& dst = decodedStorage.back();

        int rc = -1;
        switch (mc.mode) {
        case cgltf_meshopt_compression_mode_attributes:
            rc = meshopt_decodeVertexBuffer(dst.data(), mc.count, mc.stride, src, mc.size);
            break;
        case cgltf_meshopt_compression_mode_triangles:
            rc = meshopt_decodeIndexBuffer(dst.data(), mc.count, mc.stride, src, mc.size);
            break;
        case cgltf_meshopt_compression_mode_indices:
            rc = meshopt_decodeIndexSequence(dst.data(), mc.count, mc.stride, src, mc.size);
            break;
        default:
            throw std::runtime_error("Unsupported EXT_meshopt_compression mode in glTF asset");
        }
        if (rc != 0) {
            throw std::runtime_error("Failed to decode EXT_meshopt_compression buffer in glTF asset");
        }

        switch (mc.filter) {
        case cgltf_meshopt_compression_filter_none:
            break;
        case cgltf_meshopt_compression_filter_octahedral:
            meshopt_decodeFilterOct(dst.data(), mc.count, mc.stride);
            break;
        case cgltf_meshopt_compression_filter_quaternion:
            meshopt_decodeFilterQuat(dst.data(), mc.count, mc.stride);
            break;
        case cgltf_meshopt_compression_filter_exponential:
            meshopt_decodeFilterExp(dst.data(), mc.count, mc.stride);
            break;
        default:
            throw std::runtime_error("Unsupported EXT_meshopt_compression filter in glTF asset");
        }

        bv.data = dst.data();
    }
}

std::optional<std::filesystem::path> TryResolveGltfExternalImagePath(
    const cgltf_image& image, const std::filesystem::path& baseDir) {
    if (image.buffer_view || !image.uri || image.uri[0] == '\0') {
        return std::nullopt;
    }
    const std::string_view uriView(image.uri);
    if (uriView.rfind("data:", 0) == 0) {
        return std::nullopt;
    }
    std::string decodedUri(uriView);
    const cgltf_size decodedLen = cgltf_decode_uri(decodedUri.data());
    decodedUri.resize(decodedLen);

    const std::filesystem::path relPath(Utf8ToWide(decodedUri));
    if (relPath.is_absolute() || relPath.has_root_name() || relPath.has_root_directory()) {
        throw std::runtime_error("External glTF image URI must be relative: " + decodedUri);
    }
    const std::filesystem::path fullPath = (baseDir / relPath).lexically_normal();
    if (!IsSubpathSafe(fullPath, baseDir)) {
        throw std::runtime_error("External glTF image URI escapes model directory: " + decodedUri);
    }
    return fullPath;
}

RawImage DecodeGltfImage(const cgltf_image& image, const std::filesystem::path& baseDir,
    const cgltf_options& cgltfOpts) {
    const std::string debugName = image.name ? image.name : (image.uri ? image.uri : "<embedded-image>");

    if (image.buffer_view) {
        const cgltf_buffer_view* bv = image.buffer_view;
        const std::uint8_t* ptr = cgltf_buffer_view_data(bv);
        if (!ptr || bv->size == 0) {
            throw std::runtime_error("glTF image buffer_view has no data: " + debugName);
        }
        return DecodeImageFromMemory({ptr, bv->size}, debugName);
    }

    if (!image.uri || image.uri[0] == '\0') {
        throw std::runtime_error("glTF image has neither buffer_view nor uri: " + debugName);
    }

    const std::string_view uriView(image.uri);
    if (uriView.rfind("data:", 0) == 0) {
        const std::size_t b64Pos = uriView.find(";base64,");
        if (b64Pos == std::string_view::npos) {
            throw std::runtime_error("Unsupported non-base64 data URI in glTF image: " + debugName);
        }
        const std::string_view b64 = uriView.substr(b64Pos + 8);
        if (b64.empty() || (b64.size() % 4) != 0) {
            throw std::runtime_error("Malformed base64 data URI in glTF image: " + debugName);
        }
        std::size_t padding = 0;
        if (b64.size() >= 1 && b64[b64.size() - 1] == '=') {
            ++padding;
        }
        if (b64.size() >= 2 && b64[b64.size() - 2] == '=') {
            ++padding;
        }
        const std::size_t decodedSize = (b64.size() / 4) * 3 - padding;
        void* rawDecoded = nullptr;
        if (cgltf_load_buffer_base64(&cgltfOpts, decodedSize, b64.data(), &rawDecoded) != cgltf_result_success ||
            !rawDecoded) {
            throw std::runtime_error("Failed to decode base64 glTF image: " + debugName);
        }
        const std::unique_ptr<void, decltype(&std::free)> decodedGuard(rawDecoded, &std::free);
        return DecodeImageFromMemory({static_cast<const std::uint8_t*>(rawDecoded), decodedSize}, debugName);
    }

    const auto fullPath = TryResolveGltfExternalImagePath(image, baseDir);
    if (!fullPath) {
        throw std::runtime_error("Failed to resolve external glTF image path: " + debugName);
    }
    return DecodeImageFromFile(*fullPath, debugName);
}

const cgltf_image* ResolveTextureImage(const cgltf_texture_view& view) noexcept {
    if (!view.texture) {
        return nullptr;
    }
    return view.texture->image;
}

struct GltfOrmKey {
    const cgltf_image* mr = nullptr;
    const cgltf_image* occ = nullptr;
    std::uint16_t strengthQ = 1000;

    bool operator==(const GltfOrmKey&) const noexcept = default;
};

struct GltfOrmKeyHash {
    std::size_t operator()(const GltfOrmKey& k) const noexcept {
        std::size_t h = std::hash<const cgltf_image*>{}(k.mr);
        h ^= std::hash<const cgltf_image*>{}(k.occ) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<std::uint16_t>{}(k.strengthQ) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};

bool ExpandGltfTriangleIndices(const cgltf_primitive& prim, std::size_t vertexCount,
    std::vector<std::uint32_t>& outIndices) {
    const auto readRawIndex = [&](std::size_t i) -> std::uint32_t {
        const std::size_t idx = prim.indices ? cgltf_accessor_read_index(prim.indices, i) : i;
        if (idx >= vertexCount) {
            throw std::runtime_error("glTF primitive index exceeds vertex count");
        }
        return static_cast<std::uint32_t>(idx);
    };

    const std::size_t rawCount = prim.indices ? prim.indices->count : vertexCount;
    if (rawCount < 3) {
        return false;
    }

    switch (prim.type) {
    case cgltf_primitive_type_triangles: {
        const std::size_t triIndices = (rawCount / 3) * 3;
        outIndices.resize(triIndices);
        for (std::size_t i = 0; i < triIndices; ++i) {
            outIndices[i] = readRawIndex(i);
        }
        return !outIndices.empty();
    }
    case cgltf_primitive_type_triangle_strip: {
        outIndices.reserve((rawCount - 2) * 3);
        for (std::size_t i = 0; i + 2 < rawCount; ++i) {
            const std::uint32_t a = readRawIndex(i);
            const std::uint32_t b = readRawIndex(i + 1);
            const std::uint32_t c = readRawIndex(i + 2);
            if (a == b || b == c || a == c) {
                continue;
            }
            if ((i & 1u) == 0u) {
                outIndices.push_back(a);
                outIndices.push_back(b);
                outIndices.push_back(c);
            } else {
                outIndices.push_back(b);
                outIndices.push_back(a);
                outIndices.push_back(c);
            }
        }
        return !outIndices.empty();
    }
    case cgltf_primitive_type_triangle_fan: {
        const std::uint32_t pivot = readRawIndex(0);
        outIndices.reserve((rawCount - 2) * 3);
        for (std::size_t i = 1; i + 1 < rawCount; ++i) {
            const std::uint32_t b = readRawIndex(i);
            const std::uint32_t c = readRawIndex(i + 1);
            if (pivot == b || b == c || pivot == c) {
                continue;
            }
            outIndices.push_back(pivot);
            outIndices.push_back(b);
            outIndices.push_back(c);
        }
        return !outIndices.empty();
    }
    default:
        return false;
    }
}

CookedMesh BuildGltfPrimitiveMesh(const cgltf_primitive& prim, bool optimizeMeshes, bool generateLods, bool& outValid) {
    outValid = false;
    const cgltf_accessor* posAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
    if (!posAcc || posAcc->count == 0) {
        return {};
    }

    Mesh3DData mesh;
    const std::size_t vertexCount = posAcc->count;
    if (!ExpandGltfTriangleIndices(prim, vertexCount, mesh.indices)) {
        return {};
    }

    const cgltf_accessor* normAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0);
    const cgltf_accessor* tanAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_tangent, 0);
    const cgltf_accessor* uvAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, 0);
    const cgltf_accessor* jointsAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_joints, 0);
    const cgltf_accessor* weightsAcc = cgltf_find_accessor(&prim, cgltf_attribute_type_weights, 0);

    mesh.vertices.resize(vertexCount);
    for (std::size_t v = 0; v < vertexCount; ++v) {
        Vertex3D& vert = mesh.vertices[v];
        float pos[3]{};
        cgltf_accessor_read_float(posAcc, v, pos, 3);
        vert.position = {pos[0], pos[1], pos[2]};

        if (normAcc && v < normAcc->count) {
            float n[3]{0.0f, 1.0f, 0.0f};
            cgltf_accessor_read_float(normAcc, v, n, 3);
            vert.normal = Normalize({n[0], n[1], n[2]}, {0.0f, 1.0f, 0.0f});
        }

        if (uvAcc && v < uvAcc->count) {
            float uv[2]{};
            cgltf_accessor_read_float(uvAcc, v, uv, 2);
            vert.u = uv[0];
            vert.v = uv[1];
        }
    }

    std::vector<SkinVertexWeights> weights;
    if (jointsAcc && weightsAcc && jointsAcc->count >= vertexCount && weightsAcc->count >= vertexCount) {
        weights.resize(vertexCount);
        for (std::size_t v = 0; v < vertexCount; ++v) {
            cgltf_uint j[4]{};
            cgltf_float w[4]{1.0f, 0.0f, 0.0f, 0.0f};
            cgltf_accessor_read_uint(jointsAcc, v, j, 4);
            cgltf_accessor_read_float(weightsAcc, v, w, 4);
            const std::uint32_t ju[4]{j[0], j[1], j[2], j[3]};
            weights[v] = QuantizeSkinWeights(ju, w);
        }
    }

    if (!normAcc) {
        GenerateFlatOrSmoothNormals(mesh);
    }

    if (tanAcc) {
        for (std::size_t v = 0; v < vertexCount; ++v) {
            if (v < tanAcc->count) {
                float t[4]{1.0f, 0.0f, 0.0f, 1.0f};
                cgltf_accessor_read_float(tanAcc, v, t, 4);
                const Vec3 n = mesh.vertices[v].normal;
                const Vec3 tRaw{t[0], t[1], t[2]};
                const Vec3 tOrtho = tRaw - n * Dot(n, tRaw);
                const Vec3 unitT = LengthSq(tOrtho) > 1e-12f ? Normalize(tOrtho) : FallbackPerp(n);
                const float w = t[3] < 0.0f ? -1.0f : 1.0f;
                mesh.vertices[v].tangent = {unitT.x, unitT.y, unitT.z, w};
            } else {
                const Vec3 unitT = FallbackPerp(mesh.vertices[v].normal);
                mesh.vertices[v].tangent = {unitT.x, unitT.y, unitT.z, 1.0f};
            }
        }
    } else {
        GenerateTangents(mesh);
    }

    if (optimizeMeshes) {
        OptimizeMeshWithMeshoptimizer(mesh, weights.empty() ? nullptr : &weights);
    }

    outValid = true;
    return FinalizeCookedMesh(std::move(mesh), std::move(weights), generateLods);
}

Transform3D ExtractGltfNodeRestPose(const cgltf_node& node) noexcept {
    if (node.has_matrix) {
        return DecomposeColumnMajor4x4(node.matrix);
    }
    Transform3D t{};
    if (node.has_translation) {
        t.position = {node.translation[0], node.translation[1], node.translation[2]};
    }
    if (node.has_rotation) {
        t.rotation = QuatNormalize(Quat{node.rotation[0], node.rotation[1], node.rotation[2], node.rotation[3]});
    }
    if (node.has_scale) {
        t.scale = {node.scale[0], node.scale[1], node.scale[2]};
    }
    return t;
}

void ImportGltfSkeletonsAndAnimations(const cgltf_data& data, bool optimizeAnimations,
    std::unordered_map<const cgltf_skin*, std::int32_t>& outSkinIndices,
    std::vector<CookedSkeleton>& outSkeletons,
    std::vector<CookedAnimation>& outAnimations) {
    if (data.skins_count == 0) {
        return;
    }

    struct SkinBuildMap {
        std::unordered_map<const cgltf_node*, std::int32_t> nodeToRawIdx;
    };
    std::vector<SkinBuildMap> skinMaps(data.skins_count);
    outSkeletons.reserve(data.skins_count);

    for (cgltf_size s = 0; s < data.skins_count; ++s) {
        const cgltf_skin& skin = data.skins[s];
        if (skin.joints_count == 0) {
            continue;
        }

        std::vector<const cgltf_node*> collectedNodes;
        std::unordered_map<const cgltf_node*, std::int32_t>& nodeToRaw = skinMaps[s].nodeToRawIdx;
        const auto addWithAncestors = [&](const cgltf_node* leaf) {
            for (const cgltf_node* cur = leaf; cur != nullptr; cur = cur->parent) {
                if (nodeToRaw.find(cur) != nodeToRaw.end()) {
                    break;
                }
                const auto idx = static_cast<std::int32_t>(collectedNodes.size());
                nodeToRaw.emplace(cur, idx);
                collectedNodes.push_back(cur);
            }
        };

        if (skin.skeleton) {
            addWithAncestors(skin.skeleton);
        }
        for (cgltf_size j = 0; j < skin.joints_count; ++j) {
            addWithAncestors(skin.joints[j]);
        }

        std::vector<RawJointDesc> rawJoints(collectedNodes.size());
        for (std::size_t idx = 0; idx < collectedNodes.size(); ++idx) {
            const cgltf_node* node = collectedNodes[idx];
            std::int32_t parentRaw = -1;
            if (node->parent) {
                if (const auto pit = nodeToRaw.find(node->parent); pit != nodeToRaw.end()) {
                    parentRaw = pit->second;
                }
            }
            rawJoints[idx] = {
                .name = node->name ? node->name : "",
                .parentIndex = parentRaw,
                .restPose = ExtractGltfNodeRestPose(*node),
            };
        }

        std::vector<std::int32_t> skinJointRawIndices(skin.joints_count, -1);
        std::vector<Mat4> invBindMatrices(skin.joints_count, Mat4Identity());
        for (cgltf_size j = 0; j < skin.joints_count; ++j) {
            if (const auto it = nodeToRaw.find(skin.joints[j]); it != nodeToRaw.end()) {
                skinJointRawIndices[j] = it->second;
            }
            if (skin.inverse_bind_matrices && j < skin.inverse_bind_matrices->count) {
                cgltf_float m[16]{};
                cgltf_accessor_read_float(skin.inverse_bind_matrices, j, m, 16);
                invBindMatrices[j] = {
                    Vec4{m[0], m[1], m[2], m[3]},
                    Vec4{m[4], m[5], m[6], m[7]},
                    Vec4{m[8], m[9], m[10], m[11]},
                    Vec4{m[12], m[13], m[14], m[15]},
                };
            }
        }

        const auto skeletonIdx = static_cast<std::int32_t>(outSkeletons.size());
        outSkinIndices.emplace(&skin, skeletonIdx);
        outSkeletons.push_back(BuildCookedSkeleton(rawJoints, skinJointRawIndices, invBindMatrices));
    }

    if (outSkeletons.empty() || data.animations_count == 0) {
        return;
    }

    std::vector<const SkinBuildMap*> skeletonNodeMaps(outSkeletons.size(), nullptr);
    for (cgltf_size s = 0; s < data.skins_count; ++s) {
        if (const auto it = outSkinIndices.find(&data.skins[s]); it != outSkinIndices.end()) {
            skeletonNodeMaps[static_cast<std::size_t>(it->second)] = &skinMaps[s];
        }
    }

    for (cgltf_size a = 0; a < data.animations_count; ++a) {
        const cgltf_animation& anim = data.animations[a];
        const std::string clipName = anim.name ? anim.name : ("Anim_" + std::to_string(a));

        for (std::size_t skelIdx = 0; skelIdx < outSkeletons.size(); ++skelIdx) {
            const SkinBuildMap* buildMap = skeletonNodeMaps[skelIdx];
            if (!buildMap) {
                continue;
            }

            std::unordered_map<std::int32_t, std::size_t> trackIndexByRawJoint;
            RawAnimationClipDesc clipDesc;
            clipDesc.name = clipName;
            clipDesc.optimize = optimizeAnimations;
            float maxTime = 0.0f;

            for (cgltf_size c = 0; c < anim.channels_count; ++c) {
                const cgltf_animation_channel& ch = anim.channels[c];
                if (!ch.target_node || !ch.sampler || !ch.sampler->input || !ch.sampler->output) {
                    continue;
                }
                const auto jit = buildMap->nodeToRawIdx.find(ch.target_node);
                if (jit == buildMap->nodeToRawIdx.end()) {
                    continue;
                }
                const cgltf_accessor* timeAcc = ch.sampler->input;
                const cgltf_accessor* valAcc = ch.sampler->output;
                if (timeAcc->count == 0 || valAcc->count == 0) {
                    continue;
                }

                auto [tit, inserted] = trackIndexByRawJoint.emplace(jit->second, clipDesc.tracks.size());
                if (inserted) {
                    clipDesc.tracks.push_back({.jointIndex = jit->second});
                }
                RawJointTrackDesc& dstTrack = clipDesc.tracks[tit->second];

                const bool cubic = (ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline);
                for (cgltf_size k = 0; k < timeAcc->count; ++k) {
                    const cgltf_size valIdx = cubic ? (k * 3 + 1) : k;
                    if (valIdx >= valAcc->count) {
                        break;
                    }
                    cgltf_float keyTime = 0.0f;
                    cgltf_accessor_read_float(timeAcc, k, &keyTime, 1);
                    const float clampedTime = std::max(0.0f, keyTime);
                    maxTime = std::max(maxTime, clampedTime);

                    if (ch.target_path == cgltf_animation_path_type_translation) {
                        cgltf_float v[3]{};
                        cgltf_accessor_read_float(valAcc, valIdx, v, 3);
                        dstTrack.translations.push_back({clampedTime, {v[0], v[1], v[2]}});
                    } else if (ch.target_path == cgltf_animation_path_type_rotation) {
                        cgltf_float q[4]{0.0f, 0.0f, 0.0f, 1.0f};
                        cgltf_accessor_read_float(valAcc, valIdx, q, 4);
                        dstTrack.rotations.push_back({clampedTime, QuatNormalize(Quat{q[0], q[1], q[2], q[3]})});
                    } else if (ch.target_path == cgltf_animation_path_type_scale) {
                        cgltf_float sVal[3]{1.0f, 1.0f, 1.0f};
                        cgltf_accessor_read_float(valAcc, valIdx, sVal, 3);
                        dstTrack.scales.push_back({clampedTime, {sVal[0], sVal[1], sVal[2]}});
                    }
                }
            }

            if (!clipDesc.tracks.empty()) {
                clipDesc.duration = std::max(maxTime, 1e-4f);
                outAnimations.push_back(BuildCookedAnimation(outSkeletons[skelIdx], clipDesc));
                break;
            }
        }
    }
}

ImportedModel ImportGltfModel(const std::filesystem::path& modelPath, const std::filesystem::path& srcRoot,
    const ModelImportOptions& options) {
    const std::filesystem::path baseDir = modelPath.parent_path();
    const std::string utf8ModelPath = WideToUtf8(modelPath.wstring());

    ImportedModel model;
    CgltfFileContext fileCtx{baseDir, modelPath, &model.dependencyFiles};
    cgltf_options cgltfOpts{};
    cgltfOpts.file.read = &CgltfReadFile;
    cgltfOpts.file.release = &CgltfReleaseFile;
    cgltfOpts.file.user_data = &fileCtx;

    cgltf_data* rawData = nullptr;
    if (cgltf_parse_file(&cgltfOpts, utf8ModelPath.c_str(), &rawData) != cgltf_result_success || !rawData) {
        throw std::runtime_error("Failed to parse glTF model: " + utf8ModelPath);
    }
    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(rawData, &cgltf_free);

    if (cgltf_load_buffers(&cgltfOpts, data.get(), utf8ModelPath.c_str()) != cgltf_result_success) {
        throw std::runtime_error("Failed to load buffers for glTF model: " + utf8ModelPath);
    }

    std::vector<std::vector<std::uint8_t>> decodedMeshoptBuffers;
    DecodeMeshoptCompressionViews(*data, decodedMeshoptBuffers);

    // 1. Decode / reference glTF images once.
    std::unordered_map<const cgltf_image*, RawImage> decodedImages;
    const auto ensureImage = [&](const cgltf_image* img) -> const RawImage* {
        if (!img) {
            return nullptr;
        }
        if (const auto it = decodedImages.find(img); it != decodedImages.end()) {
            return &it->second;
        }
        if (const auto extPath = TryResolveGltfExternalImagePath(*img, baseDir)) {
            model.dependencyFiles.push_back(*extPath);
        }
        auto [inserted, _] = decodedImages.emplace(img, DecodeGltfImage(*img, baseDir, cgltfOpts));
        return &inserted->second;
    };

    const auto registerSingleGltfTexture = [&](const cgltf_image* img, ImportedTextureRole role,
        std::unordered_map<const cgltf_image*, std::int32_t>& cache) -> std::int32_t {
        if (!img) {
            return -1;
        }
        if (const auto it = cache.find(img); it != cache.end()) {
            return it->second;
        }
        const auto texIdx = static_cast<std::int32_t>(model.textures.size());
        cache.emplace(img, texIdx);

        ImportedTextureRef ref;
        ref.role = role;
        if (const auto extPath = TryResolveGltfExternalImagePath(*img, baseDir)) {
            model.dependencyFiles.push_back(*extPath);
            const std::string logical = MakeLogicalPathUnderRoot(*extPath, srcRoot);
            if (!logical.empty()) {
                ref.externalSourceLogicalPath = logical;
                model.textures.push_back(std::move(ref));
                return texIdx;
            }
        }

        const RawImage* decoded = ensureImage(img);
        ref.embeddedImage = *decoded;
        if (img->name && img->name[0] != '\0') {
            ref.suggestedName = SanitizeFilenameComponent(img->name);
        } else {
            const char* roleSuffix = (role == ImportedTextureRole::Normal) ? "normal"
                : (role == ImportedTextureRole::Orm ? "orm" : "albedo");
            ref.suggestedName = "tex" + std::to_string(texIdx) + "_" + roleSuffix;
        }
        model.textures.push_back(std::move(ref));
        return texIdx;
    };

    std::unordered_map<const cgltf_image*, std::int32_t> albedoTexCache;
    std::unordered_map<const cgltf_image*, std::int32_t> normalTexCache;
    std::unordered_map<GltfOrmKey, std::int32_t, GltfOrmKeyHash> ormTexCache;

    struct MaterialTexIndices {
        std::int32_t albedo = -1;
        std::int32_t normal = -1;
        std::int32_t orm = -1;
    };
    std::vector<MaterialTexIndices> matTexIndices(data->materials_count);

    for (cgltf_size m = 0; m < data->materials_count; ++m) {
        const cgltf_material& mat = data->materials[m];
        MaterialTexIndices& indices = matTexIndices[m];

        if (mat.has_pbr_metallic_roughness) {
            if (const cgltf_image* img = ResolveTextureImage(mat.pbr_metallic_roughness.base_color_texture)) {
                indices.albedo = registerSingleGltfTexture(img, ImportedTextureRole::Albedo, albedoTexCache);
            }
        }
        if (const cgltf_image* normImg = ResolveTextureImage(mat.normal_texture)) {
            indices.normal = registerSingleGltfTexture(normImg, ImportedTextureRole::Normal, normalTexCache);
        }

        const cgltf_image* mrImgPtr = mat.has_pbr_metallic_roughness
            ? ResolveTextureImage(mat.pbr_metallic_roughness.metallic_roughness_texture)
            : nullptr;
        const cgltf_image* occImgPtr = ResolveTextureImage(mat.occlusion_texture);
        if (mrImgPtr || occImgPtr) {
            const float occStrength = occImgPtr ? std::clamp(mat.occlusion_texture.scale, 0.0f, 1.0f) : 1.0f;
            const GltfOrmKey key{
                mrImgPtr,
                occImgPtr,
                occImgPtr ? static_cast<std::uint16_t>(occStrength * 1000.0f + 0.5f) : std::uint16_t{1000},
            };
            auto [it, inserted] = ormTexCache.emplace(key, static_cast<std::int32_t>(model.textures.size()));
            if (inserted) {
                ImportedTextureRef ref;
                ref.role = ImportedTextureRole::Orm;
                const bool sameDirectOrm = (mrImgPtr && occImgPtr && mrImgPtr == occImgPtr && occStrength >= 0.999f);
                if (sameDirectOrm) {
                    if (const auto extPath = TryResolveGltfExternalImagePath(*mrImgPtr, baseDir)) {
                        model.dependencyFiles.push_back(*extPath);
                        ref.externalSourceLogicalPath = MakeLogicalPathUnderRoot(*extPath, srcRoot);
                    }
                }
                if (ref.externalSourceLogicalPath.empty()) {
                    const RawImage* mrDecoded = ensureImage(mrImgPtr);
                    const RawImage* occDecoded = ensureImage(occImgPtr);
                    if (sameDirectOrm && mrDecoded) {
                        ref.embeddedImage = *mrDecoded;
                    } else {
                        ref.embeddedImage = BuildPackedOrmImage(mrDecoded, occDecoded, occStrength);
                    }
                    ref.suggestedName = "tex" + std::to_string(it->second) + "_orm";
                }
                model.textures.push_back(std::move(ref));
            }
            indices.orm = it->second;
        }
    }
    decodedImages.clear();

    // 2. Materials
    model.materials.reserve(data->materials_count + 1);
    std::unordered_map<const cgltf_material*, std::uint32_t> materialIndexMap;
    materialIndexMap.reserve(data->materials_count);

    for (cgltf_size m = 0; m < data->materials_count; ++m) {
        const cgltf_material& src = data->materials[m];
        ImportedMaterial dst;
        dst.name = src.name ? src.name : "glTF_Material";
        if (src.has_pbr_metallic_roughness) {
            const auto& pbr = src.pbr_metallic_roughness;
            dst.albedo[0] = LinearToSrgbFloat(pbr.base_color_factor[0]);
            dst.albedo[1] = LinearToSrgbFloat(pbr.base_color_factor[1]);
            dst.albedo[2] = LinearToSrgbFloat(pbr.base_color_factor[2]);
            dst.metallic = std::clamp(pbr.metallic_factor, 0.0f, 1.0f);
            dst.roughness = std::clamp(pbr.roughness_factor, 0.0f, 1.0f);
        }
        float emissiveScalar = 0.0f;
        if (!src.emissive_texture.texture) {
            const float maxEmissive = std::max({src.emissive_factor[0], src.emissive_factor[1], src.emissive_factor[2]});
            const float strength = src.has_emissive_strength ? src.emissive_strength.emissive_strength : 1.0f;
            emissiveScalar = std::max(0.0f, maxEmissive * strength);
        }
        dst.emissive[0] = emissiveScalar;
        dst.emissive[1] = emissiveScalar;
        dst.emissive[2] = emissiveScalar;
        dst.ao = 1.0f;
        dst.normalStrength = src.normal_texture.texture ? src.normal_texture.scale : 1.0f;
        dst.uvScale[0] = 1.0f;
        dst.uvScale[1] = 1.0f;
        dst.illuminationEnabled = !src.unlit;
        dst.castShadows = options.castShadows;
        dst.receiveShadows = options.receiveShadows;
        dst.albedoTexIndex = matTexIndices[m].albedo;
        dst.normalTexIndex = matTexIndices[m].normal;
        dst.ormTexIndex = matTexIndices[m].orm;

        const auto matIndex = static_cast<std::uint32_t>(model.materials.size());
        materialIndexMap.emplace(&src, matIndex);
        model.materials.push_back(std::move(dst));
    }

    std::optional<std::uint32_t> defaultMatIndex;
    const auto resolveMaterial = [&](const cgltf_material* srcMat) -> std::uint32_t {
        if (srcMat) {
            if (const auto it = materialIndexMap.find(srcMat); it != materialIndexMap.end()) {
                return it->second;
            }
        }
        if (!defaultMatIndex) {
            ImportedMaterial def;
            def.name = "glTF_Default";
            def.castShadows = options.castShadows;
            def.receiveShadows = options.receiveShadows;
            defaultMatIndex = static_cast<std::uint32_t>(model.materials.size());
            model.materials.push_back(std::move(def));
        }
        return *defaultMatIndex;
    };

    // 3. Meshes
    struct ExtractedGltfPrim {
        std::uint32_t meshIndex = 0;
        std::uint32_t materialIndex = 0;
        Vec3 localMin{};
        Vec3 localMax{};
    };
    std::unordered_map<const cgltf_mesh*, std::vector<ExtractedGltfPrim>> meshCache;
    meshCache.reserve(data->meshes_count);

    for (cgltf_size i = 0; i < data->meshes_count; ++i) {
        const cgltf_mesh& srcMesh = data->meshes[i];
        std::vector<ExtractedGltfPrim> prims;
        prims.reserve(srcMesh.primitives_count);
        for (cgltf_size p = 0; p < srcMesh.primitives_count; ++p) {
            const cgltf_primitive& prim = srcMesh.primitives[p];
            bool valid = false;
            CookedMesh cooked = BuildGltfPrimitiveMesh(prim, options.optimizeMeshes, options.generateLods, valid);
            if (!valid) {
                continue;
            }
            const auto meshIdx = static_cast<std::uint32_t>(model.meshes.size());
            prims.push_back({meshIdx, resolveMaterial(prim.material), cooked.localMin, cooked.localMax});
            model.meshes.push_back(std::move(cooked));
        }
        meshCache.emplace(&srcMesh, std::move(prims));
    }

    // 3b. Skeletons & Animations
    std::unordered_map<const cgltf_skin*, std::int32_t> skinIndexMap;
    ImportGltfSkeletonsAndAnimations(
        *data, options.optimizeAnimations, skinIndexMap, model.skeletons, model.animations);

    // 4. Node hierarchy
    bool hasBounds = false;
    const auto visitNode = [&](auto& self, const cgltf_node* node) -> void {
        if (!node) {
            return;
        }
        if (node->mesh) {
            if (const auto it = meshCache.find(node->mesh); it != meshCache.end() && !it->second.empty()) {
                std::int32_t skinIndex = -1;
                if (node->skin) {
                    if (const auto sit = skinIndexMap.find(node->skin); sit != skinIndexMap.end()) {
                        skinIndex = sit->second;
                    }
                }

                cgltf_float worldM[16]{
                    1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f, 1.0f, 0.0f, 0.0f,
                    0.0f, 0.0f, 1.0f, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f,
                };
                Transform3D localTransform{};
                if (skinIndex < 0) {
                    cgltf_node_transform_world(node, worldM);
                    localTransform = DecomposeColumnMajor4x4(worldM);
                }
                const std::string baseName = node->name ? node->name : (node->mesh->name ? node->mesh->name : "Part");

                for (const ExtractedGltfPrim& prim : it->second) {
                    model.parts.push_back({baseName, prim.meshIndex, prim.materialIndex, skinIndex, localTransform});
                    ExpandBoundsWithMatrix(
                        worldM, prim.localMin, prim.localMax, model.boundsMin, model.boundsMax, hasBounds);
                }
            }
        }
        for (cgltf_size c = 0; c < node->children_count; ++c) {
            self(self, node->children[c]);
        }
    };

    const cgltf_scene* activeScene = data->scene
        ? data->scene
        : (data->scenes_count > 0 ? &data->scenes[0] : nullptr);
    if (activeScene && activeScene->nodes_count > 0) {
        for (cgltf_size n = 0; n < activeScene->nodes_count; ++n) {
            visitNode(visitNode, activeScene->nodes[n]);
        }
    } else {
        for (cgltf_size n = 0; n < data->nodes_count; ++n) {
            if (!data->nodes[n].parent) {
                visitNode(visitNode, &data->nodes[n]);
            }
        }
    }

    if (model.parts.empty()) {
        throw std::runtime_error("glTF model contains no renderable triangle meshes: " + utf8ModelPath);
    }
    return model;
}

// ============================================================================
// Wavefront OBJ / MTL (tinyobjloader)
// ============================================================================

class SafeObjMaterialReader final : public tinyobj::MaterialReader {
public:
    SafeObjMaterialReader(std::filesystem::path baseDir, std::vector<std::filesystem::path>& deps)
        : baseDir_(std::move(baseDir)), deps_(deps) {}

    bool operator()(const std::string& matId, std::vector<tinyobj::material_t>* materials,
        std::map<std::string, int>* matMap, std::string* warn, std::string* err) override {
        if (matId.empty()) {
            return true;
        }
        std::filesystem::path mtlPath;
        try {
            mtlPath = (baseDir_ / std::filesystem::path(Utf8ToWide(matId))).lexically_normal();
        } catch (...) {
            if (warn) {
                *warn += "Invalid UTF-8 material library path: " + matId + "\n";
            }
            return false;
        }

        if (!IsSubpathSafe(mtlPath, baseDir_)) {
            if (warn) {
                *warn += "Blocked material library outside model directory: " + matId + "\n";
            }
            return false;
        }

        std::string mtlText;
        if (!ReadFileToString(mtlPath, mtlText)) {
            if (warn) {
                *warn += "Material library not found: " + matId + "\n";
            }
            return false;
        }

        deps_.push_back(mtlPath);
        std::istringstream mtlStream(std::move(mtlText));
        tinyobj::LoadMtl(matMap, materials, &mtlStream, warn, err);
        return true;
    }

private:
    std::filesystem::path baseDir_;
    std::vector<std::filesystem::path>& deps_;
};

ImportedModel ImportObjModel(const std::filesystem::path& modelPath, const std::filesystem::path& srcRoot,
    const ModelImportOptions& options) {
    const std::filesystem::path baseDir = modelPath.parent_path();
    const std::string utf8ModelPath = WideToUtf8(modelPath.wstring());

    std::string objText;
    if (!ReadFileToString(modelPath, objText)) {
        throw std::runtime_error("Could not open OBJ model: " + utf8ModelPath);
    }

    ImportedModel model;
    tinyobj::attrib_t attrib;
    std::vector<tinyobj::shape_t> shapes;
    std::vector<tinyobj::material_t> srcMaterials;
    std::string warn;
    std::string err;

    std::istringstream objStream(std::move(objText));
    SafeObjMaterialReader mtlReader(baseDir, model.dependencyFiles);
    if (!tinyobj::LoadObj(&attrib, &shapes, &srcMaterials, &warn, &err, &objStream, &mtlReader,
            /*triangulate=*/true, /*default_vcols_fallback=*/false)) {
        throw std::runtime_error("Failed to parse OBJ model '" + utf8ModelPath + "': " + err);
    }

    const auto resolveObjTexPath = [&](const std::string& relTexPath) -> std::optional<std::filesystem::path> {
        if (relTexPath.empty()) {
            return std::nullopt;
        }
        try {
            const std::filesystem::path texPath = (baseDir / std::filesystem::path(Utf8ToWide(relTexPath))).lexically_normal();
            if (!IsSubpathSafe(texPath, baseDir) || !std::filesystem::exists(texPath)) {
                return std::nullopt;
            }
            return texPath;
        } catch (...) {
            return std::nullopt;
        }
    };

    std::unordered_map<std::string, RawImage> decodedImages;
    const auto ensureTexImage = [&](const std::string& relTexPath) -> const RawImage* {
        if (relTexPath.empty()) {
            return nullptr;
        }
        if (const auto it = decodedImages.find(relTexPath); it != decodedImages.end()) {
            return &it->second;
        }
        const auto texPath = resolveObjTexPath(relTexPath);
        if (!texPath) {
            return nullptr;
        }
        model.dependencyFiles.push_back(*texPath);
        auto [it, _] = decodedImages.emplace(relTexPath, DecodeImageFromFile(*texPath, relTexPath));
        return &it->second;
    };

    std::unordered_map<std::string, std::int32_t> albedoCache;
    std::unordered_map<std::string, std::int32_t> normalCache;

    const auto registerObjSingleTex = [&](const std::string& relTexPath, ImportedTextureRole role,
        std::unordered_map<std::string, std::int32_t>& cache) -> std::int32_t {
        if (relTexPath.empty()) {
            return -1;
        }
        if (const auto it = cache.find(relTexPath); it != cache.end()) {
            return it->second;
        }
        const auto texPath = resolveObjTexPath(relTexPath);
        if (!texPath) {
            return -1;
        }
        model.dependencyFiles.push_back(*texPath);
        const auto idx = static_cast<std::int32_t>(model.textures.size());
        cache.emplace(relTexPath, idx);

        ImportedTextureRef ref;
        ref.role = role;
        const std::string logical = MakeLogicalPathUnderRoot(*texPath, srcRoot);
        if (!logical.empty()) {
            ref.externalSourceLogicalPath = logical;
        } else {
            ref.embeddedImage = *ensureTexImage(relTexPath);
            ref.suggestedName = SanitizeFilenameComponent(WideToUtf8(texPath->stem().wstring()));
        }
        model.textures.push_back(std::move(ref));
        return idx;
    };

    model.materials.reserve(srcMaterials.size() + 1);
    for (std::size_t m = 0; m < srcMaterials.size(); ++m) {
        const tinyobj::material_t& src = srcMaterials[m];
        const std::int32_t albedoIdx = registerObjSingleTex(src.diffuse_texname, ImportedTextureRole::Albedo, albedoCache);
        const std::string& normTex = !src.normal_texname.empty() ? src.normal_texname : src.bump_texname;
        const std::int32_t normalIdx = registerObjSingleTex(normTex, ImportedTextureRole::Normal, normalCache);

        std::int32_t ormIdx = -1;
        const RawImage* roughImg = ensureTexImage(src.roughness_texname);
        const RawImage* metalImg = ensureTexImage(src.metallic_texname);
        if (roughImg || metalImg) {
            const float defaultRough = src.roughness > 0.0f
                ? static_cast<float>(src.roughness)
                : (src.shininess > 0.0f
                    ? std::clamp(std::sqrt(2.0f / (static_cast<float>(src.shininess) + 2.0f)), 0.08f, 0.96f)
                    : 0.65f);
            ormIdx = static_cast<std::int32_t>(model.textures.size());
            ImportedTextureRef ref;
            ref.role = ImportedTextureRole::Orm;
            ref.suggestedName = "mat" + std::to_string(m) + "_orm";
            ref.embeddedImage = BuildObjOrmImage(roughImg, metalImg, defaultRough, static_cast<float>(src.metallic));
            model.textures.push_back(std::move(ref));
        }

        const bool hasAlbedoTex = albedoIdx >= 0;
        const bool hasOrmTex = ormIdx >= 0;

        ImportedMaterial dst;
        dst.name = src.name.empty() ? "OBJ_Material" : src.name;
        dst.albedo[0] = std::clamp(static_cast<float>(src.diffuse[0]), 0.0f, 1.0f);
        dst.albedo[1] = std::clamp(static_cast<float>(src.diffuse[1]), 0.0f, 1.0f);
        dst.albedo[2] = std::clamp(static_cast<float>(src.diffuse[2]), 0.0f, 1.0f);
        if (hasAlbedoTex && dst.albedo[0] <= 1e-4f && dst.albedo[1] <= 1e-4f && dst.albedo[2] <= 1e-4f) {
            dst.albedo[0] = dst.albedo[1] = dst.albedo[2] = 1.0f;
        }

        float roughness = 0.65f;
        if (hasOrmTex) {
            roughness = 1.0f;
        } else if (src.roughness > 0.0f) {
            roughness = std::clamp(static_cast<float>(src.roughness), 0.045f, 1.0f);
        } else if (src.shininess > 0.0f) {
            roughness = std::clamp(std::sqrt(2.0f / (static_cast<float>(src.shininess) + 2.0f)), 0.08f, 0.96f);
        }
        dst.roughness = roughness;
        dst.metallic = hasOrmTex ? 1.0f : std::clamp(static_cast<float>(src.metallic), 0.0f, 1.0f);

        const float emissiveScalar = std::max({
            0.0f,
            static_cast<float>(src.emission[0]),
            static_cast<float>(src.emission[1]),
            static_cast<float>(src.emission[2]),
        });
        dst.emissive[0] = dst.emissive[1] = dst.emissive[2] = emissiveScalar;
        dst.ao = 1.0f;
        dst.normalStrength = 1.0f;
        dst.uvScale[0] = dst.uvScale[1] = 1.0f;
        dst.illuminationEnabled = src.illum != 0;
        dst.castShadows = options.castShadows;
        dst.receiveShadows = options.receiveShadows;
        dst.albedoTexIndex = albedoIdx;
        dst.normalTexIndex = normalIdx;
        dst.ormTexIndex = ormIdx;

        model.materials.push_back(std::move(dst));
    }
    decodedImages.clear();

    std::optional<std::uint32_t> defaultMatIndex;
    const auto resolveObjMaterial = [&](int matId) -> std::uint32_t {
        if (matId >= 0 && static_cast<std::size_t>(matId) < srcMaterials.size()) {
            return static_cast<std::uint32_t>(matId);
        }
        if (!defaultMatIndex) {
            ImportedMaterial def;
            def.name = "OBJ_Default";
            def.castShadows = options.castShadows;
            def.receiveShadows = options.receiveShadows;
            defaultMatIndex = static_cast<std::uint32_t>(model.materials.size());
            model.materials.push_back(std::move(def));
        }
        return *defaultMatIndex;
    };

    bool hasBounds = false;
    const std::size_t posCount = attrib.vertices.size() / 3u;
    const std::size_t normCount = attrib.normals.size() / 3u;
    const std::size_t uvCount = attrib.texcoords.size() / 2u;

    struct ObjBucket {
        int materialId = -1;
        Mesh3DData mesh;
        bool hasAllNormals = true;
    };

    for (const tinyobj::shape_t& shape : shapes) {
        std::vector<ObjBucket> buckets;
        std::unordered_map<int, std::size_t> bucketLookup;

        std::size_t indexOffset = 0;
        const std::size_t faceCount = shape.mesh.num_face_vertices.size();
        for (std::size_t f = 0; f < faceCount; ++f) {
            const std::size_t fv = shape.mesh.num_face_vertices[f];
            if (fv < 3u || indexOffset + fv > shape.mesh.indices.size()) {
                indexOffset += fv;
                continue;
            }

            const int matId = f < shape.mesh.material_ids.size() ? shape.mesh.material_ids[f] : -1;
            auto [it, inserted] = bucketLookup.emplace(matId, buckets.size());
            if (inserted) {
                buckets.push_back(ObjBucket{.materialId = matId});
            }
            ObjBucket& bucket = buckets[it->second];

            const auto appendVertex = [&](const tinyobj::index_t& idx) -> std::uint32_t {
                Vertex3D vert{};
                if (idx.vertex_index >= 0 && static_cast<std::size_t>(idx.vertex_index) < posCount) {
                    const std::size_t p = static_cast<std::size_t>(idx.vertex_index) * 3u;
                    vert.position = {
                        static_cast<float>(attrib.vertices[p + 0]),
                        static_cast<float>(attrib.vertices[p + 1]),
                        static_cast<float>(attrib.vertices[p + 2]),
                    };
                }
                if (idx.normal_index >= 0 && static_cast<std::size_t>(idx.normal_index) < normCount) {
                    const std::size_t n = static_cast<std::size_t>(idx.normal_index) * 3u;
                    vert.normal = Normalize({
                        static_cast<float>(attrib.normals[n + 0]),
                        static_cast<float>(attrib.normals[n + 1]),
                        static_cast<float>(attrib.normals[n + 2]),
                    }, {0.0f, 1.0f, 0.0f});
                } else {
                    bucket.hasAllNormals = false;
                }
                if (idx.texcoord_index >= 0 && static_cast<std::size_t>(idx.texcoord_index) < uvCount) {
                    const std::size_t t = static_cast<std::size_t>(idx.texcoord_index) * 2u;
                    vert.u = static_cast<float>(attrib.texcoords[t + 0]);
                    vert.v = 1.0f - static_cast<float>(attrib.texcoords[t + 1]);
                }
                const auto outIndex = static_cast<std::uint32_t>(bucket.mesh.vertices.size());
                bucket.mesh.vertices.push_back(vert);
                return outIndex;
            };

            const std::uint32_t v0 = appendVertex(shape.mesh.indices[indexOffset]);
            std::uint32_t vPrev = appendVertex(shape.mesh.indices[indexOffset + 1]);
            for (std::size_t k = 2; k < fv; ++k) {
                const std::uint32_t vCurr = appendVertex(shape.mesh.indices[indexOffset + k]);
                bucket.mesh.indices.push_back(v0);
                bucket.mesh.indices.push_back(vPrev);
                bucket.mesh.indices.push_back(vCurr);
                vPrev = vCurr;
            }
            indexOffset += fv;
        }

        const std::string partName = shape.name.empty() ? "Part" : shape.name;
        for (ObjBucket& bucket : buckets) {
            if (bucket.mesh.vertices.empty() || bucket.mesh.indices.empty()) {
                continue;
            }
            if (!bucket.hasAllNormals) {
                GenerateFlatOrSmoothNormals(bucket.mesh);
            }
            GenerateTangents(bucket.mesh);
            if (options.optimizeMeshes) {
                OptimizeMeshWithMeshoptimizer(bucket.mesh);
            }

            CookedMesh cooked = FinalizeCookedMesh(std::move(bucket.mesh), {}, options.generateLods);
            if (!hasBounds) {
                model.boundsMin = cooked.localMin;
                model.boundsMax = cooked.localMax;
                hasBounds = true;
            } else {
                model.boundsMin.x = std::min(model.boundsMin.x, cooked.localMin.x);
                model.boundsMin.y = std::min(model.boundsMin.y, cooked.localMin.y);
                model.boundsMin.z = std::min(model.boundsMin.z, cooked.localMin.z);
                model.boundsMax.x = std::max(model.boundsMax.x, cooked.localMax.x);
                model.boundsMax.y = std::max(model.boundsMax.y, cooked.localMax.y);
                model.boundsMax.z = std::max(model.boundsMax.z, cooked.localMax.z);
            }

            const auto meshIdx = static_cast<std::uint32_t>(model.meshes.size());
            model.meshes.push_back(std::move(cooked));
            model.parts.push_back({partName, meshIdx, resolveObjMaterial(bucket.materialId), -1, Transform3D{}});
        }
    }

    if (model.parts.empty()) {
        throw std::runtime_error("OBJ model contains no renderable triangle meshes: " + utf8ModelPath);
    }
    return model;
}

// ============================================================================
// Autodesk FBX (ufbx)
// ============================================================================

using UfbxScenePtr = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;
using UfbxBakedAnimPtr = std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)>;

std::string_view UfbxStringView(ufbx_string str) noexcept {
    return (str.data && str.length > 0) ? std::string_view(str.data, str.length) : std::string_view{};
}

UfbxScenePtr LoadUfbxScene(const std::filesystem::path& modelPath, bool ignoreGeometry, bool ignoreEmbedded) {
    const std::string utf8Path = WideToUtf8(modelPath.wstring());
    std::string fileBytes;
    if (!ReadFileToString(modelPath, fileBytes)) {
        throw std::runtime_error("Could not open FBX model: " + utf8Path);
    }

    ufbx_load_opts opts{};
    opts.filename.data = utf8Path.c_str();
    opts.filename.length = utf8Path.size();
    opts.ignore_geometry = ignoreGeometry;
    opts.ignore_embedded = ignoreEmbedded;
    opts.load_external_files = false;
    opts.ignore_missing_external_files = true;
    opts.clean_skin_weights = true;
    opts.use_blender_pbr_material = true;
    opts.generate_missing_normals = !ignoreGeometry;
    opts.normalize_normals = !ignoreGeometry;
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1.0f;
    opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;

    ufbx_error error{};
    ufbx_scene* rawScene = ufbx_load_memory(fileBytes.data(), fileBytes.size(), &opts, &error);
    if (!rawScene) {
        std::string errMsg = "Failed to parse FBX asset '" + utf8Path + "'";
        if (error.description.data && error.description.length > 0) {
            errMsg += ": ";
            errMsg.append(error.description.data, error.description.length);
        }
        throw std::runtime_error(errMsg);
    }
    return UfbxScenePtr(rawScene, &ufbx_free_scene);
}

const ufbx_texture* UnwrapUfbxTexture(const ufbx_material_map& map) noexcept {
    if (!map.texture || !map.texture_enabled || map.feature_disabled) {
        return nullptr;
    }
    const ufbx_texture* tex = map.texture;
    if (tex->file_textures.count > 0 && tex->file_textures.data[0]) {
        tex = tex->file_textures.data[0];
    }
    return tex;
}

std::optional<std::filesystem::path> TryFindExternalFbxTexturePath(
    const ufbx_texture& tex, const std::filesystem::path& baseDir) {
    if (tex.content.data && tex.content.size > 0) {
        return std::nullopt;
    }
    const auto tryRelative = [&](const std::filesystem::path& relPath) -> std::optional<std::filesystem::path> {
        if (relPath.empty() || relPath.is_absolute() || relPath.has_root_name() || relPath.has_root_directory()) {
            return std::nullopt;
        }
        const std::filesystem::path fullPath = (baseDir / relPath).lexically_normal();
        if (!IsSubpathSafe(fullPath, baseDir) || !std::filesystem::exists(fullPath)) {
            return std::nullopt;
        }
        return fullPath;
    };

    const auto extractBasename = [](std::string_view rawPath) -> std::string_view {
        const std::size_t slash = rawPath.find_last_of("/\\");
        return (slash == std::string_view::npos) ? rawPath : rawPath.substr(slash + 1);
    };

    const std::string_view relView = UfbxStringView(tex.relative_filename);
    if (!relView.empty()) {
        try {
            if (auto found = tryRelative(std::filesystem::path(Utf8ToWide(relView)))) {
                return found;
            }
        } catch (...) {
        }
    }

    const std::array<std::string_view, 3> pathCandidates{
        relView,
        UfbxStringView(tex.filename),
        UfbxStringView(tex.absolute_filename),
    };
    for (std::string_view candidate : pathCandidates) {
        const std::string_view baseName = extractBasename(candidate);
        if (baseName.empty()) {
            continue;
        }
        try {
            const std::filesystem::path fileName(Utf8ToWide(baseName));
            if (auto found = tryRelative(fileName)) {
                return found;
            }
            if (auto found = tryRelative(std::filesystem::path(L"textures") / fileName)) {
                return found;
            }
        } catch (...) {
        }
    }
    return std::nullopt;
}

std::optional<RawImage> DecodeFbxTexture(const ufbx_texture& tex, const std::filesystem::path& baseDir,
    std::vector<std::filesystem::path>& deps) {
    const std::string_view nameView = UfbxStringView(tex.name);
    const std::string_view relView = UfbxStringView(tex.relative_filename);
    const std::string debugName = !relView.empty()
        ? std::string(relView)
        : (!nameView.empty() ? std::string(nameView) : "<fbx-texture>");

    if (tex.content.data && tex.content.size > 0) {
        try {
            return DecodeImageFromMemory(
                {static_cast<const std::uint8_t*>(tex.content.data), tex.content.size}, debugName);
        } catch (...) {
            return std::nullopt;
        }
    }

    if (const auto found = TryFindExternalFbxTexturePath(tex, baseDir)) {
        deps.push_back(*found);
        try {
            return DecodeImageFromFile(*found, debugName);
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

struct FbxOrmKey {
    const ufbx_texture* occ = nullptr;
    const ufbx_texture* rough = nullptr;
    const ufbx_texture* metal = nullptr;
    bool roughIsGloss = false;
    std::uint8_t defaultRoughQ = 166;
    std::uint8_t defaultMetalQ = 0;

    bool operator==(const FbxOrmKey&) const noexcept = default;
};

struct FbxOrmKeyHash {
    std::size_t operator()(const FbxOrmKey& k) const noexcept {
        std::size_t h = std::hash<const ufbx_texture*>{}(k.occ);
        h ^= std::hash<const ufbx_texture*>{}(k.rough) + 0x9e3779b9u + (h << 6) + (h >> 2);
        h ^= std::hash<const ufbx_texture*>{}(k.metal) + 0x9e3779b9u + (h << 6) + (h >> 2);
        const std::uint32_t flags = (k.roughIsGloss ? 1u : 0u) |
            (static_cast<std::uint32_t>(k.defaultRoughQ) << 8) |
            (static_cast<std::uint32_t>(k.defaultMetalQ) << 16);
        h ^= std::hash<std::uint32_t>{}(flags) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};

Mat4 UfbxMatrixToMat4(const ufbx_matrix& m) noexcept {
    return {
        Vec4{static_cast<float>(m.m00), static_cast<float>(m.m10), static_cast<float>(m.m20), 0.0f},
        Vec4{static_cast<float>(m.m01), static_cast<float>(m.m11), static_cast<float>(m.m21), 0.0f},
        Vec4{static_cast<float>(m.m02), static_cast<float>(m.m12), static_cast<float>(m.m22), 0.0f},
        Vec4{static_cast<float>(m.m03), static_cast<float>(m.m13), static_cast<float>(m.m23), 1.0f},
    };
}

Transform3D DecomposeUfbxMatrix(const ufbx_matrix& m) noexcept {
    const float cols[16]{
        static_cast<float>(m.m00), static_cast<float>(m.m10), static_cast<float>(m.m20), 0.0f,
        static_cast<float>(m.m01), static_cast<float>(m.m11), static_cast<float>(m.m21), 0.0f,
        static_cast<float>(m.m02), static_cast<float>(m.m12), static_cast<float>(m.m22), 0.0f,
        static_cast<float>(m.m03), static_cast<float>(m.m13), static_cast<float>(m.m23), 1.0f,
    };
    return DecomposeColumnMajor4x4(cols);
}

void ExpandBoundsWithUfbxMatrix(const ufbx_matrix& m, Vec3 localMin, Vec3 localMax,
    Vec3& boundsMin, Vec3& boundsMax, bool& hasBounds) noexcept {
    const float cols[16]{
        static_cast<float>(m.m00), static_cast<float>(m.m10), static_cast<float>(m.m20), 0.0f,
        static_cast<float>(m.m01), static_cast<float>(m.m11), static_cast<float>(m.m21), 0.0f,
        static_cast<float>(m.m02), static_cast<float>(m.m12), static_cast<float>(m.m22), 0.0f,
        static_cast<float>(m.m03), static_cast<float>(m.m13), static_cast<float>(m.m23), 1.0f,
    };
    ExpandBoundsWithMatrix(cols, localMin, localMax, boundsMin, boundsMax, hasBounds);
}

Transform3D ExtractUfbxTransform(const ufbx_transform& t) noexcept {
    return {
        .position = {
            static_cast<float>(t.translation.x),
            static_cast<float>(t.translation.y),
            static_cast<float>(t.translation.z),
        },
        .rotation = QuatNormalize(Quat{
            static_cast<float>(t.rotation.x),
            static_cast<float>(t.rotation.y),
            static_cast<float>(t.rotation.z),
            static_cast<float>(t.rotation.w),
        }),
        .scale = {
            static_cast<float>(t.scale.x),
            static_cast<float>(t.scale.y),
            static_cast<float>(t.scale.z),
        },
    };
}

SkinVertexWeights ExtractFbxSkinWeights(const ufbx_skin_deformer& skin, std::uint32_t vertexIndex) noexcept {
    if (vertexIndex >= skin.vertices.count) {
        const std::uint32_t defJoints[4]{0u, 0u, 0u, 0u};
        const float defWeights[4]{1.0f, 0.0f, 0.0f, 0.0f};
        return QuantizeSkinWeights(defJoints, defWeights);
    }

    const ufbx_skin_vertex sv = skin.vertices.data[vertexIndex];
    std::uint32_t topJoints[4]{0u, 0u, 0u, 0u};
    float topWeights[4]{0.0f, 0.0f, 0.0f, 0.0f};

    for (std::uint32_t i = 0; i < sv.num_weights; ++i) {
        const std::size_t weightIdx = static_cast<std::size_t>(sv.weight_begin) + i;
        if (weightIdx >= skin.weights.count) {
            break;
        }
        const ufbx_skin_weight sw = skin.weights.data[weightIdx];
        const float w = static_cast<float>(sw.weight);
        if (w <= 0.0f) {
            continue;
        }
        for (int slot = 0; slot < 4; ++slot) {
            if (w > topWeights[slot]) {
                for (int move = 3; move > slot; --move) {
                    topWeights[move] = topWeights[move - 1];
                    topJoints[move] = topJoints[move - 1];
                }
                topWeights[slot] = w;
                topJoints[slot] = sw.cluster_index;
                break;
            }
        }
    }
    return QuantizeSkinWeights(topJoints, topWeights);
}

CookedMesh BuildFbxMeshPart(const ufbx_mesh& mesh, std::span<const std::uint32_t> faceIndices,
    const ufbx_skin_deformer* skin, bool optimizeMeshes, bool generateLods, bool& outValid,
    std::vector<std::uint32_t>& triScratch) {
    outValid = false;
    if (!mesh.vertex_position.exists || faceIndices.empty()) {
        return {};
    }

    std::size_t estimatedVerts = 0;
    for (std::uint32_t faceIdx : faceIndices) {
        if (faceIdx < mesh.faces.count && mesh.faces.data[faceIdx].num_indices >= 3u) {
            estimatedVerts += static_cast<std::size_t>(mesh.faces.data[faceIdx].num_indices - 2u) * 3u;
        }
    }
    if (estimatedVerts == 0) {
        return {};
    }

    Mesh3DData outMesh;
    outMesh.vertices.reserve(estimatedVerts);
    outMesh.indices.reserve(estimatedVerts);
    std::vector<SkinVertexWeights> weights;
    if (skin) {
        weights.reserve(estimatedVerts);
    }

    const bool hasNormals = mesh.vertex_normal.exists;
    const bool hasUvs = mesh.vertex_uv.exists;
    const bool hasTangents = mesh.vertex_tangent.exists;
    const bool hasBitangents = mesh.vertex_bitangent.exists;

    for (std::uint32_t faceIdx : faceIndices) {
        if (faceIdx >= mesh.faces.count) {
            continue;
        }
        const ufbx_face face = mesh.faces.data[faceIdx];
        if (face.num_indices < 3u) {
            continue;
        }

        const std::size_t needed = static_cast<std::size_t>(face.num_indices - 2u) * 3u;
        if (triScratch.size() < needed) {
            triScratch.resize(needed);
        }
        const std::uint32_t numTris = ufbx_triangulate_face(triScratch.data(), triScratch.size(), &mesh, face);
        const std::size_t cornerCount = static_cast<std::size_t>(numTris) * 3u;

        for (std::size_t c = 0; c < cornerCount; ++c) {
            const std::uint32_t corner = triScratch[c];
            Vertex3D vert{};

            const ufbx_vec3 pos = ufbx_get_vertex_vec3(&mesh.vertex_position, corner);
            vert.position = {static_cast<float>(pos.x), static_cast<float>(pos.y), static_cast<float>(pos.z)};

            if (hasNormals) {
                const ufbx_vec3 n = ufbx_get_vertex_vec3(&mesh.vertex_normal, corner);
                vert.normal = Normalize(
                    {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)},
                    {0.0f, 1.0f, 0.0f});
            }

            if (hasUvs) {
                const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh.vertex_uv, corner);
                vert.u = static_cast<float>(uv.x);
                vert.v = 1.0f - static_cast<float>(uv.y);
            }

            if (hasTangents) {
                const ufbx_vec3 t = ufbx_get_vertex_vec3(&mesh.vertex_tangent, corner);
                const Vec3 tRaw{static_cast<float>(t.x), static_cast<float>(t.y), static_cast<float>(t.z)};
                const Vec3 n = vert.normal;
                const Vec3 tOrtho = tRaw - n * Dot(n, tRaw);
                const Vec3 unitT = LengthSq(tOrtho) > 1e-12f ? Normalize(tOrtho) : FallbackPerp(n);
                float handedness = 1.0f;
                if (hasBitangents) {
                    const ufbx_vec3 b = ufbx_get_vertex_vec3(&mesh.vertex_bitangent, corner);
                    const Vec3 bVec{static_cast<float>(b.x), static_cast<float>(b.y), static_cast<float>(b.z)};
                    handedness = Dot(Cross(n, unitT), bVec) < 0.0f ? -1.0f : 1.0f;
                }
                vert.tangent = {unitT.x, unitT.y, unitT.z, handedness};
            }

            const auto outIdx = static_cast<std::uint32_t>(outMesh.vertices.size());
            outMesh.vertices.push_back(vert);
            outMesh.indices.push_back(outIdx);

            if (skin) {
                const std::uint32_t controlPt = corner < mesh.vertex_indices.count
                    ? mesh.vertex_indices.data[corner]
                    : 0u;
                weights.push_back(ExtractFbxSkinWeights(*skin, controlPt));
            }
        }
    }

    if (outMesh.vertices.empty() || outMesh.indices.empty()) {
        return {};
    }

    if (!hasNormals) {
        GenerateFlatOrSmoothNormals(outMesh);
    }
    if (!hasTangents) {
        GenerateTangents(outMesh);
    }
    if (optimizeMeshes) {
        OptimizeMeshWithMeshoptimizer(outMesh, weights.empty() ? nullptr : &weights);
    }

    outValid = true;
    return FinalizeCookedMesh(std::move(outMesh), std::move(weights), generateLods);
}

template <typename ResolveJointFn>
std::optional<CookedAnimation> BakeUfbxAnimToClip(const ufbx_scene& scene, const ufbx_anim* anim,
    const std::string& clipName, const CookedSkeleton& skeleton, bool optimizeAnimations,
    bool useOzzJointIndices, ResolveJointFn&& resolveJointIndex) {
    if (!anim) {
        return std::nullopt;
    }

    ufbx_bake_opts bakeOpts{};
    bakeOpts.trim_start_time = true;
    bakeOpts.resample_rate = 60.0;
    bakeOpts.key_reduction_enabled = false;

    ufbx_error bakeErr{};
    ufbx_baked_anim* rawBaked = ufbx_bake_anim(&scene, anim, &bakeOpts, &bakeErr);
    if (!rawBaked) {
        return std::nullopt;
    }
    const UfbxBakedAnimPtr baked(rawBaked, &ufbx_free_baked_anim);

    RawAnimationClipDesc clipDesc;
    clipDesc.name = clipName;
    clipDesc.optimize = optimizeAnimations;
    clipDesc.useOzzJointIndices = useOzzJointIndices;

    float maxKeyTime = static_cast<float>(std::max(0.0, baked->playback_duration));
    clipDesc.tracks.reserve(baked->nodes.count);

    for (std::size_t i = 0; i < baked->nodes.count; ++i) {
        const ufbx_baked_node& bn = baked->nodes.data[i];
        if (bn.typed_id >= scene.nodes.count) {
            continue;
        }
        const ufbx_node* node = scene.nodes.data[bn.typed_id];
        if (!node) {
            continue;
        }

        const std::int32_t jointIndex = resolveJointIndex(node);
        if (jointIndex < 0) {
            continue;
        }

        RawJointTrackDesc track{};
        track.jointIndex = jointIndex;

        track.translations.reserve(bn.translation_keys.count);
        for (std::size_t k = 0; k < bn.translation_keys.count; ++k) {
            const ufbx_baked_vec3& key = bn.translation_keys.data[k];
            const float t = std::max(0.0f, static_cast<float>(key.time));
            maxKeyTime = std::max(maxKeyTime, t);
            track.translations.push_back({
                t,
                {static_cast<float>(key.value.x), static_cast<float>(key.value.y), static_cast<float>(key.value.z)},
            });
        }

        track.rotations.reserve(bn.rotation_keys.count);
        for (std::size_t k = 0; k < bn.rotation_keys.count; ++k) {
            const ufbx_baked_quat& key = bn.rotation_keys.data[k];
            const float t = std::max(0.0f, static_cast<float>(key.time));
            maxKeyTime = std::max(maxKeyTime, t);
            track.rotations.push_back({
                t,
                QuatNormalize(Quat{
                    static_cast<float>(key.value.x),
                    static_cast<float>(key.value.y),
                    static_cast<float>(key.value.z),
                    static_cast<float>(key.value.w),
                }),
            });
        }

        track.scales.reserve(bn.scale_keys.count);
        for (std::size_t k = 0; k < bn.scale_keys.count; ++k) {
            const ufbx_baked_vec3& key = bn.scale_keys.data[k];
            const float t = std::max(0.0f, static_cast<float>(key.time));
            maxKeyTime = std::max(maxKeyTime, t);
            track.scales.push_back({
                t,
                {static_cast<float>(key.value.x), static_cast<float>(key.value.y), static_cast<float>(key.value.z)},
            });
        }

        if (!track.translations.empty() || !track.rotations.empty() || !track.scales.empty()) {
            clipDesc.tracks.push_back(std::move(track));
        }
    }

    if (clipDesc.tracks.empty()) {
        return std::nullopt;
    }

    clipDesc.duration = std::max(maxKeyTime, 1e-4f);
    return BuildCookedAnimation(skeleton, clipDesc);
}

void ImportFbxSkeletonsAndAnimations(const ufbx_scene& scene, bool optimizeAnimations,
    std::unordered_map<const ufbx_skin_deformer*, std::int32_t>& outSkinIndices,
    std::vector<CookedSkeleton>& outSkeletons,
    std::vector<CookedAnimation>& outAnimations) {
    if (scene.skin_deformers.count == 0) {
        return;
    }

    struct FbxSkinBuildMap {
        std::unordered_map<const ufbx_node*, std::int32_t> nodeToRawIdx;
    };
    std::vector<FbxSkinBuildMap> skinMaps(scene.skin_deformers.count);
    outSkeletons.reserve(scene.skin_deformers.count);

    for (std::size_t s = 0; s < scene.skin_deformers.count; ++s) {
        const ufbx_skin_deformer* skin = scene.skin_deformers.data[s];
        if (!skin || skin->clusters.count == 0) {
            continue;
        }

        std::vector<const ufbx_node*> collectedNodes;
        std::unordered_map<const ufbx_node*, std::int32_t>& nodeToRaw = skinMaps[s].nodeToRawIdx;
        const auto addWithAncestors = [&](const ufbx_node* leaf) {
            for (const ufbx_node* cur = leaf; cur != nullptr && !cur->is_root; cur = cur->parent) {
                if (nodeToRaw.find(cur) != nodeToRaw.end()) {
                    break;
                }
                const auto idx = static_cast<std::int32_t>(collectedNodes.size());
                nodeToRaw.emplace(cur, idx);
                collectedNodes.push_back(cur);
            }
        };

        for (std::size_t c = 0; c < skin->clusters.count; ++c) {
            const ufbx_skin_cluster* cluster = skin->clusters.data[c];
            if (cluster && cluster->bone_node) {
                addWithAncestors(cluster->bone_node);
            }
        }
        if (collectedNodes.empty()) {
            continue;
        }

        std::vector<RawJointDesc> rawJoints(collectedNodes.size());
        for (std::size_t idx = 0; idx < collectedNodes.size(); ++idx) {
            const ufbx_node* node = collectedNodes[idx];
            std::int32_t parentRaw = -1;
            if (node->parent && !node->parent->is_root) {
                if (const auto pit = nodeToRaw.find(node->parent); pit != nodeToRaw.end()) {
                    parentRaw = pit->second;
                }
            }
            rawJoints[idx] = {
                .name = std::string(UfbxStringView(node->name)),
                .parentIndex = parentRaw,
                .restPose = ExtractUfbxTransform(node->local_transform),
            };
        }

        std::vector<std::int32_t> skinJointRawIndices(skin->clusters.count, -1);
        std::vector<Mat4> invBindMatrices(skin->clusters.count, Mat4Identity());
        for (std::size_t c = 0; c < skin->clusters.count; ++c) {
            const ufbx_skin_cluster* cluster = skin->clusters.data[c];
            if (!cluster) {
                continue;
            }
            if (cluster->bone_node) {
                if (const auto it = nodeToRaw.find(cluster->bone_node); it != nodeToRaw.end()) {
                    skinJointRawIndices[c] = it->second;
                }
            }
            invBindMatrices[c] = UfbxMatrixToMat4(cluster->geometry_to_bone);
        }

        const auto skeletonIdx = static_cast<std::int32_t>(outSkeletons.size());
        outSkinIndices.emplace(skin, skeletonIdx);
        outSkeletons.push_back(BuildCookedSkeleton(rawJoints, skinJointRawIndices, invBindMatrices));
    }

    if (outSkeletons.empty() || (scene.anim_stacks.count == 0 && !scene.anim)) {
        return;
    }

    std::vector<const FbxSkinBuildMap*> skeletonNodeMaps(outSkeletons.size(), nullptr);
    for (std::size_t s = 0; s < scene.skin_deformers.count; ++s) {
        const ufbx_skin_deformer* skin = scene.skin_deformers.data[s];
        if (const auto it = outSkinIndices.find(skin); it != outSkinIndices.end()) {
            skeletonNodeMaps[static_cast<std::size_t>(it->second)] = &skinMaps[s];
        }
    }

    const auto bakeForFirstMatchingSkeleton = [&](const ufbx_anim* anim, const std::string& clipName) {
        for (std::size_t skelIdx = 0; skelIdx < outSkeletons.size(); ++skelIdx) {
            const FbxSkinBuildMap* buildMap = skeletonNodeMaps[skelIdx];
            if (!buildMap) {
                continue;
            }
            auto clip = BakeUfbxAnimToClip(scene, anim, clipName, outSkeletons[skelIdx], optimizeAnimations,
                /*useOzzJointIndices=*/false, [&](const ufbx_node* node) noexcept -> std::int32_t {
                    if (const auto jit = buildMap->nodeToRawIdx.find(node); jit != buildMap->nodeToRawIdx.end()) {
                        return jit->second;
                    }
                    return -1;
                });
            if (clip) {
                outAnimations.push_back(std::move(*clip));
                break;
            }
        }
    };

    if (scene.anim_stacks.count > 0) {
        for (std::size_t a = 0; a < scene.anim_stacks.count; ++a) {
            const ufbx_anim_stack* stack = scene.anim_stacks.data[a];
            if (!stack || !stack->anim) {
                continue;
            }
            const std::string_view rawName = UfbxStringView(stack->name);
            const std::string clipName = !rawName.empty() ? std::string(rawName) : ("Anim_" + std::to_string(a));
            bakeForFirstMatchingSkeleton(stack->anim, clipName);
        }
    } else if (scene.anim) {
        bakeForFirstMatchingSkeleton(scene.anim, "Default");
    }
}

ImportedModel ImportFbxModel(const std::filesystem::path& modelPath, const std::filesystem::path& srcRoot,
    const ModelImportOptions& options) {
    const std::filesystem::path baseDir = modelPath.parent_path();
    const std::string utf8ModelPath = WideToUtf8(modelPath.wstring());
    const UfbxScenePtr scene = LoadUfbxScene(modelPath, /*ignoreGeometry=*/false, /*ignoreEmbedded=*/false);

    ImportedModel model;

    std::unordered_map<const ufbx_texture*, std::optional<RawImage>> decodedImages;
    const auto ensureTexImage = [&](const ufbx_texture* tex) -> const RawImage* {
        if (!tex) {
            return nullptr;
        }
        if (const auto it = decodedImages.find(tex); it != decodedImages.end()) {
            return it->second ? &*it->second : nullptr;
        }
        auto [it, _] = decodedImages.emplace(tex, DecodeFbxTexture(*tex, baseDir, model.dependencyFiles));
        return it->second ? &*it->second : nullptr;
    };

    std::unordered_map<const ufbx_texture*, std::int32_t> albedoCache;
    std::unordered_map<const ufbx_texture*, std::int32_t> normalCache;
    std::unordered_map<FbxOrmKey, std::int32_t, FbxOrmKeyHash> ormCache;

    const auto registerSingleFbxTex = [&](const ufbx_texture* tex, ImportedTextureRole role,
        std::unordered_map<const ufbx_texture*, std::int32_t>& cache) -> std::int32_t {
        if (!tex) {
            return -1;
        }
        if (const auto it = cache.find(tex); it != cache.end()) {
            return it->second;
        }
        if (const auto extPath = TryFindExternalFbxTexturePath(*tex, baseDir)) {
            model.dependencyFiles.push_back(*extPath);
            const std::string logical = MakeLogicalPathUnderRoot(*extPath, srcRoot);
            if (!logical.empty()) {
                const auto idx = static_cast<std::int32_t>(model.textures.size());
                cache.emplace(tex, idx);
                ImportedTextureRef ref;
                ref.externalSourceLogicalPath = logical;
                ref.role = role;
                model.textures.push_back(std::move(ref));
                return idx;
            }
        }
        const RawImage* img = ensureTexImage(tex);
        if (!img) {
            return -1;
        }
        const auto idx = static_cast<std::int32_t>(model.textures.size());
        cache.emplace(tex, idx);
        ImportedTextureRef ref;
        ref.role = role;
        ref.embeddedImage = *img;
        const std::string_view texName = UfbxStringView(tex->name);
        if (!texName.empty()) {
            ref.suggestedName = SanitizeFilenameComponent(texName);
        } else {
            const char* suffix = (role == ImportedTextureRole::Normal) ? "normal"
                : (role == ImportedTextureRole::Orm ? "orm" : "albedo");
            ref.suggestedName = "tex" + std::to_string(idx) + "_" + suffix;
        }
        model.textures.push_back(std::move(ref));
        return idx;
    };

    const auto computeScalarRoughness = [](const ufbx_material& mat) noexcept -> float {
        if (mat.pbr.roughness.has_value && !mat.pbr.roughness.feature_disabled) {
            return std::clamp(static_cast<float>(mat.pbr.roughness.value_real), 0.045f, 1.0f);
        }
        if (mat.pbr.glossiness.has_value && !mat.pbr.glossiness.feature_disabled) {
            return std::clamp(1.0f - static_cast<float>(mat.pbr.glossiness.value_real), 0.045f, 1.0f);
        }
        if (mat.fbx.specular_exponent.has_value && mat.fbx.specular_exponent.value_real > 0.0) {
            const float shininess = static_cast<float>(mat.fbx.specular_exponent.value_real);
            return std::clamp(std::sqrt(2.0f / (shininess + 2.0f)), 0.08f, 0.96f);
        }
        return 0.65f;
    };

    const auto computeScalarMetallic = [](const ufbx_material& mat) noexcept -> float {
        if (mat.pbr.metalness.has_value && !mat.pbr.metalness.feature_disabled) {
            return std::clamp(static_cast<float>(mat.pbr.metalness.value_real), 0.0f, 1.0f);
        }
        return 0.0f;
    };

    model.materials.reserve(scene->materials.count + 1);
    std::unordered_map<const ufbx_material*, std::uint32_t> materialIndexMap;
    materialIndexMap.reserve(scene->materials.count);

    for (std::size_t m = 0; m < scene->materials.count; ++m) {
        const ufbx_material* src = scene->materials.data[m];
        if (!src) {
            continue;
        }

        const ufbx_texture* albedoTex = UnwrapUfbxTexture(src->pbr.base_color);
        if (!albedoTex) {
            albedoTex = UnwrapUfbxTexture(src->fbx.diffuse_color);
        }
        const std::int32_t albedoIdx = registerSingleFbxTex(albedoTex, ImportedTextureRole::Albedo, albedoCache);

        const ufbx_texture* normalTex = UnwrapUfbxTexture(src->pbr.normal_map);
        if (!normalTex) {
            normalTex = UnwrapUfbxTexture(src->fbx.normal_map);
        }
        if (!normalTex) {
            normalTex = UnwrapUfbxTexture(src->fbx.bump);
        }
        const std::int32_t normalIdx = registerSingleFbxTex(normalTex, ImportedTextureRole::Normal, normalCache);

        const ufbx_texture* occTex = UnwrapUfbxTexture(src->pbr.ambient_occlusion);
        const ufbx_texture* roughTex = UnwrapUfbxTexture(src->pbr.roughness);
        bool roughIsGloss = false;
        if (!roughTex) {
            roughTex = UnwrapUfbxTexture(src->pbr.glossiness);
            roughIsGloss = (roughTex != nullptr);
        }
        const ufbx_texture* metalTex = UnwrapUfbxTexture(src->pbr.metalness);

        const RawImage* occImg = ensureTexImage(occTex);
        const RawImage* roughImg = ensureTexImage(roughTex);
        const RawImage* metalImg = ensureTexImage(metalTex);
        std::int32_t ormIdx = -1;
        if (occImg || roughImg || metalImg) {
            const float defRough = computeScalarRoughness(*src);
            const float defMetal = computeScalarMetallic(*src);
            const bool packedRoughMetal = (roughTex != nullptr && roughTex == metalTex);
            const FbxOrmKey key{
                occImg ? occTex : nullptr,
                roughImg ? roughTex : nullptr,
                metalImg ? metalTex : nullptr,
                roughIsGloss,
                static_cast<std::uint8_t>(std::clamp(defRough, 0.0f, 1.0f) * 255.0f + 0.5f),
                static_cast<std::uint8_t>(std::clamp(defMetal, 0.0f, 1.0f) * 255.0f + 0.5f),
            };
            auto [it, inserted] = ormCache.emplace(key, static_cast<std::int32_t>(model.textures.size()));
            if (inserted) {
                ImportedTextureRef ref;
                ref.role = ImportedTextureRole::Orm;
                const bool sameDirectOrm = (packedRoughMetal && occImg && occTex == roughTex && !roughIsGloss);
                if (sameDirectOrm && roughTex) {
                    if (const auto extPath = TryFindExternalFbxTexturePath(*roughTex, baseDir)) {
                        model.dependencyFiles.push_back(*extPath);
                        ref.externalSourceLogicalPath = MakeLogicalPathUnderRoot(*extPath, srcRoot);
                    }
                }
                if (ref.externalSourceLogicalPath.empty()) {
                    if (sameDirectOrm && roughImg) {
                        ref.embeddedImage = *roughImg;
                    } else {
                        ref.embeddedImage = BuildFbxOrmImage(
                            occImg, roughImg, metalImg, packedRoughMetal, roughIsGloss, defRough, defMetal);
                    }
                    ref.suggestedName = "tex" + std::to_string(it->second) + "_orm";
                }
                model.textures.push_back(std::move(ref));
            }
            ormIdx = it->second;
        }

        const bool hasAlbedoTex = albedoIdx >= 0;
        const bool hasOrmTex = ormIdx >= 0;

        ImportedMaterial dst;
        const std::string_view matNameView = UfbxStringView(src->name);
        dst.name = matNameView.empty() ? "FBX_Material" : std::string(matNameView);
        if (!hasAlbedoTex) {
            if (src->pbr.base_color.has_value && !src->pbr.base_color.feature_disabled) {
                const float factor = src->pbr.base_factor.has_value
                    ? std::clamp(static_cast<float>(src->pbr.base_factor.value_real), 0.0f, 1.0f)
                    : 1.0f;
                dst.albedo[0] = std::clamp(static_cast<float>(src->pbr.base_color.value_vec3.x) * factor, 0.0f, 1.0f);
                dst.albedo[1] = std::clamp(static_cast<float>(src->pbr.base_color.value_vec3.y) * factor, 0.0f, 1.0f);
                dst.albedo[2] = std::clamp(static_cast<float>(src->pbr.base_color.value_vec3.z) * factor, 0.0f, 1.0f);
            } else if (src->fbx.diffuse_color.has_value && !src->fbx.diffuse_color.feature_disabled) {
                const float factor = src->fbx.diffuse_factor.has_value
                    ? std::clamp(static_cast<float>(src->fbx.diffuse_factor.value_real), 0.0f, 1.0f)
                    : 1.0f;
                dst.albedo[0] = std::clamp(static_cast<float>(src->fbx.diffuse_color.value_vec3.x) * factor, 0.0f, 1.0f);
                dst.albedo[1] = std::clamp(static_cast<float>(src->fbx.diffuse_color.value_vec3.y) * factor, 0.0f, 1.0f);
                dst.albedo[2] = std::clamp(static_cast<float>(src->fbx.diffuse_color.value_vec3.z) * factor, 0.0f, 1.0f);
            }
        }
        dst.roughness = hasOrmTex ? 1.0f : computeScalarRoughness(*src);
        dst.metallic = hasOrmTex ? 1.0f : computeScalarMetallic(*src);

        float emissiveScalar = 0.0f;
        const ufbx_texture* emissiveTex = UnwrapUfbxTexture(src->pbr.emission_color);
        if (!emissiveTex) {
            emissiveTex = UnwrapUfbxTexture(src->fbx.emission_color);
        }
        if (!emissiveTex) {
            if (src->pbr.emission_color.has_value && !src->pbr.emission_color.feature_disabled) {
                const float fac = src->pbr.emission_factor.has_value
                    ? static_cast<float>(src->pbr.emission_factor.value_real)
                    : 1.0f;
                const float maxE = std::max({
                    static_cast<float>(src->pbr.emission_color.value_vec3.x),
                    static_cast<float>(src->pbr.emission_color.value_vec3.y),
                    static_cast<float>(src->pbr.emission_color.value_vec3.z),
                });
                emissiveScalar = std::max(0.0f, maxE * fac);
            } else if (src->fbx.emission_color.has_value && !src->fbx.emission_color.feature_disabled) {
                const float fac = src->fbx.emission_factor.has_value
                    ? static_cast<float>(src->fbx.emission_factor.value_real)
                    : 1.0f;
                const float maxE = std::max({
                    static_cast<float>(src->fbx.emission_color.value_vec3.x),
                    static_cast<float>(src->fbx.emission_color.value_vec3.y),
                    static_cast<float>(src->fbx.emission_color.value_vec3.z),
                });
                emissiveScalar = std::max(0.0f, maxE * fac);
            }
        }
        dst.emissive[0] = dst.emissive[1] = dst.emissive[2] = emissiveScalar;
        dst.ao = 1.0f;
        dst.normalStrength = 1.0f;
        dst.uvScale[0] = dst.uvScale[1] = 1.0f;
        dst.illuminationEnabled = true;
        dst.castShadows = options.castShadows;
        dst.receiveShadows = options.receiveShadows;
        dst.albedoTexIndex = albedoIdx;
        dst.normalTexIndex = normalIdx;
        dst.ormTexIndex = ormIdx;

        const auto matIdx = static_cast<std::uint32_t>(model.materials.size());
        materialIndexMap.emplace(src, matIdx);
        model.materials.push_back(std::move(dst));
    }
    decodedImages.clear();

    std::optional<std::uint32_t> defaultMatIndex;
    const auto resolveMaterial = [&](const ufbx_material* srcMat) -> std::uint32_t {
        if (srcMat) {
            if (const auto it = materialIndexMap.find(srcMat); it != materialIndexMap.end()) {
                return it->second;
            }
        }
        if (!defaultMatIndex) {
            ImportedMaterial def;
            def.name = "FBX_Default";
            def.castShadows = options.castShadows;
            def.receiveShadows = options.receiveShadows;
            defaultMatIndex = static_cast<std::uint32_t>(model.materials.size());
            model.materials.push_back(std::move(def));
        }
        return *defaultMatIndex;
    };

    std::unordered_map<const ufbx_skin_deformer*, std::int32_t> skinIndexMap;
    ImportFbxSkeletonsAndAnimations(
        *scene, options.optimizeAnimations, skinIndexMap, model.skeletons, model.animations);

    struct ExtractedFbxPart {
        std::uint32_t meshIndex = 0;
        std::uint32_t materialSlot = 0;
        bool hasMaterialSlot = false;
        Vec3 localMin{};
        Vec3 localMax{};
        std::int32_t skinIndex = -1;
    };
    std::unordered_map<const ufbx_mesh*, std::vector<ExtractedFbxPart>> meshCache;
    meshCache.reserve(scene->meshes.count);
    std::vector<std::uint32_t> triScratch;
    triScratch.reserve(64);
    std::vector<std::uint32_t> allFacesScratch;

    for (std::size_t i = 0; i < scene->meshes.count; ++i) {
        const ufbx_mesh* srcMesh = scene->meshes.data[i];
        if (!srcMesh || srcMesh->num_faces == 0) {
            continue;
        }

        const ufbx_skin_deformer* skin = nullptr;
        std::int32_t skinIndex = -1;
        if (srcMesh->skin_deformers.count > 0 && srcMesh->skin_deformers.data[0]) {
            const ufbx_skin_deformer* candidate = srcMesh->skin_deformers.data[0];
            if (const auto sit = skinIndexMap.find(candidate); sit != skinIndexMap.end()) {
                skin = candidate;
                skinIndex = sit->second;
            }
        }

        std::vector<ExtractedFbxPart> parts;
        const auto registerPart = [&](std::span<const std::uint32_t> faces, std::uint32_t matSlot, bool hasSlot) {
            bool valid = false;
            CookedMesh cooked = BuildFbxMeshPart(
                *srcMesh, faces, skin, options.optimizeMeshes, options.generateLods, valid, triScratch);
            if (!valid) {
                return;
            }
            const auto meshIdx = static_cast<std::uint32_t>(model.meshes.size());
            const std::int32_t finalSkin = cooked.hasSkinning ? skinIndex : -1;
            parts.push_back({meshIdx, matSlot, hasSlot, cooked.localMin, cooked.localMax, finalSkin});
            model.meshes.push_back(std::move(cooked));
        };

        if (srcMesh->material_parts.count > 0) {
            parts.reserve(srcMesh->material_parts.count);
            for (std::size_t p = 0; p < srcMesh->material_parts.count; ++p) {
                const ufbx_mesh_part& mp = srcMesh->material_parts.data[p];
                if (mp.num_triangles == 0 || mp.face_indices.count == 0) {
                    continue;
                }
                registerPart({mp.face_indices.data, mp.face_indices.count}, mp.index, true);
            }
        } else {
            allFacesScratch.resize(srcMesh->num_faces);
            for (std::size_t f = 0; f < srcMesh->num_faces; ++f) {
                allFacesScratch[f] = static_cast<std::uint32_t>(f);
            }
            registerPart(allFacesScratch, 0u, false);
        }

        if (!parts.empty()) {
            meshCache.emplace(srcMesh, std::move(parts));
        }
    }

    bool hasBounds = false;
    for (std::size_t n = 0; n < scene->nodes.count; ++n) {
        const ufbx_node* node = scene->nodes.data[n];
        if (!node || !node->mesh || !node->visible) {
            continue;
        }
        const auto it = meshCache.find(node->mesh);
        if (it == meshCache.end() || it->second.empty()) {
            continue;
        }

        const std::string_view nodeName = UfbxStringView(node->name);
        const std::string_view meshName = UfbxStringView(node->mesh->name);
        const std::string baseName = !nodeName.empty()
            ? std::string(nodeName)
            : (!meshName.empty() ? std::string(meshName) : "Part");

        const Transform3D staticTransform = DecomposeUfbxMatrix(node->geometry_to_world);
        for (const ExtractedFbxPart& part : it->second) {
            const ufbx_material* srcMat = nullptr;
            if (part.hasMaterialSlot) {
                if (part.materialSlot < node->materials.count) {
                    srcMat = node->materials.data[part.materialSlot];
                } else if (part.materialSlot < node->mesh->materials.count) {
                    srcMat = node->mesh->materials.data[part.materialSlot];
                }
            } else if (node->materials.count > 0) {
                srcMat = node->materials.data[0];
            } else if (node->mesh->materials.count > 0) {
                srcMat = node->mesh->materials.data[0];
            }

            const Transform3D localTransform = (part.skinIndex >= 0) ? Transform3D{} : staticTransform;
            model.parts.push_back({baseName, part.meshIndex, resolveMaterial(srcMat), part.skinIndex, localTransform});
            ExpandBoundsWithUfbxMatrix(
                node->geometry_to_world, part.localMin, part.localMax, model.boundsMin, model.boundsMax, hasBounds);
        }
    }

    if (model.parts.empty()) {
        throw std::runtime_error("FBX model contains no renderable triangle meshes: " + utf8ModelPath);
    }
    return model;
}

ImportedModel ImportBlendModel(
    const std::filesystem::path& blendPath,
    const std::filesystem::path& srcRoot,
    const ModelImportOptions& options) {
    static std::atomic<std::uint64_t> blendImportSeq{0};
    const std::uint64_t seq = blendImportSeq.fetch_add(1, std::memory_order_relaxed);
    const auto stamp = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());

    struct TempDirGuard {
        std::filesystem::path dir;
        ~TempDirGuard() {
            if (!dir.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        }
    } tempGuard{std::filesystem::temp_directory_path() /
                 (L"gck_blend_" + std::to_wstring(stamp) + L"_" + std::to_wstring(seq))};

    std::error_code ec;
    std::filesystem::create_directories(tempGuard.dir, ec);
    const std::filesystem::path tempGlb = tempGuard.dir / (blendPath.stem().wstring() + L".glb");

    std::vector<std::filesystem::path> extDeps;
    ExportBlendFileToGlb(blendPath, tempGlb, extDeps);

    ImportedModel model = ImportGltfModel(tempGlb, srcRoot, options);
    model.dependencyFiles.insert(model.dependencyFiles.end(), extDeps.begin(), extDeps.end());
    return model;
}

} // namespace

ImportedModel ImportModelFromFile(
    const std::filesystem::path& modelPath,
    const std::filesystem::path& srcRoot,
    const ModelImportOptions& options) {
    if (HasExtensionCI(modelPath, ".blend")) {
        return ImportBlendModel(modelPath, srcRoot, options);
    }
    if (HasExtensionCI(modelPath, ".obj")) {
        return ImportObjModel(modelPath, srcRoot, options);
    }
    if (HasExtensionCI(modelPath, ".fbx")) {
        return ImportFbxModel(modelPath, srcRoot, options);
    }
    return ImportGltfModel(modelPath, srcRoot, options);
}

bool IsFbxAnimationOnlyFile(const std::filesystem::path& fbxPath) {
    const UfbxScenePtr scene = LoadUfbxScene(fbxPath, /*ignoreGeometry=*/true, /*ignoreEmbedded=*/true);
    bool hasMeshNode = false;
    for (std::size_t n = 0; n < scene->nodes.count; ++n) {
        const ufbx_node* node = scene->nodes.data[n];
        if (node && node->mesh && node->visible) {
            hasMeshNode = true;
            break;
        }
    }
    const bool hasAnim = (scene->anim_stacks.count > 0) || (scene->anim != nullptr);
    return !hasMeshNode && hasAnim;
}

std::vector<CookedAnimation> ImportStandaloneFbxAnimations(
    const std::filesystem::path& fbxPath,
    const CookedSkeleton& targetSkeleton,
    bool optimizeAnimations) {
    if (!targetSkeleton.ozzSkeleton || targetSkeleton.ozzSkeleton->num_joints() <= 0) {
        throw std::invalid_argument("ImportStandaloneFbxAnimations requires a valid non-empty target skeleton");
    }

    const UfbxScenePtr scene = LoadUfbxScene(fbxPath, /*ignoreGeometry=*/true, /*ignoreEmbedded=*/true);
    std::vector<std::int32_t> nodeToOzzJoint(scene->nodes.count, -1);
    for (std::size_t n = 0; n < scene->nodes.count; ++n) {
        const ufbx_node* node = scene->nodes.data[n];
        if (!node || node->is_root) {
            continue;
        }
        nodeToOzzJoint[n] = FindMatchingSkeletonJoint(*targetSkeleton.ozzSkeleton, UfbxStringView(node->name));
    }

    const auto resolveJoint = [&](const ufbx_node* node) noexcept -> std::int32_t {
        if (!node || node->typed_id >= nodeToOzzJoint.size()) {
            return -1;
        }
        return nodeToOzzJoint[node->typed_id];
    };

    const std::string fallbackName = WideToUtf8(fbxPath.stem().wstring());
    std::vector<CookedAnimation> clips;

    if (scene->anim_stacks.count > 0) {
        clips.reserve(scene->anim_stacks.count);
        for (std::size_t a = 0; a < scene->anim_stacks.count; ++a) {
            const ufbx_anim_stack* stack = scene->anim_stacks.data[a];
            if (!stack || !stack->anim) {
                continue;
            }
            const std::string_view rawName = UfbxStringView(stack->name);
            const std::string clipName = !rawName.empty()
                ? std::string(rawName)
                : (scene->anim_stacks.count == 1 ? fallbackName : (fallbackName + "_" + std::to_string(a)));
            if (auto clip = BakeUfbxAnimToClip(
                    *scene, stack->anim, clipName, targetSkeleton, optimizeAnimations,
                    /*useOzzJointIndices=*/true, resolveJoint)) {
                clips.push_back(std::move(*clip));
            }
        }
    } else if (scene->anim) {
        if (auto clip = BakeUfbxAnimToClip(
                *scene, scene->anim, fallbackName, targetSkeleton, optimizeAnimations,
                /*useOzzJointIndices=*/true, resolveJoint)) {
            clips.push_back(std::move(*clip));
        }
    }
    return clips;
}

} // namespace gck::cooker
