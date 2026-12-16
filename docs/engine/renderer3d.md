# Внутренние подсистемы 3D-рендерера (`src/engine/mid/renderer3d/`)

Внутренние RAII-компоненты и GPU-структуры `SceneRenderer3D` (пространство имён `gck::detail3d`), отвечающие за NRI layouts/PSO (`ScenePipelines3D`), CPU-подготовку кадра (`SceneFrameBuilder3D`), BVH статической геометрии (`StaticSceneBvh3D`), Tiled 2.5D Forward+ отсечение локального света (`LightCullingPass3D`), запись проходов (`ScenePassExecutor3D`), отладочный оверлей (`SceneDebugOverlay3D` + `DebugDraw3D`), кольцевые GPU-буферы, IBL, пулы мешей и текстур, теневые каскады и `ShadowSystem3D`, Temporal Shadow, compute-скиннинг, постобработку (SSAO/Bloom/SMAA/FXAA) и частицы.

---

## `src/engine/mid/renderer3d/DebugDraw3D.hpp`

**Назначение:** Лёгкий Debug-рендерер векторных 3D-линий (`#ifndef NDEBUG`) для режимов `bounding_boxes`, `collision` и `skeleton` с персистентно замапленными покадровыми вершинными буферами (`DeferRelease`) и раздельными проходами с тестом глубины (`LESS_EQUAL` + depth bias) и X-ray (`ALWAYS`).  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `DebugLineVertex` (`position`, `color`), `DebugDraw3D`.

### Класс `DebugDraw3D`

- `DebugDraw3D(GpuContext& gpu, std::uint8_t msaaSamples)` / `~DebugDraw3D()`.
- `void SetMsaaSamples(std::uint8_t msaaSamples)` — пересоздаёт пайплайны линий при смене MSAA с отложенным освобождением прежних PSO.
- `void BeginFrame() noexcept` — очищает вершинные массивы без освобождения памяти.
- `void AddLine(...)`, `AddDualDepthLine(...)`, `AddBox(...)`, `AddOrientedBox(...)`, `AddSphere(...)`, `AddCapsule(...)`, `AddJointMarker(...)`, `AddBone(...)` — построение примитивов отладки (для `bounding_boxes`/`collision` поддерживается двухпроходный dual-depth вывод: приглушённые X-ray линии за геометрией + яркие линии поверх).
- `[[nodiscard]] bool Empty() const noexcept`, `void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj)`.

---

## `src/engine/mid/renderer3d/DebugDraw3D.cpp`

**Назначение:** Реализация `DebugDraw3D` (80-байтные root-константы без дескрипторных наборов, шейдеры `DebugLineVS`/`DebugLinePS`, геометрический рост покадровых upload-буферов).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/GpuRingBuffer.hpp`

**Назначение:** Header-only персистентно замапленные покадровые кольцевые GPU-буферы (`FramesInFlight` слотов) с отложенным освобождением через `GpuContext::DeferRelease` вместо `WaitIdle()`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / шаблоны:**
- `ConstantRingBuffer<T, SlotsPerFrame = 1>` — кольцевой буфер констант (`BufferUsageBits::CONSTANT`) с выравниванием под `constantBufferOffset` (`Init`, `Write`, `View`).
- `MappedStructuredRingBuffer<T>` — динамически расширяемый кольцевой буфер структурированных данных (`BufferUsageBits::SHADER_RESOURCE`, `EnsureCapacity`, `FramePtr`, `View`, `Capacity`).

---

## `src/engine/mid/renderer3d/SceneDebugOverlay3D.hpp`

**Назначение:** Изоляция всей отладочной 3D-визуализации (`bounding_boxes`, `collision`, `skeleton`, `wireframe`, `overdraw`, `lod`, `object_id`) поверх `DebugDraw3D`; в Release (`NDEBUG`) раскрывается в пустую zero-cost заглушку, избавляя основной конвейер от `#ifndef NDEBUG` ветвлений.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SceneDebugOverlay3D`.

### Класс `SceneDebugOverlay3D`

- `SceneDebugOverlay3D(GpuContext& gpu, std::uint8_t msaaSamples) noexcept` / `~SceneDebugOverlay3D()`.
- `#ifndef NDEBUG`: `SetWireframe`, `Wireframe`, `SetViewMode`, `ViewMode`, `SetPhysics`, `PhysicsWorld`.
- `void SetMsaaSamples(std::uint8_t samples)` / `void BeginFrame()` — синхронизация MSAA и ленивое создание `worldDraw_` / `viewmodelDraw_`.
- `void PackObjectMeta(GpuObjectData& dst, const Object3D& obj, std::uint32_t objIdx, std::uint32_t lodIdx, std::uint32_t lodCount) const noexcept` — упаковка LOD и ID объекта для отладочных режимов шейдера.
- `void CollectWorldObject(...)`, `void CollectViewmodelObject(...)`, `void CollectPhysicsColliders(Vec3 cameraPos)` — сбор AABB/сфер, скелетов (`Animator::CollectDebugSkeleton`) и коллайдеров (`Physics::CollectDebugColliders`) в `DebugDraw3D`.
- `float ShaderDebugViewIndex() const noexcept`, `bool UseOverdrawPipeline() const noexcept`, `bool DrawSkyboxAndParticles() const noexcept`, `void DrawWorld(...)`, `void DrawViewmodel(...)`.

---

## `src/engine/mid/renderer3d/SceneDebugOverlay3D.cpp`

