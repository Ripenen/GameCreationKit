#include "mid/renderer3d/SceneFrameBuilder3D.hpp"

#include "mid/Shadow.hpp"
#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpSceneInspector.hpp"
#endif
#include "mid/renderer3d/ObjectGeometry.hpp"
#include "mid/renderer3d/ParticleRenderer3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/SceneDebugOverlay3D.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace gck::detail3d {
namespace {

GpuObjectData PackObjectData(const ResourceStore3D& resources, const Object3D& obj, const Mat4& world,
    const Mat4& normalMat, const Material* mat, const Shadow* shadow) noexcept {
    const Illumination* illum = obj.GetExtension<Illumination>();
    if (!illum && mat) {
        illum = mat->GetExtension<Illumination>();
    }
    const Color3f matColor = mat ? mat->baseColor : Color3f{1.0f, 1.0f, 1.0f};
    const Vec3 linearBase = SrgbToLinearVec3({
        matColor.r * obj.colorTint.r,
        matColor.g * obj.colorTint.g,
        matColor.b * obj.colorTint.b,
    });

    const bool litEnabled = illum ? illum->enabled : true;
    const float metallic = illum ? illum->metallic : 0.0f;
    const float roughness = illum ? illum->roughness : 0.5f;
    const float ao = illum ? illum->ao : 1.0f;
    const float normalStrength = illum ? illum->normalStrength : 1.0f;
    const float emissive = illum ? illum->emissive : 0.0f;
    const float uvScale = illum ? illum->uvScale : 1.0f;
    const float slopeNormalStrength = illum ? illum->slopeNormalStrength : 1.0f;

    const std::uint32_t albedoIdx =
        illum ? resources.ResolveTextureSlot(illum->albedoMap, DefaultAlbedoSlot) : DefaultAlbedoSlot;
    const std::uint32_t normalIdx =
        illum ? resources.ResolveTextureSlot(illum->normalMap, DefaultNormalSlot) : DefaultNormalSlot;
    const std::uint32_t ormIdx =
        illum ? resources.ResolveTextureSlot(illum->metallicRoughnessMap, DefaultOrmSlot) : DefaultOrmSlot;

    const bool slopeBlendEnabled = illum ? illum->slopeBlendEnabled : false;
    const std::uint32_t slopeAlbedoIdx = (illum && slopeBlendEnabled)
        ? resources.ResolveTextureSlot(illum->slopeAlbedoMap, albedoIdx)
        : albedoIdx;
    const std::uint32_t slopeNormalIdx = (illum && slopeBlendEnabled)
        ? resources.ResolveTextureSlot(illum->slopeNormalMap, normalIdx)
        : normalIdx;

    const bool receiveShadow = shadow ? shadow->receive : false;
    const float bias = shadow ? shadow->bias : 0.0008f;
    const float normalBias = shadow ? shadow->normalBias : 0.02f;
    const float strength = shadow ? shadow->strength : 0.85f;

    return {
        .world = world,
        .normalMatrix = normalMat,
        .baseColorAndLit = {linearBase.x, linearBase.y, linearBase.z, litEnabled ? 1.0f : 0.0f},
        .pbrParams = {metallic, roughness, ao, normalStrength},
        .shadowParams = {receiveShadow ? 1.0f : 0.0f, bias, normalBias, strength},
        .materialExtra = {emissive, uvScale, slopeNormalStrength, 0.0f},
        .textureIndices = {albedoIdx, normalIdx, ormIdx, 0u},
        .slopeBlendParams = {
            slopeBlendEnabled ? 1.0f : 0.0f,
            illum ? illum->slopeUvScale : 1.0f,
            illum ? illum->slopeStartCos : 0.965f,
            illum ? illum->slopeEndCos : 0.86f,
        },
        .slopeTextureIndices = {slopeAlbedoIdx, slopeNormalIdx, 0u, 0u},
    };
}

} // namespace

