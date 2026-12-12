# Слой Mid (`src/engine/mid/`)

Высокоуровневые подсистемы движка: скелетные анимации, звук, физика, террейн, контроллер персонажа, загрузка моделей/текстур/шрифтов, частицы, 2D-рендер спрайтов/текста/UI, 3D-рендерер сцены и отладочный MCP-сервер.

*(Внутренние компоненты 3D-рендерера из `src/engine/mid/renderer3d/` вынесены в [renderer3d.md](renderer3d.md).)*

---

## `src/engine/mid/Animation.hpp`

**Назначение:** Подсистема скелетной анимации поверх runtime-библиотеки `ozz_animation` (PIMPL, без `ozz_animation_offline`): загрузка `.gskel`/`.ganim`/`.ozz` из VFS, послойный и аддитивный блендинг с масками, cross-fade, Blend1D, события, сокеты, Two-Bone и Aim IK, параллельное обновление через `JobSystem`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `SkinnedPose` — 32-байтное расширение для `Object3D` (укладывается в 64-байтный SBO `ExtensionSet`): `{ const Mat4* skinMatrices; std::uint32_t jointCount; Vec3 boundingCenter; float boundingRadius; }`.
- `AnimationEvent`, `FiredAnimationEvent` — описание события на временной шкале и сработавшего события слоя.
- `AimIkConstraint`, `TwoBoneIkConstraint` — параметры процедурной пост-коррекции позы (Aim IK и Two-Bone IK).
- `ExternalJointPose` — описание внешнего (физического/рэгдолл) положения и ориентации кости в пространстве модели (`jointIndex`, `position`, `rotation`).
- `SkeletonAsset`, `AnimationClipAsset`, `AnimationMask`, `Animator` — основные классы подсистемы.

### Класс `SkeletonAsset`

- `GCK_ENGINE_API ~SkeletonAsset()` — деструктор (освобождает PIMPL-ресурсы `ozz::animation::Skeleton`).
- `GCK_ENGINE_API static std::shared_ptr<SkeletonAsset> LoadGskel(std::string_view assetPath)` — загружает приготовленный бинарный скелет `.gskel` (архив `ozz` + `skinJointIndices` + `inverseBindMatrices` + `skeletonHash`) через VFS (`ReadAssetBytesOrThrow`).
- `GCK_ENGINE_API static std::shared_ptr<SkeletonAsset> LoadOzz(std::string_view assetPath)` — загружает бинарный архив `.ozz` скелета через VFS.
- `GCK_ENGINE_API std::uint64_t SkeletonHash() const noexcept` — возвращает 64-битный хеш совместимости иерархии скелета.
- `GCK_ENGINE_API std::int32_t JointCount() const noexcept` — возвращает число костей в runtime-скелете.
- `GCK_ENGINE_API std::uint32_t SkinJointCount() const noexcept` — возвращает число костей палитры скиннинга.
- `GCK_ENGINE_API std::int32_t FindJoint(std::string_view name) const noexcept` — ищет индекс кости в `ozz`-скелете по имени (`-1`, если не найдена).
- `GCK_ENGINE_API std::string_view JointName(std::int32_t jointIndex) const noexcept` — возвращает имя кости по индексу.
- `GCK_ENGINE_API std::int32_t JointParent(std::int32_t jointIndex) const noexcept` — возвращает индекс родительской кости (`-1` для корня).
- `GCK_ENGINE_API Transform3D RestPose(std::int32_t jointIndex) const noexcept` — возвращает локальную rest-позу кости.
- `const Impl& Internal() const noexcept` — внутренний доступ к PIMPL-данным.

### Класс `AnimationClipAsset`

- `GCK_ENGINE_API ~AnimationClipAsset()` — деструктор.
- `GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadGanim(std::string_view assetPath, const SkeletonAsset* expectedSkeleton = nullptr)` — загружает приготовленный бинарный клип `.ganim` (архив `ozz` + метаданные + события) через VFS с проверкой `skeletonHash` при переданном `expectedSkeleton`.
- `GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadOzz(std::string_view assetPath, std::string name = {})` — загружает бинарный архив `.ozz` анимации через VFS.
- `GCK_ENGINE_API std::uint64_t SkeletonHash() const noexcept` — возвращает хеш целевого скелета клипа (`0`, если не задан).
- `GCK_ENGINE_API std::string_view Name() const noexcept` — возвращает имя клипа.
- `GCK_ENGINE_API float Duration() const noexcept` — возвращает длительность клипа в секундах.
- `GCK_ENGINE_API std::int32_t TrackCount() const noexcept` — возвращает число треков в клипе.
- `GCK_ENGINE_API std::span<const AnimationEvent> Events() const noexcept` — возвращает отсортированный по времени список событий клипа.
- `GCK_ENGINE_API void AddEvent(float timeSeconds, std::string name)` — добавляет событие на временную шкалу и поддерживает сортировку.
- `GCK_ENGINE_API void ClearEvents() noexcept` — очищает все события клипа.
- `const Impl& Internal() const noexcept` — внутренний доступ к PIMPL-данным.

### Класс `AnimationMask`

- `GCK_ENGINE_API ~AnimationMask()` — деструктор.
- `GCK_ENGINE_API static std::shared_ptr<AnimationMask> Create(std::shared_ptr<SkeletonAsset> skeleton, float defaultWeight = 1.0f)` — создаёт SIMD-маску весов костей для послойного блендинга.
- `GCK_ENGINE_API void SetJointWeight(std::int32_t jointIndex, float weight) noexcept` — задаёт вес (`[0, 1]`) для одной кости.
- `GCK_ENGINE_API void SetBranchWeight(std::int32_t rootJointIndex, float weight) noexcept` — рекурсивно в глубину задаёт вес ветви скелета, начиная с `rootJointIndex`.
- `const Impl& Internal() const noexcept` — внутренний доступ к PIMPL-данным.

### Класс `Animator`

Константы: `MaxLayers = 4`, `MaxAimIkSlots = 4`, `MaxTwoBoneIkSlots = 2`. Не аллоцирует память на куче внутри `Update()`.

- `GCK_ENGINE_API explicit Animator(std::shared_ptr<SkeletonAsset> skeleton)` — создаёт инстанс аниматора, предвыделяет буферы `SamplingJob`/`BlendingJob`/матриц и вычисляет rest-позу.
- `GCK_ENGINE_API ~Animator()` — деструктор.
- `GCK_ENGINE_API Animator(Animator&&) noexcept`, `GCK_ENGINE_API Animator& operator=(Animator&&) noexcept` — перемещающие операции.
- `GCK_ENGINE_API void Play(std::shared_ptr<AnimationClipAsset> clip, float fadeSeconds = 0.0f, bool loop = true, float speed = 1.0f)` — запускает клип на слое 0 с Smoothstep cross-fade из предыдущего клипа через `fadeLayer` или из снимка текущей позы (`CrossFadeFromCurrentPose`) при прерывании перехода, переходе с `SetBlend1D` или перезапуске того же клипа.
- `GCK_ENGINE_API void SetBlend1D(std::shared_ptr<AnimationClipAsset> clipA, std::shared_ptr<AnimationClipAsset> clipB, float alpha, bool loop = true, float speed = 1.0f)` — настраивает линейный 1D-блендинг между двумя клипами на слоях 0 и 1 со сбросом локального времени при смене клипа или при нулевом `alpha` (сохраняя активный снимок `CrossFadeFromCurrentPose` до завершения перехода).
- `GCK_ENGINE_API void CrossFadeFromCurrentPose(float fadeSeconds) noexcept` — сохраняет текущую сбленженную SoA-позу в предвыделенный `fadeSnapshotLocals` и плавно (Smoothstep) затухает от неё в активные слои за `fadeSeconds` без аллокаций.
- `GCK_ENGINE_API bool IsTransitioning() const noexcept` — возвращает `true`, если активен cross-fade или снимок `CrossFadeFromCurrentPose` (`fadeRemaining > 1e-4`).
- `GCK_ENGINE_API float TransitionRemaining() const noexcept` — возвращает оставшееся время текущего cross-fade перехода в секундах (`>= 0`).
- `GCK_ENGINE_API void SetLayerClip(std::uint32_t layer, std::shared_ptr<AnimationClipAsset> clip, float weight = 1.0f, bool loop = true, float speed = 1.0f)` — назначает клип на заданный слой (`0..MaxLayers-1`).
- `GCK_ENGINE_API void SetLayerWeight(std::uint32_t layer, float weight) noexcept` — задаёт вес слоя.
- `GCK_ENGINE_API void SetLayerTime(std::uint32_t layer, float timeSeconds) noexcept` — устанавливает локальное время слоя и сбрасывает кэш сэмплера.
- `GCK_ENGINE_API void SetLayerSpeed(std::uint32_t layer, float speed) noexcept` — обновляет множитель скорости воспроизведения заданного слоя без сброса времени и кэша.
- `GCK_ENGINE_API float LayerTime(std::uint32_t layer) const noexcept` — возвращает текущее локальное время заданного слоя в секундах.
- `GCK_ENGINE_API void SetLayerMask(std::uint32_t layer, std::shared_ptr<AnimationMask> mask) noexcept` — привязывает маску костей к слою.
- `GCK_ENGINE_API void SetLayerAdditive(std::uint32_t layer, bool additive) noexcept` — включает или выключает аддитивный режим слоя.
- `GCK_ENGINE_API void ClearLayer(std::uint32_t layer) noexcept` — сбрасывает клип, маску и вес слоя.
- `GCK_ENGINE_API void SetAimIk(const AimIkConstraint& constraint) noexcept` — задаёт и включает Aim IK в слоте `0`.
- `GCK_ENGINE_API void SetAimIk(std::uint32_t slot, const AimIkConstraint& constraint) noexcept` — задаёт и включает Aim IK в указанном слоте (`0..MaxAimIkSlots-1`) для многосуставного наведения (например, грудь → шея → голова).
- `GCK_ENGINE_API void ClearAimIk() noexcept` — отключает все слоты Aim IK (`ClearAllAimIk()`).
- `GCK_ENGINE_API void ClearAimIk(std::uint32_t slot) noexcept` — отключает указанный слот Aim IK.
- `GCK_ENGINE_API void ClearAllAimIk() noexcept` — отключает все слоты Aim IK.
- `GCK_ENGINE_API void SetTwoBoneIk(std::uint32_t slot, const TwoBoneIkConstraint& constraint) noexcept` — задаёт Two-Bone IK в одном из слотов (`0..MaxTwoBoneIkSlots-1`).
- `GCK_ENGINE_API void ClearTwoBoneIk(std::uint32_t slot) noexcept` — отключает указанный слот Two-Bone IK.
- `GCK_ENGINE_API void ClearAllTwoBoneIk() noexcept` — отключает все слоты Two-Bone IK.
- `GCK_ENGINE_API void Update(float dt, std::vector<FiredAnimationEvent>* outEvents = nullptr)` — продвигает таймеры и cross-fade, собирает сработавшие события, выполняет `SamplingJob` → `BlendingJob` (с fast-path при одном клипе с весом `1.0`) → `LocalToModelJob` → Two-Bone/Aim IK → палитру матриц скиннинга и ограничивающую сферу.
- `GCK_ENGINE_API void CaptureExternalPoseBase() noexcept` — запоминает текущую анимированную иерархию костей (родительско-дочерние матрицы и масштабы) как опорную позу для физического рэгдолла без аллокаций.
- `GCK_ENGINE_API void ApplyExternalJointPoses(std::span<const ExternalJointPose> drivenJoints) noexcept` — перезаписывает управляемые кости в пространстве модели с сохранением масштаба скелета, жёстко ведёт дочерние неуправляемые кости (пальцы, стопы, оружие) и пересчитывает `skinMatrices` и ограничивающую сферу без аллокаций.
- `GCK_ENGINE_API const std::shared_ptr<SkeletonAsset>& Skeleton() const noexcept` — возвращает связанный `SkeletonAsset`.
- `GCK_ENGINE_API std::span<const Mat4> SkinMatrices() const noexcept` — возвращает вычисленные матрицы скиннинга (`model * inverseBind`).
- `GCK_ENGINE_API SkinnedPose BuildSkinnedPose(float boundsPadding = 0.5f) const noexcept` — формирует `SkinnedPose` для прикрепления к `Object3D`.
- `GCK_ENGINE_API Mat4 GetJointModelMatrix(std::int32_t jointIndex) const noexcept` — возвращает model-space матрицу кости.
- `GCK_ENGINE_API Mat4 GetJointWorldMatrix(std::int32_t jointIndex, const Transform3D& rootTransform) const noexcept` — возвращает мировую матрицу кости относительно `rootTransform`.
- `GCK_ENGINE_API Transform3D GetJointWorldTransform(std::int32_t jointIndex, const Transform3D& rootTransform) const noexcept` — извлекает декомпозированный `Transform3D` кости в мировых координатах.

### Свободные функции

- `GCK_ENGINE_API void UpdateAnimatorsParallel(JobSystem& jobs, std::span<Animator*> animators, float dt)` — параллельно обновляет массив аниматоров через `JobSystem::ParallelFor` (с батчем `4`).

---

## `src/engine/mid/Animation.cpp`

