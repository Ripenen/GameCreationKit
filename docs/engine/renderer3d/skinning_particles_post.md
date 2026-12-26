# Renderer3D — Скиннинг, частицы и постобработка (`src/engine/mid/renderer3d/`)

Compute-скиннинг, рендеринг 3D-частиц, SSAO/Bloom/Tonemap и сглаживание SMAA.

*Назад: [Оглавление Renderer3D](../renderer3d.md) · [Справочник Engine](../README.md)*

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
- `void UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot, const ResourceStore3D& resources, bool forDxr = false)` — загружает матрицы костей в `boneRing_`, обновляет дескрипторы при смене ревизии `ResourceStore3D` или реаллокации буфера, выполняет `CmdDispatch` группами по 64 потока и переводит выходной буфер в `VERTEX_BUFFER` для растеризации или в `SHADER_RESOURCE` для сборки BLAS и чтения в пиксельном шейдере DXR.
- `nri::Descriptor* OutputVertexSrv(std::uint32_t slot) const noexcept` возвращает SRV деформированных вершин после диспетчеризации на устройствах с DXR 1.1.
- `nri::Buffer* OutputVertexBuffer(std::uint32_t frameSlot) const noexcept`, `std::uint32_t DispatchedMeshCount() const noexcept`, `std::uint32_t DispatchedVertexCount() const noexcept` — выходной буфер и статистика скиннинга за кадр.

---

## `src/engine/mid/renderer3d/SkinningPass3D.cpp`

**Назначение:** Реализация `SkinningPass3D` (хеш-дедупликация `boneLookup_`, отложенное освобождение выходных UAV/VB буферов через `DeferRelease`, выравнивание и compute-барьеры).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct SkinDispatchConstants` (`sizeof == 24`) — root-константы смещений/размеров для `Skinning.hlsl`.
- Приватные методы `SkinningPass3D`: `EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices)`.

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