**Назначение:** Реализация `SceneDebugOverlay3D` (`#ifndef NDEBUG`, компилируется только в Debug): цветовая схема коллайдеров по слоям и типу движения, дедупликация скелетов `seenAnimators_` и профилируемый вывод `"Debug Overlay"`.  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/ScenePipelines3D.hpp`

**Назначение:** Владелец NRI pipeline layouts (`shadowLayout_`, `mainLayout_` с 4 root-сэмплерами и привязкой `t14` для потайловой маски Forward+ `tileLightMasks`), единого общего `DescriptorPool`, покадровых наборов дескрипторов (world + viewmodel + `materialTextureSet_`) и всех 7 графических PSO `SceneRenderer3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `FrameDescriptorBindings` (включая `tileLightMasksSrv`), `ScenePipelines3D`.

### Класс `ScenePipelines3D`

- `ScenePipelines3D(GpuContext& gpu, std::uint8_t initialMsaaSamples)` / `~ScenePipelines3D() = default` (пайплайны уничтожаются до layouts и пула).
- `void RecreateMsaaPipelines(std::uint8_t msaaSamples)` — пересоздаёт MSAA PSO (`depthPrepass`, `main`, `translucent`, `skybox`, в Debug также `wireframe` и `overdraw`) с отложенным `DeferRelease` всех прежних пайплайнов.
- `void MarkDescriptorsDirty() noexcept` / `void SyncFrameDescriptors(std::uint32_t frameSlot, const FrameDescriptorBindings& bindings)` — единое обновление 20 диапазонов world и viewmodel наборов за один вызов `UpdateDescriptorRanges`.
- Геттеры пула, layouts, наборов дескрипторов и PSO (`MainGeometryPipeline(bool useOverdraw)` скрывает выбор `overdrawPipeline_` в Debug, `TranslucentPipeline()` возвращает альфа-смешанный HDR PBR PSO).

---

## `src/engine/mid/renderer3d/ScenePipelines3D.cpp`

**Назначение:** Реализация `ScenePipelines3D` (`CreateLayoutsAndPool`, `CreateShadowPipelines`, `RecreateMsaaPipelines`, дедуплицированный `SyncFrameDescriptors`).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/SceneFrameBuilder3D.hpp`

**Назначение:** Вся CPU-подготовка 3D-кадра (без записи GPU-команд): приоритизация и отсечение до 256 локальных огней с выделением до 24 shadow slices по визуальной важности (`priority`, охват, яркость, дистанция), иерархическое отсечение статической геометрии через `StaticSceneBvh3D`, отсечение динамических объектов/CSM/локальных теней/viewmodel, выбор LOD, постановка в `SkinningPass3D`, упаковка `GpuObjectData`, сортировка/батчинг инстансов, запись `GpuSceneConstants` (включая параметры тайловой сетки Forward+) и расчёт `RenderStats3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `InstanceBatch`, `SceneFrameBuildInput` (с `const StaticSceneBvh3D* staticBvh`), `PreparedSceneFrame` (с `tileCountX`/`tileCountY`), `SceneFrameBuilder3D`.

### Класс `SceneFrameBuilder3D`

- `SceneFrameBuilder3D(GpuContext& gpu, std::uint32_t initialObjectCapacity)` / `~SceneFrameBuilder3D() = default` — владеет `sceneConstants_`, `localLights_`, `localShadowMatrices_`, `objects_`, `instanceIndices_` и переиспользуемыми scratch-векторами (включая `lightCandidates_`, `touchedStatics_`, `staticTouchStamp_`/`staticTouchedSlot_`) без аллокаций на кадр.
- `[[nodiscard]] PreparedSceneFrame BuildFrame(const SceneFrameBuildInput& in)` — выполняет полную CPU-подготовку кадра и возвращает невладеющие `std::span<const InstanceBatch>` на батчи, `HdrPassContext`, флаг `buffersReallocated` и `RenderStats3D`.
- Геттеры SRV/CBV-дескрипторов кольцевых буферов (`WorldSceneCbView`, `ViewmodelSceneCbView`, `ObjectsSrv`, `LocalLightsSrv`, `InstanceIndicesSrv`, `LocalShadowMatricesSrv`).

---

## `src/engine/mid/renderer3d/SceneFrameBuilder3D.cpp`

**Назначение:** Реализация `SceneFrameBuilder3D`: `(anon) PackObjectData` (включая `opacity` в `materialExtra.w`), `IsTranslucent`, `ClearFrameScratch`, `CullAndUploadLocalLights` (скоринг и сортировка по важности при превышении лимита источников или слоёв теней), `BuildBatchGroup`, `BuildTranslucentBatches` (back-to-front сортировка полупрозрачных объектов), `BuildWorldSceneConstants` и `BuildFrame` (иерархические запросы к `StaticSceneBvh3D` с дедупликацией по кадровому штампу, общий хелпер эмиссии объектов и MCP-переопределения `McpSceneInspector::Find`).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/ScenePassExecutor3D.hpp`

**Назначение:** Исполнитель записи NRI-команд для всех offscreen-проходов 3D-рендера (Pass 0..7) по готовому `PreparedSceneFrame` и `ScenePipelines3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ScenePassContext`, функция `void ExecuteSceneOffscreenPasses(nri::CommandBuffer& commands, const ScenePassContext& ctx)`.

---

## `src/engine/mid/renderer3d/ScenePassExecutor3D.cpp`

**Назначение:** Реализация `ExecuteSceneOffscreenPasses`: общий хелпер батчевой отрисовки `BatchDrawState::Draw`, `SetFullViewportAndScissor`, `DrawParticlesProfiled` и поэтапные функции `ExecuteSkinningPass`, `ExecuteShadowPasses` (CSM + Local Shadows), `ExecuteDepthPrepass`, `ExecuteTemporalShadowPass`, `ExecuteLightCullingPass` (Pass 3c: Tiled 2.5D Forward+ compute-отсечение локального света), `ExecuteMainHdrPass` (Geometry + Skybox + Translucent + Wireframe + `IHdrRenderPass3D` + Particles + Debug), `ExecuteViewmodelPass` (Pass 4b/4c + `CapturePresentDepth`) и пост-обработка `ExecuteResolveAndBloom`, все инструментированные `ScopedGpuProfileScope`.  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/SceneGpuTypes.hpp`

