#include "mid/PhysicsInternal.hpp"

#ifdef GCK_ENABLE_MCP
#include "mid/mcp/McpProfiler.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>

namespace gck {
namespace {

using namespace detail_phys;

// Bridges Jolt Physics' barrier/job graph onto the shared engine JobSystem (zero heap allocations).
class JoltJobSystemAdapter final : public JPH::JobSystemWithBarrier {
public:
    JoltJobSystemAdapter(JPH::uint maxJobs, JPH::uint maxBarriers, gck::JobSystem& engineJobs)
        : JPH::JobSystemWithBarrier(maxBarriers), engineJobs_(engineJobs) {
        jobs_.Init(maxJobs, maxJobs);
    }

    ~JoltJobSystemAdapter() override {
        engineJobs_.Wait(inFlightJobs_);
    }

    int GetMaxConcurrency() const override {
        return static_cast<int>(engineJobs_.TotalThreadCount());
    }

    JobHandle CreateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JPH::uint32 inNumDependencies = 0) override {
        Job* job = AllocateJob(inName, inColor, inJobFunction, inNumDependencies);
        JobHandle handle(job);
        if (inNumDependencies == 0) {
            QueueJob(job);
        }
        return handle;
    }

    void CreateJobs(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JobHandle* outJobs, JPH::uint32 inNumJobs, JPH::uint32 inNumDependencies = 0) override {
        if (inNumDependencies == 0 && inNumJobs > 0) {
            std::array<Job*, 64> ptrs{};
            std::size_t ptrCount = 0;
            for (JPH::uint32 i = 0; i < inNumJobs; ++i) {
                Job* job = AllocateJob(inName, inColor, inJobFunction, 0);
                outJobs[i] = JobHandle(job);
                ptrs[ptrCount++] = job;
                if (ptrCount == ptrs.size()) {
                    QueueJobs(ptrs.data(), static_cast<JPH::uint>(ptrCount));
                    ptrCount = 0;
                }
            }
            if (ptrCount > 0) {
                QueueJobs(ptrs.data(), static_cast<JPH::uint>(ptrCount));
            }
        } else {
            for (JPH::uint32 i = 0; i < inNumJobs; ++i) {
                outJobs[i] = JobHandle(AllocateJob(inName, inColor, inJobFunction, inNumDependencies));
            }
        }
    }

protected:
    void QueueJob(Job* inJob) override {
        engineJobs_.SubmitRaw(MakeJoltWrapperJob(inJob, &inFlightJobs_), JobPriority::Frame);
    }

    void QueueJobs(Job** inJobs, JPH::uint inNumJobs) override {
        std::array<gck::Job, 64> batch{};
        std::size_t batchCount = 0u;
        for (JPH::uint i = 0; i < inNumJobs; ++i) {
            batch[batchCount++] = MakeJoltWrapperJob(inJobs[i], &inFlightJobs_);
            if (batchCount == batch.size()) {
                engineJobs_.SubmitBatchRaw(batch, JobPriority::Frame);
                batchCount = 0u;
            }
        }
        if (batchCount > 0u) {
            engineJobs_.SubmitBatchRaw(std::span<const gck::Job>(batch.data(), batchCount), JobPriority::Frame);
        }
    }

    void FreeJob(Job* inJob) override {
        jobs_.DestructObject(inJob);
    }

private:
    using AvailableJobs = JPH::FixedSizeFreeList<Job>;

    static gck::Job MakeJoltWrapperJob(Job* inJob, JobCounter* counter) noexcept {
        inJob->AddRef();
        return gck::JobSystem::MakeJob([inJob](std::uint32_t) noexcept {
            inJob->Execute();
            inJob->Release();
        }, counter);
    }

    Job* AllocateJob(const char* inName, JPH::ColorArg inColor, const JobFunction& inJobFunction,
        JPH::uint32 inNumDependencies) {
        for (;;) {
            const JPH::uint32 index = jobs_.ConstructObject(inName, inColor, this, inJobFunction, inNumDependencies);
            if (index != AvailableJobs::cInvalidObjectIndex) {
                return &jobs_.Get(index);
            }
            if (!engineJobs_.TryHelpOne()) {
                std::this_thread::yield();
            }
        }
    }

    gck::JobSystem& engineJobs_;
    AvailableJobs jobs_;
    JobCounter inFlightJobs_{};
};

std::unique_ptr<JPH::JobSystem> CreateJoltJobSystem(gck::JobSystem* sharedJobs) {
    if (sharedJobs) {
        return std::make_unique<JoltJobSystemAdapter>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, *sharedJobs);
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    const int workerCount = static_cast<int>(hw > 1u ? hw - 1u : 1u);
    return std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, workerCount);
}

struct RigidBodyCommonDesc {
    Vec3 offset{};
    MotionType motionType = MotionType::Dynamic;
    float friction = 0.5f;
    float restitution = 0.2f;
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;
    float mass = 0.0f;
    Vec3 linearVelocity{};
    Vec3 angularVelocity{};
    ColliderLayer layer = ColliderLayer::Default;
};

BodyId AddShapeBody(JPH::PhysicsSystem& system, const Transform3D& transform, const JPH::Shape* shape,
    const RigidBodyCommonDesc& desc) {
    JPH::ObjectLayer layer =
        desc.motionType == MotionType::Static ? ObjectLayers::NonMoving : ObjectLayers::Moving;
    bool isSensor = false;
    if (desc.layer == ColliderLayer::Sensor) {
        layer = ObjectLayers::Sensor;
        isSensor = true;
    } else if (desc.layer == ColliderLayer::CharacterOnly) {
        layer = ObjectLayers::CharacterOnly;
        isSensor = false;
    } else if (desc.layer == ColliderLayer::Ragdoll) {
        layer = ObjectLayers::Ragdoll;
        isSensor = false;
    }
    const Quat normRot = QuatNormalize(transform.rotation);
    const Vec3 worldPos = transform.position + QuatRotate(normRot, desc.offset);
    JPH::BodyCreationSettings bodySettings(
        shape,
        JPH::RVec3(worldPos.x, worldPos.y, worldPos.z),
        ToJolt(normRot),
        ToJoltMotionType(desc.motionType),
        layer);
    bodySettings.mIsSensor = isSensor;
    bodySettings.mFriction = desc.friction;
    bodySettings.mRestitution = desc.restitution;
    bodySettings.mLinearDamping = desc.linearDamping;
    bodySettings.mAngularDamping = desc.angularDamping;
    bodySettings.mLinearVelocity = ToJolt(desc.linearVelocity);
    bodySettings.mAngularVelocity = ToJolt(desc.angularVelocity);
    if (desc.motionType == MotionType::Dynamic && desc.mass > 0.0f) {
        bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        bodySettings.mMassPropertiesOverride.mMass = desc.mass;
    }

    JPH::BodyInterface& bodyInterface = system.GetBodyInterface();
    const JPH::EActivation activation =
        desc.motionType == MotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
    const JPH::BodyID joltId = bodyInterface.CreateAndAddBody(bodySettings, activation);
    if (joltId.IsInvalid()) {
        throw std::runtime_error("Jolt physics body capacity exceeded");
    }

    return BodyId{joltId.GetIndexAndSequenceNumber()};
}