**Назначение:** Реализация `SkeletonAsset`, `AnimationClipAsset`, `AnimationMask`, `Animator` и `UpdateAnimatorsParallel` поверх runtime-only `ozz_animation` (zero-copy десериализация `.gskel`/`.ganim`/`.ozz` из байтовых срезов VFS).  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) class ReadOnlySpanStream final : public ozz::io::Stream` — zero-copy поток чтения поверх `std::span<const std::uint8_t>` для `ozz::io::IArchive` без промежуточного копирования буфера.
- `(anon) bool CheckByteRange(...) noexcept`, `DeserializeOzzSkeleton(...)`, `DeserializeOzzAnimation(...)`, `ComputeOzzSkeletonHash(...)` — валидация диапазонов и десериализация архивов `ozz`.
- `(anon) Transform3D FromOzzTransform(const ozz::math::Transform& t) noexcept` — конвертация трансформации из `ozz::math::Transform` в `gck::Transform3D`.
- `(anon) ozz::math::Float4x4 ToOzzFloat4x4(const Mat4& m) noexcept` / `Mat4 FromOzzFloat4x4(const ozz::math::Float4x4& m) noexcept` — конвертация SIMD-матриц `4x4`.
- `(anon) ozz::math::SimdFloat4 ToOzzSimdVector(Vec3 v, float w = 0.0f) noexcept` — загрузка `Vec3` в `SimdFloat4`.
- `(anon) void ApplyJointRotationCorrectionInSoa(ozz::span<ozz::math::SoaTransform> locals, int jointIndex, const ozz::math::SimdQuaternion& correction) noexcept` — применяет IK-коррекцию кватерниона к конкретной кости внутри SoA-упаковки `ozz` (4 кости на блок).
- `(anon) bool PrepareLayerClip(const ozz::animation::Skeleton* skel, LayerSlot& slot, const std::shared_ptr<AnimationClipAsset>& clip) noexcept` и `bool HasModifiedAncestor(...) noexcept` — валидация числа треков при назначении клипа (исключающая аллокации контекста внутри `Update()`) и батчинг пересчёта `LocalToModelJob` для независимых цепочек Two-Bone IK.
- `(anon) void CollectEventsInInterval(std::span<const AnimationEvent> events, float startTime, float endTime, bool inclusiveEnd, std::uint32_t layerIndex, std::vector<FiredAnimationEvent>& outEvents)` и `void CollectEventsInReverseInterval(...)` — выборка событий при прямом и обратном воспроизведении с поддержкой множественных циклов без дублирования на границе `duration`.
- `(anon) LayerSlot`, `ActiveAimIk`, `ActiveTwoBoneIk`, а также `SkeletonAsset::Impl`, `AnimationClipAsset::Impl`, `AnimationMask::Impl`, `Animator::Impl` (включая метод `Animator::Impl::RebuildSkinAndBounds()`, буфер `fadeSnapshotLocals`, предварительно выделенный `ikDirtyJoints` и буферы `baseLocalFromParent`/`baseModelScale`/`drivenIndexMap`) — PIMPL-состояние для zero-allocation `Update()` (включая `batchSize = 1` в `UpdateAnimatorsParallel`), `CrossFadeFromCurrentPose()` и `ApplyExternalJointPoses()`.

---

## `src/engine/mid/AsyncLoader.hpp`

**Назначение:** Поэтапный асинхронный загрузчик поверх `gck::JobSystem` (`JobPriority::Background`) с параллельными фоновыми волнами, барьерами, time-sliced GPU-шагами главного потока, прогресс/этап-снимками, перехватом исключений рабочих потоков и безопасной отменой.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `AsyncLoadState` (`Idle`, `Running`, `Succeeded`, `Failed`, `Cancelled`), `AsyncLoadSnapshot` (`state`, `progress`, `completedSteps`, `totalSteps`, `currentLabel`, `errorMessage`), `AsyncLoader`.

### Класс `AsyncLoader`

- `explicit AsyncLoader(JobSystem& jobs)`, `~AsyncLoader()` (вызывает `CancelAndWait()`), `AsyncLoader(AsyncLoader&& other) noexcept`, `AsyncLoader& operator=(AsyncLoader&& other) noexcept` — PIMPL-владение очередью этапов и состоянием.
- `void AddBackgroundStep(std::string label, std::function<void()> fn, float weight = 1.0f)` — добавляет шаг CPU-подготовки в текущую параллельную волну.
- `void AddBackgroundBarrier()` — закрывает текущую непустую волну, запуская следующие шаги только после завершения всех шагов предыдущей.
- `void AddMainThreadStep(std::string label, std::function<void()> fn, float weight = 1.0f)` — добавляет последовательный шаг загрузки на GPU, выполняемый на главном потоке после завершения всех фоновых волн.
- `void Start()` — суммирует веса/число шагов и отправляет волну `0` в `JobSystem` с приоритетом `JobPriority::Background`.
- `AsyncLoadState PumpMainThread(double budgetMs = 4.0)` — пошагово (с ограничением бюджета `budgetMs`, минимум 1 шаг за вызов) исполняет шаги главного потока без просадок живой сцены.
- `AsyncLoadSnapshot Snapshot() const`, `AsyncLoadState State() const noexcept`, `float Progress() const noexcept`, `bool IsRunning() const noexcept` — потокобезопасное чтение состояния, прогресса `[0..1]`, текущего этапа и сообщения об ошибке.
- `void Cancel() noexcept`, `void CancelAndWait() noexcept`, `void Reset()` — запрос отмены, синхронизированное ожидание завершения активных воркеров и сброс в состояние `Idle`.

---

## `src/engine/mid/AsyncLoader.cpp`

**Назначение:** Реализация `AsyncLoader` (`AsyncLoader::Impl`): потокобезопасное каскадирование волн из фоновых воркеров без блокировок главного потока, обёртывание вызовов `try/catch` (так как `JobSystem::ExecuteJob` не ловит исключения) и `condition_variable` ожидания активных воркеров при отмене.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `AsyncLoader::Impl` — хранит `waves` (с атомарным счётчиком `remaining`), `mainSteps`, тривиальный 16-байтный `WorkerDispatch` для `JobSystem::MakeJob`, а также `SubmitWaveLocked` (выносит `SubmitBatchRaw` за пределы мьютекса), `ExecuteWorkerStep`, `RecordWorkerFailure` и `FinalizeStoppedLocked`; перемещающее присваивание корректно отменяет активные задачи до замены `impl_`.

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

---

## `src/engine/mid/Camera3D.hpp`

**Назначение:** Header-only перспективная 3D-камера с углами Эйлера (`yaw`, `pitch`, `roll`) и построением матриц вида/проекции для D3D12.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Camera3D`.

### Структура `Camera3D`

- `Vec3 Forward() const noexcept` — единичный вектор направления взгляда (при `yaw=0, pitch=0` смотрит вдоль `-Z`).
- `Vec3 Right() const noexcept` — вектор «вправо» с учётом крена `rollRadians`.
- `Vec3 Up() const noexcept` — вектор «вверх» с учётом крена `rollRadians`.
- `void LookAt(Vec3 target) noexcept` — пересчитывает `yawRadians` и `pitchRadians` (с ограничением `[-1.45, 1.45]`) для наведения на точку `target`.
- `Mat4 ViewMatrix() const noexcept` — правосторонняя матрица вида `Mat4LookAtRH`.
- `Mat4 ProjectionMatrix(float aspect) const noexcept` — перспективная матрица `Mat4PerspectiveRH_ZO`.
- `Mat4 ViewProjectionMatrix(float aspect) const noexcept` — произведение `ProjectionMatrix(aspect) * ViewMatrix()`.

---

## `src/engine/mid/CharacterController.hpp`

**Назначение:** Контроллер персонажа от первого лица поверх `PhysicsCharacter` (`Jolt CharacterVirtual`) и `InputState` с буферизацией прыжка, coyote-time, приседанием с проверкой потолка и синхронизацией `Camera3D`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `CharacterControllerConfig`, `CharacterController`.

### Класс `CharacterController`

- `GCK_ENGINE_API CharacterController(Physics& physics, Vec3 spawnFeetPosition, float initialYawRadians = 0.0f, float initialPitchRadians = 0.0f, const CharacterControllerConfig& config = {})` — создаёт физического персонажа в мире `physics`.
- `GCK_ENGINE_API void UpdateInput(const InputState& input, bool mouselookEnabled, float deltaTime, float sensitivityScale = 1.0f)` — обновляет углы обзора от Raw Input/стрелок, фиксирует намерение движения (`WASD`), бега, приседания (`C`/`Ctrl`), буфера прыжка (`Space`) и рывка (`Alt`) с частотой рендера.
- `GCK_ENGINE_API void FixedUpdate(float fixedDeltaTime)` — выполняет шаг кинематики и логики прыжка/рывка (2 перезаряжаемых заряда на земле и в воздухе)/приседания/ускорения с фиксированным шагом в связке с `Physics::Step`.
- `GCK_ENGINE_API void SyncCamera(Camera3D& camera, float interpolationAlpha, float deltaTime)` — сглаживает высоту глаз и переносит интерполированную позицию/углы в `Camera3D`.
- `GCK_ENGINE_API void Teleport(Vec3 feetPosition, float yawRadians, float pitchRadians, Camera3D& camera)` — мгновенно перемещает персонажа, сбрасывает таймеры ввода (восстанавливая заряды рывка) и синхронизирует камеру.
- `Vec3 FeetPosition() const noexcept`, `Vec3 EyePosition() const noexcept`, `Vec3 Velocity() const noexcept`, `GCK_ENGINE_API float HorizontalSpeed() const noexcept` — запросы позиции и скорости.
- `float YawRadians() const noexcept`, `float PitchRadians() const noexcept`, `CharacterGroundState GroundState() const noexcept`, `bool IsGrounded() const noexcept`, `bool IsOnSteepSlope() const noexcept`, `bool IsCrouched() const noexcept`, `bool IsSprinting() const noexcept` — запросы состояния персонажа.
- `bool IsDashing() const noexcept`, `float DashProgress() const noexcept`, `float DashLateralSign() const noexcept`, `Vec3 DashDirection() const noexcept`, `int DashCharges() const noexcept`, `int DashMaxCharges() const noexcept`, `float DashRechargeFraction() const noexcept`, `bool ConsumeDashTriggered() noexcept` — состояние и счётчик зарядов рывка персонажа.
- `void SetMoveSpeedScale(float scale) noexcept`, `float MoveSpeedScale() const noexcept` — множитель скорости передвижения (включая ходьбу, спринт и присед; в диапазоне `[0.2, 2.5]`).

---

## `src/engine/mid/CharacterController.cpp`

**Назначение:** Реализация `CharacterController` (разделение кадрового ввода, фиксированного физического шага и сглаженной синхронизации камеры).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует конструктор и методы `CharacterController` (`Teleport` — предварительно переводит позу в стоячую до телепортации, `HorizontalSpeed`, `UpdateInput`, `FixedUpdate`, `SyncCamera`), используя `Math3D::MoveTowardsXZ` и `std::numbers::pi_v<float>`.
- `(anon) float WrapAnglePi(float radians) noexcept` — нормализует угол в диапазон `[-π, π)`.

---

## `src/engine/mid/FontLoader.hpp`

**Назначение:** Структуры метрик глифов/атласа и функции запекания TrueType-шрифтов (ASCII + кириллица + тире) в текстуру `R8_UNORM` с мип-уровнями.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `GlyphMetrics` — UV-координаты в атласе, смещения квада и горизонтальный сдвиг `advance`.
- `FontGlyphTable` — таблица из `TotalGlyphs = 356` глифов (ASCII `U+0020..U+007E`, кириллица `U+0400..U+04FF`, тире `U+2013..U+2014` и спецсимволы `ExtraCodepoints`: `·`, `×`, `∞`) с методом `const GlyphMetrics& Lookup(std::uint32_t codepoint) const noexcept`.
- `BakedFontAtlas` — запечённый атлас (`MipCount = 3`, базовый уровень `r8Pixels` и два уменьшенных уровня `mipPixels`).

### Свободные функции

- `GCK_ENGINE_API BakedFontAtlas BakeAssetFont(std::string_view resourceName, float pixelHeight)` — запекает TTF-файл из `assets/` для одного размера `pixelHeight`.
- `GCK_ENGINE_API std::vector<BakedFontAtlas> BakeAssetFontSizes(std::string_view resourceName, std::span<const float> pixelHeights)` — однократно читает TTF-файл и запекает набор размеров `pixelHeights`.

---

## `src/engine/mid/FontLoader.cpp`

**Назначение:** Реализация запекания шрифтов на базе `stb_rect_pack` и `stb_truetype` (2x1 oversampling, отступ 4 px, 3 мип-уровня box-фильтром).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует `BakeAssetFont` и `BakeAssetFontSizes` (читает TTF через `ReadAssetBytesOrThrow` и проверяет SFNT/TTC заголовки и границы таблиц перед вызовом `stbtt_InitFont`).
- `(anon) std::uint16_t ReadBe16(...) noexcept`, `std::uint32_t ReadBe32(...) noexcept`, `bool ValidateTtfBufferBounds(std::span<const std::uint8_t> bytes, int fontOffset) noexcept` — проверка целостности SFNT/TTC-заголовков и всех смещений/длин таблиц в памяти.
- `(anon) std::vector<std::uint8_t> DownsampleR8Box2x2(const std::vector<std::uint8_t>& src, std::uint16_t srcW, std::uint16_t srcH)` — строит следующий мип-уровень R8-атласа усреднением блоков `2x2`.
- `(anon) BakedFontAtlas BakeFontFromMemory(const std::vector<std::uint8_t>& ttfBytes, const stbtt_fontinfo& fontInfo, std::string_view resourceName, float pixelHeight)` — проверяет конечность/положительность `pixelHeight`, подбирает размер атласа (`512`/`1024`/`2048`), упаковывает диапазоны символов, генерирует мип-уровни и заполняет `FontGlyphTable`.

---

## `src/engine/mid/GraphicsSettings.hpp`

**Назначение:** Настройки графики и звука времени выполнения, пресеты качества, парсеры/форматтеры перечислений и сохранение/загрузка `settings.ini`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- Перечисления: `GraphicsPreset` (`Low`, `Medium`, `High`, `Ultra`, `Custom`), `MsaaMode` (`Off=1`, `X2=2`, `X4=4`, `X8=8`), `ShadowQuality` (`Off`, `Low`, `Medium`, `High`), `LodQuality` (`Low`, `Medium`, `High`, `Ultra`).
- `GraphicsSettings` — структура всех графических и аудио-настроек (разрешение, `renderScale`, MSAA, `PostAaMode`, тени, LOD, SSAO, Bloom, громкость).

### Inline-хелперы и функции

