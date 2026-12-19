#include "mid/Audio.hpp"

#include "core/AssetFormat.hpp"
#include "core/AssetPath.hpp"

#pragma warning(push, 0)
#include <miniaudio.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gck {
namespace {

constexpr std::size_t kBusCount = static_cast<std::size_t>(AudioBus::Count);
constexpr std::size_t kSubBusCount = kBusCount - 1u;

std::size_t BusIndex(AudioBus bus) noexcept {
    const auto idx = static_cast<std::size_t>(bus);
    return idx < kBusCount ? idx : 0u;
}

float ClampGain(float gain) noexcept {
    return std::clamp(gain, 0.0f, 4.0f);
}

float ClampPitch(float pitch) noexcept {
    return std::clamp(pitch, 0.05f, 8.0f);
}

constexpr float kTargetActiveRms = 0.15848932f;   // -16.0 dBFS
constexpr float kTargetPeakCeiling = 0.79432823f; // -2.0 dBFS

bool IsAudioEnvFlagSet(const char* name) noexcept {
    char* raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw) {
        return false;
    }
    const bool muted = (len > 1u) && (raw[0] != '0');
    std::free(raw);
    return muted;
}

bool IsAudioMutedByEnvironment() noexcept {
    return IsAudioEnvFlagSet("GCK_MUTE_AUDIO") || IsAudioEnvFlagSet("GCK_MCP_SILENT");
}

struct McpAudioTapState {
    std::atomic<bool> active{false};
    std::atomic<std::uint32_t> sampleRate{48000u};
    std::atomic<std::uint32_t> channels{2u};
    std::mutex mutex;
    std::vector<std::int16_t> pcm;
};

McpAudioTapState& GetAudioTap() noexcept {
    static McpAudioTapState tap;
    return tap;
}

void PushAudioTapFrames(const float* interleaved, std::uint32_t frames, std::uint32_t channels) noexcept {
    McpAudioTapState& tap = GetAudioTap();
    if (!tap.active.load(std::memory_order_acquire) || !interleaved || frames == 0u || channels == 0u) {
        return;
    }
    const std::size_t sampleCount = static_cast<std::size_t>(frames) * channels;
    const std::lock_guard<std::mutex> lock(tap.mutex);
    if (!tap.active.load(std::memory_order_relaxed)) {
        return;
    }
    // Cap buffered backlog at ~2 seconds of stereo 48kHz PCM to bound memory.
    constexpr std::size_t kMaxBufferedSamples = 48000u * 2u * 2u;
    if (tap.pcm.size() + sampleCount > kMaxBufferedSamples) {
        tap.pcm.clear();
    }
    const std::size_t offset = tap.pcm.size();
    tap.pcm.resize(offset + sampleCount);
    for (std::size_t i = 0; i < sampleCount; ++i) {
        const float clamped = std::clamp(interleaved[i], -1.0f, 1.0f);
        tap.pcm[offset + i] = static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
    }
}

void NormalizePcmBuffer(std::vector<float>& pcm) noexcept {
    if (pcm.empty()) {
        return;
    }
    float peak = 0.0f;
    for (float s : pcm) {
        peak = std::max(peak, std::abs(s));
    }
    if (peak < 1e-5f) {
        return;
    }

    const float activeThreshold = peak * 0.05f;
    double sumSqActive = 0.0;
    std::size_t activeCount = 0;
    double sumSqAll = 0.0;
    for (float s : pcm) {
        const double v = static_cast<double>(s);
        const double sq = v * v;
        sumSqAll += sq;
        if (std::abs(s) >= activeThreshold) {
            sumSqActive += sq;
            ++activeCount;
        }
    }

    const double meanSq = (activeCount > 0u)
        ? (sumSqActive / static_cast<double>(activeCount))
        : (sumSqAll / static_cast<double>(pcm.size()));
    const float activeRms = static_cast<float>(std::sqrt(std::max(meanSq, 1e-12)));
    const float gain = std::clamp(
        std::min(kTargetActiveRms / activeRms, kTargetPeakCeiling / peak), 0.25f, 4.0f);
    if (std::abs(gain - 1.0f) < 0.02f) {
        return;
    }
    for (float& s : pcm) {
        s *= gain;
    }
}

struct MasterLimiterNode {
    ma_node_base base{};
    ma_uint32 channels = 2;
    float gain = 1.0f;
    float releaseAlpha = 0.00023f;
    std::atomic<bool> enabled{true};
    std::atomic<float> ceiling{0.55f};
};

void MasterLimiterOnProcess(ma_node* pNode, const float** ppFramesIn, ma_uint32* pFrameCountIn,
    float** ppFramesOut, ma_uint32* pFrameCountOut) noexcept {
    auto* node = static_cast<MasterLimiterNode*>(pNode);
    const ma_uint32 outFrames = pFrameCountOut ? *pFrameCountOut : 0u;
    if (!node || !ppFramesOut || !ppFramesOut[0] || outFrames == 0u) {
        return;
    }

    const ma_uint32 ch = std::max<ma_uint32>(node->channels, 1u);
    const ma_uint32 inFrames = (ppFramesIn && ppFramesIn[0] && pFrameCountIn) ? *pFrameCountIn : 0u;
    const ma_uint32 processFrames = std::min(inFrames, outFrames);
    float* dst = ppFramesOut[0];

    if (!node->enabled.load(std::memory_order_relaxed)) {
        if (processFrames > 0u) {
            std::memcpy(dst, ppFramesIn[0], static_cast<std::size_t>(processFrames) * ch * sizeof(float));
        }
        if (processFrames < outFrames) {
            std::memset(dst + static_cast<std::size_t>(processFrames) * ch, 0,
                static_cast<std::size_t>(outFrames - processFrames) * ch * sizeof(float));
        }
        node->gain = 1.0f;
        return;
    }

    const float ceiling = std::clamp(node->ceiling.load(std::memory_order_relaxed), 0.05f, 1.0f);
    const float kneeStart = ceiling * 0.82f;
    const float kneeWidth = std::max(ceiling - kneeStart, 1e-4f);
    const float relAlpha = node->releaseAlpha;
    float gain = node->gain;

    const float* src = (processFrames > 0u) ? ppFramesIn[0] : nullptr;
    for (ma_uint32 f = 0; f < processFrames; ++f) {
        const std::size_t baseIdx = static_cast<std::size_t>(f) * ch;
        float framePeak = 0.0f;
        for (ma_uint32 c = 0; c < ch; ++c) {
            framePeak = std::max(framePeak, std::abs(src[baseIdx + c]));
        }

        float targetGain = 1.0f;
        if (framePeak > kneeStart) {
            const float excess = (framePeak - kneeStart) / kneeWidth;
            const float compressed = kneeStart + kneeWidth * std::tanh(excess);
            targetGain = compressed / framePeak;
        }

        if (targetGain < gain) {
            gain = targetGain;
        } else {
            gain += (targetGain - gain) * relAlpha;
        }

        for (ma_uint32 c = 0; c < ch; ++c) {
            dst[baseIdx + c] = std::clamp(src[baseIdx + c] * gain, -ceiling, ceiling);
        }
    }

    if (processFrames < outFrames) {
        std::memset(dst + static_cast<std::size_t>(processFrames) * ch, 0,
            static_cast<std::size_t>(outFrames - processFrames) * ch * sizeof(float));
        for (ma_uint32 f = processFrames; f < outFrames; ++f) {
            gain += (1.0f - gain) * relAlpha;
        }
    }

    node->gain = gain;
    PushAudioTapFrames(dst, outFrames, ch);
}

