# Слой Mid — Аудио (`src/engine/mid/`)

Подсистема воспроизведения 2D/3D-аудио и потоковой музыки поверх `miniaudio`.

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

---

## `src/engine/mid/Audio.hpp`

**Назначение:** RAII-аудиосистема поверх `miniaudio` (PIMPL): кэширование и потоковое воспроизведение клипов, пул голосов без аллокаций на горячем пути, шины микшера, 3D-позиционирование и пользовательские потоки PCM.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `AudioBus` (`enum class AudioBus : std::uint8_t`) — шины микшера (`Master`, `Sfx`, `Vehicle`, `Ambience`, `Ui`, `Count`).
- `AudioSettings`, `AudioClipOptions`, `AudioPlayDesc`, `AudioListenerState` — конфигурации устройства (включая `normalizeClips`, `masterLimiterEnabled`, `masterLimiterCeiling`), загрузки, запуска голоса и слушателя.
- `AudioRenderCallback` — `void (*)(void* userData, float* outInterleaved, std::uint32_t frameCount, std::uint32_t channels) noexcept`.
- `Audio` — основной класс аудиоподсистемы.

### Класс `Audio`

- `GCK_ENGINE_API static std::unique_ptr<Audio> Create(const AudioSettings& settings = {})` — инициализирует `ma_engine` (с фолбэком на null-device при `allowNullDeviceFallback`), шины и пул голосов.
- `GCK_ENGINE_API ~Audio()` — останавливает голоса, аудиопоток `miniaudio` и освобождает декодированные клипы.
- `GCK_ENGINE_API bool HasOutputDevice() const noexcept` — возвращает `true`, если активно реальное устройство вывода (не null-device).
- `GCK_ENGINE_API std::uint32_t SampleRate() const noexcept` — возвращает частоту дискретизации микшера.
- `GCK_ENGINE_API std::uint32_t ActiveVoiceCount() const noexcept` — возвращает число воспроизводящихся в данный момент голосов.
- `GCK_ENGINE_API std::uint32_t LoadedClipCount() const noexcept` — возвращает количество загруженных в память клипов.
- `GCK_ENGINE_API void Update() noexcept` — освобождает завершившиеся неуправляемые one-shot голоса без аллокаций в куче.
- `GCK_ENGINE_API void SetListener(const AudioListenerState& listener) noexcept` — обновляет позицию, направление взгляда, вектор верха и скорость слушателя.
- `GCK_ENGINE_API void SetPaused(bool paused) noexcept` — приостанавливает или возобновляет мастер-группу с сохранением позиций воспроизведения, индивидуальных пауз и настроек шин.
- `GCK_ENGINE_API void SetBusVolume(AudioBus bus, float volume) noexcept`, `GCK_ENGINE_API float BusVolume(AudioBus bus) const noexcept`, `GCK_ENGINE_API void SetBusMuted(AudioBus bus, bool muted) noexcept`, `GCK_ENGINE_API bool IsBusMuted(AudioBus bus) const noexcept` — управление громкостью и заглушением шин микшера.
- `void SetMasterVolume(float volume) noexcept`, `float MasterVolume() const noexcept`, `void SetMuted(bool muted) noexcept`, `bool IsMuted() const noexcept` — inline-обёртки для шины `AudioBus::Master`.
- `GCK_ENGINE_API void SetClipBaseVolume(std::string_view assetPath, float volume)`, `GCK_ENGINE_API float ClipBaseVolume(std::string_view assetPath) const noexcept`, `GCK_ENGINE_API void ClearClipBaseVolumes() noexcept` — управление глобальной базовой громкостью конкретного аудиофайла (`0.0 .. 4.0`, перемножается с громкостью голоса и применяется к уже загруженным клипам и активным голосам).
- `GCK_ENGINE_API void SetMasterLimiter(bool enabled, float ceiling = 0.55f) noexcept`, `GCK_ENGINE_API bool IsMasterLimiterEnabled() const noexcept`, `GCK_ENGINE_API float MasterLimiterCeiling() const noexcept` — управление мастер-лимитером реального времени (soft-knee + потолок пиков `0.05 .. 1.0`) поверх всех аудиошин.
- `GCK_ENGINE_API AudioClipHandle LoadClip(std::string_view assetPath, const AudioClipOptions& options = {})` — загружает/декодирует в float32 PCM через VFS (`ReadAssetBytesOrThrow` + `ma_decoder_init_memory`, либо открывает с диска в stream-режиме при наличии свободного файла) с кэшированием по нормализованному пути и подсчётом ссылок.
- `GCK_ENGINE_API AudioClipHandle CreateClipFromPcm(std::span<const float> pcmSamples, std::uint32_t channels, std::uint32_t sampleRate)` — создаёт клип из готового float32 PCM-буфера с ресемплингом при необходимости.
- `GCK_ENGINE_API bool UnloadClip(AudioClipHandle clip) noexcept` — уменьшает счётчик ссылок и при достижении нуля останавливает использующие клип голоса и выгружает PCM.
- `GCK_ENGINE_API void PlayOneShot(AudioClipHandle clip, const AudioPlayDesc& desc = {}) noexcept` — запускает неуправляемый голос (при переполнении пула вытесняет старейший неуправляемый).
- `GCK_ENGINE_API AudioVoiceHandle Play(AudioClipHandle clip, const AudioPlayDesc& desc = {}) noexcept` — запускает управляемый голос и возвращает его поколенческий хендл.
- `GCK_ENGINE_API AudioVoiceHandle PlayCustomStream(AudioRenderCallback callback, void* userData, std::uint32_t channels, const AudioPlayDesc& desc = {}) noexcept` — запускает управляемый голос с пользовательским `AudioRenderCallback` (например, синтезатор двигателя).
- `GCK_ENGINE_API void StopVoice(AudioVoiceHandle voice) noexcept`, `PauseVoice`, `ResumeVoice`, `ReleaseVoice`, `IsVoicePlaying` — управление жизненным циклом и состоянием воспроизведения голоса.
- `GCK_ENGINE_API void SetVoiceVolume(AudioVoiceHandle voice, float volume) noexcept`, `SetVoicePitch`, `SetVoiceLooping`, `SetVoicePosition`, `SetVoiceVelocity`, `SetVoiceAttenuation` — изменение параметров активного голоса в реальном времени.
- `GCK_ENGINE_API void StopAll(AudioBus bus = AudioBus::Master) noexcept` — останавливает управляемые и освобождает неуправляемые голоса на шине `bus` (или на всех при `Master`).