**Назначение:** Общие GPU-константы, форматы текстур, структуры константных и структурированных буферов, согласованные с HLSL-шейдерами `Scene3D*`, и описание `Vertex3DInput`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:**
- Константы конфигурации: `ShadowMapSize = 2048`, `CascadeCount = 3`, `FarShadowSlot = CascadeCount`, `ShadowMapCount = 4`, `ShadowCascadeSizes{2048u, 1024u, 512u, 1024u}`, `MsaaSamples = 4`, `HdrFormat = RGBA16_SFLOAT`, `LdrFormat = RGBA8_UNORM`, `ShadowFormat = D16_UNORM`, `BloomMipCount = 5`, `MaxMaterialTextures = 256`, `MaxLocalLights = 256`, `MaxLocalShadowSlices = 24`, `LightCullTileSize = 16`, `LightCullTileWords = 8`, `BrdfLutSize = 128`, `IrradianceCubeSize = 32`, `PrefilterCubeSize = 128`, `PrefilterMipCount = 5`, `DefaultAlbedoSlot = 0`, `DefaultNormalSlot = 1`, `DefaultOrmSlot = 2`.
- GPU-структуры (`alignas(16)`): `GpuSceneConstants` (`736` байт; `cloudColorAndPad.w` хранит `debugViewMode`, `forwardPlusParams` хранит размеры сетки тайлов), `GpuLightCullConstants` (`112` байт), `GpuObjectData` (`240` байт; в Debug `textureIndices[3]` упаковывает `lodIdx | (lodCount << 8)`, а `slopeTextureIndices[2]` хранит `debugObjectId`), `GpuLocalLight` (`64` байта), `GpuSsaoConstants` (`96` байт), `GpuPostCompositeConstants` (`112` байт), `DrawRootConstants`, `IblBakeConstants`, `GpuParticleConstants`, `GpuParticleData` (`80` байт).
- Дескриптор вершинного ввода: `Vertex3DAttributes` (`POSITION`, `NORMAL`, `TANGENT`, `TEXCOORD`), `Vertex3DStream`, `Vertex3DInput`.

---

## `src/engine/mid/renderer3d/IblBaker.hpp`

**Назначение:** Генератор текстур Split-Sum IBL (BRDF LUT, диффузная irradiance-кубмапа и префильтрованная specular-кубмапа с 5 мип-уровнями) из `AtmosphereSettings` через compute-шейдеры, использующий общий пул дескрипторов.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `IblBaker`.

### Класс `IblBaker`

- `IblBaker(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт pipeline layout, выделяет наборы из `sharedPool`, текстуры `brdfLutTexture_` (`RG16_SFLOAT`), `irradianceTexture_` (`RGBA16_SFLOAT` 32×32), `prefilteredTexture_` (128×128 с 5 мипами) и 3 compute-пайплайна.
- `~IblBaker() = default` — RAII-освобождение ресурсов через `NriUnique`.
- `void Bake(const AtmosphereSettings& atmosphere, bool includeBrdfLut)` — синхронное запекание через `ExecuteImmediate` (для `Warmup`).
- `void RecordBake(nri::CommandBuffer& commands, const AtmosphereSettings& atmosphere, bool includeBrdfLut)` — записывает compute-диспатчи запекания и барьеры прямо в активный командный буфер кадра без синхронного простоя.
- `bool IsInitialized() const noexcept` — было ли выполнено хотя бы одно запекание.
- `nri::Descriptor* BrdfLutSrv() const noexcept`, `IrradianceSrv()`, `PrefilteredSrv()` — SRV-дескрипторы для привязки в `SceneRenderer3D`.

---

## `src/engine/mid/renderer3d/IblBaker.cpp`

**Назначение:** Реализация `IblBaker` (создание кубмап/LUT, перевод цветов неба в линейное пространство и барьерная синхронизация inline/immediate compute-проходов).  
**Пространство имён:** `gck::detail3d`

### Реализуемые сущности

- Реализует конструктор `IblBaker::IblBaker(GpuContext& gpu, nri::DescriptorPool* sharedPool)`, `RecordBake(...)` и `Bake(...)` с барьерами `UNDEFINED`/`SHADER_RESOURCE` → `SHADER_RESOURCE_STORAGE` → `SHADER_RESOURCE`.

---

## `src/engine/mid/renderer3d/LightCullingPass3D.hpp`

**Назначение:** Compute-проход Tiled 2.5D Forward+ отсечения локальных источников света (тайлы 16×16, 256-битная маска видимых источников на тайл) поверх MSAA и односэмплового буфера глубины Depth Pre-pass.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `LightCullingPass3D`.

### Класс `LightCullingPass3D`

- `LightCullingPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт compute pipeline layout (`b0` `GpuLightCullConstants`, `t0` глубина, `t1` `localLights`, `u0` `tileLightMasks`), пайплайны `LightCullMsaaCS`/`LightCullSingleCS`, выделяет наборы из `sharedPool` и создаёт `ConstantRingBuffer<GpuLightCullConstants>`.
- `~LightCullingPass3D() = default` — RAII-освобождение буферов и пайплайнов.
- `bool EnsureTargets(WindowSize viewport)` — выделяет/пересоздаёт покадровые буферы масок тайлов (`FramesInFlight` слотов, старые уходят в `DeferRelease`); возвращает `true` при пересоздании SRV.
- `void InvalidateDescriptors() noexcept` — помечает покадровые наборы к обновлению при пересоздании буфера глубины.
- `void Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize viewport, const Mat4& view, const Mat4& proj, std::uint32_t lightCount, bool singleSample, const nri::Descriptor* depthSrv, const nri::Descriptor* localLightsSrv)` — пропускает работу при `lightCount == 0`, лениво обновляет дескрипторы, записывает константы и выполняет `CmdDispatch(tileCountX, tileCountY, 1)` с барьерами `SHADER_RESOURCE ↔ SHADER_RESOURCE_STORAGE`.
- `[[nodiscard]] const nri::Descriptor* TileLightMasksSrv(std::uint32_t frameSlot) const noexcept` — SRV-дескриптор потайловой маски для `ScenePipelines3D` (`t14, space0`).

