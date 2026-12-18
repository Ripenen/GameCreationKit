# Слой Mid — Анимации (`src/engine/mid/`)

Скелетные ассеты, анимационные клипы, маски костей и вычислитель поз на базе `ozz-animation`.

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

---

## `src/engine/mid/Animation.hpp`

**Назначение:** Подсистема скелетной анимации поверх runtime-библиотеки `ozz_animation` (PIMPL, без `ozz_animation_offline`): загрузка `.gskel`/`.ganim`/`.ozz` из VFS, послойный и аддитивный блендинг с масками, cross-fade, Blend1D, события, сокеты, Two-Bone и Aim IK, параллельное обновление через `JobSystem`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `SkinnedPose` — расширение для `Object3D` (32 байта в Release, 40 байт в Debug; укладывается в 64-байтный SBO `ExtensionSet`): `{ const Mat4* skinMatrices; std::uint32_t jointCount; Vec3 boundingCenter; float boundingRadius; /* #ifndef NDEBUG */ const Animator* debugAnimator; }`.
- `#ifndef NDEBUG` `DebugBoneSegment` — `{ Vec3 parentPos; Vec3 childPos; bool isRoot; }` для визуализации костей скелета.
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
- `#ifndef NDEBUG` `GCK_ENGINE_API void CollectDebugSkeleton(const Transform3D& rootTransform, std::vector<DebugBoneSegment>& outBones) const` — собирает мировые отрезки костей и корневые маркеры для режима отладки `DebugViewMode::Skeleton`.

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
