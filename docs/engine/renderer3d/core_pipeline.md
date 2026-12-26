# Renderer3D — Ядро пайплайна, буферы и BVH (`src/engine/mid/renderer3d/`)

GPU-структуры, кольцевые буферы, хранение мешей/текстур, NRI pipelines/PSO, подготовка кадра, SAH BVH и запись проходов 0–7.

## DXR

## `src/engine/mid/renderer3d/RayTracingPass3D.hpp`

Класс `gck::detail3d::RayTracingPass3D` создаётся при первом выборе DXR через [SceneRenderer3D](../mid/scene_render.md). Конструктор принимает `GpuContext&`. Метод `Record` принимает командный буфер, режим, камеру, глобальный и локальный свет, атмосферу, динамические и статические объекты, хранилище мешей, набор текстур, общий проход скиннинга и пул дескрипторов, флаг шумоподавления, постобработку и статистику. Возвращает `true`, если записан HDR-кадр с глубиной. `ResetHistory()` обнуляет счётчик PT. `InvalidateMeshes()` планирует проверку удалённых мешей при следующей записи.

## `src/engine/mid/renderer3d/RayTracingPass3D.cpp`

- `Create`, `EnsureScratch`, `GetBlas` и `BuildScene` управляют структурами ускорения NRI. BLAS строится для LOD0 и переиспользуется по индексу и поколению меша. TLAS охватывает все экземпляры, включая объекты за камерой. Перестройка нужна при изменении состава, трансформаций, флага прозрачности или позы. У каждого анимированного экземпляра свой BLAS. `GetBlas` принимает запись кеша, меш, буферы индексов и вершин, смещение и признак изменения позы. После `SkinningPass3D::UploadAndDispatch` и BLAS, и шейдер читают один буфер вершин. Без действительной палитры используется исходный меш. Ресурсы, занятые предыдущим кадром, освобождаются при возврате к его слоту.
- `EnsureOutput` создаёт графический конвейер с текущим MSAA и буфер истории. `RayTracing.hlsl` выполняет inline-запросы из полноэкранного пиксельного шейдера, пишет HDR и глубину. Диапазон `MaterialTextureRange` из `SceneGpuTypes.hpp` общий с растеризацией. `ResourceStore3D` проверяет границы индексов при регистрации и предоставляет `IndexBufferSrv()`.
- RT вычисляет прямой свет, видимость и один зеркальный отскок. В PT допускается до пяти отскоков на непрозрачных поверхностях. Шейдер использует выборку GGX и косинусную выборку для диффузной составляющей. Каждый вызов добавляет одну выборку на пиксель. Изменения камеры, разрешения, света, материала, экземпляров, матриц костей и режима сбрасывают накопление. История не переносится между ракурсами.
- При `opacity < 0.995` оба режима учитывают прохождение света через поверхность и ослабление теней на каждой границе. Нормали должны смотреть наружу. Преломление рассчитано для границы воздуха и одного материала, без стека вложенных сред. При полном внутреннем отражении луч остаётся внутри. PT выбирает отражение или преломление по Френелю, RT приближает отражённый свет цветом неба. Общий предел с учётом прозрачных границ составляет 12 сегментов.
- `DenoiseMain` фильтрует результат PT до тональной коррекции по глубине, нормалям и альбедо в окне 5 × 5. Вес соседей убывает с накоплением. История содержит исходное среднее и данные для фильтра (24 байта на пиксель). Фильтр не записывает результат в историю и не переносит его между позами.
- Поддерживаются обычные и деформированные меши, базовый цвет, карты albedo, normal, ORM, эмиссия, градиент неба, солнце, точечные и прожекторные источники. Текстуры читаются с уровня 0. Смешивание слоёв по уклону, облака, туман и SSAO в DXR не реализованы.
- Пустые сцены, невалидные меши, частицы, viewmodel, пользовательские HDR-проходы, отладочные режимы или более 256 локальных источников переключают весь кадр на растеризацию. Для собственного `IPresentPass3D` формируются цвет и линейная глубина.

### Проверка

Соберите цель `RayTracingTest` отдельно от основной сборки. Запуск без окна проверяет изображение и накопление, код 77 означает отсутствие поддержки DXR 1.1. С аргументом `--save` тест записывает в рабочий каталог кадры RGBA8 размером 640 × 360. Для сравнения фильтра смотрите `raw.rgba` и `first.rgba`, для преломления — `transparent.rgba` и `glass.rgba`, для деформации — `bind.rgba` и `skinned.rgba`.

*Назад: [Оглавление Renderer3D](../renderer3d.md) · [Справочник Engine](../README.md)*

---

## `src/engine/mid/renderer3d/GpuRingBuffer.hpp`