SceneFrameBuilder3D::SceneFrameBuilder3D(GpuContext& gpu, std::uint32_t initialObjectCapacity)
    : gpu_(gpu) {
    const std::uint32_t reserveCap = std::max<std::uint32_t>(initialObjectCapacity, 64);
    cameraRefs_.reserve(reserveCap);
    cameraBatches_.reserve(16);
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].reserve(reserveCap);
        cascadeBatches_[c].reserve(16);
    }

    sceneConstants_.Init(gpu_, "3D scene constant buffer");
    localLights_.EnsureCapacity(gpu_, MaxLocalLights, MaxLocalLights, "Create 3D local light structured buffer");
    localShadowMatrices_.EnsureCapacity(gpu_, MaxLocalShadowSlices, MaxLocalShadowSlices,
        "Create 3D local shadow matrix structured buffer");
    objects_.EnsureCapacity(gpu_, reserveCap, 64, "Create 3D object structured buffer");
    instanceIndices_.EnsureCapacity(gpu_, reserveCap * (ShadowMapCount + 1), 256,
        "Create 3D instance index structured buffer");
}

void SceneFrameBuilder3D::ClearFrameScratch() noexcept {
    cameraRefs_.clear();
    cameraBatches_.clear();
    viewmodelRefs_.clear();
    viewmodelBatches_.clear();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        cascadeRefs_[c].clear();
        cascadeBatches_[c].clear();
    }
    for (std::uint32_t s = 0; s < MaxLocalShadowSlices; ++s) {
        localShadowRefs_[s].clear();
        localShadowBatches_[s].clear();
    }
}