const ma_node_vtable kMasterLimiterVtable{
    &MasterLimiterOnProcess,
    nullptr,
    1,
    1,
    0,
};

std::string NormalizeClipVolumeKey(std::string_view assetPath) {
    std::string key = NormalizeAssetPath(assetPath);
    for (char& ch : key) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return key;
}

struct ScopedDecoder {
    ma_decoder decoder{};
    bool initialized = false;

    ScopedDecoder() = default;
    ~ScopedDecoder() {
        if (initialized) {
            ma_decoder_uninit(&decoder);
        }
    }

    ScopedDecoder(const ScopedDecoder&) = delete;
    ScopedDecoder& operator=(const ScopedDecoder&) = delete;
};

struct ClipSlot {
    std::uint32_t generation = 1;
    std::uint32_t refCount = 0;
    bool occupied = false;
    bool stream = false;
    std::uint32_t channels = 0;
    ma_uint64 frameCount = 0;
    float baseVolume = 1.0f;
    std::vector<float> pcmData;
    std::wstring filePath;
    std::wstring cacheKey;
    std::string volumeKey;
};

constexpr std::uint32_t kCustomStreamStoppingBit = 0x80000000u;

struct CustomStreamDataSource {
    ma_data_source_base base{};
    AudioRenderCallback callback = nullptr;
    void* userData = nullptr;
    std::uint32_t channels = 1;
    std::uint32_t sampleRate = 48000;
    std::atomic<std::uint32_t> state{0};
};

ma_result CustomStreamOnRead(ma_data_source* pDataSource, void* pFramesOut, ma_uint64 frameCount,
    ma_uint64* pFramesRead) noexcept {
    auto* src = static_cast<CustomStreamDataSource*>(pDataSource);
    if (pFramesRead) {
        *pFramesRead = 0;
    }
    if (!src || frameCount == 0) {
        return MA_SUCCESS;
    }

    std::uint32_t expected = src->state.load(std::memory_order_relaxed);
    bool entered = false;
    while ((expected & kCustomStreamStoppingBit) == 0u) {
        if (src->state.compare_exchange_weak(expected, expected + 1u,
                std::memory_order_acquire, std::memory_order_relaxed)) {
            entered = true;
            break;
        }
    }

    if (entered && src->callback) {
        if (pFramesOut) {
            src->callback(src->userData, static_cast<float*>(pFramesOut),
                static_cast<std::uint32_t>(frameCount), src->channels);
        }
    } else if (pFramesOut) {
        std::memset(pFramesOut, 0, static_cast<std::size_t>(frameCount) * src->channels * sizeof(float));
    }

    if (entered) {
        src->state.fetch_sub(1u, std::memory_order_release);
    }
    if (pFramesRead) {
        *pFramesRead = frameCount;
    }
    return MA_SUCCESS;
}

ma_result CustomStreamOnSeek(ma_data_source* /*pDataSource*/, ma_uint64 /*frameIndex*/) noexcept {
    return MA_SUCCESS;
}

ma_result CustomStreamOnGetDataFormat(ma_data_source* pDataSource, ma_format* pFormat, ma_uint32* pChannels,
    ma_uint32* pSampleRate, ma_channel* pChannelMap, size_t channelMapCap) noexcept {
    const auto* src = static_cast<const CustomStreamDataSource*>(pDataSource);
    if (!src) {
        return MA_INVALID_ARGS;
    }
    if (pFormat) {
        *pFormat = ma_format_f32;
    }
    if (pChannels) {
        *pChannels = src->channels;
    }
    if (pSampleRate) {
        *pSampleRate = src->sampleRate;
    }
    if (pChannelMap) {
        ma_channel_map_init_standard(ma_standard_channel_map_default, pChannelMap, channelMapCap, src->channels);
    }
    return MA_SUCCESS;
}

ma_result CustomStreamOnGetCursor(ma_data_source* /*pDataSource*/, ma_uint64* pCursor) noexcept {
    if (pCursor) {
        *pCursor = 0;
    }
    return MA_SUCCESS;
}

ma_result CustomStreamOnGetLength(ma_data_source* /*pDataSource*/, ma_uint64* /*pLength*/) noexcept {
    return MA_NOT_IMPLEMENTED;
}

ma_result CustomStreamOnSetLooping(ma_data_source* /*pDataSource*/, ma_bool32 /*isLooping*/) noexcept {
    return MA_SUCCESS;
}

const ma_data_source_vtable kCustomStreamVtable{
    &CustomStreamOnRead,
    &CustomStreamOnSeek,
    &CustomStreamOnGetDataFormat,
    &CustomStreamOnGetCursor,
    &CustomStreamOnGetLength,
    &CustomStreamOnSetLooping,
    0,
};

// Non-movable C structs (ma_sound / ma_audio_buffer_ref / CustomStreamDataSource) live in a fixed-size array allocated once.
struct VoiceSlot {
    std::uint32_t generation = 1;
    bool inUse = false;
    bool managed = false;
    bool usesBufferRef = false;
    bool usesCustomStream = false;
    std::uint32_t clipIndex = AudioClipHandle::Invalid;
    AudioBus bus = AudioBus::Sfx;
    std::uint64_t startSeq = 0;
    float requestedVolume = 1.0f;
    ma_audio_buffer_ref bufferRef{};
    CustomStreamDataSource customStream{};
    ma_sound sound{};
};

} // namespace