**Назначение:** Header-only персистентно замапленные покадровые кольцевые GPU-буферы (`FramesInFlight` слотов) с отложенным освобождением через `GpuContext::DeferRelease` вместо `WaitIdle()`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / шаблоны:**
- `ConstantRingBuffer<T, SlotsPerFrame = 1>` — кольцевой буфер констант (`BufferUsageBits::CONSTANT`) с выравниванием под `constantBufferOffset` (`Init`, `Write`, `View`).
- `MappedStructuredRingBuffer<T>` — динамически расширяемый кольцевой буфер структурированных данных (`BufferUsageBits::SHADER_RESOURCE`, `EnsureCapacity`, `FramePtr`, `View`, `Capacity`).

---

## `src/engine/mid/renderer3d/ObjectGeometry.hpp`

`gck::detail3d::ObjectGeometry` содержит матрицы мира и нормалей, центр и радиус ограничивающей сферы в мировых координатах и указатель на активную позу. Общий расчёт используется при отсечении объектов сцены и viewmodel, а также при выборе через MCP.

- `inline void BuildWorldAndNormal(const Transform3D& t, Mat4& outWorld, Mat4& outNormal) noexcept` — вычисляет обе матрицы за одно преобразование кватерниона.
- `inline bool BuildObjectGeometry(const Object3D& obj, const GpuMesh& mesh, const Transform3D& transform, ObjectGeometry& out) noexcept` — учитывает максимальный модуль масштаба, границы позы и запас для скиннинга. Возвращает `false` при вырожденном масштабе по всем осям.
- `inline void ComputeWorldAabb(const Mat4& world, Vec3 localMin, Vec3 localMax, Vec3& outMin, Vec3& outMax) noexcept` — преобразует локальный AABB меша в плотный мировой AABB (метод Арво) для построения `StaticSceneBvh3D`.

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
- `nri::Buffer* VertexBuffer() const noexcept`, `IndexBuffer()`, `IndexBufferSrv()`, `VertexBufferSrv()`, `SkinWeightBufferSrv()`, `BufferRevision()`, `DefaultWhiteLinearSrv()` — доступ к общим GPU-буферам и ревизии переаллокаций (для `SkinningPass3D`).

---

## `src/engine/mid/renderer3d/ResourceStore3D.cpp`

**Назначение:** Реализация `ResourceStore3D`: нативная загрузка `.gtex`, канонический строковый кэш текстур с `TransparentStringHash` и ref-counting, пакетная загрузка мешей/текстур и отложенное освобождение слотов/буферов через `GpuContext::DeferRelease`.  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) nri::Format ToNriFormat(GtexPixelFormat format)` — преобразование формата `.gtex` в `nri::Format`.
- Приватные методы `ResourceStore3D`: `CommitGtexUploadBatch(...)`, `FlushRetiredReleases()`, `RetireMeshEntry(...)`, `RetireTextureSlot(...)`, `CreateDefaultTextures()`, `EnsureMeshBufferCapacity(...)`, `EnsureSkinWeightCapacity(...)`, `AcquireTextureSlot()`, `RegisterMeshInternal(...)`.

---

## `src/engine/mid/renderer3d/SceneGpuTypes.hpp`

**Назначение:** Общие GPU-константы, форматы текстур, структуры константных и структурированных буферов, согласованные с HLSL-шейдерами `Scene3D*`, и описание `Vertex3DInput`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:**
- Константы конфигурации: `ShadowMapSize = 2048`, `CascadeCount = 3`, `FarShadowSlot = CascadeCount`, `ShadowMapCount = 4`, `ShadowCascadeSizes{2048u, 1024u, 512u, 1024u}`, `MsaaSamples = 4`, `HdrFormat = RGBA16_SFLOAT`, `LdrFormat = RGBA8_UNORM`, `ShadowFormat = D16_UNORM`, `BloomMipCount = 5`, `MaxMaterialTextures = 256`, `MaxLocalLights = 256`, `MaxLocalShadowSlices = 24`, `LightCullTileSize = 16`, `LightCullTileWords = 8`, `BrdfLutSize = 128`, `IrradianceCubeSize = 32`, `PrefilterCubeSize = 128`, `PrefilterMipCount = 5`, `DefaultAlbedoSlot = 0`, `DefaultNormalSlot = 1`, `DefaultOrmSlot = 2`.
- GPU-структуры (`alignas(16)`): `GpuSceneConstants` (`736` байт; `cloudColorAndPad.w` хранит `debugViewMode`, `forwardPlusParams` хранит размеры сетки тайлов), `GpuLightCullConstants` (`112` байт), `GpuObjectData` (`240` байт; в Debug `textureIndices[3]` упаковывает `lodIdx | (lodCount << 8)`, а `slopeTextureIndices[2]` хранит `debugObjectId`), `GpuLocalLight` (`64` байта), `GpuSsaoConstants` (`96` байт), `GpuPostCompositeConstants` (`112` байт), `DrawRootConstants`, `IblBakeConstants`, `GpuParticleConstants`, `GpuParticleData` (`80` байт).
- Дескриптор вершинного ввода: `Vertex3DAttributes` (`POSITION`, `NORMAL`, `TANGENT`, `TEXCOORD`), `Vertex3DStream`, `Vertex3DInput`.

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

`const Illumination* ResolveIllumination(const Object3D&, const Material*) noexcept` выбирает параметры объекта, при их отсутствии — параметры материала.

`GpuObjectData PackObjectData(const ResourceStore3D&, const Object3D&, const Mat4&, const Mat4&, const Material*, const Shadow*) noexcept` подготавливает общие параметры материалов для растеризации и DXR.

**Назначение:** Вся CPU-подготовка 3D-кадра (без записи GPU-команд): приоритизация и отсечение до 256 локальных огней с выделением до 24 shadow slices по визуальной важности (`priority`, охват, яркость, дистанция), иерархическое отсечение статической геометрии через `StaticSceneBvh3D`, отсечение динамических объектов/CSM/локальных теней/viewmodel, выбор LOD, постановка в `SkinningPass3D`, упаковка `GpuObjectData`, сортировка/батчинг инстансов, запись `GpuSceneConstants` (включая параметры тайловой сетки Forward+) и расчёт `RenderStats3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `InstanceBatch`, `SceneFrameBuildInput` (с `const StaticSceneBvh3D* staticBvh`), `PreparedSceneFrame` (с `tileCountX`/`tileCountY`), `SceneFrameBuilder3D`.