---

## `src/engine/mid/renderer3d/LightCullingPass3D.cpp`

**Назначение:** Реализация `LightCullingPass3D` (инициализация compute-пайплайнов MSAA/Single-Sample, рост покадровых буферов масок через `DeferRelease`, расчёт `GpuLightCullConstants` и compute-барьеры).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/LocalShadowMap3D.hpp`

**Назначение:** Владелец массива `Texture2DArray` (`D16_UNORM`, до `MaxSlices = 24` слоёв) для динамических карт теней локальных источников света (`Spot` = 1 слой, `Point` = 6 граней куба).  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `LocalShadowMap3D`.

### Класс `LocalShadowMap3D`

- `explicit LocalShadowMap3D(GpuContext& gpu, std::uint32_t resolution = 512)` — создаёт массив `D16_UNORM` карт глубин, SRV `TEXTURE_ARRAY` и 24 DSV по слоям.
- `~LocalShadowMap3D() = default` — RAII-освобождение.
- `bool Resize(std::uint32_t newResolution)` / `std::uint32_t Resolution() const noexcept` — изменение разрешения (в `[128, 1024]`) через `DeferRelease`.
- `void EnsureShaderReadState(nri::CommandBuffer& commands)` — перевод всех слоёв в `SHADER_RESOURCE`, если локальные тени не активны.
- `void BeginSlices(nri::CommandBuffer& commands, std::uint32_t activeSliceCount)` / `BeginSlicePass(...)` / `EndSlicePass(...)` / `EndSlices(...)` — барьеры и depth-only проходы активных слоёв.
- `nri::Descriptor* ArraySrv() const noexcept` — `TEXTURE_ARRAY` SRV для `Scene3D.hlsl`.

---

## `src/engine/mid/renderer3d/LocalShadowMap3D.cpp`

**Назначение:** Реализация `LocalShadowMap3D` (`CreateTarget`, `DeferDestroyTarget`, пакетные барьеры слоёв).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/ObjectGeometry.hpp`

`gck::detail3d::ObjectGeometry` содержит матрицы мира и нормалей, центр и радиус ограничивающей сферы в мировых координатах и указатель на активную позу. Общий расчёт используется при отсечении объектов сцены и viewmodel, а также при выборе через MCP.

- `inline void BuildWorldAndNormal(const Transform3D& t, Mat4& outWorld, Mat4& outNormal) noexcept` — вычисляет обе матрицы за одно преобразование кватерниона.
- `inline bool BuildObjectGeometry(const Object3D& obj, const GpuMesh& mesh, const Transform3D& transform, ObjectGeometry& out) noexcept` — учитывает максимальный модуль масштаба, границы позы и запас для скиннинга. Возвращает `false` при вырожденном масштабе по всем осям.
- `inline void ComputeWorldAabb(const Mat4& world, Vec3 localMin, Vec3 localMax, Vec3& outMin, Vec3& outMax) noexcept` — преобразует локальный AABB меша в плотный мировой AABB (метод Арво) для построения `StaticSceneBvh3D`.

---

## `src/engine/mid/renderer3d/ParticleRenderer3D.hpp`

**Назначение:** Инстансированный MSAA HDR рендерер 3D-биллборд частиц (раздельные батчи `Alpha` с back-to-front сортировкой и `Additive`) поверх `ConstantRingBuffer` и `MappedStructuredRingBuffer`, разделяющий общий пул дескрипторов и массив текстур материалов с `SceneRenderer3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ParticleRenderer3D` (с приватной `AlphaSortRef`).

### Класс `ParticleRenderer3D`

- `ParticleRenderer3D(GpuContext& gpu, nri::DescriptorPool* sharedPool, nri::DescriptorSet* materialTextureSet)` — создаёт layout, пайплайны альфа/аддитивного блендинга и кольцевые буферы `constantRing_`/`particleRing_`.
- `~ParticleRenderer3D() = default` — RAII-освобождение через `GpuRingBuffer` и `NriUnique`.
- `void PrepareFrame(std::uint32_t frameSlot, const Camera3D& camera, const Mat4& viewProj, const AtmosphereSettings& atmosphere, const ResourceStore3D& resources, std::span<const ParticleRenderData> particles)` — отбирает видимые частицы, сортирует альфа-частицы от дальних к ближним и записывает `GpuParticleData` + `GpuParticleConstants` (с линейным цветом тумана) в буферы слота `frameSlot`.
- `void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot)` — отрисовывает батч `Alpha`, затем батч `Additive` инстансированными квадами (`vertexNum = 6`).
- `void SetMsaaSamples(std::uint8_t samples)` — пересоздаёт графические пайплайны (откладывая уничтожение старых через `DeferRelease`).
- `std::uint32_t ActiveCount() const noexcept` — сумма `alphaCount_ + additiveCount_` в текущем кадре.

---

## `src/engine/mid/renderer3d/ParticleRenderer3D.cpp`