JPH::ShapeRefC CreateConvexHullOrFallbackBox(std::span<const Vec3> points, float maxConvexRadius) {
    Vec3 minP{1e30f, 1e30f, 1e30f};
    Vec3 maxP{-1e30f, -1e30f, -1e30f};
    std::vector<Vec3> filtered;
    filtered.reserve(std::min<std::size_t>(points.size(), 512u));

    struct CellKey {
        std::int64_t x;
        std::int64_t y;
        std::int64_t z;
        bool operator==(const CellKey&) const noexcept = default;
    };
    struct CellKeyHash {
        std::size_t operator()(const CellKey& c) const noexcept {
            std::size_t h = std::hash<std::int64_t>{}(c.x);
            h ^= std::hash<std::int64_t>{}(c.y) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
            h ^= std::hash<std::int64_t>{}(c.z) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
            return h;
        }
    };
    std::unordered_set<CellKey, CellKeyHash> seenCells;
    seenCells.reserve(std::min<std::size_t>(points.size(), 512u));
    constexpr float kInvCell = 500.0f; // 2 mm welding cell.

    for (const Vec3& p : points) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            continue;
        }
        minP.x = std::min(minP.x, p.x);
        minP.y = std::min(minP.y, p.y);
        minP.z = std::min(minP.z, p.z);
        maxP.x = std::max(maxP.x, p.x);
        maxP.y = std::max(maxP.y, p.y);
        maxP.z = std::max(maxP.z, p.z);

        const CellKey key{
            static_cast<std::int64_t>(std::llround(p.x * kInvCell)),
            static_cast<std::int64_t>(std::llround(p.y * kInvCell)),
            static_cast<std::int64_t>(std::llround(p.z * kInvCell)),
        };
        if (seenCells.insert(key).second) {
            filtered.push_back(p);
        }
    }

    if (filtered.empty()) {
        minP = {-0.05f, -0.05f, -0.05f};
        maxP = {0.05f, 0.05f, 0.05f};
    }

    const Vec3 ext{
        std::max(maxP.x - minP.x, 0.0f),
        std::max(maxP.y - minP.y, 0.0f),
        std::max(maxP.z - minP.z, 0.0f),
    };
    const float minExtent = std::min({ext.x, ext.y, ext.z});

    if (filtered.size() >= 4u && minExtent >= 0.015f) {
        JPH::Array<JPH::Vec3> joltPts;
        if (filtered.size() > 180u) {
            // Downsample to extreme hull vertices along 96 golden-spiral directions so Jolt stays < 256 points.
            constexpr std::uint32_t kDirs = 96u;
            const float goldenAngle = std::numbers::pi_v<float> * (3.0f - std::sqrt(5.0f));
            std::vector<std::size_t> bestIdx;
            bestIdx.reserve(kDirs);
            for (std::uint32_t i = 0; i < kDirs; ++i) {
                const float y = 1.0f - (static_cast<float>(i) / static_cast<float>(kDirs - 1u)) * 2.0f;
                const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                const float theta = goldenAngle * static_cast<float>(i);
                const Vec3 dir{std::cos(theta) * r, y, std::sin(theta) * r};
                float bestDot = -1e30f;
                std::size_t chosen = 0u;
                for (std::size_t k = 0; k < filtered.size(); ++k) {
                    const float d = Dot(filtered[k], dir);
                    if (d > bestDot) {
                        bestDot = d;
                        chosen = k;
                    }
                }
                bestIdx.push_back(chosen);
            }
            std::sort(bestIdx.begin(), bestIdx.end());
            bestIdx.erase(std::unique(bestIdx.begin(), bestIdx.end()), bestIdx.end());
            joltPts.reserve(bestIdx.size());
            for (const std::size_t idx : bestIdx) {
                joltPts.push_back(ToJolt(filtered[idx]));
            }
        } else {
            joltPts.reserve(filtered.size());
            for (const Vec3& p : filtered) {
                joltPts.push_back(ToJolt(p));
            }
        }

        const float convexRadius = std::clamp(maxConvexRadius, 0.002f, minExtent * 0.25f);
        JPH::ConvexHullShapeSettings hullSettings(joltPts, convexRadius);
        hullSettings.mHullTolerance = 2.0e-3f;
        JPH::ShapeSettings::ShapeResult res = hullSettings.Create();
        if (res.HasError()) {
            hullSettings.mHullTolerance = 1.5e-2f;
            hullSettings.mMaxConvexRadius = 0.005f;
            res = hullSettings.Create();
        }
        if (!res.HasError()) {
            return res.Get();
        }
    }

    const Vec3 halfExtents{
        std::max(ext.x * 0.5f, 0.02f),
        std::max(ext.y * 0.5f, 0.02f),
        std::max(ext.z * 0.5f, 0.02f),
    };
    const float boxConvexRadius = std::min({JPH::cDefaultConvexRadius, halfExtents.x * 0.25f,
        halfExtents.y * 0.25f, halfExtents.z * 0.25f});
    const JPH::ShapeSettings::ShapeResult boxRes =
        JPH::BoxShapeSettings(ToJolt(halfExtents), boxConvexRadius).Create();
    if (boxRes.HasError()) {
        throw std::runtime_error("Jolt fallback BoxShape creation failed: " + std::string(boxRes.GetError()));
    }

    const Vec3 aabbCenter = (minP + maxP) * 0.5f;
    if (LengthSq(aabbCenter) > 1e-6f) {
        const JPH::ShapeSettings::ShapeResult rtRes =
            JPH::RotatedTranslatedShapeSettings(ToJolt(aabbCenter), JPH::Quat::sIdentity(), boxRes.Get()).Create();
        if (!rtRes.HasError()) {
            return rtRes.Get();
        }
    }
    return boxRes.Get();
}

#ifndef NDEBUG
std::mutex gDebugPhysicsMutex;
std::vector<const Physics*> gDebugPhysicsInstances;

ColliderLayer FromJoltObjectLayer(JPH::ObjectLayer layer) noexcept {
    if (layer == ObjectLayers::Sensor) return ColliderLayer::Sensor;
    if (layer == ObjectLayers::CharacterOnly) return ColliderLayer::CharacterOnly;
    if (layer == ObjectLayers::Ragdoll) return ColliderLayer::Ragdoll;
    return ColliderLayer::Default;
}