- `[[nodiscard]] constexpr float LodQualityBias(LodQuality quality) noexcept` — коэффициент смещения дальности переключения LOD (`0.60f` / `0.85f` / `1.00f` / `1.45f`).
- `[[nodiscard]] constexpr std::uint8_t MsaaSampleCount(MsaaMode mode) noexcept` — переводит `MsaaMode` в число сэмплов (`1`, `2`, `4`, `8`).
- `[[nodiscard]] constexpr MsaaMode MsaaModeFromSamples(std::uint8_t samples) noexcept` — обратное преобразование числа сэмплов в `MsaaMode`.
- `[[nodiscard]] constexpr std::array<std::uint32_t, 4> ShadowCascadeResolutions(ShadowQuality quality) noexcept` — возвращает разрешения `[0..2]` CSM-каскадов и `[3]` Far Shadow Map для выбранного качества.
- `[[nodiscard]] constexpr std::uint32_t ShadowMapResolution(ShadowQuality quality) noexcept` — возвращает разрешение первого (ближнего) каскада теней.
- `[[nodiscard]] GCK_ENGINE_API static GraphicsSettings GraphicsSettings::FromPreset(GraphicsPreset preset, const GraphicsSettings& base = {}) noexcept` — применяет параметры выбранного пресета поверх `base`.
- `[[nodiscard]] GCK_ENGINE_API GraphicsPreset DetectGraphicsPreset(const GraphicsSettings& settings) noexcept` — определяет, какому пресету соответствуют текущие настройки (или `Custom`).
- `[[nodiscard]] GCK_ENGINE_API std::filesystem::path DefaultSettingsPath()` — возвращает путь `<exe_dir>/settings.ini` (с фолбэком на текущий каталог).
- `GCK_ENGINE_API bool LoadGraphicsSettings(GraphicsSettings& settings, const std::filesystem::path& path = {})` — парсит `settings.ini` (в локаль-независимом виде) с проверкой конечности и пересчитывает `preset`.
- `GCK_ENGINE_API bool SaveGraphicsSettings(const GraphicsSettings& settings, const std::filesystem::path& path = {})` — записывает настройки в INI-файл по секциям `[Display]`, `[Graphics]`, `[Audio]`.
- `GraphicsPresetToString`, `MsaaModeToString`, `PostAaModeToString`, `ShadowQualityToString`, `LodQualityToString` и `TryParseGraphicsPreset`, `TryParseMsaaMode`, `TryParsePostAaMode`, `TryParseShadowQuality`, `TryParseLodQuality` — общие `GCK_ENGINE_API` форматтеры и парсеры перечислений (используются в INI-сериализации и `McpServer`).

---

## `src/engine/mid/GraphicsSettings.cpp`

**Назначение:** Реализация пресетов, автоопределения пресета, строковых конвертеров перечислений и локаль-независимой INI-сериализации из `GraphicsSettings.hpp`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) std::string_view Trim(std::string_view s) noexcept` и `bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept` — разбор строк INI.
- `(anon) bool ParseBool(std::string_view value, bool& out) noexcept`, `ParseUint(...)`, `ParseFloat(...)` — безопасный парсинг значений через `std::from_chars` с проверкой `std::isfinite` и без аллокаций.

---

## `src/engine/mid/HdrRenderPass3D.hpp`

**Назначение:** Расширяемый интерфейс игровых MSAA HDR рендер-проходов, подключаемых в `SceneRenderer3D` (`AddHdrPass`/`RemoveHdrPass`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `HdrPassContext` — контекст кадра (`frameSlot`, `viewport`, `camera`, `view`, `proj`, `viewProj`, `viewmodelProj`, `viewmodelViewProj`, `light`, `atmosphere`, `hasViewmodel`).
- `IHdrRenderPass3D` — абстрактный интерфейс с методами `OnMsaaChanged(std::uint8_t)`, `PrepareFrame(const HdrPassContext&)`, `DrawHdr(nri::CommandBuffer&, const HdrPassContext&)`, `DrawViewmodelHdr(nri::CommandBuffer&, const HdrPassContext&)` (опциональный коллбэк для viewmodel-слоя).

---

## `src/engine/mid/Illumination.hpp`

**Назначение:** Структуры настройки PBR-освещения материалов, глобального и локального света, атмосферы/неба/тумана, SSAO и пост-обработки.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Illumination` — расширение `Material`: параметры Metallic-Roughness PBR (`metallic`, `roughness`, `ao`, `normalStrength`, `emissive`, `uvScale`), карты (`albedoMap`, `normalMap`, `metallicRoughnessMap`) и двухслойный slope-blend (`slopeBlendEnabled`, `slopeStartCos`, `slopeEndCos`, `slopeAlbedoMap`, `slopeNormalMap`).
- `GlobalLight` — направленный свет солнца, интенсивность IBL, дальность CSM (`shadowMaxDistance`) и `cascadeSplitLambda`.
- `LightType` (`enum class LightType : std::uint8_t`) — `Point = 0`, `Spot = 1`.
- `LocalLight` — точечный или прожекторный локальный источник света для forward PBR прохода (с опциональными динамическими тенями `castShadows`, `shadowBias`).
- `AtmosphereSettings` — градиенты неба, параметры солнечного диска, экспоненциального и ограничивающего видимость песчаного тумана (`fogColor`, `fogColorWeight`, `fogEnd`, `fogMaxOpacity`, `fogHeightBase`, `fogHeightFalloff`, `fogHeightDensity`, `fogSunScatter`, `fogHorizonHeight`) и процедурных облаков (`bool operator==(const AtmosphereSettings&) const noexcept = default`).
- `SsaoSettings` — параметры half-res SSAO (`enabled`, `radius`, `bias`, `intensity`).
- `ToneMappingMode` (`AcesFilmic = 0`, `Neutral = 1`), `PostAaMode` (`Off = 0`, `Fxaa = 1`, `FxaaHigh = 2`, `Smaa = 3`).
- `PostProcessSettings` — экспозиция, Bloom (`bloomThreshold`, `bloomSoftKnee`, `bloomIntensity`), виньетка, `toneMapping` и `aaMode`.

---

## `src/engine/mid/Material.hpp`

**Назначение:** Разделяемый материал поверхности (`std::shared_ptr<Material>`), хранящий базовый цвет и расширения (`Illumination`, `Shadow`) через `ExtensionSet`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Color3f` — `{ float r = 1.0f; float g = 1.0f; float b = 1.0f; }` с `bool operator==(const Color3f&) const noexcept = default`.
- `Material` — класс материала с полями `name`, `baseColor` и приватным `ExtensionSet`.

### Класс `Material`

- `explicit Material(std::string name = {}, Color3f baseColor = {1.0f, 1.0f, 1.0f})` — создаёт материал с именем и цветом.
- `static std::shared_ptr<Material> Create(std::string name = {}, Color3f baseColor = {1.0f, 1.0f, 1.0f})` — фабричный метод создания `std::shared_ptr<Material>`.
- `template <typename T, typename... Args> std::remove_cvref_t<T>& AddExtension(Args&&... args)` — добавляет расширение типа `T` в `ExtensionSet`.
- `template <typename T> std::remove_cvref_t<T>* GetExtension() noexcept` и `const` версия — возвращает указатель на расширение или `nullptr`.
- `template <typename T> bool HasExtension() const noexcept` — проверяет наличие расширения.
- `template <typename T> bool RemoveExtension() noexcept` — удаляет расширение.
- `std::size_t ExtensionCount() const noexcept` — возвращает число расширений материала.

---

## `src/engine/mid/McpDebug.hpp`

**Назначение:** Структуры команд и телеметрии для отладочного MCP-протокола (активен только при `#ifdef GCK_ENABLE_MCP`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `McpCameraCommand` (`Mode::Keep/Free/Player/Vehicle`, опциональные `position`, `yawRadians`, `pitchRadians`, `lookAt`, `fovYRadians`).
- `McpSettingsCommand` — опциональные переопределения `preset`, `msaa`, `postAa`, `shadows`, `lodQuality`, `renderScale`, `ssaoEnabled`, `bloomEnabled`, `wireframe`, `debugView`, `showPerfWindow`, `cursorLocked` и флага `saveToDisk`.
- `McpSunCommand` — опциональные `angleRadians` и `orbitEnabled`.
- `McpGameState` — полный снимок состояния игры: `PerfSnapshot`, статистика min/max/p99, `RenderStats3D`, размеры окна/рендера, `GraphicsSettings`, камера, игрок, транспорт и солнце. В автоматическом режиме `rendererLodBias` содержит фактический коэффициент LOD. Сервер пропускает поля игры, для которых у рендерера нет данных.

---

## `src/engine/mid/McpServer.hpp`