**Назначение:** Реализация `ParticleRenderer3D` (упаковка `GpuParticleData`, сортировка прозрачных частиц, переключение MSAA и управление кольцевыми буферами).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) GpuParticleData PackParticle(const ParticleRenderData& p, const ResourceStore3D& resources) noexcept` — упаковка данных частицы и резолв `TextureHandle` в слот `materialTextureSet_`.
- Приватные методы `ParticleRenderer3D`: `CreateLayouts(nri::DescriptorPool*)`, `CreatePipelines()`.

---

## `src/engine/mid/renderer3d/ResourceStore3D.hpp`

**Назначение:** Хранилище и менеджер пулов 3D-геометрии (единый вершинный/индексный буферы + буфер весов скиннинга поверх `RangeAllocator` и отложенного возврата диапазонов после `FramesInFlight` кадров) и массива до 256 текстур материалов с поколенческими дескрипторами, нативной загрузкой `.gtex` (BC7/BC5/BC4/BC1/RGBA8) и кэшированием по каноническому пути с подсчётом ссылок.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `TextureCreateRequest` (псевдоним `gck::TextureCreateRequest3D`), `MeshUploadRequest` (псевдоним `gck::MeshUploadRequest3D`), `MeshLodRange`, `GpuMesh` (включая локальные `boundsMin`/`boundsMax` и сферу `boundingCenter`/`boundingRadius`), `ResourceStore3D`.

### Класс `ResourceStore3D`

- `ResourceStore3D(GpuContext& gpu, nri::DescriptorSet* materialTextureSet)` — создаёт 3 встроенные нейтральные текстуры по умолчанию (`DefaultAlbedoSlot`, `DefaultNormalSlot`, `DefaultOrmSlot`) и начальные геометрические буферы.
- `~ResourceStore3D() = default` — RAII-освобождение буферов и текстур.
- `MeshHandle RegisterMesh(const Mesh3DData& data, bool generateLods = false)` / `RegisterMeshWithLods(...)` / `RegisterSkinnedMesh(...)` / `RegisterSkinnedMeshWithLods(...)` — регистрируют одиночные статические и скиннинговые меши.
- `std::vector<MeshHandle> RegisterMeshesWithLods(std::span<const MeshUploadRequest> requests)` — пакетная регистрация нескольких мешей (статических и скиннинговых) за один `UploadResources`.
- `bool UnregisterMesh(MeshHandle handle)` / `std::uint32_t UnregisterMeshes(std::span<const MeshHandle> handles)` — откладывают возврат диапазонов/слотов до истечения `FramesInFlight` кадров без `WaitIdle()` и увеличивают поколение слота.
- `const GpuMesh* FindMesh(MeshHandle handle) const noexcept` — O(1) поиск меша с проверкой поколения.
- `TextureHandle LoadTexture(std::string_view assetPath, bool srgb = true)` / `std::vector<TextureHandle> LoadTextures(std::span<const std::string_view> assetPaths)` / `std::vector<TextureHandle> UploadPreparedTextures(std::span<const PreparedTextureUpload> items)` — нативная загрузка `.gtex` из VFS или загрузка на GPU уже декодированных `LoadedGtex` с дедупликацией по каноническому строковому ключу пути и подсчётом ссылок.
- `TextureHandle CreateTexture(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba, bool srgb = true)` / `std::vector<TextureHandle> CreateTextures(std::span<const TextureCreateRequest> requests)` — создание одноуровневых процедурных/резервных RGBA8-текстур из CPU-памяти.
- `bool UnloadTexture(TextureHandle handle)` / `std::uint32_t UnloadTextures(std::span<const TextureHandle> handles)` — уменьшают `refCount` и при достижении нуля сбрасывают дескриптор в `materialTextureSet_` на заглушку и откладывают уничтожение NRI-ресурса + освобождение слота.
- `std::uint32_t ResolveTextureSlot(TextureHandle handle, std::uint32_t fallbackSlot) const noexcept` — O(1) резолв валидного `TextureHandle` в индекс дескриптора шейдера.
- `nri::Buffer* VertexBuffer() const noexcept`, `IndexBuffer()`, `VertexBufferSrv()`, `SkinWeightBufferSrv()`, `BufferRevision()`, `DefaultWhiteLinearSrv()` — доступ к общим GPU-буферам и ревизии переаллокаций (для `SkinningPass3D`).

---

## `src/engine/mid/renderer3d/ResourceStore3D.cpp`

**Назначение:** Реализация `ResourceStore3D`: нативная загрузка `.gtex`, канонический строковый кэш текстур с `TransparentStringHash` и ref-counting, пакетная загрузка мешей/текстур и отложенное освобождение слотов/буферов через `GpuContext::DeferRelease`.  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) nri::Format ToNriFormat(GtexPixelFormat format)` — преобразование формата `.gtex` в `nri::Format`.
- Приватные методы `ResourceStore3D`: `CommitGtexUploadBatch(...)`, `FlushRetiredReleases()`, `RetireMeshEntry(...)`, `RetireTextureSlot(...)`, `CreateDefaultTextures()`, `EnsureMeshBufferCapacity(...)`, `EnsureSkinWeightCapacity(...)`, `AcquireTextureSlot()`, `RegisterMeshInternal(...)`.

---

## `src/engine/mid/renderer3d/PostProcess3D.hpp`

**Назначение:** Оркестратор offscreen-таргетов (HDR MSAA color/depth, resolved HDR, LDR sRGB+Luma, half-res SSAO) и проходов SSAO + Bilateral Blur, Karis MSAA Resolve + 5-уровневый Bloom, Tone Mapping, прямой композит в swapchain (`PostAaMode::Off`), SMAA и FXAA.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `PostProcess3D` (с приватной `BloomMip`).

### Класс `PostProcess3D`