struct Audio::Impl {
    ma_engine engine{};
    bool engineInitialized = false;
    bool hasOutputDevice = false;
    std::jthread nullDevicePumpThread;
    bool normalizeClips = true;
    std::uint32_t sampleRate = 48000;

    MasterLimiterNode masterLimiter{};
    bool masterLimiterInitialized = false;
    ma_sound_group masterGroup{};
    bool masterGroupInitialized = false;

    std::array<ma_sound_group, kSubBusCount> subGroups{};
    std::array<bool, kSubBusCount> subGroupInitialized{};
    std::array<float, kBusCount> busVolumes{};
    std::array<bool, kBusCount> busMuted{};

    std::vector<ClipSlot> clips;
    std::vector<std::uint32_t> freeClipSlots;
    std::unordered_map<std::wstring, std::uint32_t> clipCache;
    std::unordered_map<std::string, float> clipBaseVolumes;
    std::uint32_t loadedClipCount = 0;

    std::unique_ptr<VoiceSlot[]> voices;
    std::uint32_t voiceCapacity = 0;
    std::uint64_t nextStartSeq = 1;

    explicit Impl(const AudioSettings& settings) {
        busVolumes.fill(1.0f);
        busMuted.fill(false);

        const std::uint32_t channels = std::clamp(settings.channels, 1u, 2u);
        sampleRate = std::max(settings.sampleRate, 8000u);
        voiceCapacity = std::clamp(settings.maxVoices, 8u, 256u);
        normalizeClips = settings.normalizeClips;
        masterLimiter.enabled.store(settings.masterLimiterEnabled, std::memory_order_relaxed);
        masterLimiter.ceiling.store(
            std::clamp(settings.masterLimiterCeiling, 0.05f, 1.0f), std::memory_order_relaxed);

        ma_engine_config cfg = ma_engine_config_init();
        cfg.channels = channels;
        cfg.sampleRate = sampleRate;
        cfg.listenerCount = 1;

        const bool envMuted = IsAudioMutedByEnvironment();
        if (envMuted) {
            cfg.noDevice = MA_TRUE;
            const ma_result res = ma_engine_init(&cfg, &engine);
            if (res != MA_SUCCESS) {
                throw std::runtime_error("Failed to initialize miniaudio null-device engine");
            }
            engineInitialized = true;
            hasOutputDevice = false;
        } else {
            ma_result res = ma_engine_init(&cfg, &engine);
            if (res == MA_SUCCESS) {
                engineInitialized = true;
                hasOutputDevice = true;
            } else if (settings.allowNullDeviceFallback) {
                cfg.noDevice = MA_TRUE;
                res = ma_engine_init(&cfg, &engine);
                if (res != MA_SUCCESS) {
                    throw std::runtime_error("Failed to initialize miniaudio engine (including null-device fallback)");
                }
                engineInitialized = true;
                hasOutputDevice = false;
            } else {
                throw std::runtime_error("Failed to initialize miniaudio output device");
            }
        }

        try {
            const ma_uint32 engChannels = std::max<ma_uint32>(ma_engine_get_channels(&engine), 1u);
            const ma_uint32 engRate = std::max<ma_uint32>(ma_engine_get_sample_rate(&engine), 8000u);
            sampleRate = engRate;
            masterLimiter.channels = engChannels;
            masterLimiter.releaseAlpha = 1.0f - std::exp(-1.0f / (0.090f * static_cast<float>(engRate)));

            ma_node_config limiterCfg = ma_node_config_init();
            limiterCfg.vtable = &kMasterLimiterVtable;
            limiterCfg.pInputChannels = &engChannels;
            limiterCfg.pOutputChannels = &engChannels;

            if (ma_node_init(ma_engine_get_node_graph(&engine), &limiterCfg, nullptr, &masterLimiter.base) != MA_SUCCESS) {
                throw std::runtime_error("Failed to initialize miniaudio master limiter node");
            }
            masterLimiterInitialized = true;
            if (ma_node_attach_output_bus(&masterLimiter.base, 0, ma_engine_get_endpoint(&engine), 0) != MA_SUCCESS) {
                throw std::runtime_error("Failed to attach miniaudio master limiter node");
            }

            if (ma_sound_group_init(&engine, 0, nullptr, &masterGroup) != MA_SUCCESS) {
                throw std::runtime_error("Failed to initialize miniaudio master sound group");
            }
            masterGroupInitialized = true;
            if (ma_node_attach_output_bus(&masterGroup, 0, &masterLimiter.base, 0) != MA_SUCCESS) {
                throw std::runtime_error("Failed to route master sound group through limiter");
            }

            for (std::size_t i = 0; i < kSubBusCount; ++i) {
                if (ma_sound_group_init(&engine, 0, &masterGroup, &subGroups[i]) != MA_SUCCESS) {
                    throw std::runtime_error("Failed to initialize miniaudio sound group");
                }
                subGroupInitialized[i] = true;
            }
            voices = std::make_unique<VoiceSlot[]>(voiceCapacity);
        } catch (...) {
            Shutdown();
            throw;
        }

        ma_engine_listener_set_world_up(&engine, 0, 0.0f, 1.0f, 0.0f);
        ma_engine_listener_set_direction(&engine, 0, 0.0f, 0.0f, -1.0f);
        ma_engine_listener_set_position(&engine, 0, 0.0f, 0.0f, 0.0f);

        busVolumes[0] = ClampGain(settings.masterVolume);
        ApplyBusGain(AudioBus::Master);

        GetAudioTap().sampleRate.store(sampleRate, std::memory_order_relaxed);
        GetAudioTap().channels.store(masterLimiter.channels, std::memory_order_relaxed);

        // When running on the null device (e.g. GCK_MUTE_AUDIO=1), pump the miniaudio graph
        // in real time without opening any speaker device so mixed PCM can be captured into video.
        if (!hasOutputDevice && engineInitialized) {
            const std::uint32_t pumpRate = sampleRate;
            const std::uint32_t pumpCh = std::max<std::uint32_t>(masterLimiter.channels, 1u);
            nullDevicePumpThread = std::jthread([this, pumpRate, pumpCh](std::stop_token stop) {
                constexpr std::uint32_t kChunkFrames = 480u;
                std::vector<float> discardBuf(static_cast<std::size_t>(kChunkFrames) * pumpCh, 0.0f);
                const auto chunkPeriod = std::chrono::microseconds(
                    (static_cast<long long>(kChunkFrames) * 1'000'000LL) / std::max<long long>(pumpRate, 8000LL));
                auto nextTick = std::chrono::steady_clock::now();
                while (!stop.stop_requested()) {
                    ma_engine_read_pcm_frames(&engine, discardBuf.data(), kChunkFrames, nullptr);
                    nextTick += chunkPeriod;
                    const auto now = std::chrono::steady_clock::now();
                    if (nextTick < now) {
                        nextTick = now;
                    }
                    std::this_thread::sleep_until(nextTick);
                }
            });
        }
    }

