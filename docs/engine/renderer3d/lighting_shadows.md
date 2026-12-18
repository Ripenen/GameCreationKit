# Renderer3D — Освещение, IBL и тени (`src/engine/mid/renderer3d/`)

Запекание IBL, Tiled 2.5D Forward+ отсечение локального света, CSM/локальные тени и временная фильтрация теней.

*Назад: [Оглавление Renderer3D](../renderer3d.md) · [Справочник Engine](../README.md)*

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