- `PostProcess3D(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт pipeline layouts (`ssao`, `bloom`, `composite`), выделяет наборы из `sharedPool`, создаёт кольцевые буферы констант и пайплайны SSAO/Bloom/Composite.
- `~PostProcess3D() = default` — RAII-освобождение ресурсов.
- `bool EnsureTargets(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv)` — создаёт или пересоздаёт все offscreen-текстуры под новый `viewport` (старые цели уходят в `DeferRelease`); возвращает `true` при пересоздании.
- `bool Warmup(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv, nri::Format swapChainFormat, const PostProcessSettings& postProcess)` — прогревает таргеты, `SmaaPass` (при активном SMAA) и swapchain-пайплайны (`FXAA` / прямой композит `Off`).
- `bool SetMsaaSamples(std::uint8_t samples)` / `std::uint8_t MsaaSampleCount() const noexcept` — меняет число сэмплов MSAA (`1/2/4/8`), откладывая уничтожение прежних offscreen-таргетов.
- `void TransitionDepthForPrepass(nri::CommandBuffer& commands)` — переводит буфер глубины в `DEPTH_STENCIL_ATTACHMENT_WRITE`.
- `void ExecuteSsao(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, const SsaoSettings& ssao)` — выполняет half-res SSAO + горизонтальное и вертикальное depth-aware двустороннее размытие (пропускается при `!ssao.enabled`).
- `void EnsureDepthInShaderRead(nri::CommandBuffer& commands)` — гарантирует перевод буфера глубины в `SHADER_RESOURCE` для `FRAGMENT_SHADER | COMPUTE_SHADER` (если SSAO был пропущен, для `TemporalShadowPass` и `LightCullingPass3D`).
- `void CapturePresentDepth(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, bool isViewmodel)` — резолвит аппаратный MSAA/односэмпловый буфер глубины в `R32_FLOAT` текстуру линейного расстояния до камеры (`0` = небо, `> 0` = мир, `< 0` = viewmodel поверх мира) для пользовательских `IPresentPass3D`.
- `void TransitionForHdrPass(nri::CommandBuffer& commands)` — переводит глубину в чтение/тест и `hdrMsaaTexture_` в `COLOR_ATTACHMENT_WRITE`.
- `void TransitionForViewmodelPrepass(nri::CommandBuffer& commands)` / `TransitionForViewmodelHdr(nri::CommandBuffer& commands, bool depthPrepassRan = true)` — барьеры глубины/цвета между основным проходом и отдельным viewmodel-проходом.
- `void ExecuteResolveAndBloom(nri::CommandBuffer& commands, std::uint32_t frameSlot, const PostProcessSettings& postProcess, bool forceLdrOutput = false)` — при необходимости выполняет Karis-resolve и 5-уровневую пирамиду Bloom (пакетные барьеры); для `PostAaMode::Off` без `forceLdrOutput` пропускает промежуточный проход в `ldrTexture_`, а при активном FXAA/SMAA или `forceLdrOutput == true` композитит в `ldrTexture_` (и при `PostAaMode::Smaa` вызывает `SmaaPass::ExecuteOffscreen`).
- `void DrawComposite(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat)` — выводит финал в swapchain напрямую (для `PostAaMode::Off`) либо через `FXAA`/`SMAA`.
- `nri::Descriptor* HdrMsaaRtv() const noexcept`, `HdrDepthMsaaDsv()`, `HdrDepthMsaaSrv()`, `SsaoSrv()`, `LdrSrv()`, `nri::Texture* LdrTexture() const noexcept`, `PresentDepthSrv()`, `WindowSize OffscreenSize() const noexcept` — дескрипторы, текстуры и размеры ключевых таргетов для `SceneRenderer3D`, `TemporalShadowPass` и `IPresentPass3D`.

---

## `src/engine/mid/renderer3d/PostProcess3D.cpp`

**Назначение:** Реализация `PostProcess3D` (offscreen-таргеты с отложенным освобождением, 5-уровневая пирамида Bloom, покадровая ленивая синхронизация дескрипторов, детерминированная анимация film grain от `SimulationClock` с фолбэком на `steady_clock` и диспетчеризация SSAO/Composite/AA).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- Реализует все публичные и приватные методы `PostProcess3D`: `DeferDestroyTargets()`, `SyncFrameDescriptors(std::uint32_t frameSlot)`, `CreateFxaaPipeline(nri::Format)`, `CreateSwapCompositePipelines(nri::Format)`.

---

## `src/engine/mid/renderer3d/ShadowMap3D.hpp`

**Назначение:** Владелец 4 односэмпловых `D16_UNORM` карт глубин: 3 каскадов CSM (слоты `0..2`) и кэшированной Far Shadow Map (слот `3`).  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ShadowMap3D`.

### Класс `ShadowMap3D`

- `explicit ShadowMap3D(GpuContext& gpu)` — создаёт 4 теневые текстуры с разрешениями `ShadowCascadeSizes`.
- `~ShadowMap3D() = default` — RAII-освобождение.
- `bool Resize(const std::array<std::uint32_t, ShadowMapCount>& newSizes)` — изменяет разрешения слотов (с ограничением `[256, 4096]`), возвращая `true`, если ресурсы пересоздавались.
- `std::array<std::uint32_t, ShadowMapCount> Sizes() const noexcept` / `std::uint32_t Size(std::uint32_t slotIndex) const noexcept` — текущие разрешения теневых карт.
- `void EnsureShaderReadState(nri::CommandBuffer& commands)` — переводит неинициализированные теневые текстуры в `SHADER_RESOURCE` при отключённых тенях.
- `void BeginCascades(nri::CommandBuffer& commands, std::uint8_t updateMask)` — пакетный барьер слотов из `updateMask` в `DEPTH_STENCIL_ATTACHMENT_WRITE` (и непроинициализированных в `SHADER_RESOURCE`).
- `void BeginCascadePass(nri::CommandBuffer& commands, std::uint32_t slotIndex)` / `EndCascadePass(nri::CommandBuffer& commands)` — открытие и закрытие depth-only рендер-прохода с очисткой глубины в `1.0f`.
- `void EndCascades(nri::CommandBuffer& commands, std::uint8_t updateMask)` — пакетный перевод обновлённых слотов обратно в `SHADER_RESOURCE`.
- `nri::Descriptor* CascadeSrv(std::uint32_t slotIndex) const noexcept` — SRV-дескриптор указанного слота.

