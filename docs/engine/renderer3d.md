# Внутренние подсистемы 3D-рендерера (`src/engine/mid/renderer3d/`)

Внутренние RAII-компоненты и GPU-структуры `SceneRenderer3D` (пространство имён `gck::detail3d`), отвечающие за IBL, пулы мешей и текстур, теневые каскады, временную фильтрацию теней, compute-скиннинг, постобработку (SSAO/Bloom/SMAA/FXAA/Outline) и частицы.

---

## `src/engine/mid/renderer3d/SceneGpuTypes.hpp`

**Назначение:** Общие GPU-константы, форматы текстур, структуры константных и структурированных буферов, согласованные с HLSL-шейдерами `Scene3D*`, и описание `Vertex3DInput`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:**
- Константы конфигурации: `ShadowMapSize = 2048`, `CascadeCount = 3`, `FarShadowSlot = CascadeCount`, `ShadowMapCount = 4`, `ShadowCascadeSizes{2048u, 1024u, 512u, 1024u}`, `MsaaSamples = 4`, `HdrFormat = RGBA16_SFLOAT`, `LdrFormat = RGBA8_UNORM`, `NormalFormat = RGBA16_SFLOAT`, `ShadowFormat = D16_UNORM`, `BloomMipCount = 5`, `MaxMaterialTextures = 256`, `MaxLocalLights = 64`, `BrdfLutSize = 128`, `IrradianceCubeSize = 32`, `PrefilterCubeSize = 128`, `PrefilterMipCount = 5`, `DefaultAlbedoSlot = 0`, `DefaultNormalSlot = 1`, `DefaultOrmSlot = 2`.
- GPU-структуры (`alignas(16)`): `GpuSceneConstants`, `GpuObjectData` (`240` байт), `GpuLocalLight` (`64` байта), `GpuSsaoConstants`, `GpuPostCompositeConstants` (`112` байт), `DrawRootConstants`, `IblBakeConstants`, `GpuParticleConstants`, `GpuParticleData` (`80` байт).
- Дескриптор вершинного ввода: `Vertex3DAttributes` (`POSITION`, `NORMAL`, `TANGENT`, `TEXCOORD`), `Vertex3DStream`, `Vertex3DInput`.

---

## `src/engine/mid/renderer3d/IblBaker.hpp`

**Назначение:** Генератор текстур Split-Sum IBL (BRDF LUT, диффузная irradiance-кубмапа и префильтрованная specular-кубмапа с 5 мип-уровнями) из `AtmosphereSettings` через compute-шейдеры.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `IblBaker`.

### Класс `IblBaker`

- `explicit IblBaker(GpuContext& gpu)` — создаёт pipeline layout, пул/наборы дескрипторов, текстуры `brdfLutTexture_` (`RG16_SFLOAT`), `irradianceTexture_` (`RGBA16_SFLOAT` кубмапа 32×32), `prefilteredTexture_` (кубмапа 128×128 с 5 мипами) и 3 compute-пайплайна.
- `~IblBaker() = default` — RAII-освобождение ресурсов через `NriUnique`.
- `void Bake(const AtmosphereSettings& atmosphere, bool includeBrdfLut)` — переводит текстуры в `SHADER_RESOURCE_STORAGE`, запускает `BrdfLutCS` (при `includeBrdfLut`), `IrradianceCubeCS` и `PrefilterCubeCS` для всех мипов шероховатости через `ExecuteImmediate`, затем возвращает в `SHADER_RESOURCE`.
- `bool IsInitialized() const noexcept` — было ли выполнено хотя бы одно запекание.
- `nri::Descriptor* BrdfLutSrv() const noexcept`, `IrradianceSrv()`, `PrefilteredSrv()` — SRV-дескрипторы для привязки в `SceneRenderer3D`.

---

## `src/engine/mid/renderer3d/IblBaker.cpp`

**Назначение:** Реализация `IblBaker` (создание кубмап/LUT и барьерная синхронизация compute-проходов запекания).  
**Пространство имён:** `gck::detail3d`

### Реализуемые сущности

- Реализует конструктор `IblBaker::IblBaker(GpuContext& gpu)` и `void IblBaker::Bake(const AtmosphereSettings& atmosphere, bool includeBrdfLut)` поверх `GpuContext::ExecuteImmediate` с барьерами `UNDEFINED`/`SHADER_RESOURCE` → `SHADER_RESOURCE_STORAGE` → `SHADER_RESOURCE`.