void SceneFrameBuilder3D::CullAndUploadLocalLights(const SceneFrameBuildInput& in, const FrustumPlanes& cameraFrustum,
    std::array<LocalShadowSliceInfo, MaxLocalShadowSlices>& outSlices,
    std::uint32_t& outActiveSlices, std::uint32_t& outLightCount) {
    outActiveSlices = 0;
    outLightCount = 0;
    if (in.localLights.empty()) {
        return;
    }

    GpuLocalLight* mappedLights = localLights_.FramePtr(in.frameSlot);
    Mat4* mappedShadowMats = localShadowMatrices_.FramePtr(in.frameSlot);
    // 92-degree cube-face FOV gives a clean ~2% border guard band for seamless PCF across cube edges.
    constexpr float kCubeFaceFov = 1.60570291f;
    static constexpr std::array<Vec3, 6> kCubeDirs{{
        { 1.0f,  0.0f,  0.0f},
        {-1.0f,  0.0f,  0.0f},
        { 0.0f,  1.0f,  0.0f},
        { 0.0f, -1.0f,  0.0f},
        { 0.0f,  0.0f,  1.0f},
        { 0.0f,  0.0f, -1.0f},
    }};
    static constexpr std::array<Vec3, 6> kCubeUps{{
        {0.0f, 1.0f,  0.0f},
        {0.0f, 1.0f,  0.0f},
        {0.0f, 0.0f,  1.0f},
        {0.0f, 0.0f, -1.0f},
        {0.0f, 1.0f,  0.0f},
        {0.0f, 1.0f,  0.0f},
    }};

    for (const LocalLight& l : in.localLights) {
        if (outLightCount >= MaxLocalLights) {
            break;
        }
        if (l.range <= 0.0f || l.intensity <= 0.0f ||
            !SphereIntersectsFrustum(cameraFrustum, l.position, l.range)) {
            continue;
        }
        const Vec3 dir = Normalize(l.direction, {0.0f, -1.0f, 0.0f});
        const float outerRad = std::max(l.innerConeRadians, l.outerConeRadians);
        const float cosInner = std::cos(std::min(l.innerConeRadians, l.outerConeRadians));
        const float cosOuter = std::cos(outerRad);
        const Vec3 linCol = SrgbToLinearVec3({l.color.r, l.color.g, l.color.b});

        float shadowBaseSlice = -1.0f;
        if (in.shadowsEnabled && l.castShadows) {
            const std::uint32_t neededSlices = (l.type == LightType::Spot) ? 1u : 6u;
            if (outActiveSlices + neededSlices <= MaxLocalShadowSlices) {
                const std::uint32_t baseSlice = outActiveSlices;
                shadowBaseSlice = static_cast<float>(baseSlice);
                const float nearZ = std::clamp(l.range * 0.005f, 0.04f, 0.10f);
                const float farZ = std::max(l.range, nearZ + 0.5f);
                if (l.type == LightType::Spot) {
                    const float spotFov = std::clamp(outerRad * 2.05f, 0.20f, 2.85f);
                    const Vec3 up = (std::abs(dir.y) < 0.98f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
                    const Mat4 vp = Mat4PerspectiveRH_ZO(spotFov, 1.0f, nearZ, farZ) *
                        Mat4LookAtRH(l.position, l.position + dir, up);
                    mappedShadowMats[baseSlice] = vp;
                    outSlices[baseSlice] = {l.position, farZ, ExtractFrustumPlanes(vp)};
                } else {
                    const Mat4 cubeProj = Mat4PerspectiveRH_ZO(kCubeFaceFov, 1.0f, nearZ, farZ);
                    for (std::uint32_t face = 0; face < 6u; ++face) {
                        const Mat4 vp = cubeProj *
                            Mat4LookAtRH(l.position, l.position + kCubeDirs[face], kCubeUps[face]);
                        const std::uint32_t sliceIdx = baseSlice + face;
                        mappedShadowMats[sliceIdx] = vp;
                        outSlices[sliceIdx] = {l.position, farZ, ExtractFrustumPlanes(vp)};
                    }
                }
                outActiveSlices += neededSlices;
            }
        }

        mappedLights[outLightCount++] = {
            .positionAndRange = {l.position.x, l.position.y, l.position.z, l.range},
            .colorAndPower = {linCol.x, linCol.y, linCol.z, l.intensity},
            .dirAndType = {dir.x, dir.y, dir.z, l.type == LightType::Spot ? 1.0f : 0.0f},
            .coneParams = {cosInner, cosOuter, shadowBaseSlice, std::max(l.shadowBias, 0.0f)},
        };
    }
}

void SceneFrameBuilder3D::BuildBatchGroup(std::vector<InstanceRef>& refs, std::vector<InstanceBatch>& outBatches,
    std::uint32_t* mappedIndices, std::uint32_t& writeCursor, bool sortFrontToBack) const {
    if (refs.empty()) {
        return;
    }
    std::sort(refs.begin(), refs.end(), [](const InstanceRef& a, const InstanceRef& b) noexcept {
        if (a.isSkinned != b.isSkinned) {
            return !a.isSkinned;
        }
        if (a.baseIndex != b.baseIndex) {
            return a.baseIndex < b.baseIndex;
        }
        if (a.baseVertex != b.baseVertex) {
            return a.baseVertex < b.baseVertex;
        }
        return a.indexCount < b.indexCount;
    });
    std::size_t i = 0;
    while (i < refs.size()) {
        const InstanceRef& key = refs[i];
        const std::uint32_t batchStart = writeCursor;
        float minDistSq = refs[i].distSq;
        while (i < refs.size() && refs[i].isSkinned == key.isSkinned && refs[i].baseVertex == key.baseVertex &&
            refs[i].baseIndex == key.baseIndex && refs[i].indexCount == key.indexCount) {
            minDistSq = std::min(minDistSq, refs[i].distSq);
            mappedIndices[writeCursor++] = refs[i].objectIndex;
            ++i;
        }
        outBatches.push_back({
            key.baseVertex,
            key.baseIndex,
            key.indexCount,
            batchStart,
            writeCursor - batchStart,
            minDistSq,
            key.isSkinned,
        });
    }
    if (sortFrontToBack && outBatches.size() > 1u) {
        std::sort(outBatches.begin(), outBatches.end(),
            [](const InstanceBatch& a, const InstanceBatch& b) noexcept {
                return a.minDistSq < b.minDistSq;
            });
    }
}

PreparedSceneFrame SceneFrameBuilder3D::BuildFrame(const SceneFrameBuildInput& in) {
    ClearFrameScratch();

    const Camera3D& camera = *in.camera;
    const GlobalLight& light = *in.light;
    const AtmosphereSettings& atmosphere = *in.atmosphere;
    const ShadowFrameState& shadowState = *in.shadowState;
    const ResourceStore3D& resources = *in.resources;
    SceneDebugOverlay3D& debugOverlay = *in.debugOverlay;

    const float aspect = static_cast<float>(in.viewport.width) / static_cast<float>(in.viewport.height);
    const Mat4 view = camera.ViewMatrix();
    const Mat4 invView = Mat4Inverse(view);
    const Mat4 proj = camera.ProjectionMatrix(aspect);
    const Mat4 viewProj = proj * view;
    const Mat4 invViewProj = Mat4Inverse(viewProj);
    const FrustumPlanes cameraFrustum = ExtractFrustumPlanes(viewProj);

    // 0. Frustum-cull and upload visible LocalLights, allocating shadow slices (Spot=1, Point=6).
    std::array<LocalShadowSliceInfo, MaxLocalShadowSlices> localShadowSlices{};
    std::uint32_t activeLocalShadowSlices = 0;
    std::uint32_t lightCount = 0;
    CullAndUploadLocalLights(in, cameraFrustum, localShadowSlices, activeLocalShadowSlices, lightCount);

    // 1. Camera + per-cascade CSM + local light frustum culling & upload into mapped object buffer.
    bool buffersReallocated = false;
    const std::size_t maxTotalObjects = in.objects.size() + in.viewmodelObjects.size();
    if (maxTotalObjects > 0) {
        if (objects_.EnsureCapacity(gpu_, static_cast<std::uint32_t>(maxTotalObjects), 64,
            "Create 3D object structured buffer")) {
            buffersReallocated = true;
        }
    }
    GpuObjectData* mappedObjects = objects_.FramePtr(in.frameSlot);

    const float projScaleY = proj.cols[1].y * in.lodBias;
    std::uint32_t activeObjectCount = 0;
    std::uint32_t visibleCount = 0;
    std::uint32_t renderedTriangles = 0;
    std::uint32_t shadowTriangles = 0;

    auto queueSkinningIfNeeded = [&](const GpuMesh& mesh, const SkinnedPose* skin) -> std::uint32_t {
        if (!skin) {
            return mesh.baseVertex;
        }
        auto& skinPass = *in.skinningPass;
        if (!skinPass) {
            skinPass = std::make_unique<SkinningPass3D>(gpu_, in.sharedPool);
        }
        return skinPass->QueueSkinning(mesh, skin->skinMatrices, skin->jointCount);
    };

    for (const Object3D& obj : in.objects) {
        const GpuMesh* mesh = resources.FindMesh(obj.Mesh());
        if (!mesh) {
            assert(false && "3D object references an invalid or unregistered MeshHandle");
            continue;
        }

#ifdef GCK_ENABLE_MCP
        const auto* edit = in.mcpInspector ? in.mcpInspector->Find(obj.mcpId.value) : nullptr;
        if (edit && !edit->visible) {
            continue;
        }
        const auto& transform = edit && edit->transform ? *edit->transform : obj.transform;
#else
        const auto& transform = obj.transform;
#endif
        ObjectGeometry geometry;
        if (!BuildObjectGeometry(obj, *mesh, transform, geometry)) {
            continue;
        }
        const auto& [world, normalMat, worldCenter, worldRadius, skin] = geometry;
        const bool useSkinning = skin != nullptr;
        const bool visible = SphereIntersectsFrustum(cameraFrustum, worldCenter, worldRadius);

        const Material* mat = obj.material.get();
        const Shadow* shadow = obj.GetExtension<Shadow>();
        if (!shadow && mat) {
            shadow = mat->GetExtension<Shadow>();
        }
        const bool castShadow = in.shadowsEnabled && shadow && shadow->cast;

        std::uint8_t cascadeMask = 0;
        std::uint32_t localShadowMask = 0;
        if (castShadow) {
            for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
                if ((shadowState.updateMask & (1u << c)) != 0u &&
                    worldRadius >= shadowState.minCasterRadius[c] &&
                    SphereIntersectsShadowFrustum(shadowState.frustums[c], worldCenter, worldRadius)) {
                    cascadeMask |= static_cast<std::uint8_t>(1u << c);
                }
            }
            for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
                const LocalShadowSliceInfo& sl = localShadowSlices[s];
                const float maxDist = sl.range + worldRadius;
                if (LengthSq(worldCenter - sl.lightPos) <= maxDist * maxDist &&
                    SphereIntersectsFrustum(sl.frustum, worldCenter, worldRadius)) {
                    localShadowMask |= (1u << s);
                }
            }
        }

        if (!visible && cascadeMask == 0 && localShadowMask == 0) {
            continue;
        }

        const std::uint32_t drawBaseVertex = queueSkinningIfNeeded(*mesh, skin);
        const std::uint32_t objIdx = activeObjectCount++;
        mappedObjects[objIdx] = PackObjectData(resources, obj, world, normalMat, mat, shadow);
#ifdef GCK_ENABLE_MCP
        if (edit && edit->highlight) {
            auto& data = mappedObjects[objIdx];
            data.baseColorAndLit = {1.0f, 0.14f, 0.01f, 0.0f};
            data.textureIndices[0] = DefaultAlbedoSlot;
            data.textureIndices[1] = DefaultNormalSlot;
            data.textureIndices[2] = DefaultOrmSlot;
            data.materialExtra.x = 2.0f;
            data.slopeBlendParams.x = 0.0f;
        }
#endif

        const float centerDistSq = LengthSq(worldCenter - camera.position);
        std::uint32_t lodIdx = 0u;
        if (mesh->lodCount > 1u) {
            const float dist = std::max(std::sqrt(centerDistSq) - worldRadius * 0.5f, 0.01f);
            const float screenSize = (worldRadius * projScaleY) / dist;
            while (lodIdx + 1u < mesh->lodCount && screenSize < mesh->lods[lodIdx].minScreenSize) {
                ++lodIdx;
            }
        }

        if (visible) {
            ++visibleCount;
            const MeshLodRange& camLod = mesh->lods[lodIdx];
            cameraRefs_.push_back(
                {drawBaseVertex, camLod.baseIndex, camLod.indexCount, objIdx, centerDistSq, useSkinning});
            renderedTriangles += camLod.indexCount / 3u;

            debugOverlay.PackObjectMeta(mappedObjects[objIdx], obj, objIdx, lodIdx, mesh->lodCount);
            debugOverlay.CollectWorldObject(transform, world, *mesh, worldCenter, worldRadius, skin);
        }

        const bool receiveShadow = shadow ? shadow->receive : false;
        for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
            if ((cascadeMask & (1u << c)) != 0u) {
                std::uint32_t shadowLodIdx = lodIdx;
                if (!receiveShadow && mesh->lodCount > 1u) {
                    if (c == FarShadowSlot) {
                        shadowLodIdx = mesh->lodCount - 1u;
                    } else if (c > 0u) {
                        shadowLodIdx = std::min(lodIdx + c, mesh->lodCount - 1u);
                    }
                }
                const MeshLodRange& shadowLod = mesh->lods[shadowLodIdx];
                cascadeRefs_[c].push_back(
                    {drawBaseVertex, shadowLod.baseIndex, shadowLod.indexCount, objIdx, 0.0f, useSkinning});
                shadowTriangles += shadowLod.indexCount / 3u;
            }
        }
        if (localShadowMask != 0u) {
            const MeshLodRange& localShadowLod = mesh->lods[lodIdx];
            for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
                if ((localShadowMask & (1u << s)) != 0u) {
                    localShadowRefs_[s].push_back({drawBaseVertex, localShadowLod.baseIndex,
                        localShadowLod.indexCount, objIdx, 0.0f, useSkinning});
                    shadowTriangles += localShadowLod.indexCount / 3u;
                }
            }
        }
    }

    // Viewmodel frustum & culling.
    const bool hasAnyViewmodelInput = !in.viewmodelObjects.empty() || !in.viewmodelParticles.empty();
    const float vmNear = std::max(in.viewmodelSettings->nearPlane, 0.005f);
    const float vmFar = std::max(in.viewmodelSettings->farPlane, vmNear + 0.5f);
    const float vmFov = std::clamp(in.viewmodelSettings->fovYRadians, 0.25f, 2.2f);
    Mat4 vmProj = proj;
    Mat4 vmViewProj = viewProj;
    Mat4 vmInvViewProj = invViewProj;
    if (hasAnyViewmodelInput) {
        vmProj = Mat4PerspectiveRH_ZO(vmFov, aspect, vmNear, vmFar);
        vmViewProj = vmProj * view;
        vmInvViewProj = Mat4Inverse(vmViewProj);
    }

    if (!in.viewmodelObjects.empty()) {
        const FrustumPlanes vmFrustum = ExtractFrustumPlanes(vmViewProj);

        for (const Object3D& obj : in.viewmodelObjects) {
            const GpuMesh* mesh = resources.FindMesh(obj.Mesh());
            if (!mesh) {
                assert(false && "3D viewmodel object references an invalid or unregistered MeshHandle");
                continue;
            }

            ObjectGeometry geometry;
            if (!BuildObjectGeometry(obj, *mesh, obj.transform, geometry)) {
                continue;
            }
            const auto& [world, normalMat, worldCenter, worldRadius, skin] = geometry;
            const bool useSkinning = skin != nullptr;

            if (!SphereIntersectsFrustum(vmFrustum, worldCenter, worldRadius)) {
                continue;
            }

            const std::uint32_t drawBaseVertex = queueSkinningIfNeeded(*mesh, skin);
            const Material* mat = obj.material.get();
            const Shadow* shadow = obj.GetExtension<Shadow>();
            if (!shadow && mat) {
                shadow = mat->GetExtension<Shadow>();
            }
            const std::uint32_t objIdx = activeObjectCount++;
            mappedObjects[objIdx] = PackObjectData(resources, obj, world, normalMat, mat, shadow);
            debugOverlay.PackObjectMeta(mappedObjects[objIdx], obj, objIdx, 0u, mesh->lodCount);
            debugOverlay.CollectViewmodelObject(obj.transform, skin);

            ++visibleCount;
            const MeshLodRange& vmLod = mesh->lods[0];
            viewmodelRefs_.push_back(
                {drawBaseVertex, vmLod.baseIndex, vmLod.indexCount, objIdx,
                 LengthSq(worldCenter - camera.position), useSkinning});
            renderedTriangles += vmLod.indexCount / 3u;
        }
    }

    // 2. Group per-pass refs by vertex source/mesh and write compact 4-byte instance indirection indices.
    std::size_t totalInstanceEntries = cameraRefs_.size() + viewmodelRefs_.size();
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        totalInstanceEntries += cascadeRefs_[c].size();
    }
    for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
        totalInstanceEntries += localShadowRefs_[s].size();
    }
    if (totalInstanceEntries > 0) {
        if (instanceIndices_.EnsureCapacity(gpu_, static_cast<std::uint32_t>(totalInstanceEntries), 256,
            "Create 3D instance index structured buffer")) {
            buffersReallocated = true;
        }
    }
    std::uint32_t* mappedIndices = instanceIndices_.FramePtr(in.frameSlot);
    std::uint32_t writeCursor = 0;

    BuildBatchGroup(cameraRefs_, cameraBatches_, mappedIndices, writeCursor, true);
    BuildBatchGroup(viewmodelRefs_, viewmodelBatches_, mappedIndices, writeCursor, true);
    std::uint32_t totalShadowDraws = 0;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        BuildBatchGroup(cascadeRefs_[c], cascadeBatches_[c], mappedIndices, writeCursor, false);
        totalShadowDraws += static_cast<std::uint32_t>(cascadeBatches_[c].size());
    }
    for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
        BuildBatchGroup(localShadowRefs_[s], localShadowBatches_[s], mappedIndices, writeCursor, false);
        totalShadowDraws += static_cast<std::uint32_t>(localShadowBatches_[s].size());
    }

    // 3. Upload SceneConstants with pre-linearized colors & sun disc cosines.
    debugOverlay.CollectPhysicsColliders(camera.position);
    const GpuSceneConstants sceneData = BuildWorldSceneConstants(
        in, view, viewProj, invViewProj, lightCount, debugOverlay.ShaderDebugViewIndex());
    sceneConstants_.Write(in.frameSlot, sceneData, 0);

    // 4. Prepare viewmodel particles, viewmodel constants, custom HDR passes, and world particles.
    if (!in.viewmodelParticles.empty()) {
        Camera3D vmCamera = camera;
        vmCamera.fovYRadians = vmFov;
        vmCamera.nearPlane = vmNear;
        vmCamera.farPlane = vmFar;
        AtmosphereSettings vmAtmo = atmosphere;
        vmAtmo.fogDensity = 0.0f;
        vmAtmo.fogMaxOpacity = 0.0f;
        in.viewmodelParticlePass->PrepareFrame(in.frameSlot, vmCamera, vmViewProj, vmAtmo, resources,
            in.viewmodelParticles);
    } else {
        in.viewmodelParticlePass->PrepareFrame(in.frameSlot, camera, vmViewProj, atmosphere, resources, {});
    }

    const bool hasViewmodelParticles = (in.viewmodelParticlePass->ActiveCount() > 0u);
    const bool hasViewmodelRender = !viewmodelBatches_.empty() || hasViewmodelParticles;
    if (hasViewmodelRender) {
        GpuSceneConstants vmSceneData = sceneData;
        vmSceneData.viewProj = vmViewProj;
        vmSceneData.invViewProj = vmInvViewProj;
        vmSceneData.featureFlags.x = 0.0f; // Disable world-depth SSAO on viewmodel.
        vmSceneData.cascadeSplits.w = 1.0f; // Bypass world-depth temporal shadow buffer.
        vmSceneData.skyZenithAndFogDensity.w = 0.0f;
        vmSceneData.fogRangeAndHeight.y = 0.0f;
        sceneConstants_.Write(in.frameSlot, vmSceneData, 1);
    }

    const HdrPassContext hdrCtx{
        .frameSlot = in.frameSlot,
        .viewport = in.viewport,
        .camera = &camera,
        .view = view,
        .proj = proj,
        .viewProj = viewProj,
        .viewmodelProj = vmProj,
        .viewmodelViewProj = vmViewProj,
        .light = &light,
        .atmosphere = &atmosphere,
        .hasViewmodel = hasViewmodelRender,
    };
    for (IHdrRenderPass3D* pass : in.customHdrPasses) {
        pass->PrepareFrame(hdrCtx);
    }
    in.particlePass->PrepareFrame(in.frameSlot, camera, viewProj, atmosphere, resources, in.particles);

    const SkinningPass3D* skinPtr = in.skinningPass ? in.skinningPass->get() : nullptr;

    PreparedSceneFrame out{};
    out.frameSlot = in.frameSlot;
    out.viewport = in.viewport;
    out.view = view;
    out.invView = invView;
    out.proj = proj;
    out.viewProj = viewProj;
    out.vmProj = vmProj;
    out.vmViewProj = vmViewProj;
    out.shadowsEnabled = in.shadowsEnabled;
    out.shadowState = in.shadowState;
    out.shadowSizes = in.shadowSizes;
    out.activeLocalShadowSlices = activeLocalShadowSlices;
    out.hasViewmodelRender = hasViewmodelRender;
    out.buffersReallocated = buffersReallocated;
    out.hdrCtx = hdrCtx;
    out.stats = {
        .totalObjects = static_cast<std::uint32_t>(in.objects.size() + in.viewmodelObjects.size()),
        .visibleObjects = visibleCount,
        .instancedDrawCalls = static_cast<std::uint32_t>(cameraBatches_.size() + viewmodelBatches_.size()),
        .shadowDrawCalls = totalShadowDraws,
        .renderedTriangles = renderedTriangles,
        .shadowTriangles = shadowTriangles,
        .localLightCount = lightCount,
        .particleCount = in.particlePass->ActiveCount() + in.viewmodelParticlePass->ActiveCount(),
        .skinnedDispatches = skinPtr ? skinPtr->DispatchedMeshCount() : 0u,
        .skinnedVertices = skinPtr ? skinPtr->DispatchedVertexCount() : 0u,
    };
    out.cameraBatches = cameraBatches_;
    out.viewmodelBatches = viewmodelBatches_;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        out.cascadeBatches[c] = cascadeBatches_[c];
    }
    for (std::uint32_t s = 0; s < activeLocalShadowSlices; ++s) {
        out.localShadowBatches[s] = localShadowBatches_[s];
    }
    return out;
}