    ~Impl() {
        Shutdown();
    }

    void Shutdown() noexcept {
        if (nullDevicePumpThread.joinable()) {
            nullDevicePumpThread.request_stop();
            nullDevicePumpThread.join();
        }
        if (engineInitialized) {
            ma_engine_stop(&engine);
        }
        if (voices) {
            for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
                ReleaseVoiceSlot(voices[i]);
            }
        }
        for (std::size_t i = 0; i < kSubBusCount; ++i) {
            if (subGroupInitialized[i]) {
                ma_sound_group_uninit(&subGroups[i]);
                subGroupInitialized[i] = false;
            }
        }
        if (masterGroupInitialized) {
            ma_sound_group_uninit(&masterGroup);
            masterGroupInitialized = false;
        }
        if (masterLimiterInitialized) {
            ma_node_uninit(&masterLimiter.base, nullptr);
            masterLimiterInitialized = false;
        }
        if (engineInitialized) {
            ma_engine_uninit(&engine);
            engineInitialized = false;
        }
        // Safe to free decoded PCM data only after ma_engine_uninit stops and joins the audio thread.
        clips.clear();
        freeClipSlots.clear();
        clipCache.clear();
        clipBaseVolumes.clear();
        loadedClipCount = 0;
    }

    ma_sound_group* ResolveTargetGroup(AudioBus bus) noexcept {
        if (bus == AudioBus::Master) {
            return masterGroupInitialized ? &masterGroup : nullptr;
        }
        const std::size_t subIdx = BusIndex(bus) - 1u;
        return (subIdx < kSubBusCount && subGroupInitialized[subIdx]) ? &subGroups[subIdx] : nullptr;
    }

    void ApplyBusGain(AudioBus bus) noexcept {
        if (!engineInitialized) {
            return;
        }
        const std::size_t idx = BusIndex(bus);
        const float effectiveGain = busMuted[idx] ? 0.0f : busVolumes[idx];
        if (ma_sound_group* group = ResolveTargetGroup(bus)) {
            ma_sound_group_set_volume(group, effectiveGain);
        }
    }

    float LookupClipBaseVolume(const std::string& key) const noexcept {
        if (key.empty()) {
            return 1.0f;
        }
        if (const auto it = clipBaseVolumes.find(key); it != clipBaseVolumes.end()) {
            return it->second;
        }
        return 1.0f;
    }

    void ApplyClipVolumeToActiveVoices(std::uint32_t clipIndex, float clipBaseVolume) noexcept {
        if (!voices) {
            return;
        }
        for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
            VoiceSlot& v = voices[i];
            if (v.inUse && !v.usesCustomStream && v.clipIndex == clipIndex) {
                ma_sound_set_volume(&v.sound, ClampGain(v.requestedVolume * clipBaseVolume));
            }
        }
    }

    void ReleaseVoiceSlot(VoiceSlot& slot) noexcept {
        if (!slot.inUse) {
            return;
        }
        if (slot.usesCustomStream) {
            slot.customStream.state.fetch_or(kCustomStreamStoppingBit, std::memory_order_acq_rel);
            while ((slot.customStream.state.load(std::memory_order_acquire) & ~kCustomStreamStoppingBit) != 0u) {
                std::this_thread::yield();
            }
        }
        ma_sound_stop(&slot.sound);
        ma_sound_uninit(&slot.sound);
        if (slot.usesBufferRef) {
            ma_audio_buffer_ref_uninit(&slot.bufferRef);
            slot.usesBufferRef = false;
        }
        if (slot.usesCustomStream) {
            ma_data_source_uninit(&slot.customStream.base);
            slot.customStream.callback = nullptr;
            slot.customStream.userData = nullptr;
            slot.usesCustomStream = false;
        }
        slot.inUse = false;
        slot.managed = false;
        slot.clipIndex = AudioClipHandle::Invalid;
        slot.bus = AudioBus::Sfx;
        slot.startSeq = 0;
        slot.requestedVolume = 1.0f;
        ++slot.generation;
        if (slot.generation == 0) {
            slot.generation = 1;
        }
    }

    static bool IsSlotFinished(const VoiceSlot& slot) noexcept {
        return ma_sound_at_end(&slot.sound) != MA_FALSE || ma_sound_is_playing(&slot.sound) == MA_FALSE;
    }

    void ReclaimFinishedUnmanagedVoices() noexcept {
        for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
            VoiceSlot& slot = voices[i];
            if (slot.inUse && !slot.managed && IsSlotFinished(slot)) {
                ReleaseVoiceSlot(slot);
            }
        }
    }

    std::uint32_t AcquireVoiceSlot() noexcept {
        for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
            if (!voices[i].inUse) {
                return i;
            }
        }

        ReclaimFinishedUnmanagedVoices();
        for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
            if (!voices[i].inUse) {
                return i;
            }
        }

        // Pool exhausted: evict the oldest unmanaged one-shot voice; never steal a managed voice.
        std::uint32_t oldestIdx = AudioVoiceHandle::Invalid;
        std::uint64_t oldestSeq = std::numeric_limits<std::uint64_t>::max();
        for (std::uint32_t i = 0; i < voiceCapacity; ++i) {
            const VoiceSlot& slot = voices[i];
            if (slot.inUse && !slot.managed && slot.startSeq < oldestSeq) {
                oldestSeq = slot.startSeq;
                oldestIdx = i;
            }
        }
        if (oldestIdx != AudioVoiceHandle::Invalid) {
            ReleaseVoiceSlot(voices[oldestIdx]);
        }
        return oldestIdx;
    }

    const ClipSlot* ResolveClip(AudioClipHandle handle) const noexcept {
        if (!handle.IsValid() || handle.index >= clips.size()) {
            return nullptr;
        }
        const ClipSlot& slot = clips[handle.index];
        return (slot.occupied && slot.generation == handle.generation) ? &slot : nullptr;
    }

    VoiceSlot* ResolveVoice(AudioVoiceHandle handle) noexcept {
        if (!handle.IsValid() || handle.index >= voiceCapacity) {
            return nullptr;
        }
        VoiceSlot& slot = voices[handle.index];
        return (slot.inUse && slot.generation == handle.generation) ? &slot : nullptr;
    }

    const VoiceSlot* ResolveVoice(AudioVoiceHandle handle) const noexcept {
        if (!handle.IsValid() || handle.index >= voiceCapacity) {
            return nullptr;
        }
        const VoiceSlot& slot = voices[handle.index];
        return (slot.inUse && slot.generation == handle.generation) ? &slot : nullptr;
    }

    static void ConfigureSpatial(ma_sound& sound, const AudioPlayDesc& desc) noexcept {
        if (!desc.spatial) {
            return;
        }
        const float minDist = std::max(desc.minDistance, 0.05f);
        const float maxDist = std::max(desc.maxDistance, minDist + 0.05f);
        ma_sound_set_attenuation_model(&sound, ma_attenuation_model_inverse);
        ma_sound_set_min_distance(&sound, minDist);
        ma_sound_set_max_distance(&sound, maxDist);
        ma_sound_set_rolloff(&sound, std::max(desc.rolloff, 0.0f));
        ma_sound_set_doppler_factor(&sound, std::max(desc.dopplerFactor, 0.0f));
        ma_sound_set_position(&sound, desc.position.x, desc.position.y, desc.position.z);
        ma_sound_set_velocity(&sound, desc.velocity.x, desc.velocity.y, desc.velocity.z);
    }

    AudioVoiceHandle StartVoice(AudioClipHandle clipHandle, const AudioPlayDesc& desc, bool managed) noexcept {
        if (!engineInitialized) {
            return {};
        }
        const ClipSlot* clip = ResolveClip(clipHandle);
        if (!clip) {
            return {};
        }

        const std::uint32_t voiceIdx = AcquireVoiceSlot();
        if (voiceIdx == AudioVoiceHandle::Invalid) {
            return {};
        }

        VoiceSlot& slot = voices[voiceIdx];
        ma_uint32 flags = desc.spatial ? 0u : MA_SOUND_FLAG_NO_SPATIALIZATION;
        ma_sound_group* targetGroup = ResolveTargetGroup(desc.bus);

        ma_result initRes = MA_ERROR;
        if (clip->stream) {
            initRes = ma_sound_init_from_file_w(
                &engine, clip->filePath.c_str(), flags | MA_SOUND_FLAG_STREAM, targetGroup, nullptr, &slot.sound);
            slot.usesBufferRef = false;
        } else {
            if (ma_audio_buffer_ref_init(ma_format_f32, clip->channels, clip->pcmData.data(),
                    clip->frameCount, &slot.bufferRef) != MA_SUCCESS) {
                return {};
            }
            slot.usesBufferRef = true;
            initRes = ma_sound_init_from_data_source(
                &engine, &slot.bufferRef, flags, targetGroup, &slot.sound);
            if (initRes != MA_SUCCESS) {
                ma_audio_buffer_ref_uninit(&slot.bufferRef);
                slot.usesBufferRef = false;
                return {};
            }
        }

        if (initRes != MA_SUCCESS) {
            return {};
        }

        slot.inUse = true;
        slot.managed = managed;
        slot.clipIndex = clipHandle.index;
        slot.bus = desc.bus;
        slot.startSeq = nextStartSeq++;
        slot.requestedVolume = desc.volume;

        ma_sound_set_volume(&slot.sound, ClampGain(desc.volume * clip->baseVolume));
        ma_sound_set_pitch(&slot.sound, ClampPitch(desc.pitch));
        ma_sound_set_looping(&slot.sound, desc.looping ? MA_TRUE : MA_FALSE);
        ConfigureSpatial(slot.sound, desc);

        if (ma_sound_start(&slot.sound) != MA_SUCCESS) {
            ReleaseVoiceSlot(slot);
            return {};
        }

        return AudioVoiceHandle{voiceIdx, slot.generation};
    }

    AudioVoiceHandle StartCustomStream(AudioRenderCallback callback, void* userData, std::uint32_t channels,
        const AudioPlayDesc& desc) noexcept {
        if (!engineInitialized || !callback) {
            return {};
        }
        const std::uint32_t clampedChannels = std::clamp(channels, 1u, 2u);
        const std::uint32_t voiceIdx = AcquireVoiceSlot();
        if (voiceIdx == AudioVoiceHandle::Invalid) {
            return {};
        }

        VoiceSlot& slot = voices[voiceIdx];
        slot.customStream.callback = callback;
        slot.customStream.userData = userData;
        slot.customStream.channels = clampedChannels;
        slot.customStream.sampleRate = sampleRate;
        slot.customStream.state.store(0u, std::memory_order_release);

        ma_data_source_config dsCfg = ma_data_source_config_init();
        dsCfg.vtable = &kCustomStreamVtable;
        if (ma_data_source_init(&dsCfg, &slot.customStream.base) != MA_SUCCESS) {
            slot.customStream.callback = nullptr;
            slot.customStream.userData = nullptr;
            return {};
        }

        const ma_uint32 flags = desc.spatial ? 0u : MA_SOUND_FLAG_NO_SPATIALIZATION;
        ma_sound_group* targetGroup = ResolveTargetGroup(desc.bus);
        if (ma_sound_init_from_data_source(&engine, &slot.customStream.base, flags, targetGroup, &slot.sound) != MA_SUCCESS) {
            ma_data_source_uninit(&slot.customStream.base);
            slot.customStream.callback = nullptr;
            slot.customStream.userData = nullptr;
            return {};
        }

        slot.usesBufferRef = false;
        slot.usesCustomStream = true;
        slot.inUse = true;
        slot.managed = true;
        slot.clipIndex = AudioClipHandle::Invalid;
        slot.bus = desc.bus;
        slot.startSeq = nextStartSeq++;
        slot.requestedVolume = desc.volume;

        ma_sound_set_volume(&slot.sound, ClampGain(desc.volume));
        ma_sound_set_pitch(&slot.sound, ClampPitch(desc.pitch));
        ma_sound_set_looping(&slot.sound, MA_FALSE);
        ConfigureSpatial(slot.sound, desc);

        if (ma_sound_start(&slot.sound) != MA_SUCCESS) {
            ReleaseVoiceSlot(slot);
            return {};
        }

        return AudioVoiceHandle{voiceIdx, slot.generation};
    }
};