**Назначение:** Интерфейс фонового MCP JSON-RPC сервера поверх stdio (включается в Debug при `GCK_ENABLE_MCP=ON`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `McpServer` (PIMPL).

### Класс `McpServer`

- `GCK_ENGINE_API McpServer(GpuContext& gpu, void* windowHandle)` — запускает фоновый поток `std::jthread`, обслуживающий stdin/stdout при подключении через pipe.
- `GCK_ENGINE_API ~McpServer()` — сигнализирует остановку, отменяет синхронный ввод (`CancelSynchronousIo`) и дожидается завершения рабочего потока.
- `GCK_ENGINE_API void ProcessMainThread(EngineContextView engine, IGame& game)` — выполняет на главном потоке в начале кадра не более одной отложенной задачи от MCP-потока.
- `GCK_ENGINE_API void OnFramePresented() noexcept` — увеличивает счётчик завершённых кадров и будит ожидающих `wait_frames`.

---

## `src/engine/mid/McpServer.cpp`

Сервер принимает JSON-RPC 2.0 по stdio. Доступны 17 инструментов — `capture_frame`, `press_key`, `mouse_input`, `wait_frames`, `get_stats`, `set_camera`, `set_settings`, `set_sun`, `record_video` и восемь [команд инспектора](#инструменты-инспектора).

**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `struct McpServer::Impl` — хранит синхронизацию с главным потоком; методы:
  - `void RunOnMainThread(std::stop_token stop, std::function<void(EngineContextView, IGame&)> fn)` — ждёт начала задачи до 5 секунд. Отменяет только задачу в очереди. Если главный поток уже забрал функцию, дожидается её завершения до освобождения захваченных данных и передаёт исключение вызывающему потоку.
  - `void WaitFrames(std::stop_token stop, std::uint32_t count)` — детерминированно ждёт завершения `count` кадров с ограниченным таймаутом.
  - Декомпозированные обработчики инструментов (`HandleCaptureFrame`, `HandlePressKey`, `HandleMouseInput`, `HandleSetCamera`, `HandleSetSettings`, `HandleSetSun`, `HandleRecordVideo`) с использованием парсеров `TryParse*` из `GraphicsSettings.hpp`.
  - `nlohmann::json HandleRequest(std::string_view line, std::stop_token stop, bool& initialized)` — диспетчер JSON-RPC (`server/discover`, `initialize`, `ping`, `tools/list`, `tools/call`).
  - `void Serve(HANDLE input, HANDLE output, std::stop_token stop)` — цикл чтения построчного JSON из Win32 pipe.
- `(anon) std::optional<UINT> ParseVirtualKey(std::string_view key) noexcept` и `void PostKeyEvent(HWND window, UINT vk, std::string_view action)` — маппинг имён клавиш и отправка `WM_KEYDOWN`/`WM_KEYUP` окну.
- `(anon) std::string EncodePng(const FramePixels& pixels, std::uint32_t scale)` — масштабирование (1×–4×) и кодирование в 24bpp BGR PNG через WIC + Base64. Во время записи видео `HandleCaptureFrame` копирует только выбранный прямоугольник и освобождает `captureMutex` до кодирования. Вне записи читает напрямую из GPU readback.
- `(anon) void SetJsonResult(Json& result, Json data)` — заполняет `structuredContent` и совместимое текстовое представление.
- `(anon) Json BuildToolList()` и `Json StateToJson(const McpGameState& s)` — схемы инструментов MCP и сериализация телеметрии.
- `(anon) bool WriteResponse(HANDLE output, const Json& response)` — запись JSON-строки в pipe.

---

## `src/engine/mid/McpSceneInspector.hpp`

Внутренний интерфейс отладки `gck` для сборки Debug с `GCK_ENABLE_MCP=ON`. `McpSceneRequest` переносит проверенные аргументы и копию результата. Указатели на элементы сцены и GPU-ресурсы остаются на главном потоке.

- `std::optional<Vec3> ParseMcpVec3(const nlohmann::json& arr)` — проверка трёх конечных чисел для камеры и трансформаций.
- `McpSceneRequest` предоставляет `static void AppendTools(nlohmann::json& list)`, `static std::shared_ptr<McpSceneRequest> Parse(std::string_view name, const nlohmann::json& args)` и `nlohmann::json Result() const`. Рабочий поток обрабатывает JSON и получает результат после завершения кадра.
- `McpSceneInspector` привязан к главному потоку через `static thread_local McpSceneInspector* current` только при подключении по pipe. `static McpSceneInspector& Active()` требует активного рендерера.
- `bool Begin(SceneRenderer3D& renderer, const detail3d::ResourceStore3D& resources, const Camera3D& inputCamera, const GlobalLight& inputLight, WindowSize viewport, std::span<const Object3D> objects, std::span<const LocalLight> lights)` — принимает первый вызов с ненулевым размером кадра и применяет настройки камеры и света.
- `const Edit* Find(std::uint64_t id) noexcept` — находит временные изменения и отмечает экземпляр как присутствующий в кадре.
- `void EndFrame(float gpuMs) noexcept` — обновляет `PerfMonitor`, удаляет изменения исчезнувших объектов и завершает запросы. `void Detach(SceneRenderer3D& renderer) noexcept` сбрасывает привязку при смене или уничтожении рендерера.
- `bool ReadState(Window& window, McpGameState& state) const` — собирает доступную телеметрию, включая `skinnedDispatches` и `skinnedVertices`. Статистика времени кадра учитывает до 60 последних измерений.
- `void SetCamera(const McpCameraCommand& cmd)`, `void SetSettings(const McpSettingsCommand& cmd)`, `void SetSun(const McpSunCommand& cmd)` — реализации для стандартных методов `IGame`. Режим камеры `player` возвращает управление игре. Угол света задаёт азимут в плоскости XZ, скорость вращения 0,1 рад/с. Режим `vehicle`, пресеты, масштаб рендера, запись настроек, HUD и курсор требуют реализации со стороны игры.

### Инструменты инспектора

Команды работают с массивом `objects` первого прохода `SceneRenderer3D`. Интерфейс, частицы и `viewmodelObjects` в выборку не входят. Изменения действуют только на рендер, пока экземпляр присутствует в кадрах. Физика, игровые данные и файлы остаются без изменений.

| Команда | Пример аргументов | Результат |
| --- | --- | --- |
| `list_objects` | `{"offset":0,"limit":32,"visible":true}` | Объекты, `offset` и общее число совпадений `total`. Поле `visible` отражает разрешение отрисовки в инспекторе до отсечения по камере. |
| `find_object` | `{"query":"stone"}` | Поиск подстроки в имени части, пути `.gmdl` и материале. Регистр ASCII игнорируется. Фильтр `query` также доступен в `list_objects`. |
| `get_object` | `{"id":1}` | Дескриптор меша, материал, цвета, позиция, кватернион XYZW, масштаб и мировая сфера. ID берётся из ответа сервера. |
| `set_transform` | `{"id":1,"position":[1,2,3],"rotation":[0,1,0]}` | Фиксирует мировую трансформацию. Углы XYZ в радианах, порядок YXZ. Доступен `scale`. Сброс через `{"id":1,"reset":true}`. |
| `set_visibility` | `{"id":1,"visible":false}` | Исключает экземпляр из рендера и расчёта теней. Для возврата передайте `true`. |
| `highlight_object` | `{"id":1,"enabled":true}` | Оранжевая подсветка без изменения общего материала. Снятие через `false`. |
| `pick_object` | `{"x":640,"y":360}` | Приближённое пересечение луча с ближайшей сферой. При промахе `id` равен `null`. Пиксели отсчитываются сверху слева по полному снимку без увеличения. Для растянутой картинки передайте `preserveAspect:false`. |
| `list_lights` | `{"offset":0,"limit":16}` | Глобальный и локальные источники до отсечения. |

Для списков `limit` по умолчанию равен 32, допустимо от 1 до 128. Ошибочные аргументы дают JSON-RPC `-32602`, недоступный объект или режим — `isError`. Проверка из корня самостоятельной сборки с MCP требует D3D12. Соберите `cmake --build build --config Debug --target McpTestHost` и запустите `python tests/mcp_scene.py`.

---

## `src/engine/mid/McpSceneInspector.cpp`

- `(anon) Json MakeSchema(Tool tool)` и `const Json& Schema(Tool tool)` — общие схемы для `tools/list` и валидации. `bool Contains(std::string_view text, std::string_view query) noexcept` выполняет поиск без временных строк. `Json ObjectJson(const McpSceneRequest::Item& item, bool detail)` сериализует запись.
- `void McpSceneInspector::Inspect(McpSceneRequest& request, const detail3d::ResourceStore3D& resources, std::span<const Object3D> objects, std::span<const LocalLight> lights)` — обходит сцену по запросу, выбирает страницу, вычисляет пересечения и применяет изменения по ID. Использует `BuildObjectGeometry` без дополнительного GPU-прохода.
- `McpObjectId::McpObjectId() noexcept` выдаёт ID из общего атомарного счётчика движка. Реализации `IGame::ApplyMcpCamera`, `IGame::ApplyMcpSettings` и `IGame::ApplyMcpSun` делегируют команды активному инспектору.

---

## `src/engine/mid/McpVideoRecorder.hpp`

`gck::McpVideoRecorder` записывает видео в отдельном потоке. `VideoRecordOptions` задаёт путь, частоту, уменьшение размера и длительность. `VideoRecordStats` содержит статус, параметры файла, статистику и ошибку.

- `void Start(GpuContext& gpu, std::mutex& captureMutex, const VideoRecordOptions& options)` запускает запись.
- `VideoRecordStats Stop()` останавливает поток и возвращает итог. Деструктор также завершает запись.
- `[[nodiscard]] VideoRecordStats Status() const` возвращает снимок статистики, `[[nodiscard]] bool IsRecording() const` читает только флаг под блокировкой без копирования строк.

---

## `src/engine/mid/McpVideoRecorder.cpp`

`void McpVideoRecorder::RecordLoop(std::stop_token stop, GpuContext& gpu, std::mutex& captureMutex, VideoRecordOptions options)` захватывает кадры, передаёт их Media Foundation и завершает MP4. `ScopedMf` и `ScopedAudioTap` управляют временем жизни ресурсов.

- `void DownscaleRgbaToTopDownBgrx(const FramePixels& src, std::uint32_t scale, std::uint32_t dstW, std::uint32_t dstH, std::vector<std::uint8_t>& dst)` готовит пиксели.
- `void InitSinkWriter(const std::wstring& pathW, std::uint32_t width, std::uint32_t height, std::uint32_t fps, std::uint32_t audioRate, std::uint32_t audioChannels, ComPtr<IMFSinkWriter>& outWriter, DWORD& outStreamIdx, bool& outHasAudio, DWORD& outAudioStreamIdx)` создаёт поток H.264 и при возможности добавляет AAC через `bool TryAddAacAudioStream(IMFSinkWriter* writer, std::uint32_t sampleRate, std::uint32_t channels, DWORD& outAudioStreamIdx) noexcept`.
- `void WriteVideoFrame(IMFSinkWriter* writer, DWORD streamIdx, const std::vector<std::uint8_t>& bgrx, LONGLONG sampleTime100ns, LONGLONG duration100ns)` записывает кадр.
- `void WriteAudioPcm(IMFSinkWriter* writer, DWORD audioStreamIdx, const std::vector<std::int16_t>& pcm, std::uint32_t sampleRate, std::uint32_t channels, std::uint64_t& audioFramesWritten)` записывает звук по счётчику аудиокадров.

---

## `src/engine/mid/Mesh3D.hpp`

**Назначение:** Формат 3D-вершины (`Vertex3D`), компактных весов скиннинга (`SkinVertexWeights`), уровней LOD и генераторы базовых процедурных 3D-примитивов.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Vertex3D` (`sizeof == 48`) — `position`, `normal`, `tangent` (`w` = знак битангенса `+1`/`-1`), `u`, `v`.
- `SkinVertexWeights` (`sizeof == 12`) — 4 индекса костей (`uint16_t[4]`) и 4 нормализованных веса (`uint8_t[4]`, сумма `255`).
- `MaxMeshLods = 4`, `MeshLodLevel` (`indices`, `minScreenSize`), `Mesh3DData` (`vertices`, `indices`).

### Свободные функции

- `GCK_ENGINE_API Mesh3DData BuildCubeMesh(float size = 1.0f)` — строит куб с раздельными нормалями/UV/тангентами граней (24 вершины, 36 индексов).
- `GCK_ENGINE_API Mesh3DData BuildPlaneMesh(float width = 1.0f, float depth = 1.0f, std::uint32_t subdivisions = 1)` — строит горизонтальную плоскость XZ с сеткой `subdivisions × subdivisions`.
- `GCK_ENGINE_API Mesh3DData BuildSphereMesh(float radius = 0.5f, std::uint32_t slices = 20, std::uint32_t stacks = 12)` — строит UV-сферу с тангентами.
- `GCK_ENGINE_API Mesh3DData BuildCylinderMesh(float radius = 0.5f, float height = 1.0f, std::uint32_t slices = 24)` — строит боковую поверхность и верхнюю/нижнюю крышки цилиндра.

---

## `src/engine/mid/Mesh3D.cpp`

**Назначение:** Реализация генераторов процедурных примитивов `BuildCubeMesh`, `BuildPlaneMesh`, `BuildSphereMesh`, `BuildCylinderMesh`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) Vec4 ComputeTangent(Vec3 normal, Vec3 tangentDir, Vec3 expectedBitangent) noexcept` — ортогонализация тангента по Граму–Шмидту и вычисление знака битангенса `w` (`+1` или `-1`).

---

## `src/engine/mid/Model3D.hpp`

**Назначение:** Лёгкий RAII-загрузчик и владелец ресурсов приготовленных бинарных 3D-моделей `.gmdl` из VFS (свободные файлы `assets/` или `assets.gpack`): декодирование `meshoptimizer`, регистрация предзапечённых LOD-мешей, пакетная загрузка `.gtex`-материалов и связанных `.gskel`/`.ganim`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `ModelPart3D` — часть модели (`MeshHandle`, `std::shared_ptr<Material>`, `Transform3D localTransform`, `name`, `skinIndex`). При `GCK_ENABLE_MCP` поле `std::shared_ptr<const McpObjectSource> mcpSource` хранит имя части и путь к модели.
- `ModelLoadOptions` — флаги `castShadows = true`, `receiveShadows = true`.
- `PreparedModel3D` — PIMPL-результат чистой CPU-подготовки `.gmdl` (`IsValid()`, `AssetPath()`).
- `ModelPreloadBank` — явный RAII-контейнер заранее загруженных на GPU моделей (`Insert`, `Take`, `Clear`, `Count`).
- `ScopedModelPreloadScope` — стековый RAII-гард, привязывающий `ModelPreloadBank*` к вызывающему потоку для прозрачного перехвата в `Model3D::Load(...)`.
- `Model3D` — владеет зарегистрированными мешами, текстурами, материалами, скелетами и клипами.

### Класс `Model3D`

- `Model3D() = default`, `GCK_ENGINE_API ~Model3D()` — конструктор по умолчанию и RAII-деструктор (вызывает `Unload()`).
- `GCK_ENGINE_API Model3D(Model3D&& other) noexcept`, `GCK_ENGINE_API Model3D& operator=(Model3D&& other) noexcept` — перемещающие операции.
- `GCK_ENGINE_API static PreparedModel3D PrepareCpu(std::string_view assetPath, const ModelLoadOptions& options = {})` — потокобезопасное чтение `.gmdl`, декодирование `meshoptimizer` (LOD0–LOD3 и скин-весов), чтение `.gtex` в `LoadedGtex` и загрузка `.gskel`/`.ganim` полностью на CPU.
- `GCK_ENGINE_API static Model3D CommitGpu(SceneRenderer3D& renderer, PreparedModel3D&& prepared)` — загрузка подготовленных текстур и мешей на GPU в главном потоке.
- `GCK_ENGINE_API static Model3D Load(SceneRenderer3D& renderer, std::string_view assetPath, const ModelLoadOptions& options = {})` — сначала проверяет активный `ScopedModelPreloadScope`, иначе вызывает `CommitGpu(renderer, PrepareCpu(assetPath, options))`.
- `GCK_ENGINE_API static std::shared_ptr<AnimationClipAsset> LoadAnimation(const SkeletonAsset& skeleton, std::string_view ganimPath)` — загружает отдельный приготовленный клип `.ganim` с проверкой `skeletonHash` относительно `skeleton`.
- `bool IsLoaded() const noexcept` — проверяет, что модель привязана к рендереру и содержит части.
- `GCK_ENGINE_API void Unload() noexcept` — выгружает из `SceneRenderer3D` принадлежащие модели меши/текстуры и очищает массивы.
- `std::span<const ModelPart3D> Parts() const noexcept`, `std::span<const std::shared_ptr<Material>> Materials() const noexcept` — доступ к частям и материалам.
- `bool HasSkeleton() const noexcept`, `std::shared_ptr<SkeletonAsset> Skeleton(std::size_t index = 0) const noexcept`, `std::span<const std::shared_ptr<SkeletonAsset>> Skeletons() const noexcept`, `std::span<const std::shared_ptr<AnimationClipAsset>> Animations() const noexcept` — доступ к загруженным скелетам и клипам.
- `GCK_ENGINE_API std::shared_ptr<AnimationClipAsset> FindAnimation(std::string_view name) const noexcept` — поиск клипа по точному имени.
- `Vec3 BoundsMin() const noexcept`, `BoundsMax()`, `BoundsCenter()`, `BoundsSize()` — AABB-границы модели.
- `GCK_ENGINE_API std::size_t AppendInstances(std::vector<Object3D>& outObjects, const Transform3D& rootTransform = {}, Color3f colorTint = {1.0f, 1.0f, 1.0f}) const` — добавляет по одному `Object3D` на каждую часть модели и возвращает стартовый индекс.
- `GCK_ENGINE_API void UpdateInstances(std::span<Object3D> objects, std::size_t firstIndex, const Transform3D& rootTransform) const noexcept` — обновляет мировые трансформации инстансов без аллокаций.
- `GCK_ENGINE_API Animator CreateAnimator(std::size_t skeletonIndex = 0) const` — создаёт `Animator` для указанного скелета модели.
- `GCK_ENGINE_API void BindAnimator(std::span<Object3D> objects, std::size_t firstIndex, const Animator& animator, std::int32_t skinIndex = 0, float boundsPadding = 0.5f) const noexcept` — прикрепляет/обновляет `SkinnedPose` от `animator` на скиннинговых частях модели.

---

## `src/engine/mid/Model3D.cpp`

**Назначение:** Реализация бинарного загрузчика `.gmdl` (без `cgltf`, `ufbx`, `tinyobjloader` и `ozz_animation_offline`): валидация заголовка и секций `GmdlHeader`, пакетная дедуплицированная загрузка `.gtex`, декодирование `meshopt_decodeVertexBuffer`/`meshopt_decodeIndexBuffer` (или raw), пакетная регистрация предзапечённых LOD0–LOD3 через `RegisterMeshesWithLods`, массовая выгрузка в `Unload()` через `UnregisterMeshes`/`UnloadTextures` и загрузка `.gskel`/`.ganim`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- При `GCK_ENABLE_MCP` метод `CommitGpu` создаёт метаданные один раз на часть, а `AppendInstances` передаёт экземплярам общий указатель.
- `(anon) ComputeModelCacheKey(...)`, `PreparedModelMaterial`, `PreparedModelMesh`, `PreparedModelPart`, `PreparedModel3D::Data`, `ModelPreloadBank::Entry`, `thread_local ModelPreloadBank* gActiveModelPreloadBank` — структуры промежуточного CPU-состояния и RAII-банка предзагрузки.
- `(anon) template <typename T> T ReadPodAt(std::span<const std::uint8_t> bytes, std::uint64_t offset) noexcept` — безопасное чтение POD-структуры по смещению через `std::memcpy`.

---

## `src/engine/mid/Navigation.hpp`

**Назначение:** RAII-подсистема навигации поверх Recast & Detour (PIMPL скрывает заголовки Recast/Detour): сбор геометрии уровня (`NavMeshGeometry`), тайловый NavMesh с динамическими OBB-препятствиями (`DetourTileCache`), многоагентный steering/RVO (`DetourCrowd`) и прямые запросы пути без аллокаций.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `NavMeshBuildSettings`, `NavObstacleId`, `NavAgentId`, `NavAgentDesc`, `NavAgentState`, `NavMeshGeometry`, `NavMesh`.

### Хендлы `NavObstacleId` / `NavAgentId`

- `NavObstacleId` — `{ uint32_t value = 0; }`, `IsValid() const noexcept`.
- `NavAgentId` — `{ int32_t value = Invalid; uint32_t generation = 0; }`, `IsValid() const noexcept` (`value >= 0 && generation != 0`).
- `constexpr bool operator==(const NavObstacleId&) const noexcept = default` / `operator==(const NavAgentId&) const noexcept = default`.

### Класс `NavMeshGeometry`

- `GCK_ENGINE_API NavMeshGeometry() = default` / `GCK_ENGINE_API ~NavMeshGeometry() = default`.
- `GCK_ENGINE_API void AddTerrain(const Terrain& terrain, std::uint32_t sampleStride = 2)` — делегирует в `AddHeightfield(...)` для готового `Terrain`.
- `GCK_ENGINE_API void AddHeightfield(std::span<const float> heights, std::uint32_t resolution, float worldSizeX, float worldSizeZ, Vec3 origin, std::uint32_t sampleStride = 2)` — потокобезопасная триангуляция heightfield по сырым высотам с шагом `sampleStride` (пригодна для фоновой сборки NavMesh).
- `GCK_ENGINE_API void AddBox(Vec3 center, Vec3 halfExtents, Quat rotation = QuatIdentity())` — добавляет ориентированный бокс в геометрию запекания.
- `GCK_ENGINE_API void AddMesh(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices, const Mat4& worldTransform = Mat4Identity())` — добавляет индексированный меш с мировой матрицей.
- `GCK_ENGINE_API void Clear() noexcept` — очищает накопленные вершины и индексы.
- `std::span<const float> Vertices() const noexcept`, `std::span<const int> Indices() const noexcept`, `bool Empty() const noexcept`.

### Класс `NavMesh`

- `GCK_ENGINE_API static std::unique_ptr<NavMesh> Build(const NavMeshGeometry& geometry, const NavMeshBuildSettings& settings = {})` — запекает тайловый `dtNavMesh` + `dtTileCache` + `dtCrowd` из накопленной геометрии.
- `GCK_ENGINE_API ~NavMesh()` — деструктор.
- `GCK_ENGINE_API NavObstacleId AddBoxObstacle(Vec3 center, Vec3 halfExtents, float yawRadians)` — добавляет динамическое ориентированное препятствие в `DetourTileCache`.
- `GCK_ENGINE_API void RemoveObstacle(NavObstacleId id)` — удаляет динамическое препятствие.
- `GCK_ENGINE_API NavAgentId AddAgent(const NavAgentDesc& desc)` — регистрирует агента `DetourCrowd` и возвращает стабильный `NavAgentId`.
- `GCK_ENGINE_API void RemoveAgent(NavAgentId id) noexcept` — удаляет агента.
- `GCK_ENGINE_API void SetAgentActive(NavAgentId id, bool active, Vec3 teleportPosition = {}) noexcept` — деактивирует агента или переактивирует/телепортирует его в новую позицию.
- `GCK_ENGINE_API void SyncAgentPosition(NavAgentId id, Vec3 position, bool resetVelocity = false) noexcept` — синхронизирует позицию активного агента `DetourCrowd` без удаления из RVO (при необходимости сбрасывая скорость, чтобы остановленные враги оставались препятствиями).
- `GCK_ENGINE_API void SetAgentTarget(NavAgentId id, Vec3 targetPosition) noexcept` — задаёт целевую точку движения агенту, выбирая кратчайший беспетлевой коридор по прямой видимости или боковому обходу препятствий без лишних круговых петель.
- `GCK_ENGINE_API void StopAgent(NavAgentId id) noexcept` — сбрасывает текущую цель движения агента и обнуляет его векторы скорости.
- `GCK_ENGINE_API void SetAgentMaxSpeed(NavAgentId id, float maxSpeed) noexcept` — обновляет максимальную скорость агента.
- `GCK_ENGINE_API NavAgentState GetAgentState(NavAgentId id) const noexcept` — возвращает текущую позицию, скорость и флаги активности агента.
- `GCK_ENGINE_API void Update(float dt)` — обновляет пересборку тайлов `DetourTileCache` (до 4 шагов за кадр) и симулирует `DetourCrowd`.
- `GCK_ENGINE_API std::size_t FindPath(Vec3 start, Vec3 end, std::span<Vec3> outWaypoints) const noexcept` — строит сглажённый путь в буфер вызывающей стороны без аллокаций.
- `GCK_ENGINE_API std::optional<Vec3> FindNearestPoint(Vec3 position, Vec3 searchExtents = {4.0f, 8.0f, 4.0f}) const noexcept` — проецирует точку на ближайший полигон NavMesh.
- `GCK_ENGINE_API std::uint32_t TileCount() const noexcept` / `GCK_ENGINE_API std::uint32_t ActiveObstacleCount() const noexcept` — число построенных тайлов и активных динамических препятствий.

---

## `src/engine/mid/Navigation.cpp`

**Назначение:** Реализация `NavMeshGeometry` и `NavMesh` поверх `Recast`, `Detour`, `DetourTileCache` и `DetourCrowd`: пространственное распределение треугольников по тайлам при запекании, линейный арена-аллокатор тайлов без аллокаций в кадре, поколенческие агенты, потокобезопасный пул `dtNavMeshQuery` и O(N) RVO-обход препятствий.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct LinearTileCacheAlloc final : dtTileCacheAlloc` — переиспользуемый линейный буфер памяти для `DetourTileCache` с UB-безопасной проверкой принадлежности указателя через `std::less<>`.
- `(anon) struct PassthroughCompressor final : dtTileCacheCompressor` — копирующий in-memory компрессор слоёв тайлов без внешних зависимостей.
- `(anon) struct DefaultTileCacheMeshProcess final : dtTileCacheMeshProcess` — помечает проходимые полигоны флагом `kWalkableFlag` при сборке тайлов.
- `(anon) dtCrowdAgentParams BuildCrowdParams(const NavAgentDesc& desc) noexcept` — заполнение параметров агента `DetourCrowd` с флагами сглаживания пути и RVO-сепарации.
- `NavMeshGeometry::AddHeightfield` добавляет `origin.y` к высотам и триангулирует по диагонали `(0,0)-(1,1)`; `NavMeshGeometry::AddMesh` проверяет границы индексов и инвертирует обход вершин при отрицательном определителе матрицы трансформации.
- `NavMesh::Impl` — хранит RAII-обёртки `dtNavMesh`, `dtNavMeshQuery`, `dtTileCache`, `dtCrowd`, поколенческие слоты агентов (`ResolveAgent`), множество `activeObstacles`, защищённый мьютексом пул `queryPool` для потокобезопасных `FindPath`/`FindNearestPoint`, а также стек/таблицу O(N)-схлопывания петель коридора в `SetAgentTarget` без аллокаций на горячем пути (в `NavMesh::Build` проверяет 14-битный лимит тайлов и согласует `walkableClimb` с `agentMaxSlopeDegrees`).

---

## `src/engine/mid/Object3D.hpp`

**Назначение:** Лёгкий 3D-объект сцены, объединяющий `Transform3D`, `MeshHandle`, `std::shared_ptr<Material>`, цветовой оттенок и расширения (`RigidBody`, `SkinnedPose` и др.).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Object3D`.

При `GCK_ENABLE_MCP` у `Object3D` есть поля `McpObjectId mcpId` и `std::shared_ptr<const McpObjectSource> mcpSource`. `McpObjectSource` хранит строки `name` и `assetPath`. Для процедурной геометрии источник необязателен. После изменения конфигурации MCP следует пересобрать движок и потребителей заголовков вместе.

- `GCK_ENGINE_API McpObjectId() noexcept` и `McpObjectId(const McpObjectId&) noexcept` выдают новый числовой `value`. `McpObjectId& operator=(const McpObjectId&) noexcept` сохраняет ID получателя.
- `McpObjectId(McpObjectId&& other) noexcept` и `McpObjectId& operator=(McpObjectId&& other) noexcept` переносят ID вместе с экземпляром.

### Класс `Object3D`

Публичные поля: `Transform3D transform{}`, `std::shared_ptr<Material> material`, `Color3f colorTint{1.0f, 1.0f, 1.0f}`.

- `explicit Object3D(MeshHandle mesh = {}, Transform3D transform = {}, std::shared_ptr<Material> material = nullptr, Color3f colorTint = {1.0f, 1.0f, 1.0f})` — создаёт 3D-объект с мешем, трансформацией, материалом и оттенком.
- `MeshHandle Mesh() const noexcept` / `void SetMesh(MeshHandle mesh) noexcept` — чтение и смена дескриптора меша.
- `void SetMaterial(std::shared_ptr<Material> newMaterial) noexcept` / `const std::shared_ptr<Material>& GetMaterial() const noexcept` — установка и получение разделяемого материала.
- `template <typename T, typename... Args> std::remove_cvref_t<T>& AddExtension(Args&&... args)` — добавляет расширение типа `T` в `ExtensionSet`.
- `template <typename T> std::remove_cvref_t<T>* GetExtension() noexcept` и `const` версия — возвращает указатель на расширение или `nullptr`.
- `template <typename T> bool HasExtension() const noexcept` — проверяет наличие расширения.
- `template <typename T> bool RemoveExtension() noexcept` — удаляет расширение.
- `std::size_t ExtensionCount() const noexcept` — возвращает число расширений объекта.

---

## `src/engine/mid/Particles.hpp`

**Назначение:** Плотный предвыделенный CPU-пул 3D-частиц (swap-and-pop, эмиттеры, линейный HDR-цвет, растяжение по скорости, flipbook) без аллокаций на горячем пути.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `ParticleBlendMode` (`Alpha = 0`, `Additive = 1`), `ParticleShape` (`SoftDisc = 0`, `Spark = 1`, `Ring = 2`, `CloudPuff = 3`).
- `ParticleColor` (`r`, `g`, `b`, `a`), `ParticleSpawnDesc`, `ParticleEmitter`, `ParticleEmitterHandle` (`index`, `generation`, `IsValid()`), `ParticleRenderData`.
- `ParticleSystem` — класс управления эмиттерами и частицами.

### Класс `ParticleSystem`

- `GCK_ENGINE_API explicit ParticleSystem(std::size_t maxParticles = 4096, std::uint32_t seed = 0x5EED1234u)` — предвыделяет буферы `particles_` и `renderData_` под `maxParticles` и инициализирует xorshift32-ГПСЧ.
- `GCK_ENGINE_API void Update(float deltaTime)` — проверяет конечность `deltaTime` и `rate`, обновляет эмиттеры, в одном проходе интегрирует физику (с экспоненциальным затуханием `std::exp(-drag * dt)`), удаляет истёкшие через swap-and-pop и заполняет `renderData_`.
- `GCK_ENGINE_API void Emit(const ParticleSpawnDesc& desc)` — создаёт одну частицу со случайным разбросом из `desc` (если пул не заполнен).
- `GCK_ENGINE_API void EmitBurst(const ParticleSpawnDesc& desc, std::uint32_t count)` — залповый выпуск до `count` частиц в пределах свободной ёмкости пула.
- `GCK_ENGINE_API void Clear() noexcept` — удаляет все активные частицы и очищает `renderData_`.
- `GCK_ENGINE_API ParticleEmitterHandle AddEmitter(const ParticleEmitter& emitter)` — добавляет эмиттер (переиспользуя свободные слоты) и возвращает его поколенческий дескриптор.
- `GCK_ENGINE_API void RemoveEmitter(ParticleEmitterHandle handle) noexcept` — удаляет эмиттер по поколенческому дескриптору с увеличением поколения слота.
- `GCK_ENGINE_API void ClearEmitters() noexcept` — деактивирует все эмиттеры с инвалидацией существующих хендлов.
- `GCK_ENGINE_API ParticleEmitter* Emitter(ParticleEmitterHandle handle) noexcept` / `GCK_ENGINE_API const ParticleEmitter* Emitter(ParticleEmitterHandle handle) const noexcept` — O(1) доступ к эмиттеру с проверкой поколения.
- `std::size_t ActiveCount() const noexcept`, `std::size_t MaxParticles() const noexcept`, `std::span<const ParticleRenderData> RenderData() const noexcept` — счётчики и готовый буфер данных для `SceneRenderer3D`.

---

## `src/engine/mid/Particles.cpp`

**Назначение:** Реализация `ParticleSystem` (xorshift32-рандомизация, интеграция скорости с экспоненциальным затуханием, однопроходный swap-and-pop и интерполяция `ParticleRenderData` через `Math3D::Lerp`).  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) ParticleColor LerpColor(const ParticleColor& a, const ParticleColor& b, float t) noexcept` — линейная интерполяция HDR-цвета частицы через `Math3D::Lerp`.
- Приватные методы `ParticleSystem`: `float NextFloat01() noexcept`, `float NextSigned01() noexcept`, `float RangeFloat(float a, float b) noexcept` — быстрый xorshift32-генератор без обращений к стандартным распределениям.

---

## `src/engine/mid/Physics.hpp`

**Назначение:** RAII-обёртка над Jolt Physics (PIMPL скрывает заголовки Jolt): твёрдые тела (`Box`/`Sphere`/`HeightField`), `Raycast`, виртуальный контроллер персонажа `PhysicsCharacter`, колёсный транспорт `PhysicsVehicle` и сочленённые физические рэгдоллы `PhysicsRagdoll`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `MotionType` (`Static`, `Kinematic`, `Dynamic`), `ColliderLayer` (`Default`, `Sensor`, `CharacterOnly`, `Ragdoll`), `BodyId` (`Invalid = 0xFFFFFFFFu`, `IsValid()`).
- `RigidBody` — расширение `Object3D` (`bodyId`, `motionType`, `colliderOffset`, `syncTransform`).
- Описания коллайдеров и запросов: `BoxColliderDesc` (с полем `ColliderLayer layer`), `SphereColliderDesc` (с полем `ColliderLayer layer`), `HeightFieldColliderDesc`, `RaycastHit`.
- Персонаж: `CharacterGroundState` (`OnGround`, `OnSteepGround`, `InAir`), `CharacterPhysicsDesc`, `CharacterPhysicsState`, `PhysicsCharacter`.
- Транспорт: `VehicleDesc` (чистая физическая модель шасси/подвески/шин без аркадных помощников), `VehicleWheelContact`, `VehicleCollisionImpact`, `VehicleTelemetry`, `PhysicsVehicle`.
- Рэгдолл: `RagdollJointType` (`SwingTwist`, `Hinge`), `RagdollPartDesc` (поддерживает асимметричные конусы `parentTwistAxis`/`parentPlaneAxis` и шарнирные пределы `hingeMinRadians`/`hingeMaxRadians`), `RagdollDesc`, `PhysicsRagdoll`.
- Настройки и мир: `PhysicsSettings`, `Physics`.

### Класс `PhysicsCharacter`

- `GCK_ENGINE_API ~PhysicsCharacter()` — деструктор (освобождает `JPH::CharacterVirtual`).
- `GCK_ENGINE_API CharacterPhysicsState State() const noexcept` — возвращает позицию стоп, скорость, состояние/нормаль/скорость опоры и флаг приседа.
- `GCK_ENGINE_API Vec3 InterpolatedPosition(float alpha) const noexcept` — линейно интерполирует позицию между предыдущим и текущим фиксированным шагом.
- `GCK_ENGINE_API Vec3 CancelVelocityTowardsSteepSlopes(Vec3 desiredVelocity) const noexcept` — обнуляет компоненту скорости, направленную вверх по слишком крутому склону.
- `GCK_ENGINE_API void Update(Vec3 desiredVelocity, float deltaTime)` — продвигает `CharacterVirtual::ExtendedUpdate` с учётом ступенек и прилипания к полу.
- `GCK_ENGINE_API bool SetCrouched(bool crouched)` — переключает капсулу стоя/сидя; при вставании проверяет свободное место над головой и возвращает `false`, если мешает потолок.
- `GCK_ENGINE_API void Teleport(Vec3 feetPosition)` — мгновенно перемещает персонажа, сбрасывает скорость и обновляет контакты.

### Класс `PhysicsVehicle`

Порядок колёс: `0 = Front-Left`, `1 = Front-Right`, `2 = Rear-Left`, `3 = Rear-Right`.

- `GCK_ENGINE_API ~PhysicsVehicle()` — удаляет `VehicleConstraint`, step-listener и тело из `PhysicsSystem`.
- `GCK_ENGINE_API void SetDriverInput(float forward, float right, float brake, float handBrake)` — передаёт газ, руль, тормоз и ручник в контроллер (пробуждает спящее авто только при газе или рулении).
- `GCK_ENGINE_API Transform3D InterpolatedChassisTransform(float alpha) const noexcept` — интерполированная мировая трансформация шасси.
- `GCK_ENGINE_API Transform3D InterpolatedWheelTransform(std::size_t wheelIndex, float alpha) const noexcept` — интерполированная мировая трансформация колеса (`0..3`).
- `GCK_ENGINE_API VehicleTelemetry Telemetry() const noexcept` — возвращает позицию, вращение, скорость (м/с и км/ч), текущую передачу, обороты двигателя и флаг касания земли.
- `GCK_ENGINE_API VehicleWheelContact WheelContact(std::size_t wheelIndex) const noexcept` — возвращает контакт, проскальзывания, сжатие подвески и силу опоры для колеса.
- `GCK_ENGINE_API std::optional<VehicleCollisionImpact> ConsumeCollisionImpact() noexcept` — потокобезопасно забирает сильнейшее зафиксированное столкновение кузова с предыдущего чтения.
- `GCK_ENGINE_API BodyId ChassisBodyId() const noexcept` — возвращает `BodyId` шасси (для игнорирования в `Raycast`).
- `GCK_ENGINE_API void Teleport(Vec3 position, Quat rotation = QuatIdentity())` — перемещает авто, сбрасывает скорости, обороты, трансмиссию и warm-start.

### Класс `PhysicsRagdoll`

- `GCK_ENGINE_API ~PhysicsRagdoll()` — деструктор (при активности снимает рэгдолл с `PhysicsSystem` до уничтожения тел и ограничений).
- `GCK_ENGINE_API void Activate(std::span<const Transform3D> initialPartWorldTransforms, Vec3 initialLinearVelocity = {})` — размещает капсулы рэгдолла в стартовой позе, сбрасывает warm-start ограничений и включает симуляцию.
- `GCK_ENGINE_API void Deactivate()` — снимает тела и ограничения рэгдолла из `PhysicsSystem` без освобождения настроек (для респавна).
- `GCK_ENGINE_API bool IsActive() const noexcept` / `GCK_ENGINE_API std::size_t PartCount() const noexcept` — состояние активности и число звеньев.
- `GCK_ENGINE_API void AddImpulse(Vec3 impulse)` / `GCK_ENGINE_API void AddPartImpulse(std::size_t partIndex, Vec3 impulse, Vec3 worldPoint)` / `GCK_ENGINE_API void AddImpulseAtWorldPoint(Vec3 impulse, Vec3 worldPoint)` — прикладывает импульс ко всему рэгдоллу, к конкретной части или к ближайшей к точке попадания кости с частичным распределением по телу.
- `GCK_ENGINE_API void ReadPartWorldTransforms(std::span<Transform3D> outTransforms, float alpha = 1.0f) const noexcept` / `GCK_ENGINE_API Vec3 RootPosition(float alpha = 1.0f) const noexcept` — читает интерполированные мировые позы звеньев и позицию корня без аллокаций.

### Класс `Physics`

- `GCK_ENGINE_API static std::unique_ptr<Physics> Create(const PhysicsSettings& settings = {})` — инициализирует Jolt `PhysicsSystem`, временный аллокатор и общий `JobSystem` (если передан).
- `GCK_ENGINE_API ~Physics()` — деструктор.
- `GCK_ENGINE_API BodyId AddBox(Object3D& object, const BoxColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddSphere(Object3D& object, const SphereColliderDesc& desc)` — создают `BoxShape` / `SphereShape`, прикрепляя `RigidBody` к `object`.
- `GCK_ENGINE_API BodyId AddBox(const Transform3D& transform, const BoxColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddSphere(const Transform3D& transform, const SphereColliderDesc& desc)` — ECS-совместимые перегрузки без `Object3D`.
- `GCK_ENGINE_API BodyId AddHeightField(const HeightFieldColliderDesc& desc)` — создаёт статический коллайдер `HeightFieldShape` для сетки `N × N`.
- `GCK_ENGINE_API void RemoveBody(BodyId id)` и `GCK_ENGINE_API void RemoveBody(Object3D& object)` — удаляет и уничтожает тело (вторая перегрузка также снимает `RigidBody` с `object`).
- `GCK_ENGINE_API void SetBodyTransform(BodyId id, Vec3 position, Quat rotation, Vec3 linearVelocity = {}, Vec3 angularVelocity = {})` — устанавливает позицию, ориентацию, скорости и синхронизирует снимок интерполяции.
- `GCK_ENGINE_API void AddImpulse(BodyId id, Vec3 impulse)` / `GCK_ENGINE_API void AddImpulseAtPoint(BodyId id, Vec3 impulse, Vec3 worldPoint)` — прикладывает импульс к телу (в центр масс или в точку).
- `GCK_ENGINE_API std::optional<RaycastHit> Raycast(Vec3 origin, Vec3 direction, float maxDistance, BodyId ignoreBody = {}, bool hitSensors = true) const noexcept` — выполняет луч-запрос в узкой фазе Jolt с опциональным исключением одного тела и фильтрацией сенсорных хитбоксов (`hitSensors`).
- `GCK_ENGINE_API std::unique_ptr<PhysicsCharacter> CreateCharacter(const CharacterPhysicsDesc& desc)` — создаёт виртуальный коллайдер персонажа.
- `GCK_ENGINE_API std::unique_ptr<PhysicsVehicle> CreateVehicle(const VehicleDesc& desc)` — создаёт колёсный автомобиль с 4-колёсным `WheeledVehicleController`.
- `GCK_ENGINE_API std::unique_ptr<PhysicsRagdoll> CreateRagdoll(const RagdollDesc& desc)` — создаёт неактивный сочленённый `PhysicsRagdoll` со звеньями `SwingTwistConstraint` и/или `HingeConstraint` и стабилизацией масс/инерций.
- `GCK_ENGINE_API void OptimizeBroadPhase()` — оптимизирует дерево broad-phase после массового добавления статических тел.
- `GCK_ENGINE_API void Step(float deltaTime, const std::function<void(float)>& onFixedStep = {})` — выполняет фиксированные шаги физического симулятора с колбэком `onFixedStep` на каждом шаге и сохранением снимков для интерполяции.
- `GCK_ENGINE_API float InterpolationAlpha() const noexcept` — возвращает долю оставшегося в аккумуляторе времени `[0, 1]`.
- `GCK_ENGINE_API bool TryGetInterpolatedTransform(BodyId id, Vec3& outPosition, Quat& outRotation) const noexcept` — читает интерполированную мировую позу тела по `BodyId` без `Object3D` (используется `PhysicsSyncSystem`).
- `GCK_ENGINE_API void SyncToObjects(std::span<Object3D> objects) const noexcept` — записывает интерполированные позы твёрдых тел в `Object3D::transform`.
- `GCK_ENGINE_API std::uint32_t BodyCount() const noexcept` / `GCK_ENGINE_API std::uint32_t ActiveBodyCount() const noexcept` — общее число тел и число активных тел.

---

## `src/engine/mid/PhysicsInternal.hpp`

**Назначение:** Общий внутренний заголовок подсистемы физики: слои/фильтры Jolt (`ObjectLayers`, `BroadPhaseLayers`), адаптер `JoltJobSystemAdapter` (поверх `gck::JobSystem` без strict-aliasing нарушений), отслеживание `BodyId` по поколениям слотов (`DynamicBodySlot`), а также определения `Physics::Impl`, `PhysicsCharacter::Impl`, `PhysicsVehicle::Impl` и `PhysicsRagdoll::Impl`.  
**Пространство имён:** `gck::detail_phys`, `gck`

---

## `src/engine/mid/Physics.cpp`

**Назначение:** Реализация ядра `Physics` поверх Jolt Physics v5.7.0 (`JoltRuntimeLease`, `TempAllocatorImplWithMallocFallback`, твёрдые тела с проверкой `BodyId` и повёрнутым `colliderOffset`, проверка `EPhysicsUpdateError`, контакты шасси/сфер, raycast и интерполяция активных тел без обновления спящих).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsCharacter.cpp`

**Назначение:** Реализация виртуального контроллера персонажа `PhysicsCharacter` поверх `JPH::CharacterVirtual` (`CharacterContactListenerImpl`, обновление с учётом `CharacterPhysicsDesc::mass`, присед, телепорт и интерполяция позиции).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsVehicle.cpp`

**Назначение:** Реализация физической 4-колёсной модели транспорта `PhysicsVehicle` поверх Jolt `WheeledVehicleController` и `SlopeFilteredWheelTester` (честная симуляция подвески, дифференциала и трения шин без аркадных оверрайдов).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsRagdoll.cpp`

**Назначение:** Реализация сочленённых рэгдоллов `PhysicsRagdoll` поверх `JPH::Ragdoll` (`SwingTwist`/`Hinge` ограничения, стабилизация масс/инерций, импульсы и zero-allocation интерполяция поз).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PresentPass3D.hpp`

**Назначение:** Расширяемый интерфейс игровых проходов презентации / полноэкранной постобработки, заменяющих стандартный swapchain-композит `SceneRenderer3D` (`SetPresentPass`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `PresentPassContext` — контекст вывода (`frameSlot`, `offscreenSize`, `colorFormat`, `ldrSrv`, `ldrTexture`, `linearDepthSrv`, `view`, `invView`, `proj`, `viewmodelProj`, `light`, `atmosphere`).
- `IPresentPass3D` — абстрактный интерфейс с методом `virtual void DrawPresent(nri::CommandBuffer& commands, const PresentPassContext& ctx) = 0`.

---

## `src/engine/mid/SceneRenderer3D.hpp`

**Назначение:** Фасад 3D-рендерера сцены: управление ресурсами (`MeshHandle`/`TextureHandle`), качеством MSAA/теней/LOD, атмосферой, SSAO и оркестрация всех offscreen-проходов (включая единый общий пул дескрипторов и отложенное освобождение) и финальной композиции в swapchain.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `TextureCreateRequest3D` (`detail3d::TextureCreateRequest`), `MeshUploadRequest3D` (`detail3d::MeshUploadRequest`), `ViewmodelRenderSettings`, `TextureFilter3D` (`Linear = 0`, `Nearest = 1`), `RenderStats3D`.
- `#ifndef NDEBUG` `DebugViewMode` (`Final`, `ShadowMask`, `Ssao`, `Normals`, `Depth`).
- `SceneRenderer3D` (константы: `ShadowMapSize`, `CascadeCount`, `ShadowMapCount`, `MsaaSamples`, `HdrFormat`, `BloomMipCount`, `MaxMaterialTextures`, `MaxLocalLights`, `MaxLocalShadowSlices`).

### Класс `SceneRenderer3D`

- `GCK_ENGINE_API static std::unique_ptr<SceneRenderer3D> Create(GpuContext& gpu, std::uint32_t initialObjectCapacity = 64)` — создаёт и инициализирует рендерер и все внутренние проходы.
- `GCK_ENGINE_API ~SceneRenderer3D()` — ждёт простоя GPU (`WaitIdle`) и освобождает все ресурсы через `NriUnique` и `GpuRingBuffer`.
- `GCK_ENGINE_API MeshHandle RegisterMesh(...)` / `RegisterMeshWithLods(...)` / `RegisterSkinnedMesh(...)` / `RegisterSkinnedMeshWithLods(...)` / `RegisterMeshesWithLods(std::span<const MeshUploadRequest3D>)` — одиночная и пакетная регистрация статических и скиннинговых мешей (с предзапечёнными уровнями LOD).
- `GCK_ENGINE_API bool UnregisterMesh(MeshHandle handle)` / `GCK_ENGINE_API std::uint32_t UnregisterMeshes(std::span<const MeshHandle> handles)` — отложенное освобождение слотов мешей и их диапазонов в GPU-буферах.
- `GCK_ENGINE_API TextureHandle LoadTexture(...)` / `LoadTextures(...)` / `UploadPreparedTextures(...)` / `CreateTexture(...)` / `CreateTextures(...)` / `UnloadTexture(...)` / `UnloadTextures(...)` — нативная загрузка `.gtex`, отправка на GPU подготовленных в фоне `LoadedGtex`, создание процедурных RGBA8-текстур и отложенная выгрузка из `materialTextureSet_`.
- `void SetAtmosphere(const AtmosphereSettings& atmosphere) noexcept` / `const AtmosphereSettings& Atmosphere() const noexcept` — настройка неба/тумана/облаков; при изменении цветов неба/земли помечает IBL для inline-перепекания.
- `GCK_ENGINE_API void Warmup(WindowSize renderViewport, nri::Format swapChainFormat)` — заранее запекает IBL и создаёт offscreen-таргеты/PSO до первого кадра.
- `void SetSsao(...)` / `Ssao()`, `SetPostProcess(...)` / `PostProcess()`, `SetLodBias(...)` / `LodBias()`, `LastFrameStats()` — inline-геттеры и сеттеры параметров проходов и статистики.
- `GCK_ENGINE_API void SetMsaaMode(MsaaMode mode)` / `GetMsaaMode()` / `ActiveMsaaSamples()` / `MaxSupportedMsaaMode()` / `Gpu()` — смена уровня MSAA с пересозданием MSAA PSO и таргетов, доступ к числу сэмплов и `GpuContext`.
- `GCK_ENGINE_API void AddHdrPass(IHdrRenderPass3D* pass)` / `RemoveHdrPass(IHdrRenderPass3D* pass) noexcept` — регистрация и удаление пользовательских игровых проходов, исполняемых в MSAA HDR-проходе.
- `void SetPresentPass(IPresentPass3D* pass) noexcept` / `IPresentPass3D* PresentPass() const noexcept` — подключение пользовательского прохода презентации / полноэкранной постобработки, получающего offscreen LDR-текстуру вместо стандартного композита.
- `void SetVertexSnapGrid(float gridX, float gridY) noexcept` / `float VertexSnapGridX() const noexcept` / `float VertexSnapGridY() const noexcept` — опциональная сетка квантования вершин в NDC (`0` = отключено).
- `void SetTextureFilter(TextureFilter3D filter) noexcept` / `TextureFilter3D TextureFilter() const noexcept` — выбор фильтрации текстур материалов (`Linear` или `Nearest`).
- `GCK_ENGINE_API void SetShadowQuality(ShadowQuality quality)` / `GetShadowQuality()` — смена разрешения каскадов CSM и Far Shadow Map.
- `#ifndef NDEBUG`: `SetDebugWireframe(bool)`, `DebugWireframe()`, `SetDebugView(DebugViewMode)`, `DebugView()` — отладочный каркас и режимы визуализации буферов.
- `GCK_ENGINE_API void RenderOffscreenPasses(...)` — выполняет compute-скиннинг, inline IBL-перепекание, CSM + Far Shadow Map, MSAA Depth Pre-pass, SSAO, Temporal Shadow Filtering, HDR PBR + Skybox + `IHdrRenderPass3D` (`DrawHdr`) + частицы, проход viewmodel (включая `DrawViewmodelHdr` и независимую отрисовку viewmodel-частиц с `fogMaxOpacity = 0`) и Resolve + Bloom + AA pre-passes (с обязательной записью LDR при активном `presentPass_`).
- `GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, nri::Format colorFormat)` — вызывает пользовательский `IPresentPass3D::DrawPresent` (если установлен) либо выводит итоговую композицию пост-обработки в swapchain.

---

## `src/engine/mid/SceneRenderer3D.cpp`

**Назначение:** Реализация `SceneRenderer3D`: единый общий пул дескрипторов, `ShadowSystem3D`, frustum-culling объектов и локальных источников света, экранный выбор LOD, front-to-back сортировка батчей, `GpuRingBuffer` для констант/инстансов/огней и запись всех проходов рендера.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `BuildObjectGeometry` из `renderer3d/ObjectGeometry.hpp` обслуживает объекты сцены и viewmodel. При `GCK_ENABLE_MCP` первый рендер сцены в кадре вызывает `McpSceneInspector::Begin`. Временная трансформация участвует в отсечении и тенях, подсветка меняет данные одного экземпляра в существующем GPU-буфере.
- Приватные методы `SceneRenderer3D`:
  - `Initialize()` — проверка аппаратной поддержки MSAA, создание pipeline layout, единого общего пула дескрипторов и подсистем (`ShadowSystem3D`, `ShadowMap3D`, `TemporalShadowPass`, `IblBaker`, `ResourceStore3D`, `PostProcess3D`, `ParticleRenderer3D`).
  - `SyncFrameDescriptorSet(std::uint32_t frameSlot)` — обновление дескрипторов кадра только при реальной смене ресурсов/буферов.
  - `CreateShadowPipeline()`, `CreateMsaaPipelines()` — создание PSO (`shadow`, `depthPrepass`, `main`, `skybox`, `wireframe`).

---

## `src/engine/mid/Shadow.hpp`

**Назначение:** Простое расширение для `Material`/`Object3D`, задающее параметры отбрасывания и приёма теней.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Shadow` — `{ bool cast = true; bool receive = true; float bias = 0.0008f; float normalBias = 0.02f; float strength = 0.85f; }`.

---

## `src/engine/mid/Sprite.hpp`

**Назначение:** Лёгкое описание 2D-спрайта (трансформация в долях экрана и имя загруженного текстурного ресурса).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Sprite`.

### Класс `Sprite`

Публичное поле: `Transform transform`.

- `Sprite(Position2D position, std::string resourceName, std::optional<Size2D> size = std::nullopt, float rotationRadians = 0.0f)` — создаёт спрайт с позицией, именем ресурса и опциональным размером/поворотом.
- `std::string_view ResourceName() const noexcept` — возвращает имя текстурного ресурса.

---

## `src/engine/mid/SpriteMesh.hpp`

**Назначение:** Структуры и генератор плотного триангулированного меша (tight mesh) по альфа-каналу спрайта для снижения overdraw.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `SpriteVertex` (`u`, `v`), `SpriteMeshOptions` (`tightMesh`, `alphaThreshold`, `rdpEpsilon`, `paddingPixels`), `SpriteMeshStats` (`vertexCount`, `triangleCount`), `SpriteMesh`.

### Свободные функции

- `GCK_ENGINE_API SpriteMesh BuildSpriteMesh(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba, const SpriteMeshOptions& options = {})` — строит либо обычный квад, либо плотный меш островов с отверстиями по альфа-маске (морфологическое расширение, трассировка границ, консервативное упрощение RDP и триангуляция `earcut`).

---

## `src/engine/mid/SpriteMesh.cpp`

**Назначение:** Реализация `BuildSpriteMesh` (1D+1D сепарабельная дилатация маски, целочисленный обход контуров по сетке текселей, консервативный замкнутый RDP и триангуляция `mapbox::earcut`).  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) SpriteMesh BuildQuadMesh()` — возвращает стандартный 4-вершинный прямоугольник `[0, 1] × [0, 1]`.
- `(anon) double SignedArea2(const Ring& ring) noexcept` — удвоенная знаковая площадь кольца для различения внешних контуров и отверстий.
- `(anon) Ring CleanRing(const Ring& input)` — дедупликация и схлопывание коллинеарных вершин.
- `(anon) void SimplifyOpenChain(...)` и `Ring SimplifyClosedPolygon(const Ring& ring, float epsilon)` — консервативное упрощение Рамера–Дугласа–Пекера с разделением по диаметральной хорде и жёстким лимитом обрезки непрозрачных пикселей (`<= 0.25 px`).
- `(anon) bool PointInRing(...)` и `bool RingStrictlyInside(...)` — привязка отверстий к самому тесному внешнему полигону.
- `(anon) void AddBoundaryEdge(...)` и `std::uint8_t TakeOutgoingDir(...)` — построение ориентированного графа границ текселей и разрез самопересекающихся ("восьмёрочных") вершин.

---

## `src/engine/mid/SpriteRenderer.hpp`

**Назначение:** Инстансированный 2D-рендерер спрайтов поверх общих вершинно/индексного буферов (`RangeAllocator`) и tight-мешей.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `SpriteFilter` (`Nearest`, `Linear`), `SpriteTextureLoadRequest`, `SpriteRenderer`.

### Класс `SpriteRenderer`

- `GCK_ENGINE_API static std::unique_ptr<SpriteRenderer> Create(GpuContext& gpu, std::uint32_t textureCapacity, SpriteFilter filter = SpriteFilter::Nearest, std::uint32_t initialInstanceCapacity = 256)` — создаёт рендерер, pipeline layout, пул дескрипторов и начальные буферы.
- `GCK_ENGINE_API ~SpriteRenderer()` — ожидает `WaitIdle()`, снимает постоянное отображение `instanceBuffer_` и освобождает `NriUnique` ресурсы.
- `GCK_ENGINE_API void LoadTexture(std::string_view resourceName, const SpriteMeshOptions& meshOptions = {})` — загружает одну текстуру из `assets/` и строит её меш.
- `GCK_ENGINE_API void LoadTextures(std::span<const SpriteTextureLoadRequest> requests)` — пакетно декодирует текстуры, строит меши и загружает всё на GPU за один `UploadResources` с транзакционным откатом при ошибке.
- `GCK_ENGINE_API void CreateTexture(std::string_view resourceName, std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba, const SpriteMeshOptions& meshOptions = {})` — создаёт спрайт-текстуру из RGBA8-буфера в памяти.
- `GCK_ENGINE_API bool UnloadTexture(std::string_view resourceName)` — выгружает текстуру с отложенным освобождением через `GpuContext::DeferRelease`, возвращая диапазоны вершин/индексов в `RangeAllocator` и дескрипторный набор в очередь `retiredDescriptorSets_`.
- `GCK_ENGINE_API SpriteMeshStats TextureMeshStats(std::string_view resourceName) const` — возвращает число вершин и треугольников меша указанной текстуры.
- `#ifndef NDEBUG` `void SetDebugWireframe(bool enabled) noexcept` / `bool DebugWireframe() const noexcept` — включение отладочного wireframe-прохода поверх спрайтов.
- `GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format, std::span<const Sprite> sprites)` — проверяет ненулевой `viewport`, батчирует спрайты по текстуре и пишет в персистентно замапленный `instanceBuffer_` с покадровым bump-курсором `frameInstanceCursor_`.

---

## `src/engine/mid/SpriteRenderer.cpp`

**Назначение:** Реализация `SpriteRenderer` (`NriUnique`, отложенное освобождение через `DeferRelease`, персистентное отображение буфера инстансов и покадровый bump-курсор).  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) SpriteInstance MakeSpriteInstance(...) noexcept` — вычисляет NDC-центр и 2×2 базисные векторы спрайта с учётом аспекта экрана и поворота.
- Приватные методы `SpriteRenderer`: `Initialize()`, `AcquireDescriptorSet()`, `EnsureMeshBufferCapacity(std::uint32_t, std::uint32_t)`, `EnsureInstanceCapacity(std::uint32_t)`, `BuildPipeline(nri::Format, bool)`, `CreatePipeline(nri::Format)`, `#ifndef NDEBUG CreateWireframePipeline(nri::Format)`.

---

## `src/engine/mid/Terrain.hpp`

**Назначение:** Чанковый террейн со ступенчатыми LOD-сетками, сшивкой границ и физическим `HeightFieldShape`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `TerrainDesc`, `PreparedTerrain`, `Terrain`.

### Класс `Terrain`

- `GCK_ENGINE_API static PreparedTerrain PrepareCpu(TerrainDesc desc)` — потокобезопасная подготовка нормалей и всех чанковых LOD-мешей на CPU (`PreparedTerrain::SetMaterial(...)` позволяет задать материал позже перед созданием `Terrain`).
- `Terrain() = default`, `GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects, TerrainDesc desc)` и перегрузка `GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects, PreparedTerrain&& prepared)` — создают статический коллайдер `HeightFieldShape`, регистрируют чанковые меши (синхронно через `PrepareCpu` или из готового `PreparedTerrain`) и добавляют `Object3D` с расширением `Shadow` в `objects`.
- `GCK_ENGINE_API ~Terrain()`, `Terrain(Terrain&&) noexcept`, `Terrain& operator=(Terrain&&) noexcept` — RAII-управление мешами и физическим телом.
- `GCK_ENGINE_API float SampleHeight(float worldX, float worldZ) const noexcept` — точная интерполяция высоты в точке мира с диагональю треугольников, согласованной с Jolt `HeightFieldShape`.
- `GCK_ENGINE_API Vec3 SampleNormal(float worldX, float worldZ) const noexcept` — точная нормаль треугольника террейна в мировых координатах `(worldX, worldZ)`.
- `std::uint32_t Resolution() const noexcept`, `float WorldSizeX() const noexcept`, `float WorldSizeZ() const noexcept`, `Vec3 Origin() const noexcept`, `std::span<const float> Heights() const noexcept`, `BodyId ColliderBody() const noexcept`, `std::span<const MeshHandle> ChunkMeshes() const noexcept` — геттеры параметров террейна, коллайдера и зарегистрированных чанковых мешей.

---

## `src/engine/mid/Terrain.cpp`

**Назначение:** Реализация чанкового `Terrain` (бесшовные 2:1 transition rings между уровнями LOD, согласованная с Jolt диагональ триангуляции).  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) Vec4 ComputeTerrainTangent(...) noexcept` и `std::vector<Vec3> ComputeGridNormals(...)` — расчёт нормалей центральными разностями и тангентов по сетке высот.
- `(anon) void AppendTransitionRing(...)`, `std::vector<std::uint32_t> BuildChunkIndicesForStep(...)`, `TerrainChunkMeshData BuildChunkMeshWithLods(...)` — построение индексных буферов (с кешированием по `(quadsX, quadsZ)` в `PrepareCpu`) для шагов 1, 2 и 4 с кольцами переходов и смещением вершин на `origin.y`.
- `(anon) TerrainCellSample SampleTerrainCell(...) noexcept` — выборка 4 вершин ячейки с проверкой `std::isfinite` и `origin.y` в `SampleHeight`.
- `Terrain::PrepareCpu`, `Terrain::BuildFromPrepared` (с откатом `outObjects` и `ReleaseResources()` при исключении), `void Terrain::ReleaseResources() noexcept`.

---

## `src/engine/mid/Text.hpp`

**Назначение:** Представление текстового элемента для 2D-рендеринга (позиция, шрифт, содержимое, размер в пикселях, выравнивание и цвет).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Color4f` (`r`, `g`, `b`, `a`), `TextAlign` (`Left`, `Center`, `Right`), `Text`.