GpuSceneConstants SceneFrameBuilder3D::BuildWorldSceneConstants(const SceneFrameBuildInput& in, const Mat4& view,
    const Mat4& viewProj, const Mat4& invViewProj, std::uint32_t lightCount, float debugViewIndex) const noexcept {
    const Camera3D& camera = *in.camera;
    const GlobalLight& light = *in.light;
    const AtmosphereSettings& atmosphere = *in.atmosphere;
    const SsaoSettings& ssao = *in.ssao;
    const ShadowFrameState& shadowState = *in.shadowState;

    const Vec3 linLightCol = SrgbToLinearVec3({light.color.r, light.color.g, light.color.b});
    const Vec3 linSkyZenith = SrgbToLinearVec3(
        {atmosphere.skyZenithColor.r, atmosphere.skyZenithColor.g, atmosphere.skyZenithColor.b});
    const Vec3 linSkyHorizon = SrgbToLinearVec3(
        {atmosphere.skyHorizonColor.r, atmosphere.skyHorizonColor.g, atmosphere.skyHorizonColor.b});
    const Vec3 linGroundHorizon = SrgbToLinearVec3(
        {atmosphere.groundHorizonColor.r, atmosphere.groundHorizonColor.g, atmosphere.groundHorizonColor.b});
    const Vec3 linCloudCol = SrgbToLinearVec3(
        {atmosphere.cloudColor.r, atmosphere.cloudColor.g, atmosphere.cloudColor.b});
    const Vec3 linCloudShadowCol = SrgbToLinearVec3(
        {atmosphere.cloudShadowColor.r, atmosphere.cloudShadowColor.g, atmosphere.cloudShadowColor.b});
    const Vec3 linFogCol = SrgbToLinearVec3(
        {atmosphere.fogColor.r, atmosphere.fogColor.g, atmosphere.fogColor.b});

    const float sunRadiusRad = std::max(atmosphere.sunDiscRadius, 0.004f);
    const float sunDiscCosInner = std::cos(sunRadiusRad);
    const float sunDiscCosOuter = std::cos(sunRadiusRad * 1.45f);

    GpuSceneConstants sceneData{};
    sceneData.view = view;
    sceneData.viewProj = viewProj;
    sceneData.invViewProj = invViewProj;
    for (std::uint32_t c = 0; c < ShadowMapCount; ++c) {
        sceneData.cascadeViewProj[c] = shadowState.viewProj[c];
    }
    if (in.shadowsEnabled) {
        sceneData.cascadeSplits = {
            shadowState.splits[0],
            shadowState.splits[1],
            shadowState.splits[2],
            0.0f,
        };
        sceneData.cascadeTexelSizes = {
            shadowState.texelWorldSizes[0],
            shadowState.texelWorldSizes[1],
            shadowState.texelWorldSizes[2],
            0.0f,
        };
        sceneData.cascadeInvSizes = {
            1.0f / static_cast<float>(in.shadowSizes[0]),
            1.0f / static_cast<float>(in.shadowSizes[1]),
            1.0f / static_cast<float>(in.shadowSizes[2]),
            shadowState.cascade0ZSpan,
        };
        sceneData.farShadowParams = {
            shadowState.texelWorldSizes[FarShadowSlot],
            1.0f / static_cast<float>(in.shadowSizes[FarShadowSlot]),
            shadowState.farMaxDistance,
            1.0f,
        };
    }
    sceneData.cascadeTexelSizes.w = (in.textureFilter == TextureFilter3D::Nearest) ? 1.0f : 0.0f;
    sceneData.cameraPosAndLightCount = {
        camera.position.x, camera.position.y, camera.position.z, static_cast<float>(lightCount)};
    sceneData.lightDirAndPower = {
        shadowState.toLightDir.x, shadowState.toLightDir.y, shadowState.toLightDir.z, light.intensity};
    sceneData.lightColorAndSunPower = {
        linLightCol.x, linLightCol.y, linLightCol.z, atmosphere.sunDiscIntensity};
    sceneData.iblParams = {
        light.iblIntensity,
        static_cast<float>(PrefilterMipCount - 1u),
        sunDiscCosOuter,
        atmosphere.fogStart,
    };
    sceneData.skyZenithAndFogDensity = {
        linSkyZenith.x, linSkyZenith.y, linSkyZenith.z, atmosphere.fogDensity};
    sceneData.skyHorizonAndInvW = {
        linSkyHorizon.x, linSkyHorizon.y, linSkyHorizon.z, 1.0f / static_cast<float>(in.viewport.width)};
    sceneData.groundHorizonAndInvH = {
        linGroundHorizon.x, linGroundHorizon.y, linGroundHorizon.z, 1.0f / static_cast<float>(in.viewport.height)};
    sceneData.featureFlags = {
        ssao.enabled ? 1.0f : 0.0f,
        sunDiscCosInner,
        atmosphere.cloudCoverage,
        atmosphere.cloudScale,
    };
    sceneData.cloudColorAndPad = {linCloudCol.x, linCloudCol.y, linCloudCol.z, debugViewIndex};
    sceneData.cloudShadowColorAndPad = {
        linCloudShadowCol.x, linCloudShadowCol.y, linCloudShadowCol.z, in.vertexSnapGridX};
    sceneData.fogColorAndWeight = {linFogCol.x, linFogCol.y, linFogCol.z, atmosphere.fogColorWeight};
    sceneData.fogRangeAndHeight = {
        atmosphere.fogEnd,
        atmosphere.fogMaxOpacity,
        atmosphere.fogHeightBase,
        atmosphere.fogHeightFalloff,
    };
    sceneData.fogExtraParams = {
        atmosphere.fogHeightDensity,
        atmosphere.fogSunScatter,
        atmosphere.fogHorizonHeight,
        in.vertexSnapGridY,
    };
    return sceneData;
}

} // namespace gck::detail3d