---

## `src/engine/mid/renderer3d/ParticleRenderer3D.hpp`

**Назначение:** Инстансированный MSAA HDR рендерер 3D-биллборд частиц (раздельные батчи `Alpha` с back-to-front сортировкой и `Additive`), разделяющий пул дескрипторов и массив текстур материалов с `SceneRenderer3D`.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `ParticleRenderer3D` (с приватной `AlphaSortRef`).

### Класс `ParticleRenderer3D`

- `ParticleRenderer3D(GpuContext& gpu, nri::DescriptorPool* sharedPool, nri::DescriptorSet* materialTextureSet)` — создаёт layout, пайплайны альфа/аддитивного блендинга, константный и начальный инстансный буфер (512 частиц).
- `~ParticleRenderer3D()` — снимает постоянные отображения `particleBuffer_` и `constantBuffer_`.
- `void PrepareFrame(std::uint32_t frameSlot, const Camera3D& camera, const Mat4& viewProj, const AtmosphereSettings& atmosphere, const ResourceStore3D& resources, std::span<const ParticleRenderData> particles)` — отбирает видимые частицы, сортирует альфа-частицы от дальних к ближним и записывает `GpuParticleData` + `GpuParticleConstants` в буферы слота `frameSlot`.
- `void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot)` — отрисовывает батч `Alpha`, затем батч `Additive` инстансированными квадами (`vertexNum = 6`).
- `void SetMsaaSamples(std::uint8_t samples)` — пересоздаёт графические пайплайны под новое число сэмплов MSAA.
- `std::uint32_t ActiveCount() const noexcept` — сумма `alphaCount_ + additiveCount_` в текущем кадре.

---

## `src/engine/mid/renderer3d/ParticleRenderer3D.cpp`

