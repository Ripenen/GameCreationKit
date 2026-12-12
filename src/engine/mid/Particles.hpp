#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gck {

enum class ParticleBlendMode : std::uint8_t {
    Alpha = 0,
    Additive = 1,
};

enum class ParticleShape : std::uint8_t {
    SoftDisc = 0,
    Spark = 1,
    Ring = 2,
    CloudPuff = 3,
};

struct ParticleColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

struct ParticleSpawnDesc {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 positionJitter{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 1.0f, 0.0f};
    Vec3 velocityJitter{0.5f, 0.5f, 0.5f};
    Vec3 acceleration{0.0f, 0.0f, 0.0f};
    float drag = 0.0f;

    float minLifetime = 0.6f;
    float maxLifetime = 1.2f;
    float startSize = 0.12f;
    float endSize = 0.0f;
    float sizeJitter = 0.0f;

    float minRotation = 0.0f;
    float maxRotation = 0.0f;
    float minAngularVelocity = 0.0f;
    float maxAngularVelocity = 0.0f;

    ParticleColor startColor{1.0f, 1.0f, 1.0f, 1.0f};
    ParticleColor endColor{1.0f, 1.0f, 1.0f, 0.0f};

    ParticleBlendMode blendMode = ParticleBlendMode::Additive;
    ParticleShape shape = ParticleShape::SoftDisc;
    float softness = 1.4f;
    float velocityStretch = 0.0f;

    TextureHandle texture{};
    std::uint8_t flipbookCols = 1;
    std::uint8_t flipbookRows = 1;
};

struct ParticleEmitter {
    ParticleSpawnDesc spawn{};
    float rate = 20.0f;
    bool enabled = true;
    float accumulator = 0.0f;
};

struct ParticleEmitterHandle {
    static constexpr std::uint32_t InvalidIndex = UINT32_MAX;
    std::uint32_t index = InvalidIndex;
    std::uint32_t generation = 0;

    constexpr bool IsValid() const noexcept { return index != InvalidIndex && generation != 0; }
    constexpr bool operator==(const ParticleEmitterHandle&) const noexcept = default;
};

struct ParticleRenderData {
    Vec3 position{0.0f, 0.0f, 0.0f};
    float size = 0.1f;
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float rotation = 0.0f;
    ParticleColor color{};
    float velocityStretch = 0.0f;
    float softness = 1.4f;
    float normalizedAge = 0.0f;
    TextureHandle texture{};
    ParticleBlendMode blendMode = ParticleBlendMode::Additive;
    ParticleShape shape = ParticleShape::SoftDisc;
    std::uint8_t flipbookCols = 1;
    std::uint8_t flipbookRows = 1;
};

// Pre-allocated dense CPU particle pool with O(1) swap-and-pop removal and zero hot-path allocations.
class ParticleSystem final {
public:
    GCK_ENGINE_API explicit ParticleSystem(std::size_t maxParticles = 4096, std::uint32_t seed = 0x5EED1234u);

    GCK_ENGINE_API void SetSeed(std::uint32_t seed) noexcept;
    GCK_ENGINE_API void Update(float deltaTime);
    GCK_ENGINE_API void Emit(const ParticleSpawnDesc& desc);
    GCK_ENGINE_API void EmitBurst(const ParticleSpawnDesc& desc, std::uint32_t count);
    GCK_ENGINE_API void Clear() noexcept;

    GCK_ENGINE_API ParticleEmitterHandle AddEmitter(const ParticleEmitter& emitter);
    GCK_ENGINE_API void RemoveEmitter(ParticleEmitterHandle handle) noexcept;
    GCK_ENGINE_API void ClearEmitters() noexcept;

    GCK_ENGINE_API ParticleEmitter* Emitter(ParticleEmitterHandle handle) noexcept;
    GCK_ENGINE_API const ParticleEmitter* Emitter(ParticleEmitterHandle handle) const noexcept;

    std::size_t ActiveCount() const noexcept { return particles_.size(); }
    std::size_t MaxParticles() const noexcept { return maxParticles_; }
    std::span<const ParticleRenderData> RenderData() const noexcept { return renderData_; }

private:
    struct Particle {
        Vec3 position{0.0f, 0.0f, 0.0f};
        Vec3 velocity{0.0f, 0.0f, 0.0f};
        Vec3 acceleration{0.0f, 0.0f, 0.0f};
        float drag = 0.0f;
        float age = 0.0f;
        float lifetime = 1.0f;
        float startSize = 0.1f;
        float endSize = 0.0f;
        float rotation = 0.0f;
        float angularVelocity = 0.0f;
        ParticleColor startColor{};
        ParticleColor endColor{};
        float velocityStretch = 0.0f;
        float softness = 1.4f;
        TextureHandle texture{};
        ParticleBlendMode blendMode = ParticleBlendMode::Additive;
        ParticleShape shape = ParticleShape::SoftDisc;
        std::uint8_t flipbookCols = 1;
        std::uint8_t flipbookRows = 1;
    };

    struct EmitterSlot {
        ParticleEmitter emitter{};
        std::uint32_t generation = 1;
        bool occupied = false;
    };

    float NextFloat01() noexcept;
    float NextSigned01() noexcept;
    float RangeFloat(float a, float b) noexcept;

    std::vector<Particle> particles_;
    std::vector<ParticleRenderData> renderData_;
    std::vector<EmitterSlot> emitters_;
    std::vector<std::uint32_t> freeEmitterSlots_;
    std::size_t maxParticles_ = 0;
    std::uint32_t rngState_ = 0x5EED1234u;
};

} // namespace gck