---

## `src/engine/mid/renderer3d/ShadowMap3D.cpp`

**Назначение:** Реализация `ShadowMap3D` (создание/отложенное пересоздание `D16_UNORM` текстур через `DeferRelease`, DSV/SRV и пакетные барьеры).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- Реализует публичные методы `ShadowMap3D` и приватные `CreateTargets(const std::array<std::uint32_t, ShadowMapCount>&)` и `DeferDestroyTargets() noexcept`.

---

## `src/engine/mid/renderer3d/ShadowSystem3D.hpp`

**Назначение:** Изолированная подсистема расчёта матриц CSM и Far Shadow Map, тексельного снапа, ограничивающих сфер/фрустумов и time-slicing расписания обновления каскадов.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ShadowFrameState`, `ShadowSystem3D`.

### Класс `ShadowSystem3D`

- `void InvalidateAll() noexcept` — принудительно помечает все каскады (и Far Shadow) к пересчёту на следующем кадре.
- `ShadowFrameState UpdateFrame(const Camera3D& camera, float aspect, const GlobalLight& light, bool shadowsEnabled, const std::array<std::uint32_t, ShadowMapCount>& shadowSizes) noexcept` — вычисляет правосторонний базис света (`right × up == -lightDir`), сплиты CSM, матрицы и `updateMask` с периодическим обновлением дальнего слота (раз в 30 кадров) и проверкой сдвига солнца/камеры.

---

## `src/engine/mid/renderer3d/ShadowSystem3D.cpp`

**Назначение:** Реализация `ShadowSystem3D` (ортографические проекции каскадов `[0, 1]`, сферический биндинг без мерцания, периодическая регенерация `FarShadowSlot`).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/SkinningPass3D.hpp`

**Назначение:** Лениво инициализируемый GPU compute-скиннинг проход: трансформирует вершины `Vertex3D` по `SkinVertexWeights` и матрицам костей (`MappedStructuredRingBuffer<Mat4>`) в покадровые выходные вершинные буферы, используя общий пул дескрипторов и хеш-дедупликацию палитр костей.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SkinningPass3D` (с приватными `DispatchEntry`, `BoneUploadEntry`, `BonePaletteKey`).

### Класс `SkinningPass3D`

- `SkinningPass3D(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт compute pipeline layout, pipeline (`SkinningCS`) и выделяет наборы из `sharedPool`.
- `~SkinningPass3D() = default` — RAII-освобождение через `GpuRingBuffer` и `NriUnique`.
- `void ResetFrame() noexcept` — очищает списки скиннинга и таблицу дедупликации палитр без освобождения памяти.
- `std::uint32_t QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices, std::uint32_t jointCount)` — ставит скиннинг меша в очередь и возвращает базовое смещение вершин в выходном буфере.
- `void UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot, const ResourceStore3D& resources)` — загружает матрицы костей в `boneRing_`, обновляет дескрипторы при смене ревизии `ResourceStore3D` или реаллокации буфера, выполняет `CmdDispatch` группами по 64 потока и переводит выходной буфер в `VERTEX_BUFFER`.
- `nri::Buffer* OutputVertexBuffer(std::uint32_t frameSlot) const noexcept`, `std::uint32_t DispatchedMeshCount() const noexcept`, `std::uint32_t DispatchedVertexCount() const noexcept` — выходной буфер и статистика скиннинга за кадр.

---

## `src/engine/mid/renderer3d/SkinningPass3D.cpp`

**Назначение:** Реализация `SkinningPass3D` (хеш-дедупликация `boneLookup_`, отложенное освобождение выходных UAV/VB буферов через `DeferRelease`, выравнивание и compute-барьеры).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct SkinDispatchConstants` (`sizeof == 24`) — root-константы смещений/размеров для `Skinning.hlsl`.
- Приватные методы `SkinningPass3D`: `EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices)`.

---

## `src/engine/mid/renderer3d/SmaaPass.hpp`

**Назначение:** Лениво создаваемый 3-проходный `SMAA 1x` (`iryoku/smaa`, preset High, определение краёв по цвету): Edge Detection, Blending Weight Calculation и Neighborhood Blending, разделяющий общий пул дескрипторов с `SceneRenderer3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SmaaPass` (`EdgesFormat = RG8_UNORM`, `BlendFormat = RGBA8_UNORM`).

### Класс `SmaaPass`

- `SmaaPass(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт статические ресурсы (сэмплеры, layout, выделяет покадровые наборы из `sharedPool`, загружает LUT `AreaTex`/`SearchTex`, создаёт `edgePipeline_` и `blendWeightPipeline_`).
- `~SmaaPass() = default` — RAII-освобождение.
- `void Warmup(WindowSize size, nri::Descriptor* ldrSrv, nri::Format colorFormat)` — заранее создаёт буферы краёв/весов и финальный `neighborhoodPipeline_`.
- `void ExecuteOffscreen(nri::CommandBuffer& commands, std::uint32_t frameSlot, WindowSize size, nri::Descriptor* ldrSrv)` — выполняет 1-й (Edges) и 2-й (Blend Weights) offscreen-проходы для `frameSlot`.
- `void DrawNeighborhood(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat)` — выполняет 3-й финальный проход сглаживания непосредственно в swapchain.
- `void InvalidateLdrBinding() noexcept` — сбрасывает кэшированный `boundLdrSrv_` и помечает покадровые наборы `setsDirty_` к обновлению при пересоздании целей в `PostProcess3D`.

---

## `src/engine/mid/renderer3d/SmaaPass.cpp`

**Назначение:** Реализация `SmaaPass` (загрузка предвычисленных LUT `AreaTex.h`/`SearchTex.h`, отложенное пересоздание `edgesTexture_`/`blendTexture_` через `DeferRelease`, покадровое обновление наборов и барьеры 3-х проходов).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) Vec4 MakeRtMetrics(WindowSize size) noexcept` — формирует `SMAA_RT_METRICS` (`1/w, 1/h, w, h`).
- Приватные методы `SmaaPass`: `CreateStaticResources(nri::DescriptorPool*)`, `EnsureViewportTargets(std::uint32_t, WindowSize, nri::Descriptor*)`, `DeferDestroyViewportTargets() noexcept`, `CreateNeighborhoodPipeline(nri::Format)`.

---

## `src/engine/mid/renderer3d/StaticSceneBvh3D.hpp`

**Назначение:** Плоский binned-SAH BVH для неизменяемых 3D-объектов сцены с предвычисленными матрицами мира/нормалей, плотными мировыми AABB, флагами/радиусами кастеров теней в узлах и итеративными zero-allocation обходами для камеры, CSM и локальных теней.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `StaticSceneItem`, `StaticSceneBvh3D` (`MaxLeafItems = 4`).

### Класс `StaticSceneBvh3D`

- `void Rebuild(std::span<const Object3D> objects, const ResourceStore3D& resources)` — предвычисляет трансформации и мировые AABB, переупорядочивает `items_` в порядке листьев и строит SAH-дерево (`NumSahBins = 8`, `MaxBvhDepth = 56`).
- `void Clear() noexcept` — очищает элементы и узлы BVH.
- `[[nodiscard]] bool Empty() const noexcept`, `[[nodiscard]] std::uint32_t ItemCount() const noexcept`, `[[nodiscard]] std::span<const StaticSceneItem> Items() const noexcept`.
- `template <typename Visitor> void QueryFrustum(const FrustumPlanes& frustum, Visitor&& visit) const` — итеративное AABB-отсечение по фрустуму камеры.
- `template <typename Visitor> void QueryShadowFrustum(const FrustumPlanes& frustum, float minCasterRadius, Visitor&& visit) const` — итеративное отсечение для CSM/Far shadow с ранним отсечением поддеревьев без кастеров и по `maxCasterRadius`.
- `template <typename Visitor> void QueryLocalShadow(const FrustumPlanes& frustum, Vec3 lightPos, float lightRange, Visitor&& visit) const` — итеративное отсечение для слоёв локальных теней с проверкой сфера–AABB и фрустум–AABB.

---

## `src/engine/mid/renderer3d/StaticSceneBvh3D.cpp`

**Назначение:** Реализация `StaticSceneBvh3D`: `(anon) Aabb`, `SahBin`, `AxisValue`, `ItemCentroid`, `Rebuild`, `Clear` и рекурсивное построение `BuildNode` (8-биновый SAH по трём осям с безопасным медианым разбиением при совпадающих центроидах).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/TemporalShadowPass.hpp`