**Назначение:** Реализация `ParticleRenderer3D` (упаковка `GpuParticleData`, сортировка прозрачных частиц, управление емкостью буферов).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) float SrgbToLinearFloat(float srgb) noexcept` — перевод цвета неба/тумана из sRGB в линейное пространство (с интерполяцией между `skyHorizonColor` и `fogColor` по `fogColorWeight`).
- `(anon) GpuParticleData PackParticle(const ParticleRenderData& p, const ResourceStore3D& resources) noexcept` — упаковка данных частицы и резолв `TextureHandle` в слот `materialTextureSet_`.
- Приватные методы `ParticleRenderer3D`: `CreateLayouts(nri::DescriptorPool*)`, `CreatePipelines()`, `CreateConstantBuffer()`, `EnsureParticleBufferCapacity(std::uint32_t)`, `UpdateDescriptors()`.

---

## `src/engine/mid/renderer3d/ResourceStore3D.hpp`

**Назначение:** Хранилище и менеджер пулов 3D-геометрии (единый вершинный/индексный буферы + буфер весов скиннинга поверх `RangeAllocator`) и массива до 256 текстур материалов с поколенческими дескрипторами, нативной загрузкой `.gtex` (BC7/BC5/BC4/BC1/RGBA8) и кэшированием по хешу пути с подсчётом ссылок.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `TextureCreateRequest`, `MeshLodRange`, `GpuMesh`, `ResourceStore3D`.

### Класс `ResourceStore3D`

- `ResourceStore3D(GpuContext& gpu, nri::DescriptorSet* materialTextureSet)` — создаёт 3 встроенные нейтральные текстуры по умолчанию (`DefaultAlbedoSlot`, `DefaultNormalSlot`, `DefaultOrmSlot`) и начальные геометрические буферы.
- `~ResourceStore3D() = default` — RAII-освобождение буферов и текстур.
- `MeshHandle RegisterMesh(const Mesh3DData& data, bool generateLods = false)` — регистрирует статический меш (параметр `generateLods` сохранён для совместимости; предзапечённые LOD передаются через `RegisterMeshWithLods`).
- `MeshHandle RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize = 0.0f)` — регистрирует меш с заданными уровнями LOD, уложенными последовательно в общий индексный буфер.
- `MeshHandle RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights, bool generateLods = false)` — регистрирует скиннинговый меш с 12-байтными весами скиннинга.
- `MeshHandle RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh, std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize = 0.0f)` — регистрирует скиннинговый меш с предзапечёнными уровнями LOD.
- `bool UnregisterMesh(MeshHandle handle)` — ждёт `WaitIdle()`, возвращает диапазоны вершин/индексов/весов в аллокаторы и увеличивает поколение слота.
- `const GpuMesh* FindMesh(MeshHandle handle) const noexcept` — O(1) поиск меша с проверкой поколения.
- `TextureHandle LoadTexture(std::string_view assetPath, bool srgb = true)` / `std::vector<TextureHandle> LoadTextures(std::span<const std::string_view> assetPaths)` / `std::vector<TextureHandle> UploadPreparedTextures(std::span<const PreparedTextureUpload> items)` — нативная загрузка `.gtex` из VFS или загрузка на GPU уже декодированных в фоне `LoadedGtex` с дедупликацией по `HashAssetPath` и подсчётом ссылок; пакетные вызовы загружают все некэшированные текстуры и их предзапечённые мип-цепочки за один `UploadResources` и один `UpdateDescriptorRanges`.
- `TextureHandle CreateTexture(std::uint16_t width, std::uint16_t height, std::span<const std::uint8_t> rgba, bool srgb = true)` / `std::vector<TextureHandle> CreateTextures(std::span<const TextureCreateRequest> requests)` — создание одноуровневых процедурных/резервных RGBA8-текстур из CPU-памяти.
- `bool UnloadTexture(TextureHandle handle)` — уменьшает `refCount` и при достижении нуля освобождает пользовательский слот текстуры (`slot >= 3`), удаляет запись из кэша и сбрасывает дескриптор в `materialTextureSet_` на заглушку.
- `std::uint32_t ResolveTextureSlot(TextureHandle handle, std::uint32_t fallbackSlot) const noexcept` — O(1) резолв валидного `TextureHandle` в индекс дескриптора шейдера.
- `nri::Buffer* VertexBuffer() const noexcept`, `IndexBuffer()`, `VertexBufferSrv()`, `SkinWeightBufferSrv()`, `BufferRevision()`, `DefaultWhiteLinearSrv()` — доступ к общим GPU-буферам и ревизии переаллокаций (для `SkinningPass3D`).

---

## `src/engine/mid/renderer3d/ResourceStore3D.cpp`

**Назначение:** Реализация `ResourceStore3D`: нативная загрузка `.gtex` (`BC7`/`BC5`/`BC4`/`BC1`/`RGBA8` с предзапечёнными мипами, без `stb_image`, CPU-мипов и runtime `meshoptimizer`), path-hash кэш с ref-counting и динамическое расширение геометрических пулов через `CopyBufferRegion`.  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) nri::Format ToNriFormat(GtexPixelFormat format)` — преобразование формата `.gtex` в `nri::Format`.
- Приватные методы `ResourceStore3D`: `CommitGtexUploadBatch(...)` (общая реализация пакетного создания NRI-текстур, мип-загрузки, SRV и транзакционной регистрации в `textureCache_` для `LoadTextures` и `UploadPreparedTextures`), `CreateDefaultTextures()`, `EnsureMeshBufferCapacity(std::uint32_t, std::uint32_t)`, `EnsureSkinWeightCapacity(std::uint32_t)`, `AcquireTextureSlot()`, `RegisterMeshInternal(...)`.

---

## `src/engine/mid/renderer3d/PostProcess3D.hpp`

**Назначение:** Оркестратор offscreen-таргетов (HDR MSAA color/depth, resolved HDR, LDR sRGB+Luma, half-res SSAO) и проходов SSAO + Bilateral Blur, Karis MSAA Resolve + 5-уровневый Bloom, Tone Mapping + Stylized Outlines, SMAA и FXAA.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `PostProcess3D` (с приватной `BloomMip`).

### Класс `PostProcess3D`