void EmitJoltShapeDebug(const JPH::Shape* shape, Vec3 worldPos, Quat worldRot, Vec3 scale,
    MotionType motionType, ColliderLayer layer, bool isActive, bool isCharacter,
    Vec3 cameraPos, std::vector<DebugColliderShape>& outShapes) {
    if (!shape) {
        return;
    }
    const Quat q = QuatNormalize(worldRot);
    const JPH::EShapeSubType sub = shape->GetSubType();
    if (sub == JPH::EShapeSubType::Box) {
        const auto* box = static_cast<const JPH::BoxShape*>(shape);
        const Vec3 he = FromJolt(box->GetHalfExtent());
        outShapes.push_back({
            .type = DebugColliderShape::Type::Box,
            .position = worldPos,
            .rotation = q,
            .params = {he.x * std::abs(scale.x), he.y * std::abs(scale.y), he.z * std::abs(scale.z)},
            .motionType = motionType,
            .layer = layer,
            .isActive = isActive,
            .isCharacter = isCharacter,
        });
    } else if (sub == JPH::EShapeSubType::Sphere) {
        const auto* sph = static_cast<const JPH::SphereShape*>(shape);
        const float maxScale = std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
        outShapes.push_back({
            .type = DebugColliderShape::Type::Sphere,
            .position = worldPos,
            .rotation = q,
            .params = {sph->GetRadius() * maxScale, 0.0f, 0.0f},
            .motionType = motionType,
            .layer = layer,
            .isActive = isActive,
            .isCharacter = isCharacter,
        });
    } else if (sub == JPH::EShapeSubType::Capsule) {
        const auto* cap = static_cast<const JPH::CapsuleShape*>(shape);
        const float radialScale = std::max(std::abs(scale.x), std::abs(scale.z));
        outShapes.push_back({
            .type = DebugColliderShape::Type::Capsule,
            .position = worldPos,
            .rotation = q,
            .params = {cap->GetRadius() * radialScale, cap->GetHalfHeightOfCylinder() * std::abs(scale.y), 0.0f},
            .motionType = motionType,
            .layer = layer,
            .isActive = isActive,
            .isCharacter = isCharacter,
        });
    } else if (sub == JPH::EShapeSubType::RotatedTranslated) {
        const auto* rt = static_cast<const JPH::RotatedTranslatedShape*>(shape);
        const Vec3 localPos = FromJolt(rt->GetPosition());
        const Vec3 scaledPos{localPos.x * scale.x, localPos.y * scale.y, localPos.z * scale.z};
        const Vec3 childPos = worldPos + QuatRotate(q, scaledPos);
        const Quat childRot = QuatNormalize(q * FromJolt(rt->GetRotation()));
        EmitJoltShapeDebug(rt->GetInnerShape(), childPos, childRot, scale,
            motionType, layer, isActive, isCharacter, cameraPos, outShapes);
    } else if (sub == JPH::EShapeSubType::OffsetCenterOfMass) {
        const auto* com = static_cast<const JPH::OffsetCenterOfMassShape*>(shape);
        EmitJoltShapeDebug(com->GetInnerShape(), worldPos, q, scale,
            motionType, layer, isActive, isCharacter, cameraPos, outShapes);
    } else if (sub == JPH::EShapeSubType::Scaled) {
        const auto* sc = static_cast<const JPH::ScaledShape*>(shape);
        const Vec3 s = FromJolt(sc->GetScale());
        EmitJoltShapeDebug(sc->GetInnerShape(), worldPos, q, {scale.x * s.x, scale.y * s.y, scale.z * s.z},
            motionType, layer, isActive, isCharacter, cameraPos, outShapes);
    } else if (sub == JPH::EShapeSubType::StaticCompound || sub == JPH::EShapeSubType::MutableCompound) {
        const auto* comp = static_cast<const JPH::CompoundShape*>(shape);
        for (const auto& subShape : comp->GetSubShapes()) {
            if (!subShape.mShape) continue;
            const JPH::Quat subRotJ = subShape.GetRotation();
            const JPH::Vec3 subOriginJ = subShape.GetPositionCOM() - subRotJ * subShape.mShape->GetCenterOfMass();
            const Vec3 subOrigin = FromJolt(subOriginJ);
            const Vec3 scaledOrigin{subOrigin.x * scale.x, subOrigin.y * scale.y, subOrigin.z * scale.z};
            const Vec3 childPos = worldPos + QuatRotate(q, scaledOrigin);
            const Quat childRot = QuatNormalize(q * FromJolt(subRotJ));
            EmitJoltShapeDebug(subShape.mShape.GetPtr(), childPos, childRot, scale,
                motionType, layer, isActive, isCharacter, cameraPos, outShapes);
        }
    } else if (sub == JPH::EShapeSubType::ConvexHull) {
        const auto* hull = static_cast<const JPH::ConvexHullShape*>(shape);
        const JPH::Vec3 com = hull->GetCenterOfMass();
        const JPH::uint numFaces = hull->GetNumFaces();
        std::array<JPH::uint, 64> faceVerts{};
        for (JPH::uint f = 0; f < numFaces; ++f) {
            const JPH::uint count = std::min<JPH::uint>(
                hull->GetFaceVertices(f, static_cast<JPH::uint>(faceVerts.size()), faceVerts.data()),
                static_cast<JPH::uint>(faceVerts.size()));
            if (count < 2u) {
                continue;
            }
            for (JPH::uint i = 0; i < count; ++i) {
                const JPH::uint idxA = faceVerts[i];
                const JPH::uint idxB = faceVerts[(i + 1u) % count];
                if (idxA >= idxB) {
                    continue; // Each manifold edge appears once in ascending vertex order.
                }
                const Vec3 la = FromJolt(hull->GetPoint(idxA) + com);
                const Vec3 lb = FromJolt(hull->GetPoint(idxB) + com);
                const Vec3 wa = worldPos + QuatRotate(q, {la.x * scale.x, la.y * scale.y, la.z * scale.z});
                const Vec3 wb = worldPos + QuatRotate(q, {lb.x * scale.x, lb.y * scale.y, lb.z * scale.z});
                outShapes.push_back({
                    .type = DebugColliderShape::Type::WireSegment,
                    .position = wa,
                    .params = wb,
                    .motionType = motionType,
                    .layer = layer,
                    .isActive = isActive,
                    .isCharacter = isCharacter,
                });
            }
        }
    } else if (sub == JPH::EShapeSubType::HeightField) {
        const auto* hf = static_cast<const JPH::HeightFieldShape*>(shape);
        const JPH::uint count = hf->GetSampleCount();
        if (count < 2u) {
            return;
        }
        const JPH::Mat44 xform = JPH::Mat44::sRotationTranslation(ToJolt(q), ToJolt(worldPos));
        const JPH::Vec3 p00 = xform * hf->GetPosition(0u, 0u);
        const JPH::Vec3 p11 = xform * hf->GetPosition(count - 1u, count - 1u);
        const float spanX = std::max(std::abs(p11.GetX() - p00.GetX()), 1.0f);
        const float spanZ = std::max(std::abs(p11.GetZ() - p00.GetZ()), 1.0f);
        const float cellX = spanX / static_cast<float>(count - 1u);
        const float cellZ = spanZ / static_cast<float>(count - 1u);
        constexpr float kRadius = 28.0f;
        const JPH::uint stride = std::max<JPH::uint>(1u, static_cast<JPH::uint>(std::ceil(2.0f / std::max(cellX, 0.1f))));

        const int centerIx = static_cast<int>((cameraPos.x - p00.GetX()) / std::max(cellX, 1e-4f));
        const int centerIz = static_cast<int>((cameraPos.z - p00.GetZ()) / std::max(cellZ, 1e-4f));
        const int radIx = static_cast<int>(kRadius / std::max(cellX, 1e-4f)) + static_cast<int>(stride);
        const int radIz = static_cast<int>(kRadius / std::max(cellZ, 1e-4f)) + static_cast<int>(stride);
        const int minX = std::max(0, centerIx - radIx);
        const int maxX = std::min(static_cast<int>(count - 1u), centerIx + radIx);
        const int minZ = std::max(0, centerIz - radIz);
        const int maxZ = std::min(static_cast<int>(count - 1u), centerIz + radIz);

        for (int z = minZ; z <= maxZ; z += static_cast<int>(stride)) {
            for (int x = minX; x <= maxX; x += static_cast<int>(stride)) {
                const auto ux = static_cast<JPH::uint>(x);
                const auto uz = static_cast<JPH::uint>(z);
                if (hf->IsNoCollision(ux, uz)) continue;
                const Vec3 a = FromJolt(xform * hf->GetPosition(ux, uz));
                if (x + static_cast<int>(stride) <= maxX) {
                    const auto nx = static_cast<JPH::uint>(x + static_cast<int>(stride));
                    if (!hf->IsNoCollision(nx, uz)) {
                        outShapes.push_back({
                            .type = DebugColliderShape::Type::WireSegment,
                            .position = a,
                            .params = FromJolt(xform * hf->GetPosition(nx, uz)),
                            .motionType = motionType,
                            .layer = layer,
                            .isActive = isActive,
                            .isCharacter = false,
                        });
                    }
                }
                if (z + static_cast<int>(stride) <= maxZ) {
                    const auto nz = static_cast<JPH::uint>(z + static_cast<int>(stride));
                    if (!hf->IsNoCollision(ux, nz)) {
                        outShapes.push_back({
                            .type = DebugColliderShape::Type::WireSegment,
                            .position = a,
                            .params = FromJolt(xform * hf->GetPosition(ux, nz)),
                            .motionType = motionType,
                            .layer = layer,
                            .isActive = isActive,
                            .isCharacter = false,
                        });
                    }
                }
            }
        }
    } else {
        const JPH::AABox bounds = shape->GetWorldSpaceBounds(
            JPH::RMat44::sRotationTranslation(ToJolt(q), ToJolt(worldPos)), ToJolt(scale));
        const Vec3 bMin = FromJolt(bounds.mMin);
        const Vec3 bMax = FromJolt(bounds.mMax);
        outShapes.push_back({
            .type = DebugColliderShape::Type::Box,
            .position = (bMin + bMax) * 0.5f,
            .rotation = QuatIdentity(),
            .params = (bMax - bMin) * 0.5f,
            .motionType = motionType,
            .layer = layer,
            .isActive = isActive,
            .isCharacter = isCharacter,
        });
    }
}
#endif

} // namespace