### Класс `Text`

Публичные поля: `Transform transform`, `Color4f color`, `float fontSizePixels = 32.0f`, `TextAlign align = TextAlign::Left`.

- `Text(Position2D position, std::string fontResourceName, std::string content, float fontSizePixels = 32.0f, Color4f color = {}, TextAlign align = TextAlign::Left, float rotationRadians = 0.0f)` — конструктор текстового объекта.
- `std::string_view FontResourceName() const noexcept` / `void SetFontResourceName(std::string_view fontResourceName)` — чтение и обновление имени ресурса шрифта (используется при переиспользовании слотов `Text` в `UiContext`).
- `std::string_view Content() const noexcept` / `void SetContent(std::string_view content)` — чтение и обновление строки без переаллокации буфера при достаточной ёмкости.

---

## `src/engine/mid/TextRenderer.hpp`

**Назначение:** Рендерер UTF-8 текста с автоматическим выбором ближайшего запечённого размера атласа и персистентно замапленным вершинным буфером.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `TextRenderer` (`MaxVariantsPerFont = 6`).

### Класс `TextRenderer`

- `GCK_ENGINE_API static std::unique_ptr<TextRenderer> Create(GpuContext& gpu, std::uint32_t fontCapacity, std::uint32_t initialGlyphCapacity = 1024)` — инициализирует pipeline layout, пул дескрипторов и буферы квадов.
- `GCK_ENGINE_API ~TextRenderer()` — ожидает `WaitIdle()`, снимает отображение вершинного буфера и уничтожает ресурсы.
- `GCK_ENGINE_API void LoadFont(std::string_view resourceName, float bakedPixelHeight = 64.0f)` — загружает и запекает один размер шрифта.
- `GCK_ENGINE_API void LoadFontSizes(std::string_view resourceName, std::span<const float> bakedPixelHeights)` — запекает несколько размеров шрифта в `R8_UNORM` текстуры с мип-уровнями и сортирует варианты семейства.
- `GCK_ENGINE_API bool UnloadFont(std::string_view resourceName)` — выгружает все варианты шрифта через `DeferRelease` и возвращает дескрипторные наборы в очередь `retiredDescriptorSets_`.
- `#ifndef NDEBUG` `void SetDebugWireframe(bool enabled) noexcept` / `bool DebugWireframe() const noexcept` — включение отладочного wireframe для текстовых квадов.
- `GCK_ENGINE_API void Warmup(nri::Format format)` — заранее создаёт графический пайплайн под формат `format`.
- `GCK_ENGINE_API float MeasureTextWidth(std::string_view resourceName, std::string_view text, float fontSizePixels) const noexcept` — измеряет максимальную ширину строки (в пикселях) с поддержкой `\t` и проверкой `std::isfinite` без аллокаций с тем же подбором варианта атласа, что и в `Draw`.
- `GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format, std::span<const Text> texts)` — строгий UTF-8 декодер, покадровый bump-курсор `frameQuadCursor_`, раскладка глифов и табуляции с pixel-snapping и отрисовка батчей по шрифтам.