- `explicit PostProcess3D(GpuContext& gpu)` — создаёт pipeline layouts (`ssao`, `bloom`, `composite`), пулы, персистентно замапленные буферы констант, все пайплайны SSAO/Bloom/Composite и `StylizedPostPass`.
- `~PostProcess3D()` — снимает постоянные отображения буферов констант.
- `bool EnsureTargets(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv)` — создаёт или пересоздаёт все offscreen-текстуры под новый `viewport` и обновляет дескрипторы; возвращает `true` при пересоздании.
- `bool Warmup(WindowSize viewport, nri::Descriptor* fallbackWhiteSrv, nri::Format swapChainFormat, const PostProcessSettings& postProcess, const StylizedPostEffects& stylized)` — прогревает таргеты, `StylizedPostPass`, `SmaaPass` (при активном SMAA) и FXAA-пайплайн.
- `void EnsureStylizedNormalTarget()` — лениво аллоцирует MSAA-буфер нормалей в `StylizedPostPass` и обновляет дескрипторы `compositeSets_`.
- `bool SetMsaaSamples(std::uint8_t samples)` / `std::uint8_t MsaaSampleCount() const noexcept` — меняет число сэмплов MSAA (`1/2/4/8`), сбрасывая offscreen-таргеты.
- `void TransitionDepthForPrepass(nri::CommandBuffer& commands, bool writeNormals)` — переводит глубину (и нормали при `writeNormals`) в состояние записи препасса.
- `void ExecuteSsao(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, const Mat4& invProj, const SsaoSettings& ssao)` — выполняет half-res SSAO + горизонтальное и вертикальное depth-aware двустороннее размытие (пропускается при `!ssao.enabled`).
- `void EnsureDepthInShaderRead(nri::CommandBuffer& commands)` — гарантирует перевод буфера глубины в `SHADER_RESOURCE` (если SSAO был пропущен).
- `void TransitionForHdrPass(nri::CommandBuffer& commands)` — переводит глубину в чтение/тест и `hdrMsaaTexture_` в `COLOR_ATTACHMENT_WRITE`.
- `void TransitionForViewmodelPrepass(nri::CommandBuffer& commands)` / `TransitionForViewmodelHdr(nri::CommandBuffer& commands)` — барьеры глубины между основным проходом и отдельным viewmodel-проходом.
- `void ExecuteResolveAndBloom(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& proj, const AtmosphereSettings& atmosphere, const PostProcessSettings& postProcess, const StylizedPostEffects& stylized, bool resolveOutlines)` — при необходимости выполняет Karis-resolve + пирамиду Bloom (5 мипов), композитит в `ldrTexture_` с тонемаппингом и обводкой (растворяя её в тумане по `fogParams`) и при `PostAaMode::Smaa` вызывает `SmaaPass::ExecuteOffscreen`.
- `void DrawComposite(nri::CommandBuffer& commands, std::uint32_t frameSlot, nri::Format colorFormat)` — рисует финальный проход в swapchain через SMAA neighborhood blending либо FXAA / passthrough.
- `nri::Descriptor* HdrMsaaRtv() const noexcept`, `HdrDepthMsaaDsv()`, `HdrDepthMsaaSrv()`, `NormalMsaaRtv()`, `SsaoSrv()` — дескрипторы ключевых таргетов для `SceneRenderer3D` и `TemporalShadowPass`.

---

## `src/engine/mid/renderer3d/PostProcess3D.cpp`

**Назначение:** Реализация `PostProcess3D` (создание всех offscreen-таргетов, 5-уровневой пирамиды Bloom, барьеров переходов и диспетчеризация SSAO/Composite/AA).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- Реализует все публичные и приватные методы `PostProcess3D`:
  - `void DestroyTargets()` — сброс всех offscreen-текстур, RTV/SRV/DSV и флагов готовности (включая `stylizedPass_->DestroyTarget()` и `smaaPass_->InvalidateLdrBinding()`).
  - `void UpdateDescriptorSets(nri::Descriptor* fallbackWhiteSrv)` — массовое обновление наборов `ssao`, `ssaoBlur`, `bloomDownsample`, `bloomUpsample`, `composite`, `hdrResolve`, `fxaa`.
  - `void UpdateCompositeNormalDescriptors()` — точечное обновление SRV `t2` (MSAA view-normals) при ленивой активации контуров.
  - `void CreateFxaaPipeline(nri::Format format)` — создание PSO для FXAA / копирования LDR в swapchain.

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

**Назначение:** Реализация `ShadowMap3D` (создание/пересоздание `D16_UNORM` текстур, DSV/SRV и пакетные барьеры).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- Реализует публичные методы `ShadowMap3D` и приватные `CreateTargets(const std::array<std::uint32_t, ShadowMapCount>&)` и `DestroyTargets() noexcept`.

---

## `src/engine/mid/renderer3d/SkinningPass3D.hpp`