Physics::Impl::Impl(const PhysicsSettings& settings)
    : tempAllocator(settings.tempAllocatorBytes),
      jobSystem(CreateJoltJobSystem(settings.jobSystem)),
      contactListener(*this),
      fixedTimeStep(std::max(settings.fixedTimeStep, 1.0f / 240.0f)),
      maxSubSteps(std::max<std::uint32_t>(settings.maxSubSteps, 1u)),
      bodyIndexToSnapshot(settings.maxBodies, kInvalidSnapshot),
      sphereGroundedFlags(std::make_unique<std::atomic<std::uint8_t>[]>(settings.maxBodies)),
      groundedDirtyIndices(std::make_unique<std::uint32_t[]>(settings.maxBodies)),
      maxBodiesCapacity(settings.maxBodies) {
    physicsSystem.Init(
        settings.maxBodies,
        0, // default body mutex count
        settings.maxBodyPairs,
        settings.maxContactConstraints,
        broadPhaseLayerInterface,
        objectVsBroadPhaseLayerFilter,
        objectLayerPairFilter);
    physicsSystem.SetGravity(ToJolt(settings.gravity));
    physicsSystem.SetContactListener(&contactListener);

    // Slightly higher sleep threshold lets slow-rolling spheres & settling crates rest cleanly.
    JPH::PhysicsSettings joltSettings = physicsSystem.GetPhysicsSettings();
    joltSettings.mPointVelocitySleepThreshold = 0.06f;
    joltSettings.mTimeBeforeSleep = 0.35f;
    physicsSystem.SetPhysicsSettings(joltSettings);

    dynamicBodies.reserve(128);
}

Physics::Impl::~Impl() {
    physicsSystem.SetContactListener(nullptr);
}

void Physics::Impl::TrackDynamicBody(JPH::BodyID id, Vec3 pos, Quat rot, bool isSphere) {
    const std::uint32_t bodyIdx = id.GetIndex();
    if (bodyIdx >= bodyIndexToSnapshot.size()) {
        return;
    }
    const auto slot = static_cast<std::uint32_t>(dynamicBodies.size());
    dynamicBodies.push_back({id, pos, rot, pos, rot, isSphere, true});
    bodyIndexToSnapshot[bodyIdx] = slot;
}

void Physics::Impl::UntrackDynamicBody(JPH::BodyID id) noexcept {
    const std::uint32_t bodyIdx = id.GetIndex();
    if (bodyIdx >= bodyIndexToSnapshot.size()) {
        return;
    }
    const std::uint32_t slot = bodyIndexToSnapshot[bodyIdx];
    if (slot == kInvalidSnapshot || dynamicBodies[slot].id != id) {
        return;
    }
    const std::uint32_t lastSlot = static_cast<std::uint32_t>(dynamicBodies.size() - 1u);
    if (slot != lastSlot) {
        dynamicBodies[slot] = dynamicBodies[lastSlot];
        bodyIndexToSnapshot[dynamicBodies[slot].id.GetIndex()] = slot;
    }
    dynamicBodies.pop_back();
    bodyIndexToSnapshot[bodyIdx] = kInvalidSnapshot;
}

void Physics::Impl::MarkSphereGrounded(std::uint32_t bodyIdx) noexcept {
    if (bodyIdx >= maxBodiesCapacity) {
        return;
    }
    if (sphereGroundedFlags[bodyIdx].exchange(1, std::memory_order_relaxed) == 0) {
        const std::uint32_t slot = groundedDirtyCount.fetch_add(1, std::memory_order_relaxed);
        if (slot < maxBodiesCapacity) {
            groundedDirtyIndices[slot] = bodyIdx;
        }
    }
}

void Physics::Impl::ClearSphereGroundedFlags() noexcept {
    const std::uint32_t dirtyCount = std::min<std::uint32_t>(
        groundedDirtyCount.load(std::memory_order_relaxed),
        static_cast<std::uint32_t>(maxBodiesCapacity));
    for (std::uint32_t i = 0; i < dirtyCount; ++i) {
        sphereGroundedFlags[groundedDirtyIndices[i]].store(0, std::memory_order_relaxed);
    }
    groundedDirtyCount.store(0, std::memory_order_relaxed);
}

void Physics::Impl::PhysicsContactListener::RecordSphereGround(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold) const noexcept {
    // Jolt manifold normal points from body 1 to body 2:
    // - Body 1 rests on body 2 when mWorldSpaceNormal.y < -0.35 (world +Y push onto body 1).
    // - Body 2 rests on body 1 when mWorldSpaceNormal.y > +0.35 (world +Y push onto body 2).
    const float ny = inManifold.mWorldSpaceNormal.GetY();
    if (ny < -0.35f && inBody1.GetMotionType() == JPH::EMotionType::Dynamic &&
        inBody1.GetShape() && inBody1.GetShape()->GetSubType() == JPH::EShapeSubType::Sphere) {
        physics_.MarkSphereGrounded(inBody1.GetID().GetIndex());
    }
    if (ny > 0.35f && inBody2.GetMotionType() == JPH::EMotionType::Dynamic &&
        inBody2.GetShape() && inBody2.GetShape()->GetSubType() == JPH::EShapeSubType::Sphere) {
        physics_.MarkSphereGrounded(inBody2.GetID().GetIndex());
    }
}

void Physics::Impl::PhysicsContactListener::OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold, JPH::ContactSettings&) {
    RecordSphereGround(inBody1, inBody2, inManifold);
}