Audio::Audio(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Audio::~Audio() = default;

std::unique_ptr<Audio> Audio::Create(const AudioSettings& settings) {
    return std::unique_ptr<Audio>(new Audio(std::make_unique<Impl>(settings)));
}

bool Audio::HasOutputDevice() const noexcept {
    return impl_ && impl_->hasOutputDevice;
}

std::uint32_t Audio::SampleRate() const noexcept {
    return impl_ ? impl_->sampleRate : 0u;
}

std::uint32_t Audio::ActiveVoiceCount() const noexcept {
    if (!impl_ || !impl_->voices) {
        return 0;
    }
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < impl_->voiceCapacity; ++i) {
        const VoiceSlot& slot = impl_->voices[i];
        if (slot.inUse && ma_sound_is_playing(&slot.sound) != MA_FALSE) {
            ++count;
        }
    }
    return count;
}

std::uint32_t Audio::LoadedClipCount() const noexcept {
    return impl_ ? impl_->loadedClipCount : 0;
}

void Audio::Update() noexcept {
    if (impl_ && impl_->voices) {
        impl_->ReclaimFinishedUnmanagedVoices();
    }
}

void Audio::SetPaused(bool paused) noexcept {
    if (!impl_ || !impl_->masterGroupInitialized) {
        return;
    }
    // Stop pulling samples from all buses without changing individual voice states.
    if (paused) {
        ma_sound_group_stop(&impl_->masterGroup);
    } else {
        ma_sound_group_start(&impl_->masterGroup);
    }
}