**Назначение:** Лениво инициализируемый GPU compute-скиннинг проход: трансформирует вершины `Vertex3D` по `SkinVertexWeights` и матрицам костей в покадровые выходные вершинные буферы.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SkinningPass3D` (с приватными `DispatchEntry` и `BoneUploadEntry`).

### Класс `SkinningPass3D`

- `explicit SkinningPass3D(GpuContext& gpu)` — создаёт compute pipeline layout, pipeline (`SkinningCS`), пул и 2 набора дескрипторов.
- `~SkinningPass3D()` — снимает постоянное отображение `boneBuffer_`.
- `void ResetFrame() noexcept` — очищает списки скиннинга и счётчики перед новым кадром (без освобождения памяти).
- `std::uint32_t QueueSkinning(const GpuMesh& mesh, const Mat4* skinMatrices, std::uint32_t jointCount)` — ставит скиннинг меша в очередь (дедуплицируя общую палитру костей по указателю `skinMatrices` и `jointCount`) и возвращает базовое смещение вершин в выходном буфере.
- `void UploadAndDispatch(nri::CommandBuffer& commands, std::uint32_t frameSlot, const ResourceStore3D& resources)` — загружает матрицы костей в `boneBuffer_`, обновляет дескрипторы при смене ревизии `ResourceStore3D`, выполняет `CmdDispatch` группами по 64 потока и переводит выходной буфер в `VERTEX_BUFFER`.
- `nri::Buffer* OutputVertexBuffer(std::uint32_t frameSlot) const noexcept`, `std::uint32_t DispatchedMeshCount() const noexcept`, `std::uint32_t DispatchedVertexCount() const noexcept` — выходной буфер и статистика скиннинга за кадр.

---

## `src/engine/mid/renderer3d/SkinningPass3D.cpp`

**Назначение:** Реализация `SkinningPass3D` (управление ёмкостью буфера костей и покадровых UAV/VB-буферов, выравнивание и compute-барьеры).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct SkinDispatchConstants` (`sizeof == 24`) — root-константы смещений/размеров для `Skinning.hlsl`.
- Приватные методы `SkinningPass3D`: `EnsureBoneCapacity(std::uint32_t requiredBones)` и `EnsureOutputVertexCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices)`.

---

## `src/engine/mid/renderer3d/SmaaPass.hpp`

