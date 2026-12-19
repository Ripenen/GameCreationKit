#pragma once

#include "Export.hpp"
#include "core/Math3D.hpp"
#include "core/ResourceHandle.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gck {

enum class AudioBus : std::uint8_t {
    Master = 0,
    Sfx,
    Vehicle,
    Ambience,
    Ui,
    Count,
};

struct AudioSettings {
    std::uint32_t sampleRate = 48000;
    std::uint32_t channels = 2;
    std::uint32_t maxVoices = 64;
    float masterVolume = 1.0f;
    bool allowNullDeviceFallback = true;
    bool normalizeClips = true;
    bool masterLimiterEnabled = true;
    float masterLimiterCeiling = 0.55f;
};

struct AudioClipOptions {
    bool stream = false;
};

struct AudioPlayDesc {
    AudioBus bus = AudioBus::Sfx;
    float volume = 1.0f;
    float pitch = 1.0f;
    bool looping = false;
    bool spatial = false;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float minDistance = 2.5f;
    float maxDistance = 90.0f;
    float rolloff = 1.0f;
    float dopplerFactor = 0.0f;
};

struct AudioListenerState {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
};

using AudioRenderCallback = void (*)(void* userData, float* outInterleaved,
    std::uint32_t frameCount, std::uint32_t channels) noexcept;

// RAII audio engine backed by miniaudio (PIMPL keeps miniaudio.h private to Audio.cpp).
// Provides asset clip caching, pre-allocated voice pooling, 3D spatialization, and mixer buses.
class Audio final {
public:
    GCK_ENGINE_API static std::unique_ptr<Audio> Create(const AudioSettings& settings = {});
    GCK_ENGINE_API ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    GCK_ENGINE_API bool HasOutputDevice() const noexcept;
    GCK_ENGINE_API std::uint32_t SampleRate() const noexcept;
    GCK_ENGINE_API std::uint32_t ActiveVoiceCount() const noexcept;
    GCK_ENGINE_API std::uint32_t LoadedClipCount() const noexcept;

    // Reclaims finished unmanaged one-shot voices; zero heap allocations.
    GCK_ENGINE_API void Update() noexcept;
    GCK_ENGINE_API void SetPaused(bool paused) noexcept;
    GCK_ENGINE_API void SetListener(const AudioListenerState& listener) noexcept;

    GCK_ENGINE_API void SetBusVolume(AudioBus bus, float volume) noexcept;
    GCK_ENGINE_API float BusVolume(AudioBus bus) const noexcept;
    GCK_ENGINE_API void SetBusMuted(AudioBus bus, bool muted) noexcept;
    GCK_ENGINE_API bool IsBusMuted(AudioBus bus) const noexcept;

    void SetMasterVolume(float volume) noexcept { SetBusVolume(AudioBus::Master, volume); }
    float MasterVolume() const noexcept { return BusVolume(AudioBus::Master); }
    void SetMuted(bool muted) noexcept { SetBusMuted(AudioBus::Master, muted); }
    bool IsMuted() const noexcept { return IsBusMuted(AudioBus::Master); }

    // Global per-clip base volume multiplier (0.0 .. 4.0, keyed by normalized asset path).
    // Applied on top of AudioPlayDesc::volume / SetVoiceVolume for all loaded and active voices.
    GCK_ENGINE_API void SetClipBaseVolume(std::string_view assetPath, float volume);
    GCK_ENGINE_API float ClipBaseVolume(std::string_view assetPath) const noexcept;
    GCK_ENGINE_API void ClearClipBaseVolumes() noexcept;

    // Real-time soft-knee master brickwall limiter applied after all buses before audio output.
    GCK_ENGINE_API void SetMasterLimiter(bool enabled, float ceiling = 0.55f) noexcept;
    GCK_ENGINE_API bool IsMasterLimiterEnabled() const noexcept;
    GCK_ENGINE_API float MasterLimiterCeiling() const noexcept;

    GCK_ENGINE_API AudioClipHandle LoadClip(std::string_view assetPath, const AudioClipOptions& options = {});
    GCK_ENGINE_API AudioClipHandle CreateClipFromPcm(std::span<const float> pcmSamples, std::uint32_t channels,
        std::uint32_t sampleRate);
    GCK_ENGINE_API bool UnloadClip(AudioClipHandle clip) noexcept;

    GCK_ENGINE_API void PlayOneShot(AudioClipHandle clip, const AudioPlayDesc& desc = {}) noexcept;
    GCK_ENGINE_API AudioVoiceHandle Play(AudioClipHandle clip, const AudioPlayDesc& desc = {}) noexcept;
    GCK_ENGINE_API AudioVoiceHandle PlayCustomStream(AudioRenderCallback callback, void* userData,
        std::uint32_t channels, const AudioPlayDesc& desc = {}) noexcept;

    GCK_ENGINE_API void StopVoice(AudioVoiceHandle voice) noexcept;
    GCK_ENGINE_API void PauseVoice(AudioVoiceHandle voice) noexcept;
    GCK_ENGINE_API void ResumeVoice(AudioVoiceHandle voice) noexcept;
    GCK_ENGINE_API void ReleaseVoice(AudioVoiceHandle voice) noexcept;
    GCK_ENGINE_API bool IsVoicePlaying(AudioVoiceHandle voice) const noexcept;

    GCK_ENGINE_API void SetVoiceVolume(AudioVoiceHandle voice, float volume) noexcept;
    GCK_ENGINE_API void SetVoicePitch(AudioVoiceHandle voice, float pitch) noexcept;
    GCK_ENGINE_API void SetVoiceLooping(AudioVoiceHandle voice, bool looping) noexcept;
    GCK_ENGINE_API void SetVoicePosition(AudioVoiceHandle voice, Vec3 position) noexcept;
    GCK_ENGINE_API void SetVoiceVelocity(AudioVoiceHandle voice, Vec3 velocity) noexcept;
    GCK_ENGINE_API void SetVoiceAttenuation(AudioVoiceHandle voice, float minDistance, float maxDistance,
        float rolloff = 1.0f) noexcept;

    GCK_ENGINE_API void StopAll(AudioBus bus = AudioBus::Master) noexcept;

private:
    struct Impl;
    explicit Audio(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

// Engine-internal mixed PCM tap used by McpVideoRecorder to mux game audio into MP4
// even when hardware speaker output is silenced via GCK_MUTE_AUDIO=1.
void BeginMcpAudioTap(std::uint32_t& outSampleRate, std::uint32_t& outChannels) noexcept;
void DrainMcpAudioTap(std::vector<std::int16_t>& outInterleavedPcm) noexcept;
void EndMcpAudioTap() noexcept;

} // namespace gck