void Audio::SetListener(const AudioListenerState& listener) noexcept {
    if (!impl_ || !impl_->engineInitialized) {
        return;
    }
    const Vec3 fwd = Normalize(listener.forward, {0.0f, 0.0f, -1.0f});
    const Vec3 up = Normalize(listener.up, {0.0f, 1.0f, 0.0f});
    ma_engine_listener_set_position(&impl_->engine, 0, listener.position.x, listener.position.y, listener.position.z);
    ma_engine_listener_set_direction(&impl_->engine, 0, fwd.x, fwd.y, fwd.z);
    ma_engine_listener_set_world_up(&impl_->engine, 0, up.x, up.y, up.z);
    ma_engine_listener_set_velocity(&impl_->engine, 0, listener.velocity.x, listener.velocity.y, listener.velocity.z);
}

void Audio::SetBusVolume(AudioBus bus, float volume) noexcept {
    if (!impl_) {
        return;
    }
    impl_->busVolumes[BusIndex(bus)] = ClampGain(volume);
    impl_->ApplyBusGain(bus);
}

float Audio::BusVolume(AudioBus bus) const noexcept {
    return impl_ ? impl_->busVolumes[BusIndex(bus)] : 0.0f;
}

void Audio::SetBusMuted(AudioBus bus, bool muted) noexcept {
    if (!impl_) {
        return;
    }
    impl_->busMuted[BusIndex(bus)] = muted;
    impl_->ApplyBusGain(bus);
}

bool Audio::IsBusMuted(AudioBus bus) const noexcept {
    return impl_ ? impl_->busMuted[BusIndex(bus)] : false;
}

void Audio::SetClipBaseVolume(std::string_view assetPath, float volume) {
    if (!impl_) {
        return;
    }
    std::string key = NormalizeClipVolumeKey(assetPath);
    if (key.empty()) {
        return;
    }
    const float clamped = ClampGain(volume);
    impl_->clipBaseVolumes[key] = clamped;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(impl_->clips.size()); ++i) {
        ClipSlot& slot = impl_->clips[i];
        if (slot.occupied && slot.volumeKey == key) {
            slot.baseVolume = clamped;
            impl_->ApplyClipVolumeToActiveVoices(i, clamped);
        }
    }
}

float Audio::ClipBaseVolume(std::string_view assetPath) const noexcept {
    if (!impl_) {
        return 1.0f;
    }
    try {
        return impl_->LookupClipBaseVolume(NormalizeClipVolumeKey(assetPath));
    } catch (...) {
        return 1.0f;
    }
}

void Audio::ClearClipBaseVolumes() noexcept {
    if (!impl_) {
        return;
    }
    impl_->clipBaseVolumes.clear();
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(impl_->clips.size()); ++i) {
        ClipSlot& slot = impl_->clips[i];
        if (slot.occupied && slot.baseVolume != 1.0f) {
            slot.baseVolume = 1.0f;
            impl_->ApplyClipVolumeToActiveVoices(i, 1.0f);
        }
    }
}

void Audio::SetMasterLimiter(bool enabled, float ceiling) noexcept {
    if (!impl_) {
        return;
    }
    impl_->masterLimiter.enabled.store(enabled, std::memory_order_relaxed);
    impl_->masterLimiter.ceiling.store(std::clamp(ceiling, 0.05f, 1.0f), std::memory_order_relaxed);
}

bool Audio::IsMasterLimiterEnabled() const noexcept {
    return impl_ && impl_->masterLimiter.enabled.load(std::memory_order_relaxed);
}

float Audio::MasterLimiterCeiling() const noexcept {
    return impl_ ? impl_->masterLimiter.ceiling.load(std::memory_order_relaxed) : 0.55f;
}