**Назначение:** Экранное временное сглаживание теней (Temporal Shadow Filtering): двухпроходная оценка теней с квазислучайным R2-джиттером и темпоральной репроекцией с 3×3 variance clamping.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `GpuTemporalShadowConstants` (`592` байта), `TemporalShadowInput`, `TemporalShadowPass`.

### Класс `TemporalShadowPass`

- `TemporalShadowPass(GpuContext& gpu, nri::DescriptorPool* sharedPool)` — создаёт layouts (`raw`, `resolve`), выделяет покадровые наборы из `sharedPool`, создаёт `ConstantRingBuffer<GpuTemporalShadowConstants>` и 3 полноэкранных пайплайна (`rawMsaa`, `rawSingle`, `resolve`).
- `~TemporalShadowPass() = default` — RAII-освобождение через `GpuRingBuffer` и `NriUnique`.
- `bool EnsureTargets(WindowSize viewport, nri::Descriptor* depthSrv, const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs)` — создаёт `rawTexture_` и ping-pong `historyTextures_[2]` формата `RG16_SFLOAT` (старые цели освобождаются через `DeferRelease`).
- `void UpdateExternalDescriptors(nri::Descriptor* depthSrv, const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs)` — помечает покадровые наборы к обновлению при смене глубины/теневых карт без пересоздания истории.
- `void InvalidateHistory() noexcept` — сбрасывает флаг `hasPrevFrame_`.
- `void EnsureShaderReadState(nri::CommandBuffer& commands)` — переводит буферы истории в `SHADER_RESOURCE`, если тени выключены.
- `void Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, bool singleSampleDepth, const TemporalShadowInput& input)` — запускает Raw (PCSS/PCF с R2-джиттером) и Resolve (репроекция по `prevViewProj` с проверкой телепорта камеры `> 5 м`).
- `nri::Descriptor* HistorySrv(std::uint32_t frameSlot) const noexcept` — SRV-дескриптор отфильтрованной тени текущего кадра.

---

## `src/engine/mid/renderer3d/TemporalShadowPass.cpp`

**Назначение:** Реализация `TemporalShadowPass` (`RG16_SFLOAT` таргеты с `DeferRelease`, R2-последовательность, детекция телепорта, синхронизация покадровых дескрипторов, заморозка джиттера на паузе и сброс истории по `SimulationVisualResetEpoch()` и ping-pong переключение истории).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции и вспомогательные сущности

- Приватные методы `TemporalShadowPass`: `DeferDestroyTargets() noexcept` и `SyncFrameDescriptors(std::uint32_t frameSlot)`.