void Physics::Impl::PhysicsContactListener::OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2,
    const JPH::ContactManifold& inManifold, JPH::ContactSettings& ioSettings) {
    RecordSphereGround(inBody1, inBody2, inManifold);

    const bool isRagdoll1 = inBody1.GetObjectLayer() == ObjectLayers::Ragdoll;
    const bool isRagdoll2 = inBody2.GetObjectLayer() == ObjectLayers::Ragdoll;
    if (isRagdoll1 || isRagdoll2) {
        // Heavy vehicles plow through ragdoll corpses without deflecting or playing metallic crash impacts.
        if (isRagdoll1 && inBody2.GetMotionType() == JPH::EMotionType::Dynamic) {
            if (const JPH::MotionProperties* mp = inBody2.GetMotionPropertiesUnchecked();
                mp && mp->GetInverseMass() < 0.005f) {
                ioSettings.mInvMassScale2 = 0.0f;
                ioSettings.mInvInertiaScale2 = 0.0f;
            }
        }
        if (isRagdoll2 && inBody1.GetMotionType() == JPH::EMotionType::Dynamic) {
            if (const JPH::MotionProperties* mp = inBody1.GetMotionPropertiesUnchecked();
                mp && mp->GetInverseMass() < 0.005f) {
                ioSettings.mInvMassScale1 = 0.0f;
                ioSettings.mInvInertiaScale1 = 0.0f;
            }
        }
        return;
    }

    // Fast lock-free early-out when neither body is a tagged vehicle chassis.
    if (inBody1.GetUserData() != kVehicleChassisUserDataTag &&
        inBody2.GetUserData() != kVehicleChassisUserDataTag) {
        return;
    }

    const JPH::BodyID id1 = inBody1.GetID();
    const JPH::BodyID id2 = inBody2.GetID();
    const JPH::Vec3 relVel = inBody1.GetLinearVelocity() - inBody2.GetLinearVelocity();
    const float normalSpeed = std::abs(relVel.Dot(inManifold.mWorldSpaceNormal));
    const float impactSpeed = std::max(normalSpeed, relVel.Length() * 0.35f);
    if (impactSpeed < 1.5f) {
        return;
    }

    const Vec3 contactPt = !inManifold.mRelativeContactPointsOn1.empty()
        ? FromJolt(inManifold.GetWorldSpaceContactPointOn1(0))
        : FromJolt(inManifold.mBaseOffset);

    std::lock_guard<std::mutex> lock(physics_.collisionMutex);
    for (PhysicsVehicle::Impl* v : physics_.vehicles) {
        if (!v || !v->body) {
            continue;
        }
        const JPH::BodyID vid = v->body->GetID();
        if (vid != id1 && vid != id2) {
            continue;
        }
        if (!v->hasPendingCollision || impactSpeed > v->pendingCollision.impactSpeed) {
            v->pendingCollision = {impactSpeed, contactPt};
            v->hasPendingCollision = true;
        }
    }
}

Physics::Physics(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
#ifndef NDEBUG
    {
        const std::lock_guard<std::mutex> lock(gDebugPhysicsMutex);
        gDebugPhysicsInstances.push_back(this);
    }
#endif
}

Physics::~Physics() {
#ifndef NDEBUG
    {
        const std::lock_guard<std::mutex> lock(gDebugPhysicsMutex);
        std::erase(gDebugPhysicsInstances, this);
    }
#endif
}

std::unique_ptr<Physics> Physics::Create(const PhysicsSettings& settings) {
    return std::unique_ptr<Physics>(new Physics(std::make_unique<Impl>(settings)));
}

BodyId Physics::AddBox(const Transform3D& transform, const BoxColliderDesc& desc) {
    const Vec3 halfExtents{
        std::max(desc.halfExtents.x, 0.02f),
        std::max(desc.halfExtents.y, 0.02f),
        std::max(desc.halfExtents.z, 0.02f),
    };

    const float convexRadius = std::min({JPH::cDefaultConvexRadius, halfExtents.x * 0.25f,
        halfExtents.y * 0.25f, halfExtents.z * 0.25f});
    const JPH::ShapeSettings::ShapeResult shapeResult =
        JPH::BoxShapeSettings(ToJolt(halfExtents), convexRadius).Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt BoxShape creation failed: " + std::string(shapeResult.GetError()));
    }

    const BodyId id = AddShapeBody(impl_->physicsSystem, transform, shapeResult.Get(), RigidBodyCommonDesc{
        .offset = desc.offset,
        .motionType = desc.motionType,
        .friction = desc.friction,
        .restitution = desc.restitution,
        .linearDamping = desc.linearDamping,
        .angularDamping = desc.angularDamping,
        .mass = desc.mass,
        .linearVelocity = desc.linearVelocity,
        .angularVelocity = desc.angularVelocity,
        .layer = desc.layer,
    });
    if (desc.motionType == MotionType::Dynamic) {
        const Quat normRot = QuatNormalize(transform.rotation);
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + QuatRotate(normRot, desc.offset),
            normRot, false);
    }
    return id;
}

BodyId Physics::AddSphere(const Transform3D& transform, const SphereColliderDesc& desc) {
    const float radius = std::max(desc.radius, 0.05f);
    const JPH::ShapeSettings::ShapeResult shapeResult = JPH::SphereShapeSettings(radius).Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt SphereShape creation failed: " + std::string(shapeResult.GetError()));
    }

    const BodyId id = AddShapeBody(impl_->physicsSystem, transform, shapeResult.Get(), RigidBodyCommonDesc{
        .offset = desc.offset,
        .motionType = desc.motionType,
        .friction = desc.friction,
        .restitution = desc.restitution,
        .linearDamping = desc.linearDamping,
        .angularDamping = desc.angularDamping,
        .mass = desc.mass,
        .linearVelocity = desc.linearVelocity,
        .angularVelocity = desc.angularVelocity,
        .layer = desc.layer,
    });
    if (desc.motionType == MotionType::Dynamic) {
        const Quat normRot = QuatNormalize(transform.rotation);
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + QuatRotate(normRot, desc.offset),
            normRot, true);
    }
    return id;
}