---

## `src/engine/mid/Audio.cpp`

**Назначение:** Реализация `Audio` поверх `miniaudio` (PIMPL, кастомный поток `CustomStreamDataSource` с lock-free защитой остановки, фиксированный массив `VoiceSlot` для неперемещаемых C-структур `ma_sound`).  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) std::size_t BusIndex(AudioBus bus) noexcept`, `float ClampGain(float gain) noexcept`, `float ClampPitch(float pitch) noexcept`, `bool IsAudioMutedByEnvironment() noexcept`, `std::string NormalizeClipVolumeKey(std::string_view assetPath)`, `void NormalizePcmBuffer(std::vector<float>& pcm) noexcept` — проверка `GCK_MUTE_AUDIO=1` (принудительный null-device и заглушённый мастер-канал для автотестов), нормализация индекса шины, ключей базовой громкости клипов (нижний регистр), авто-нормализация громкости декодированных/процедурных PCM-буферов (`-16 dBFS` active RMS / `-2 dBFS` peak ceiling) и ограничение усиления/питча.
- `(anon) struct MasterLimiterNode`, `void MasterLimiterOnProcess(...) noexcept`, `kMasterLimiterVtable` — кастомный узел графа `miniaudio` без аллокаций с soft-knee компрессией, мгновенной атакой и плавным восстановлением (90 мс) перед endpoint.
- `(anon) struct ScopedDecoder` — RAII-обёртка над `ma_decoder`.
- `(anon) struct ClipSlot` и `struct VoiceSlot` — слоты кэша клипов (с `volumeKey` и `baseVolume`) и пула голосов (`ma_sound`, `ma_audio_buffer_ref`, `CustomStreamDataSource`, `requestedVolume`).
- `(anon) struct CustomStreamDataSource` и функции vtable `kCustomStreamVtable`: `CustomStreamOnRead`, `CustomStreamOnSeek`, `CustomStreamOnGetDataFormat`, `CustomStreamOnGetCursor`, `CustomStreamOnGetLength`, `CustomStreamOnSetLooping` — адаптер `ma_data_source_base`, использующий атомарный битовый счётчик `state` (`kCustomStreamStoppingBit`) для безопасного освобождения колбэка без гонок с аудиопотоком.
- `struct Audio::Impl` — хранит `ma_engine`, `ma_sound_group` (`masterGroup` и подшины, маршрутизирующие громкость `Master` через `masterGroup` перед `masterLimiter`), `clipCache`, `clipBaseVolumes`, пул `voices` (инициализируемый внутри `try/catch` конструктора) с резервированием `clipCache`/`freeClipSlots`; ключевые методы: `Shutdown()`, `ResolveTargetGroup(AudioBus)`, `ApplyBusGain(AudioBus)`, `LookupClipBaseVolume(...)`, `ApplyClipVolumeToActiveVoices(...)`, `ReleaseVoiceSlot(VoiceSlot&)`, `IsSlotFinished(const VoiceSlot&)`, `ReclaimFinishedUnmanagedVoices()`, `AcquireVoiceSlot()`, `ResolveClip(AudioClipHandle)`, `ResolveVoice(AudioVoiceHandle)`, `ConfigureSpatial(ma_sound&, const AudioPlayDesc&)`, `StartVoice(...)`, `StartCustomStream(...)`.

---

## `src/engine/mid/MiniaudioImpl.cpp`

**Назначение:** Выделенная единица трансляции, определяющая `MINIAUDIO_IMPLEMENTATION` (`#define MA_NO_ENCODING`) для изоляции тяжёлой реализации `miniaudio.h` от `Audio.cpp`.  
**Пространство имён:** глобальное (`miniaudio` C-API)