AudioClipHandle Audio::LoadClip(std::string_view assetPath, const AudioClipOptions& options) {
    const std::string normalizedPath = NormalizeAssetPath(assetPath);
    if (normalizedPath.empty()) {
        throw std::invalid_argument("Audio clip path must not be empty");
    }

    std::wstring cacheKey = std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(normalizedPath.data()), normalizedPath.size())).wstring();
    cacheKey += options.stream ? L"|S" : L"|M";

    if (const auto it = impl_->clipCache.find(cacheKey); it != impl_->clipCache.end()) {
        ClipSlot& existing = impl_->clips[it->second];
        ++existing.refCount;
        return AudioClipHandle{it->second, existing.generation};
    }

    ClipSlot newSlot{};
    newSlot.occupied = true;
    newSlot.refCount = 1;
    newSlot.cacheKey = cacheKey;
    newSlot.volumeKey = NormalizeClipVolumeKey(normalizedPath);
    newSlot.baseVolume = impl_->LookupClipBaseVolume(newSlot.volumeKey);

    bool streamFromFile = false;
    if (options.stream) {
        if (const auto loosePath = TryResolveLooseAssetPath(assetPath)) {
            newSlot.filePath = loosePath->lexically_normal().wstring();
            ScopedDecoder probe;
            if (ma_decoder_init_file_w(newSlot.filePath.c_str(), nullptr, &probe.decoder) != MA_SUCCESS) {
                throw std::runtime_error("Failed to open streaming audio clip: " + std::string(assetPath));
            }
            probe.initialized = true;
            newSlot.channels = probe.decoder.outputChannels;
            newSlot.stream = true;
            streamFromFile = true;
        }
    }

    if (!streamFromFile) {
        newSlot.stream = false;
        const std::vector<std::uint8_t> encodedBytes = ReadAssetBytesOrThrow(assetPath);
        if (encodedBytes.empty()) {
            throw std::runtime_error("Audio clip is empty: " + std::string(assetPath));
        }

        const ma_decoder_config decCfg = ma_decoder_config_init(ma_format_f32, 0, impl_->sampleRate);
        ScopedDecoder dec;
        if (ma_decoder_init_memory(encodedBytes.data(), encodedBytes.size(), &decCfg, &dec.decoder) != MA_SUCCESS) {
            throw std::runtime_error("Failed to decode audio clip: " + std::string(assetPath));
        }
        dec.initialized = true;

        const std::uint32_t channels = std::max<std::uint32_t>(dec.decoder.outputChannels, 1u);
        ma_uint64 totalFramesHint = 0;
        if (ma_decoder_get_length_in_pcm_frames(&dec.decoder, &totalFramesHint) == MA_SUCCESS && totalFramesHint > 0) {
            newSlot.pcmData.reserve(static_cast<std::size_t>(totalFramesHint) * channels);
        }

        constexpr ma_uint64 kChunkFrames = 4096;
        std::vector<float> chunk(static_cast<std::size_t>(kChunkFrames) * channels);
        for (;;) {
            ma_uint64 framesRead = 0;
            const ma_result readRes =
                ma_decoder_read_pcm_frames(&dec.decoder, chunk.data(), kChunkFrames, &framesRead);
            if (framesRead > 0) {
                const std::size_t sampleCount = static_cast<std::size_t>(framesRead) * channels;
                newSlot.pcmData.insert(newSlot.pcmData.end(), chunk.begin(), chunk.begin() + sampleCount);
            }
            if (readRes == MA_AT_END || framesRead == 0) {
                break;
            }
            if (readRes != MA_SUCCESS) {
                throw std::runtime_error("Error decoding PCM frames for audio clip: " + std::string(assetPath));
            }
        }

        newSlot.channels = channels;
        newSlot.frameCount = newSlot.pcmData.size() / channels;
        if (newSlot.frameCount == 0) {
            throw std::runtime_error("Audio clip contains zero PCM frames: " + std::string(assetPath));
        }
        if (impl_->normalizeClips) {
            NormalizePcmBuffer(newSlot.pcmData);
        }
    }

    impl_->clipCache.reserve(impl_->clipCache.size() + 1u);
    impl_->freeClipSlots.reserve(impl_->clips.size() + 1u);

    std::uint32_t slotIndex = 0;
    if (!impl_->freeClipSlots.empty()) {
        slotIndex = impl_->freeClipSlots.back();
        impl_->freeClipSlots.pop_back();
        newSlot.generation = impl_->clips[slotIndex].generation;
        impl_->clips[slotIndex] = std::move(newSlot);
    } else {
        slotIndex = static_cast<std::uint32_t>(impl_->clips.size());
        impl_->clips.push_back(std::move(newSlot));
    }

    impl_->clipCache.emplace(std::move(cacheKey), slotIndex);
    ++impl_->loadedClipCount;
    return AudioClipHandle{slotIndex, impl_->clips[slotIndex].generation};
}

AudioClipHandle Audio::CreateClipFromPcm(std::span<const float> pcmSamples, std::uint32_t channels,
    std::uint32_t sampleRate) {
    if (channels < 1u || channels > 2u || sampleRate < 8000u || pcmSamples.size() < channels ||
        (pcmSamples.size() % channels) != 0u) {
        throw std::invalid_argument("Invalid PCM buffer passed to Audio::CreateClipFromPcm");
    }

    const ma_uint64 inFrames = pcmSamples.size() / channels;
    ClipSlot newSlot{};
    newSlot.occupied = true;
    newSlot.refCount = 1;
    newSlot.stream = false;
    newSlot.channels = channels;

    if (sampleRate == impl_->sampleRate) {
        newSlot.pcmData.assign(pcmSamples.begin(), pcmSamples.end());
        newSlot.frameCount = inFrames;
    } else {
        const ma_uint64 outFramesCap = ma_convert_frames(nullptr, 0, ma_format_f32, channels, impl_->sampleRate,
            pcmSamples.data(), inFrames, ma_format_f32, channels, sampleRate);
        if (outFramesCap == 0) {
            throw std::runtime_error("Failed to compute resampled PCM frame count");
        }
        newSlot.pcmData.resize(static_cast<std::size_t>(outFramesCap) * channels);
        const ma_uint64 convertedFrames = ma_convert_frames(newSlot.pcmData.data(), outFramesCap,
            ma_format_f32, channels, impl_->sampleRate,
            pcmSamples.data(), inFrames, ma_format_f32, channels, sampleRate);
        if (convertedFrames == 0) {
            throw std::runtime_error("Failed to resample PCM buffer");
        }
        newSlot.pcmData.resize(static_cast<std::size_t>(convertedFrames) * channels);
        newSlot.frameCount = convertedFrames;
    }

    if (impl_->normalizeClips) {
        NormalizePcmBuffer(newSlot.pcmData);
    }

    impl_->freeClipSlots.reserve(impl_->clips.size() + 1u);

    std::uint32_t slotIndex = 0;
    if (!impl_->freeClipSlots.empty()) {
        slotIndex = impl_->freeClipSlots.back();
        impl_->freeClipSlots.pop_back();
        newSlot.generation = impl_->clips[slotIndex].generation;
        impl_->clips[slotIndex] = std::move(newSlot);
    } else {
        slotIndex = static_cast<std::uint32_t>(impl_->clips.size());
        impl_->clips.push_back(std::move(newSlot));
    }

    ++impl_->loadedClipCount;
    return AudioClipHandle{slotIndex, impl_->clips[slotIndex].generation};
}