BodyId Physics::AddBox(Object3D& object, const BoxColliderDesc& desc) {
    const BodyId id = AddBox(object.transform, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

BodyId Physics::AddSphere(Object3D& object, const SphereColliderDesc& desc) {
    const BodyId id = AddSphere(object.transform, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

BodyId Physics::AddConvexHull(const Transform3D& transform, const ConvexHullColliderDesc& desc) {
    const JPH::ShapeRefC shape = CreateConvexHullOrFallbackBox(desc.points, desc.maxConvexRadius);
    const BodyId id = AddShapeBody(impl_->physicsSystem, transform, shape.GetPtr(), RigidBodyCommonDesc{
        .offset = desc.offset,
        .motionType = desc.motionType,
        .friction = desc.friction,
        .restitution = desc.restitution,
        .linearDamping = desc.linearDamping,
        .angularDamping = desc.angularDamping,
        .mass = desc.mass,
        .linearVelocity = desc.linearVelocity,
        .angularVelocity = desc.angularVelocity,
        .layer = desc.layer,
    });
    if (desc.motionType == MotionType::Dynamic) {
        const Quat normRot = QuatNormalize(transform.rotation);
        impl_->TrackDynamicBody(JPH::BodyID(id.value), transform.position + QuatRotate(normRot, desc.offset),
            normRot, false);
    }
    return id;
}

BodyId Physics::AddConvexHull(Object3D& object, const ConvexHullColliderDesc& desc) {
    const BodyId id = AddConvexHull(object.transform, desc);
    object.AddExtension<RigidBody>(RigidBody{
        .bodyId = id,
        .motionType = desc.motionType,
        .colliderOffset = desc.offset,
        .syncTransform = desc.motionType != MotionType::Static,
    });
    return id;
}

BodyId Physics::AddHeightField(const HeightFieldColliderDesc& desc) {
    if (desc.sampleCount < 4u ||
        desc.samples.size() < static_cast<std::size_t>(desc.sampleCount) * desc.sampleCount) {
        throw std::invalid_argument("HeightFieldColliderDesc requires at least sampleCount * sampleCount samples (N >= 4)");
    }

    JPH::HeightFieldShapeSettings settings(
        desc.samples.data(), ToJolt(desc.offset), ToJolt(desc.scale), desc.sampleCount);
    settings.mBlockSize = 2;
    settings.mBitsPerSample = 16;

    const JPH::ShapeSettings::ShapeResult shapeResult = settings.Create();
    if (shapeResult.HasError()) {
        throw std::runtime_error("Jolt HeightFieldShape creation failed: " + std::string(shapeResult.GetError()));
    }

    JPH::BodyCreationSettings bodySettings(
        shapeResult.Get(),
        JPH::RVec3::sZero(),
        JPH::Quat::sIdentity(),
        JPH::EMotionType::Static,
        ObjectLayers::NonMoving);
    bodySettings.mFriction = desc.friction;
    bodySettings.mRestitution = desc.restitution;

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    const JPH::BodyID joltId = bodyInterface.CreateAndAddBody(bodySettings, JPH::EActivation::DontActivate);
    if (joltId.IsInvalid()) {
        throw std::runtime_error("Jolt heightfield physics body capacity exceeded");
    }
    return BodyId{joltId.GetIndexAndSequenceNumber()};
}

JPH::ShapeRefC CreateConvexHullOrFallbackBox(std::span<const Vec3> points, float maxConvexRadius) {
    Vec3 minP{1e30f, 1e30f, 1e30f};
    Vec3 maxP{-1e30f, -1e30f, -1e30f};
    std::vector<Vec3> filtered;
    filtered.reserve(std::min<std::size_t>(points.size(), 512u));

    struct CellKey {
        std::int64_t x;
        std::int64_t y;
        std::int64_t z;
        bool operator==(const CellKey&) const noexcept = default;
    };
    struct CellKeyHash {
        std::size_t operator()(const CellKey& c) const noexcept {
            std::size_t h = std::hash<std::int64_t>{}(c.x);
            h ^= std::hash<std::int64_t>{}(c.y) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
            h ^= std::hash<std::int64_t>{}(c.z) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
            return h;
        }
    };
    std::unordered_set<CellKey, CellKeyHash> seenCells;
    seenCells.reserve(std::min<std::size_t>(points.size(), 512u));
    constexpr float kInvCell = 500.0f; // 2 mm welding cell.

    for (const Vec3& p : points) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            continue;
        }
        minP.x = std::min(minP.x, p.x);
        minP.y = std::min(minP.y, p.y);
        minP.z = std::min(minP.z, p.z);
        maxP.x = std::max(maxP.x, p.x);
        maxP.y = std::max(maxP.y, p.y);
        maxP.z = std::max(maxP.z, p.z);

        const CellKey key{
            static_cast<std::int64_t>(std::llround(p.x * kInvCell)),
            static_cast<std::int64_t>(std::llround(p.y * kInvCell)),
            static_cast<std::int64_t>(std::llround(p.z * kInvCell)),
        };
        if (seenCells.insert(key).second) {
            filtered.push_back(p);
        }
    }

    if (filtered.empty()) {
        minP = {-0.05f, -0.05f, -0.05f};
        maxP = {0.05f, 0.05f, 0.05f};
    }

    const Vec3 ext{
        std::max(maxP.x - minP.x, 0.0f),
        std::max(maxP.y - minP.y, 0.0f),
        std::max(maxP.z - minP.z, 0.0f),
    };
    const float minExtent = std::min({ext.x, ext.y, ext.z});

    if (filtered.size() >= 4u && minExtent >= 0.015f) {
        JPH::Array<JPH::Vec3> joltPts;
        if (filtered.size() > 180u) {
            // Downsample to extreme hull vertices along 96 golden-spiral directions so Jolt stays < 256 points.
            constexpr std::uint32_t kDirs = 96u;
            const float goldenAngle = std::numbers::pi_v<float> * (3.0f - std::sqrt(5.0f));
            std::vector<std::size_t> bestIdx;
            bestIdx.reserve(kDirs);
            for (std::uint32_t i = 0; i < kDirs; ++i) {
                const float y = 1.0f - (static_cast<float>(i) / static_cast<float>(kDirs - 1u)) * 2.0f;
                const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                const float theta = goldenAngle * static_cast<float>(i);
                const Vec3 dir{std::cos(theta) * r, y, std::sin(theta) * r};
                float bestDot = -1e30f;
                std::size_t chosen = 0u;
                for (std::size_t k = 0; k < filtered.size(); ++k) {
                    const float d = Dot(filtered[k], dir);
                    if (d > bestDot) {
                        bestDot = d;
                        chosen = k;
                    }
                }
                bestIdx.push_back(chosen);
            }
            std::sort(bestIdx.begin(), bestIdx.end());
            bestIdx.erase(std::unique(bestIdx.begin(), bestIdx.end()), bestIdx.end());
            joltPts.reserve(bestIdx.size());
            for (const std::size_t idx : bestIdx) {
                joltPts.push_back(ToJolt(filtered[idx]));
            }
        } else {
            joltPts.reserve(filtered.size());
            for (const Vec3& p : filtered) {
                joltPts.push_back(ToJolt(p));
            }
        }

        const float convexRadius = std::clamp(maxConvexRadius, 0.002f, minExtent * 0.25f);
        JPH::ConvexHullShapeSettings hullSettings(joltPts, convexRadius);
        hullSettings.mHullTolerance = 2.0e-3f;
        JPH::ShapeSettings::ShapeResult res = hullSettings.Create();
        if (res.HasError()) {
            hullSettings.mHullTolerance = 1.5e-2f;
            hullSettings.mMaxConvexRadius = 0.005f;
            res = hullSettings.Create();
        }
        if (!res.HasError()) {
            return res.Get();
        }
    }

    const Vec3 halfExtents{
        std::max(ext.x * 0.5f, 0.02f),
        std::max(ext.y * 0.5f, 0.02f),
        std::max(ext.z * 0.5f, 0.02f),
    };
    const float boxConvexRadius = std::min({JPH::cDefaultConvexRadius, halfExtents.x * 0.25f,
        halfExtents.y * 0.25f, halfExtents.z * 0.25f});
    const JPH::ShapeSettings::ShapeResult boxRes =
        JPH::BoxShapeSettings(ToJolt(halfExtents), boxConvexRadius).Create();
    if (boxRes.HasError()) {
        throw std::runtime_error("Jolt fallback BoxShape creation failed: " + std::string(boxRes.GetError()));
    }

    const Vec3 aabbCenter = (minP + maxP) * 0.5f;
    if (LengthSq(aabbCenter) > 1e-6f) {
        const JPH::ShapeSettings::ShapeResult rtRes =
            JPH::RotatedTranslatedShapeSettings(ToJolt(aabbCenter), JPH::Quat::sIdentity(), boxRes.Get()).Create();
        if (!rtRes.HasError()) {
            return rtRes.Get();
        }
    }
    return boxRes.Get();
}

void Physics::RemoveBody(BodyId id) {
    if (!id.IsValid()) {
        return;
    }
    const JPH::BodyID joltId(id.value);
    {
        const JPH::BodyLockRead lock(impl_->physicsSystem.GetBodyLockInterface(), joltId);
        if (!lock.Succeeded()) {
            impl_->UntrackDynamicBody(joltId);
            return;
        }
    }
    impl_->UntrackDynamicBody(joltId);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    if (bodyInterface.IsAdded(joltId)) {
        bodyInterface.RemoveBody(joltId);
    }
    bodyInterface.DestroyBody(joltId);
}

void Physics::RemoveBody(Object3D& object) {
    if (const RigidBody* rb = object.GetExtension<RigidBody>()) {
        RemoveBody(rb->bodyId);
        object.RemoveExtension<RigidBody>();
    }
}

void Physics::SetBodyTransform(BodyId id, Vec3 position, Quat rotation, Vec3 linearVelocity, Vec3 angularVelocity) {
    if (!id.IsValid()) {
        return;
    }
    const JPH::BodyID joltId(id.value);
    const Quat normRot = QuatNormalize(rotation);
    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    bodyInterface.SetPositionAndRotation(joltId, JPH::RVec3(position.x, position.y, position.z),
        ToJolt(normRot), JPH::EActivation::Activate);
    bodyInterface.SetLinearAndAngularVelocity(joltId, ToJolt(linearVelocity), ToJolt(angularVelocity));

    const std::uint32_t bodyIdx = joltId.GetIndex();
    if (bodyIdx < impl_->bodyIndexToSnapshot.size()) {
        const std::uint32_t slot = impl_->bodyIndexToSnapshot[bodyIdx];
        if (slot != kInvalidSnapshot && impl_->dynamicBodies[slot].id == joltId) {
            auto& snap = impl_->dynamicBodies[slot];
            snap.prevPos = snap.currPos = position;
            snap.prevRot = snap.currRot = normRot;
            snap.wasActive = true;
        }
    }
}

bool Physics::TryGetBodyVelocity(BodyId id, Vec3& outLinearVelocity, Vec3& outAngularVelocity) const noexcept {
    if (!id.IsValid()) {
        return false;
    }
    const JPH::BodyLockRead lock(impl_->physicsSystem.GetBodyLockInterface(), JPH::BodyID(id.value));
    if (!lock.Succeeded()) {
        return false;
    }
    const JPH::Body& body = lock.GetBody();
    const JPH::Vec3 lin = body.GetLinearVelocity();
    const JPH::Vec3 ang = body.GetAngularVelocity();
    outLinearVelocity = {lin.GetX(), lin.GetY(), lin.GetZ()};
    outAngularVelocity = {ang.GetX(), ang.GetY(), ang.GetZ()};
    return true;
}

void Physics::ActivateBodiesInBounds(Vec3 boundsMin, Vec3 boundsMax) {
    const Vec3 lo{
        std::min(boundsMin.x, boundsMax.x),
        std::min(boundsMin.y, boundsMax.y),
        std::min(boundsMin.z, boundsMax.z),
    };
    const Vec3 hi{
        std::max(boundsMin.x, boundsMax.x),
        std::max(boundsMin.y, boundsMax.y),
        std::max(boundsMin.z, boundsMax.z),
    };
    const JPH::AABox box(ToJolt(lo), ToJolt(hi));
    const JPH::BroadPhaseLayerFilter bpFilter{};
    const ExcludeSensorObjectLayerFilter objFilter{};
    impl_->physicsSystem.GetBodyInterface().ActivateBodiesInAABox(box, bpFilter, objFilter);
}

void Physics::AddImpulse(BodyId id, Vec3 impulse) {
    if (!id.IsValid()) {
        return;
    }
    impl_->physicsSystem.GetBodyInterface().AddImpulse(JPH::BodyID(id.value), ToJolt(impulse));
}

void Physics::AddImpulseAtPoint(BodyId id, Vec3 impulse, Vec3 worldPoint) {
    if (!id.IsValid()) {
        return;
    }
    impl_->physicsSystem.GetBodyInterface().AddImpulse(
        JPH::BodyID(id.value), ToJolt(impulse), JPH::RVec3(worldPoint.x, worldPoint.y, worldPoint.z));
}

std::optional<RaycastHit> Physics::Raycast(Vec3 origin, Vec3 direction, float maxDistance,
    BodyId ignoreBody, bool hitSensors) const noexcept {
    if (maxDistance <= 0.0f || LengthSq(direction) <= 1e-12f) {
        return std::nullopt;
    }
    const Vec3 dir = Normalize(direction);
    const JPH::RRayCast ray(
        JPH::RVec3(origin.x, origin.y, origin.z),
        ToJolt(dir * maxDistance));
    JPH::RayCastResult hit{};
    const auto& narrowPhase = impl_->physicsSystem.GetNarrowPhaseQuery();
    const JPH::BroadPhaseLayerFilter bpFilter{};
    const DefaultRaycastObjectLayerFilter defaultFilter{};
    const ExcludeSensorObjectLayerFilter noSensorFilter{};
    const JPH::ObjectLayerFilter& objFilter = hitSensors
        ? static_cast<const JPH::ObjectLayerFilter&>(defaultFilter)
        : static_cast<const JPH::ObjectLayerFilter&>(noSensorFilter);
    bool hasHit = false;
    if (ignoreBody.IsValid()) {
        const JPH::IgnoreSingleBodyFilter bodyFilter(JPH::BodyID(ignoreBody.value));
        hasHit = narrowPhase.CastRay(ray, hit, bpFilter, objFilter, bodyFilter);
    } else {
        hasHit = narrowPhase.CastRay(ray, hit, bpFilter, objFilter);
    }
    if (!hasHit) {
        return std::nullopt;
    }

    const JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
    Vec3 hitNormal{0.0f, 1.0f, 0.0f};
    MotionType motionType = MotionType::Static;
    {
        const JPH::BodyLockRead lock(impl_->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body = lock.GetBody();
            hitNormal = FromJolt(body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos));
            motionType = FromJoltMotionType(body.GetMotionType());
        }
    }

    return RaycastHit{
        .bodyId = BodyId{hit.mBodyID.GetIndexAndSequenceNumber()},
        .position = FromJolt(hitPos),
        .normal = hitNormal,
        .distance = hit.mFraction * maxDistance,
        .motionType = motionType,
    };
}

void Physics::OptimizeBroadPhase() {
    impl_->physicsSystem.OptimizeBroadPhase();
}

void Physics::Step(float deltaTime, const std::function<void(float)>& onFixedStep) {
#ifdef GCK_ENABLE_MCP
    const detail_mcp::ScopedPhysicsCpuTimer physicsTimer;
#endif
    if (!std::isfinite(deltaTime) || deltaTime <= 0.0f) {
        return;
    }
    const float dtFixed = impl_->fixedTimeStep;
    impl_->accumulator += std::min(deltaTime, dtFixed * static_cast<float>(impl_->maxSubSteps));

    JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterfaceNoLock();
    std::uint32_t steps = 0;
    while (impl_->accumulator >= dtFixed && steps < impl_->maxSubSteps) {
        // 1. Snapshot active dynamic body & vehicle poses for smooth render interpolation.
        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            if (snap.wasActive || bodyInterface.IsActive(snap.id)) {
                snap.prevPos = snap.currPos;
                snap.prevRot = snap.currRot;
            }
        }
        for (PhysicsVehicle::Impl* vehicle : impl_->vehicles) {
            vehicle->SnapshotPose();
        }
        for (PhysicsRagdoll::Impl* ragdoll : impl_->ragdolls) {
            ragdoll->SnapshotPose();
        }

        // 2. Step lockstep gameplay controllers (e.g., CharacterVirtual) in sync with physics ticks.
        if (onFixedStep) {
            onFixedStep(dtFixed);
        }

        // 3. Apply Coulomb-like rolling resistance to grounded rolling spheres only.
        const float linRollDecel = 0.55f * dtFixed;
        const float angRollDecel = 1.45f * dtFixed;
        for (const DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            if (!snap.isSphere || !bodyInterface.IsActive(snap.id)) {
                continue;
            }
            const std::uint32_t bodyIdx = snap.id.GetIndex();
            const bool isGrounded = (bodyIdx < impl_->maxBodiesCapacity) &&
                (impl_->sphereGroundedFlags[bodyIdx].load(std::memory_order_relaxed) != 0);
            if (!isGrounded) {
                continue;
            }
            JPH::Vec3 linVel = bodyInterface.GetLinearVelocity(snap.id);
            JPH::Vec3 angVel = bodyInterface.GetAngularVelocity(snap.id);
            const float horizSpeed = std::sqrt(linVel.GetX() * linVel.GetX() + linVel.GetZ() * linVel.GetZ());
            const float angSpeed = angVel.Length();
            if (horizSpeed <= 1e-5f && angSpeed <= 1e-5f) {
                continue;
            }
            if (horizSpeed > 1e-5f) {
                const float newHoriz = std::max(0.0f, horizSpeed - linRollDecel);
                const float scale = newHoriz / horizSpeed;
                linVel.SetX(linVel.GetX() * scale);
                linVel.SetZ(linVel.GetZ() * scale);
            }
            if (angSpeed > 1e-5f) {
                const float newAng = std::max(0.0f, angSpeed - angRollDecel);
                angVel *= (newAng / angSpeed);
            }
            if (horizSpeed < 0.045f && angSpeed < 0.14f && std::abs(linVel.GetY()) < 0.05f) {
                linVel = JPH::Vec3::sZero();
                angVel = JPH::Vec3::sZero();
            }
            bodyInterface.SetLinearAndAngularVelocity(snap.id, linVel, angVel);
        }

        // 4. Advance Jolt simulation one fixed step and capture new dynamic & vehicle poses.
        impl_->ClearSphereGroundedFlags();
        const JPH::EPhysicsUpdateError updateErr =
            impl_->physicsSystem.Update(dtFixed, 1, &impl_->tempAllocator, impl_->jobSystem.get());
        if (updateErr != JPH::EPhysicsUpdateError::None) {
            std::fprintf(stderr, "[Physics] Jolt Update returned error flags: 0x%X\n",
                static_cast<unsigned>(updateErr));
        }

        for (DynamicBodySnapshot& snap : impl_->dynamicBodies) {
            const bool activeNow = bodyInterface.IsActive(snap.id);
            if (activeNow) {
                JPH::RVec3 pos;
                JPH::Quat rot;
                bodyInterface.GetPositionAndRotation(snap.id, pos, rot);
                snap.currPos = FromJolt(pos);
                snap.currRot = FromJolt(rot);
                snap.wasActive = true;
            } else if (snap.wasActive) {
                JPH::RVec3 pos;
                JPH::Quat rot;
                bodyInterface.GetPositionAndRotation(snap.id, pos, rot);
                snap.currPos = FromJolt(pos);
                snap.currRot = FromJolt(rot);
                snap.prevPos = snap.currPos;
                snap.prevRot = snap.currRot;
                snap.wasActive = false;
            }
        }
        for (PhysicsVehicle::Impl* vehicle : impl_->vehicles) {
            vehicle->CapturePose();
        }
        for (PhysicsRagdoll::Impl* ragdoll : impl_->ragdolls) {
            ragdoll->CapturePose();
        }

        impl_->accumulator -= dtFixed;
        ++steps;
    }
}