**Назначение:** Лениво создаваемый 3-проходный `SMAA 1x` (`iryoku/smaa`, preset High, определение краёв по цвету): Edge Detection, Blending Weight Calculation и Neighborhood Blending.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SmaaPass` (`EdgesFormat = RG8_UNORM`, `BlendFormat = RGBA8_UNORM`).

### Класс `SmaaPass`

- `explicit SmaaPass(GpuContext& gpu)` — создаёт статические ресурсы (сэмплеры, layout, загружает LUT-текстуры `AreaTex` и `SearchTex`, создаёт `edgePipeline_` и `blendWeightPipeline_`).
- `~SmaaPass() = default` — RAII-освобождение.
- `void Warmup(WindowSize size, nri::Descriptor* ldrSrv, nri::Format colorFormat)` — заранее создаёт буферы краёв/весов и финальный `neighborhoodPipeline_`.
- `void ExecuteOffscreen(nri::CommandBuffer& commands, WindowSize size, nri::Descriptor* ldrSrv)` — выполняет 1-й (Edges) и 2-й (Blend Weights) offscreen-проходы.
- `void DrawNeighborhood(nri::CommandBuffer& commands, nri::Format colorFormat)` — выполняет 3-й финальный проход сглаживания непосредственно в swapchain.
- `void InvalidateLdrBinding() noexcept` — сбрасывает кэшированный `boundLdrSrv_` при пересоздании целей в `PostProcess3D`.

---

## `src/engine/mid/renderer3d/SmaaPass.cpp`

**Назначение:** Реализация `SmaaPass` (загрузка предвычисленных LUT `AreaTex.h`/`SearchTex.h`, пересоздание `edgesTexture_`/`blendTexture_`, барьеры 3-х проходов).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции

- `(anon) Vec4 MakeRtMetrics(WindowSize size) noexcept` — формирует `SMAA_RT_METRICS` (`1/w, 1/h, w, h`).
- Приватные методы `SmaaPass`: `CreateStaticResources()`, `EnsureViewportTargets(WindowSize, nri::Descriptor*)`, `DestroyViewportTargets() noexcept`, `CreateNeighborhoodPipeline(nri::Format)`.

---

## `src/engine/mid/renderer3d/StylizedPostPass.hpp`

**Назначение:** Изолированный модуль стилизованной контурной постобработки: лениво выделяемый MSAA-буфер view-space нормалей и 4 варианта пайплайнов комиксной обводки (Sobel + 1/Z Laplacian).  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `StylizedPostPass`.

### Класс `StylizedPostPass`

- `StylizedPostPass(GpuContext& gpu, nri::PipelineLayout& compositeLayout)` — создаёт 4 варианта PSO (`StylizedCompositeResolved`, `StylizedCompositeMsaa`, `StylizedCompositeSingleResolved`, `StylizedCompositeSingle`).
- `~StylizedPostPass() = default` — RAII-освобождение.
- `bool EnsureNormalTarget(WindowSize viewport)` — лениво создаёт или пересоздаёт MSAA-текстуру view-нормалей (`RGBA16_SFLOAT`); возвращает `true` при пересоздании.
- `void SetMsaaSamples(std::uint8_t samples)` — обновляет число сэмплов и сбрасывает буфер нормалей.
- `void DestroyTarget()` — освобождает текстуру нормалей и её RTV/SRV.
- `nri::TextureBarrierDesc MakePrepassBarrier() noexcept` / `MakeShaderReadBarrier(bool writtenThisFrame) noexcept` — генерирует барьеры для записи нормалей в препассе и чтения в композите.
- `static void FillOutlineConstants(const StylizedPostEffects& stylized, bool active, GpuPostCompositeConstants& out) noexcept` — заполняет поля `outlineParams`, `outlineExtra` и `outlineColor` константного буфера.
- `nri::Pipeline* CompositePipeline(bool directHdr, bool singleSample) const noexcept`, `NormalMsaaRtv()`, `NormalMsaaSrv()`, `HasTarget()` — доступ к пайплайну и дескрипторам.

---

## `src/engine/mid/renderer3d/StylizedPostPass.cpp`

**Назначение:** Реализация `StylizedPostPass` (создание PSO и управление MSAA-буфером нормалей).  
**Пространство имён:** `gck::detail3d`

### Реализуемые сущности

- Реализует конструктор и все не-inline методы `StylizedPostPass`.

---

## `src/engine/mid/renderer3d/TemporalShadowPass.hpp`

**Назначение:** Экранное временное сглаживание теней (Temporal Shadow Filtering): двухпроходная оценка теней с квазислучайным R2-джиттером и темпоральной репроекцией с 3×3 variance clamping.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `TemporalShadowInput`, `TemporalShadowPass`.

### Класс `TemporalShadowPass`

- `explicit TemporalShadowPass(GpuContext& gpu)` — создаёт layouts (`raw`, `resolve`), пул дескрипторов, константный буфер и 3 полноэкранных пайплайна (`rawMsaa`, `rawSingle`, `resolve`).
- `~TemporalShadowPass()` — снимает постоянное отображение `constantBuffer_`.
- `bool EnsureTargets(WindowSize viewport, nri::Descriptor* depthSrv, const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs)` — создаёт `rawTexture_` и ping-pong `historyTextures_[2]` формата `RG16_SFLOAT` (shadow, linearZ).
- `void UpdateExternalDescriptors(nri::Descriptor* depthSrv, const std::array<nri::Descriptor*, ShadowMapCount>& shadowSrvs)` — обновляет привязки буфера глубины и 4 теневых карт без пересоздания истории.
- `void InvalidateHistory() noexcept` — сбрасывает флаг `hasPrevFrame_`.
- `void EnsureShaderReadState(nri::CommandBuffer& commands)` — переводит буферы истории в `SHADER_RESOURCE`, если тени выключены.
- `void Execute(nri::CommandBuffer& commands, std::uint32_t frameSlot, bool singleSampleDepth, const TemporalShadowInput& input)` — запускает Raw (PCSS/PCF с R2-джиттером) и Resolve (репроекция по `prevViewProj` с проверкой телепорта камеры `> 5 м`).
- `nri::Descriptor* HistorySrv(std::uint32_t frameSlot) const noexcept` — SRV-дескриптор отфильтрованной тени текущего кадра.

---

## `src/engine/mid/renderer3d/TemporalShadowPass.cpp`

**Назначение:** Реализация `TemporalShadowPass` (`RG16_SFLOAT` таргеты, R2-последовательность, детекция телепорта и ping-pong переключение истории).  
**Пространство имён:** `gck::detail3d`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct GpuTemporalShadowConstants` — константный буфер матриц текущего/предыдущего кадра и параметров каскадов/экрана.
- Приватные методы `TemporalShadowPass`: `DestroyTargets() noexcept` и `UpdateResolveDescriptors()`.