---

## `src/engine/mid/TextRenderer.cpp`

**Назначение:** Реализация `TextRenderer` (`NriUnique`, отложенное освобождение через `DeferRelease`, строгий UTF-8, табуляция, покадровый bump-курсор квадов и контроль 32-битного индекса).  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) std::uint32_t DecodeUtf8(std::string_view text, std::size_t& pos) noexcept` — строгое 1–4-байтное декодирование UTF-8 с отклонением overlong-последовательностей и UTF-16 суррогатов (фолбэк `U+FFFD`).
- `(anon) float MeasureLineWidth(std::string_view line, const FontGlyphTable& table, float scaleX) noexcept` — измерение ширины строки (с 4-пробельной табуляцией `\t`) для `Center`/`Right` выравнивания.
- `const TextRenderer::GpuFont* TextRenderer::FontFamily::SelectVariant(float desiredPixelHeight) const noexcept` — подбор ближайшего варианта атласа ≥ `0.94 * desiredPixelHeight`.
- Приватные методы `TextRenderer`: `Initialize()`, `AcquireDescriptorSet()`, `EnsureGeometryCapacity(std::uint32_t)`, `BuildPipeline(nri::Format, bool)`, `CreatePipeline(nri::Format)`, `#ifndef NDEBUG CreateWireframePipeline(nri::Format)`.