float Physics::InterpolationAlpha() const noexcept {
    return std::clamp(impl_->accumulator / impl_->fixedTimeStep, 0.0f, 1.0f);
}

bool Physics::TryGetInterpolatedTransform(BodyId id, Vec3& outPosition, Quat& outRotation) const noexcept {
    if (!id.IsValid()) {
        return false;
    }
    const JPH::BodyID joltId(id.value);
    const std::uint32_t bodyIdx = joltId.GetIndex();
    if (bodyIdx < impl_->bodyIndexToSnapshot.size()) {
        const std::uint32_t slot = impl_->bodyIndexToSnapshot[bodyIdx];
        if (slot != kInvalidSnapshot && impl_->dynamicBodies[slot].id == joltId) {
            const float alpha = InterpolationAlpha();
            const DynamicBodySnapshot& snap = impl_->dynamicBodies[slot];
            outPosition = LerpVec3(snap.prevPos, snap.currPos, alpha);
            outRotation = NlerpQuat(snap.prevRot, snap.currRot, alpha);
            return true;
        }
    }
    const JPH::BodyInterface& bodyInterface = impl_->physicsSystem.GetBodyInterfaceNoLock();
    if (!bodyInterface.IsAdded(joltId)) {
        return false;
    }
    JPH::RVec3 pos;
    JPH::Quat rot;
    bodyInterface.GetPositionAndRotation(joltId, pos, rot);
    outPosition = FromJolt(pos);
    outRotation = FromJolt(rot);
    return true;
}