bool Audio::UnloadClip(AudioClipHandle clip) noexcept {
    if (!impl_ || !clip.IsValid() || clip.index >= impl_->clips.size()) {
        return false;
    }
    ClipSlot& slot = impl_->clips[clip.index];
    if (!slot.occupied || slot.generation != clip.generation) {
        return false;
    }
    if (slot.refCount > 1) {
        --slot.refCount;
        return true;
    }

    // Stop and uninitialize all voices reading this clip before freeing its PCM buffer.
    if (impl_->voices) {
        for (std::uint32_t i = 0; i < impl_->voiceCapacity; ++i) {
            VoiceSlot& v = impl_->voices[i];
            if (v.inUse && v.clipIndex == clip.index) {
                impl_->ReleaseVoiceSlot(v);
            }
        }
    }

    if (!slot.cacheKey.empty()) {
        impl_->clipCache.erase(slot.cacheKey);
    }
    slot.pcmData.clear();
    slot.pcmData.shrink_to_fit();
    slot.filePath.clear();
    slot.cacheKey.clear();
    slot.volumeKey.clear();
    slot.baseVolume = 1.0f;
    slot.occupied = false;
    slot.refCount = 0;
    slot.frameCount = 0;
    slot.channels = 0;
    ++slot.generation;
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    impl_->freeClipSlots.push_back(clip.index);
    if (impl_->loadedClipCount > 0) {
        --impl_->loadedClipCount;
    }
    return true;
}

void Audio::PlayOneShot(AudioClipHandle clip, const AudioPlayDesc& desc) noexcept {
    if (impl_) {
        impl_->StartVoice(clip, desc, /*managed=*/false);
    }
}

AudioVoiceHandle Audio::Play(AudioClipHandle clip, const AudioPlayDesc& desc) noexcept {
    return impl_ ? impl_->StartVoice(clip, desc, /*managed=*/true) : AudioVoiceHandle{};
}

AudioVoiceHandle Audio::PlayCustomStream(AudioRenderCallback callback, void* userData, std::uint32_t channels,
    const AudioPlayDesc& desc) noexcept {
    return impl_ ? impl_->StartCustomStream(callback, userData, channels, desc) : AudioVoiceHandle{};
}

void Audio::StopVoice(AudioVoiceHandle voice) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_stop(&slot->sound);
        ma_sound_seek_to_pcm_frame(&slot->sound, 0);
    }
}

void Audio::PauseVoice(AudioVoiceHandle voice) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_stop(&slot->sound);
    }
}

void Audio::ResumeVoice(AudioVoiceHandle voice) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_start(&slot->sound);
    }
}

void Audio::ReleaseVoice(AudioVoiceHandle voice) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        impl_->ReleaseVoiceSlot(*slot);
    }
}

bool Audio::IsVoicePlaying(AudioVoiceHandle voice) const noexcept {
    const VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr;
    return slot && ma_sound_is_playing(&slot->sound) != MA_FALSE;
}

void Audio::SetVoiceVolume(AudioVoiceHandle voice, float volume) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        slot->requestedVolume = volume;
        float clipGain = 1.0f;
        if (!slot->usesCustomStream && slot->clipIndex < impl_->clips.size()) {
            const ClipSlot& clip = impl_->clips[slot->clipIndex];
            if (clip.occupied) {
                clipGain = clip.baseVolume;
            }
        }
        ma_sound_set_volume(&slot->sound, ClampGain(volume * clipGain));
    }
}

void Audio::SetVoicePitch(AudioVoiceHandle voice, float pitch) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_set_pitch(&slot->sound, ClampPitch(pitch));
    }
}

void Audio::SetVoiceLooping(AudioVoiceHandle voice, bool looping) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_set_looping(&slot->sound, looping ? MA_TRUE : MA_FALSE);
    }
}

void Audio::SetVoicePosition(AudioVoiceHandle voice, Vec3 position) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_set_position(&slot->sound, position.x, position.y, position.z);
    }
}

void Audio::SetVoiceVelocity(AudioVoiceHandle voice, Vec3 velocity) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        ma_sound_set_velocity(&slot->sound, velocity.x, velocity.y, velocity.z);
    }
}

void Audio::SetVoiceAttenuation(AudioVoiceHandle voice, float minDistance, float maxDistance, float rolloff) noexcept {
    if (VoiceSlot* slot = impl_ ? impl_->ResolveVoice(voice) : nullptr) {
        const float minD = std::max(minDistance, 0.05f);
        const float maxD = std::max(maxDistance, minD + 0.05f);
        ma_sound_set_min_distance(&slot->sound, minD);
        ma_sound_set_max_distance(&slot->sound, maxD);
        ma_sound_set_rolloff(&slot->sound, std::max(rolloff, 0.0f));
    }
}

void Audio::StopAll(AudioBus bus) noexcept {
    if (!impl_ || !impl_->voices) {
        return;
    }
    const bool matchAll = (bus == AudioBus::Master);
    for (std::uint32_t i = 0; i < impl_->voiceCapacity; ++i) {
        VoiceSlot& slot = impl_->voices[i];
        if (!slot.inUse || (!matchAll && slot.bus != bus)) {
            continue;
        }
        if (slot.managed) {
            ma_sound_stop(&slot.sound);
            ma_sound_seek_to_pcm_frame(&slot.sound, 0);
        } else {
            impl_->ReleaseVoiceSlot(slot);
        }
    }
}

void BeginMcpAudioTap(std::uint32_t& outSampleRate, std::uint32_t& outChannels) noexcept {
    McpAudioTapState& tap = GetAudioTap();
    {
        const std::lock_guard<std::mutex> lock(tap.mutex);
        tap.pcm.clear();
        tap.active.store(true, std::memory_order_release);
    }
    outSampleRate = tap.sampleRate.load(std::memory_order_relaxed);
    outChannels = tap.channels.load(std::memory_order_relaxed);
}

void DrainMcpAudioTap(std::vector<std::int16_t>& outInterleavedPcm) noexcept {
    McpAudioTapState& tap = GetAudioTap();
    const std::lock_guard<std::mutex> lock(tap.mutex);
    if (!tap.pcm.empty()) {
        outInterleavedPcm.insert(outInterleavedPcm.end(), tap.pcm.begin(), tap.pcm.end());
        tap.pcm.clear();
    }
}

void EndMcpAudioTap() noexcept {
    McpAudioTapState& tap = GetAudioTap();
    const std::lock_guard<std::mutex> lock(tap.mutex);
    tap.active.store(false, std::memory_order_release);
    tap.pcm.clear();
}

} // namespace gck