---

## `src/engine/mid/TextureLoader.hpp`

**Назначение:** Нативный загрузчик бинарных `.gtex` текстур (`LoadedGtex`) из VFS и RAII-контейнер CPU RGBA8 mip 0 (`LoadedImage`) без `stb_image`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `LoadedImage` (с кастомным `Deleter` поверх `delete[]`), `LoadedGtex` (хранит `GtexHeader`, `std::vector<GtexMipDesc> mips`, `std::vector<std::uint8_t> fileBytes` и метод `MipData(mip, layer)`), `PreparedTextureUpload` (`assetPath`, `const LoadedGtex* gtex`).

### Структуры и свободные функции

- `GCK_ENGINE_API void LoadedImage::Deleter::operator()(std::uint8_t* pixels) const noexcept` — освобождает буфер через `delete[]`.
- `std::span<const std::uint8_t> LoadedImage::Rgba() const noexcept` — представление буфера пикселей длиной `width * height * 4`.
- `std::span<const std::uint8_t> LoadedGtex::MipData(std::uint32_t mip, std::uint32_t layer = 0) const noexcept` — возвращает срез байт указанного мип-уровня и слоя с проверкой `mip < header.mipCount && layer < header.arrayLayers`; `MipWidth(std::uint32_t mip) const noexcept` и `MipHeight(std::uint32_t mip) const noexcept` возвращают размеры мип-уровня.
- `GCK_ENGINE_API LoadedGtex LoadAssetGtex(std::string_view resourceName)` — загружает `.gtex` через VFS (`ReadAssetBytes`, прозрачно отображая `.png/.jpg/.jpeg/.tga/.bmp` через `MapSourceToCookedPath`).
- `GCK_ENGINE_API LoadedGtex LoadGtexFromMemory(std::span<const std::uint8_t> bytes, std::string_view debugName = {})` — парсит и валидирует `.gtex` (`GtexHeader`, `GtexMipDesc`, границы и шаги строк) из памяти.
- `GCK_ENGINE_API LoadedImage LoadAssetImage(std::string_view resourceName)` / `LoadImageFromFile(...)` / `LoadImageFromMemory(...)` — извлекает mip 0 несжатого `RGBA8_SRGB`/`RGBA8_UNORM` `.gtex` для CPU-доступа (например, контура альфы `SpriteMesh`).