### Класс `SceneFrameBuilder3D`

- `SceneFrameBuilder3D(GpuContext& gpu, std::uint32_t initialObjectCapacity)` / `~SceneFrameBuilder3D() = default` — владеет `sceneConstants_`, `localLights_`, `localShadowMatrices_`, `objects_`, `instanceIndices_` и переиспользуемыми scratch-векторами (включая `lightCandidates_`, `touchedStatics_`, `staticTouchStamp_`/`staticTouchedSlot_`) без аллокаций на кадр.
- `[[nodiscard]] PreparedSceneFrame BuildFrame(const SceneFrameBuildInput& in)` — выполняет полную CPU-подготовку кадра и возвращает невладеющие `std::span<const InstanceBatch>` на батчи, `HdrPassContext`, флаг `buffersReallocated` и `RenderStats3D`.
- Геттеры SRV/CBV-дескрипторов кольцевых буферов (`WorldSceneCbView`, `ViewmodelSceneCbView`, `ObjectsSrv`, `LocalLightsSrv`, `InstanceIndicesSrv`, `LocalShadowMatricesSrv`).

---

## `src/engine/mid/renderer3d/SceneFrameBuilder3D.cpp`

**Назначение:** Реализация `SceneFrameBuilder3D`: `PackObjectData` (включая `opacity` в `materialExtra.w`), `IsTranslucent`, `ClearFrameScratch`, `CullAndUploadLocalLights` (скоринг и сортировка по важности при превышении лимита источников или слоёв теней), `BuildBatchGroup`, `BuildTranslucentBatches` (back-to-front сортировка полупрозрачных объектов), `BuildWorldSceneConstants` и `BuildFrame` (иерархические запросы к `StaticSceneBvh3D` с дедупликацией по кадровому штампу, общий хелпер эмиссии объектов и MCP-переопределения `McpSceneInspector::Find`).
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/ScenePassExecutor3D.hpp`

`void SetFullViewportAndScissor(const nri::CoreInterface&, nri::CommandBuffer&, WindowSize)` задаёт область вывода в обоих конвейерах.

**Назначение:** Исполнитель записи NRI-команд для всех offscreen-проходов 3D-рендера (Pass 0..7) по готовому `PreparedSceneFrame` и `ScenePipelines3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ScenePassContext`, функция `void ExecuteSceneOffscreenPasses(nri::CommandBuffer& commands, const ScenePassContext& ctx)`.

---

## `src/engine/mid/renderer3d/ScenePassExecutor3D.cpp`

**Назначение:** Реализация `ExecuteSceneOffscreenPasses`: общий хелпер батчевой отрисовки `BatchDrawState::Draw`, `SetFullViewportAndScissor`, `DrawParticlesProfiled` и поэтапные функции `ExecuteSkinningPass`, `ExecuteShadowPasses` (CSM + Local Shadows), `ExecuteDepthPrepass`, `ExecuteTemporalShadowPass`, `ExecuteLightCullingPass` (Pass 3c: Tiled 2.5D Forward+ compute-отсечение локального света), `ExecuteMainHdrPass` (Geometry + Skybox + Translucent + Wireframe + `IHdrRenderPass3D` + Particles + Debug), `ExecuteViewmodelPass` (Pass 4b/4c + `CapturePresentDepth`) и пост-обработка `ExecuteResolveAndBloom`, все инструментированные `ScopedGpuProfileScope`.  
**Пространство имён:** `gck::detail3d`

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