void Physics::SyncToObjects(std::span<Object3D> objects) const noexcept {
    for (Object3D& obj : objects) {
        const RigidBody* rb = obj.GetExtension<RigidBody>();
        if (!rb || !rb->syncTransform || !rb->bodyId.IsValid()) {
            continue;
        }
        Vec3 pos{};
        Quat rot{};
        if (TryGetInterpolatedTransform(rb->bodyId, pos, rot)) {
            obj.transform.position = pos - QuatRotate(rot, rb->colliderOffset);
            obj.transform.rotation = rot;
        }
    }
}

std::uint32_t Physics::BodyCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->physicsSystem.GetNumBodies());
}

std::uint32_t Physics::ActiveBodyCount() const noexcept {
    return static_cast<std::uint32_t>(impl_->physicsSystem.GetNumActiveBodies(JPH::EBodyType::RigidBody));
}

#ifndef NDEBUG
const Physics* Physics::ActiveDebugInstance() noexcept {
    const std::lock_guard<std::mutex> lock(gDebugPhysicsMutex);
    return gDebugPhysicsInstances.empty() ? nullptr : gDebugPhysicsInstances.back();
}

void Physics::CollectDebugColliders(std::vector<DebugColliderShape>& outShapes, Vec3 cameraPos,
    float maxDistance) const {
    outShapes.clear();
    const float maxDistSq = maxDistance * maxDistance;

    impl_->debugBodyIdsScratch.clear();
    impl_->physicsSystem.GetBodies(impl_->debugBodyIdsScratch);
    const JPH::BodyLockInterface& lockInterface = impl_->physicsSystem.GetBodyLockInterface();

    for (const JPH::BodyID bodyId : impl_->debugBodyIdsScratch) {
        const JPH::BodyLockRead lock(lockInterface, bodyId);
        if (!lock.Succeeded()) {
            continue;
        }
        const JPH::Body& body = lock.GetBody();
        const JPH::Shape* shape = body.GetShape();
        if (!shape) {
            continue;
        }
        const Vec3 pos = FromJolt(body.GetPosition());
        const bool isHeightField = (shape->GetSubType() == JPH::EShapeSubType::HeightField);
        if (!isHeightField) {
            const JPH::AABox bounds = body.GetWorldSpaceBounds();
            const Vec3 center = FromJolt(bounds.GetCenter());
            const Vec3 ext = FromJolt(bounds.GetExtent());
            const float radius = Length(ext);
            const float dist = Length(center - cameraPos) - radius;
            if (dist > maxDistance && LengthSq(pos - cameraPos) > maxDistSq) {
                continue;
            }
        }
        EmitJoltShapeDebug(shape, pos, FromJolt(body.GetRotation()), {1.0f, 1.0f, 1.0f},
            FromJoltMotionType(body.GetMotionType()), FromJoltObjectLayer(body.GetObjectLayer()),
            body.IsActive(), false, cameraPos, outShapes);
    }

    for (const JPH::CharacterVirtual* ch : impl_->debugCharacters) {
        if (!ch) continue;
        const JPH::Shape* shape = ch->GetShape();
        if (!shape) continue;
        const Vec3 pos = FromJolt(ch->GetPosition());
        if (LengthSq(pos - cameraPos) <= maxDistSq) {
            EmitJoltShapeDebug(shape, pos, FromJolt(ch->GetRotation()), {1.0f, 1.0f, 1.0f},
                MotionType::Kinematic, ColliderLayer::CharacterOnly, true, true, cameraPos, outShapes);
        }
    }
}
#endif

} // namespace gck