---

## `src/engine/mid/TextureLoader.cpp`

**Назначение:** Реализация парсинга и валидации бинарных `.gtex` текстур без зависимости от `stb_image`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- Реализует `LoadedImage::Deleter::operator()`, `LoadAssetGtex`, `LoadGtexFromMemory`, `LoadAssetImage`, `LoadImageFromFile`, `LoadImageFromMemory`.

---

## `src/engine/mid/Ui.hpp`

**Назначение:** Immediate-mode 2D UI-система: инстансированный рендер скруглённых и рублено-фасетных SDF-прямоугольников (с опциональной точечной halftone-заливкой) и повёрнутых SDF-шевронов с рамками + батчированный текст поверх `TextRenderer`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `UiRect` (`x`, `y`, `width`, `height`), `UiTheme`, `UiContext`.

### Класс `UiContext`

- `GCK_ENGINE_API static std::unique_ptr<UiContext> Create(GpuContext& gpu, TextRenderer& textRenderer, std::string defaultFont = "fonts/Roboto-Regular.ttf", std::uint32_t initialRectCapacity = 256)` — создаёт UI-контекст и буферы.
- `GCK_ENGINE_API ~UiContext()` — ожидает `WaitIdle()` и снимает отображение `rectBuffer_`.
- `UiTheme& Theme() noexcept` / `const UiTheme& Theme() const noexcept` — настройка цветов темы.
- `GCK_ENGINE_API void BeginFrame(WindowSize viewport, const InputState& input, bool interactive)` — вычисляет масштаб логической системы координат (база 1080p, `scale` в `[0.75, 2.0]`), состояние мыши и очищает очереди кадра.
- `GCK_ENGINE_API void SetBoldFont(std::string boldFont)` — задаёт ресурс жирного начертания, используемый при `bold = true` в `MeasureTextWidth` и `DrawText`.
- `bool WantsMouse() const noexcept`, `float LogicalWidth() const noexcept`, `float LogicalHeight() const noexcept` — статус перехвата мыши UI и логические размеры экрана.
- `GCK_ENGINE_API void DrawRect(UiRect rect, Color4f fill, float cornerRadius = 0.0f, Color4f border = {}, float borderWidth = 0.0f)` — добавляет скруглённый прямоугольник в батч.
- `GCK_ENGINE_API void DrawChamferRect(UiRect rect, Color4f fill, float chamferSize = 4.0f, Color4f border = {}, float borderWidth = 0.0f, float dotStrength = 0.0f)` — добавляет рублено-скруглённый (45° фаска) SDF-прямоугольник с опциональной точечной halftone-текстурой (`dotStrength` в `0..1`) в тот же инстансированный батч.
- `GCK_ENGINE_API void DrawChevron(float centerX, float centerY, float width, float height, float angleRadians, Color4f fill, float thickness = 3.0f, Color4f border = {}, float borderWidth = 0.0f)` — добавляет повёрнутый на `angleRadians` SDF-шеврон указателя угрозы в тот же инстансированный батч.
- `GCK_ENGINE_API float MeasureTextWidth(std::string_view text, float fontSize, bool bold = false) const noexcept` / `GCK_ENGINE_API float MeasureTextWidthFont(std::string_view text, float fontSize, std::string_view fontResourceName) const noexcept` — возвращают точную ширину текста `text` в логических пикселях (через `TextRenderer::MeasureTextWidth`) для базового/жирного или явно указанного шрифта.
- `GCK_ENGINE_API void DrawText(float x, float y, std::string_view text, float fontSize, Color4f color, TextAlign align = TextAlign::Left, bool bold = false)` / `GCK_ENGINE_API void DrawTextFont(float x, float y, std::string_view text, float fontSize, Color4f color, std::string_view fontResourceName, TextAlign align = TextAlign::Left)` — добавляют переиспользуемый `Text` в батч кадра с базовым/жирным или явно указанным шрифтом.
- Виджеты панели: `BeginPanel(UiRect rect, std::string_view title = {})`, `EndPanel()`, `Separator(float spacing = 6.0f)`, `Label(...)`, `KeyValue(...)`, `ProgressBar(...)`, `Sparkline(...)`, `Checkbox(...)`, `Button(...)`, `Selector(...)`, `Tabs(...)`.
- `GCK_ENGINE_API void Warmup(nri::Format colorFormat)` — заранее создаёт UI-пайплайн и прогревает `TextRenderer`.
- `GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, nri::Format colorFormat)` — загружает прямоугольники в структурированный буфер, рисует их одним инстансированным draw-call и выводит текст.

---

## `src/engine/mid/Ui.cpp`

**Назначение:** Реализация `UiContext` (layout курсора панели, интерактивные виджеты, масштабирование под DPI/разрешение и переиспользование слотов `Text`).  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- Приватные методы `UiContext`:
  - `Initialize()` — создание pipeline layout, descriptor pool/sets и начального `rectBuffer_`.
  - `EnsureRectBufferCapacity(std::uint32_t requiredRects)` — экспоненциальное расширение персистентно замапленного `HOST_UPLOAD` буфера `GpuUiRect` с отложенным освобождением старых буферов/view через `GpuContext::DeferRelease`.
  - `CreatePipeline(nri::Format colorFormat)` — создание альфа-блендинг пайплайна `UiVS`/`UiPS` (с отложенным освобождением прежнего PSO).
  - `bool IsHovered(UiRect rect) const noexcept` — проверка попадания логического курсора в прямоугольник при `interactive_`.
  - `bool DrawButtonRect(UiRect rect, std::string_view label, float fontSize, float cornerRadius)` — общая отрисовка и обработка клика для `Button` и стрелок `Selector`.
