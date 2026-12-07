#include "mid/Particles.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gck {
namespace {

float Lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

ParticleColor LerpColor(const ParticleColor& a, const ParticleColor& b, float t) noexcept {
    return {
        Lerp(a.r, b.r, t),
        Lerp(a.g, b.g, t),
        Lerp(a.b, b.b, t),
        Lerp(a.a, b.a, t),
    };
}

} // namespace

ParticleSystem::ParticleSystem(std::size_t maxParticles, std::uint32_t seed)
    : maxParticles_(maxParticles), rngState_(seed ? seed : 0x5EED1234u) {
    particles_.reserve(maxParticles_);
    renderData_.reserve(maxParticles_);
}

float ParticleSystem::NextFloat01() noexcept {
    std::uint32_t x = rngState_;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    rngState_ = x;
    return static_cast<float>(x >> 8u) * (1.0f / 16777216.0f);
}

float ParticleSystem::NextSigned01() noexcept {
    return NextFloat01() * 2.0f - 1.0f;
}

float ParticleSystem::RangeFloat(float a, float b) noexcept {
    const float lo = std::min(a, b);
    const float hi = std::max(a, b);
    return lo + (hi - lo) * NextFloat01();
}

void ParticleSystem::Emit(const ParticleSpawnDesc& desc) {
    if (particles_.size() >= maxParticles_) {
        return;
    }

    const float lifetime = std::max(RangeFloat(desc.minLifetime, desc.maxLifetime), 0.01f);
    const float sizeOffset = desc.sizeJitter > 0.0f ? RangeFloat(-desc.sizeJitter, desc.sizeJitter) : 0.0f;

    particles_.push_back(Particle{
        .position = {
            desc.position.x + desc.positionJitter.x * NextSigned01(),
            desc.position.y + desc.positionJitter.y * NextSigned01(),
            desc.position.z + desc.positionJitter.z * NextSigned01(),
        },
        .velocity = {
            desc.velocity.x + desc.velocityJitter.x * NextSigned01(),
            desc.velocity.y + desc.velocityJitter.y * NextSigned01(),
            desc.velocity.z + desc.velocityJitter.z * NextSigned01(),
        },
        .acceleration = desc.acceleration,
        .drag = std::max(desc.drag, 0.0f),
        .age = 0.0f,
        .lifetime = lifetime,
        .startSize = std::max(desc.startSize + sizeOffset, 0.001f),
        .endSize = std::max(desc.endSize + sizeOffset, 0.0f),
        .rotation = RangeFloat(desc.minRotation, desc.maxRotation),
        .angularVelocity = RangeFloat(desc.minAngularVelocity, desc.maxAngularVelocity),
        .startColor = desc.startColor,
        .endColor = desc.endColor,
        .velocityStretch = std::max(desc.velocityStretch, 0.0f),
        .softness = std::max(desc.softness, 0.1f),
        .texture = desc.texture,
        .blendMode = desc.blendMode,
        .shape = desc.shape,
        .flipbookCols = std::max<std::uint8_t>(desc.flipbookCols, 1),
        .flipbookRows = std::max<std::uint8_t>(desc.flipbookRows, 1),
    });
}

void ParticleSystem::EmitBurst(const ParticleSpawnDesc& desc, std::uint32_t count) {
    const std::size_t available = maxParticles_ - particles_.size();
    const std::size_t toSpawn = std::min<std::size_t>(count, available);
    for (std::size_t i = 0; i < toSpawn; ++i) {
        Emit(desc);
    }
}

void ParticleSystem::Clear() noexcept {
    particles_.clear();
    renderData_.clear();
}

std::size_t ParticleSystem::AddEmitter(const ParticleEmitter& emitter) {
    emitters_.push_back(emitter);
    return emitters_.size() - 1;
}

void ParticleSystem::RemoveEmitter(std::size_t index) {
    if (index >= emitters_.size()) {
        throw std::out_of_range("ParticleEmitter index out of range");
    }
    emitters_.erase(emitters_.begin() + static_cast<std::ptrdiff_t>(index));
}

void ParticleSystem::ClearEmitters() noexcept {
    emitters_.clear();
}

void ParticleSystem::Update(float deltaTime) {
    const float dt = std::clamp(deltaTime, 0.0f, 0.1f);

    if (dt > 0.0f) {
        for (ParticleEmitter& emitter : emitters_) {
            if (!emitter.enabled || emitter.rate <= 0.0f) {
                continue;
            }
            emitter.accumulator += emitter.rate * dt;
            while (emitter.accumulator >= 1.0f) {
                if (particles_.size() >= maxParticles_) {
                    emitter.accumulator = std::fmod(emitter.accumulator, 1.0f);
                    break;
                }
                Emit(emitter.spawn);
                emitter.accumulator -= 1.0f;
            }
        }
    }

    std::size_t i = 0;
    while (i < particles_.size()) {
        Particle& p = particles_[i];
        p.age += dt;
        if (p.age >= p.lifetime) {
            particles_[i] = particles_.back();
            particles_.pop_back();
            continue;
        }

        if (dt > 0.0f) {
            p.velocity += p.acceleration * dt;
            if (p.drag > 0.0f) {
                p.velocity = p.velocity * std::max(0.0f, 1.0f - p.drag * dt);
            }
            p.position += p.velocity * dt;
            p.rotation += p.angularVelocity * dt;
        }
        ++i;
    }

    renderData_.resize(particles_.size());
    for (std::size_t idx = 0; idx < particles_.size(); ++idx) {
        const Particle& p = particles_[idx];
        const float t = std::clamp(p.age / p.lifetime, 0.0f, 1.0f);
        renderData_[idx] = ParticleRenderData{
            .position = p.position,
            .size = Lerp(p.startSize, p.endSize, t),
            .velocity = p.velocity,
            .rotation = p.rotation,
            .color = LerpColor(p.startColor, p.endColor, t),
            .velocityStretch = p.velocityStretch,
            .softness = p.softness,
            .normalizedAge = t,
            .texture = p.texture,
            .blendMode = p.blendMode,
            .shape = p.shape,
            .flipbookCols = p.flipbookCols,
            .flipbookRows = p.flipbookRows,
        };
    }
}

} // namespace gck
