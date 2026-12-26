# Слой Mid — 3D-сцена, освещение, частицы и настройки рендера (`src/engine/mid/`)

Камера, материалы, источники света, объекты сцены, система частиц, настройки графики/пост-обработки, интерфейсы рендер-проходов и `SceneRenderer3D`.

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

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
- `IHdrRenderPass3D` — абстрактный интерфейс с методами `virtual const char* DebugName() const noexcept` (по умолчанию `"Custom HDR Pass"`, имя для GPU-профилировщика под `GCK_ENABLE_MCP`), `OnMsaaChanged(std::uint8_t)`, `PrepareFrame(const HdrPassContext&)`, `DrawHdr(nri::CommandBuffer&, const HdrPassContext&)`, `DrawViewmodelHdr(nri::CommandBuffer&, const HdrPassContext&)` (опциональный коллбэк для viewmodel-слоя).

---

## `src/engine/mid/Illumination.hpp`

**Назначение:** Структуры настройки PBR-освещения материалов, глобального и локального света, атмосферы/неба/тумана, SSAO и пост-обработки.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Illumination` — расширение `Material`: параметры Metallic-Roughness PBR (`metallic`, `roughness`, `ao`, `normalStrength`, `emissive`, `uvScale`, `opacity` для полупрозрачного прохода), карты (`albedoMap`, `normalMap`, `metallicRoughnessMap`) и двухслойный slope-blend (`slopeBlendEnabled`, `slopeStartCos`, `slopeEndCos`, `slopeAlbedoMap`, `slopeNormalMap`).
- Для прозрачности DXR задайте `opacity < 0.995f`. Поле `Illumination::indexOfRefraction` задаёт показатель преломления в пределах от 1 до 3. По умолчанию луч идёт прямо (1), для воды используйте 1.333, для стекла 1.5. Значение на объекте имеет приоритет перед материалом. Растеризация использует прежнее альфа-смешивание. Пересоберите приложение и DLL вместе из-за изменения размера `Illumination`.
- `GlobalLight` — направленный свет солнца, интенсивность IBL, дальность CSM (`shadowMaxDistance`) и `cascadeSplitLambda`.
- `LightType` (`enum class LightType : std::uint8_t`) — `Point = 0`, `Spot = 1`.
- `LocalLight` — точечный или прожекторный локальный источник света для Forward+ PBR прохода (с опциональными динамическими тенями `castShadows`, `shadowBias` и смещением приоритета `float priority = 0.0f` для отбора при превышении лимита источников/слоёв теней).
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

*(Реализация MCP-сервера, реестра инструментов, управления симуляцией, захвата кадров/видео и инспектора сцены в `src/engine/mid/mcp/` описана в [mcp.md](../mcp.md).)*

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
- `GCK_ENGINE_API void SetSeed(std::uint32_t seed) noexcept` — переинициализирует внутренний xorshift32-генератор (`0` заменяется на `0x5EED1234u`) для детерминированного повторения эффектов.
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

## `src/engine/mid/PostProcessConfig.hpp`

**Назначение:** Применение загруженного `.gcfg` (`ConfigAsset`) к `PostProcessSettings` и однократная загрузка конфигурации пост-обработки по логическому пути.  
**Пространство имён:** `gck`

### Свободные функции

- `GCK_ENGINE_API void ApplyPostProcessConfig(const ConfigAsset& config, PostProcessSettings& outSettings) noexcept` — применяет ключи из загруженного `ConfigAsset` к `outSettings` (отсутствующие ключи сохраняют текущие значения).
- `GCK_ENGINE_API bool LoadPostProcessConfig(std::string_view logicalPath, PostProcessSettings& outSettings, std::string* outError = nullptr)` — загружает `.gcfg` по `logicalPath` (например, `"configs/post_process.gcfg"`) и применяет его к `outSettings`.

---

## `src/engine/mid/PostProcessConfig.cpp`

**Назначение:** Реализация `ApplyPostProcessConfig` и `LoadPostProcessConfig` (маппинг `toneMapping`, `aaMode`, экспозиции, bloom, виньетки, color adjustments, white balance, split toning и lens/film эффектов с поддержкой вложенных и плоских ключей).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PresentPass3D.hpp`

**Назначение:** Расширяемый интерфейс игровых проходов презентации / полноэкранной постобработки, заменяющих стандартный swapchain-композит `SceneRenderer3D` (`SetPresentPass`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `PresentPassContext` — контекст вывода (`frameSlot`, `offscreenSize`, `colorFormat`, `ldrSrv`, `ldrTexture`, `linearDepthSrv`, `view`, `invView`, `proj`, `viewmodelProj`, `light`, `atmosphere`).
- `IPresentPass3D` — абстрактный интерфейс с методами `virtual const char* DebugName() const noexcept` (по умолчанию `"Custom Present Pass"`, имя для GPU-профилировщика под `GCK_ENABLE_MCP`) и `virtual void DrawPresent(nri::CommandBuffer& commands, const PresentPassContext& ctx) = 0`.

---

## `src/engine/mid/SceneRenderer3D.hpp`

**Назначение:** Публичный PIMPL-фасад 3D-рендерера сцены (без утечки внутренних заголовков `mid/renderer3d/*` и `NriUnique.hpp` в ABI `Engine.dll`): управление ресурсами (`MeshHandle`/`TextureHandle`), качеством MSAA/теней/LOD, атмосферой, SSAO и оркестрация offscreen-проходов и финальной композиции в swapchain.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `TextureCreateRequest3D`, `MeshUploadRequest3D`, `ViewmodelRenderSettings`, `TextureFilter3D` (`Linear = 0`, `Nearest = 1`), `RenderStats3D`.
- `#ifndef NDEBUG` `DebugViewMode` (`Final`, `ShadowMask`, `Ssao`, `Normals`, `Depth`, `Albedo`, `Roughness`, `LightingOnly`, `ShadowCascades`, `Overdraw`, `Lod`, `Collision`, `BoundingBoxes`, `Skeleton`, `ObjectId`).
- `SceneRenderer3D` (PIMPL; константы: `ShadowMapSize`, `CascadeCount`, `ShadowMapCount`, `MsaaSamples`, `HdrFormat`, `BloomMipCount`, `MaxMaterialTextures`, `MaxLocalLights = 256`, `MaxLocalShadowSlices = 24`; все публичные методы экспортированы с `GCK_ENGINE_API`).

### Класс `SceneRenderer3D`

- `bool SupportsRayTracing() const noexcept` проверяет DXR 1.1 и Shader Model 6.5.
- `bool SetRenderMode(RenderMode3D mode)` выбирает `Raster` (по умолчанию), `RayTracing` или `PathTracing`. Неподдерживаемый режим возвращает `false` и сохраняет предыдущий выбор. `RenderMode3D GetRenderMode() const noexcept` показывает запрошенный режим.
- `void SetPathTracingDenoising(bool enabled) noexcept` управляет пространственным фильтром PT. Он включён по умолчанию. Переключение сохраняет накопленные выборки.
- `LastFrameStats().accumulatedSamples` равен 0 при растеризации, 1 для RT и числу накопленных выборок для PT. После изменения структуры `RenderStats3D` пересоберите приложение вместе с DLL.

```cpp
if (renderer->SetRenderMode(gck::RenderMode3D::PathTracing)) {
    // Keep camera, transforms, lights and materials fixed across frames to accumulate.
}
```

Для [трассировки мешей](../renderer3d/core_pipeline.md#dxr) используйте штатные `RegisterMesh`, `SetStaticObjects` и `RenderOffscreenPasses`. Для анимации используйте `RegisterSkinnedMesh` и расширение `SkinnedPose` на объекте. Для вывода ролика зафиксируйте время и позу на все выборки одного кадра. Включение режима не меняет произвольные пользовательские шейдеры вне `SceneRenderer3D`.

- `GCK_ENGINE_API static std::unique_ptr<SceneRenderer3D> Create(GpuContext& gpu, std::uint32_t initialObjectCapacity = 64)` — создаёт и инициализирует фасад и все внутренние подсистемы.
- `GCK_ENGINE_API ~SceneRenderer3D()` — отключает `McpSceneInspector`, ждёт простоя GPU (`WaitIdle`) и освобождает `Impl` в обратном порядке зависимостей.
- `GCK_ENGINE_API MeshHandle RegisterMesh(...)` / `RegisterMeshWithLods(...)` / `RegisterSkinnedMesh(...)` / `RegisterSkinnedMeshWithLods(...)` / `RegisterMeshesWithLods(std::span<const MeshUploadRequest3D>)` — одиночная и пакетная регистрация статических и скиннинговых мешей (с предзапечёнными уровнями LOD).
- `GCK_ENGINE_API bool UnregisterMesh(MeshHandle handle)` / `GCK_ENGINE_API std::uint32_t UnregisterMeshes(std::span<const MeshHandle> handles)` — отложенное освобождение слотов мешей и их диапазонов в GPU-буферах.
- `GCK_ENGINE_API TextureHandle LoadTexture(...)` / `LoadTextures(...)` / `UploadPreparedTextures(...)` / `CreateTexture(...)` / `CreateTextures(...)` / `UnloadTexture(...)` / `UnloadTextures(...)` — нативная загрузка `.gtex`, отправка на GPU подготовленных в фоне `LoadedGtex`, создание процедурных RGBA8-текстур и отложенная выгрузка из `materialTextureSet_`.
- `GCK_ENGINE_API void SetAtmosphere(const AtmosphereSettings& atmosphere) noexcept` / `GCK_ENGINE_API const AtmosphereSettings& Atmosphere() const noexcept` — настройка неба/тумана/облаков; при изменении цветов неба/земли помечает IBL для inline-перепекания.
- `GCK_ENGINE_API void Warmup(WindowSize renderViewport, nri::Format swapChainFormat)` — заранее запекает IBL и создаёт offscreen-таргеты/PSO до первого кадра.
- `GCK_ENGINE_API void SetSsao(...)` / `Ssao()`, `SetPostProcess(...)` / `PostProcess()`, `SetLodBias(...)` / `LodBias()`, `LastFrameStats()` — экспортируемые геттеры и сеттеры параметров проходов и статистики.
- `GCK_ENGINE_API void SetStaticObjects(std::span<const Object3D> objects)` / `GCK_ENGINE_API void ClearStaticObjects() noexcept` / `GCK_ENGINE_API std::uint32_t StaticObjectCount() const noexcept` — регистрация и очистка неизменяемой геометрии сцены во внутреннем SAH BVH (`StaticSceneBvh3D`) для быстрого иерархического отсечения камерой и тенями (динамические объекты по-прежнему передаются в `RenderOffscreenPasses`).
- `GCK_ENGINE_API void SetMsaaMode(MsaaMode mode)` / `GetMsaaMode()` / `ActiveMsaaSamples()` / `MaxSupportedMsaaMode()` / `Gpu()` — смена уровня MSAA с пересозданием MSAA PSO и таргетов, доступ к числу сэмплов и `GpuContext`.
- `GCK_ENGINE_API void AddHdrPass(IHdrRenderPass3D* pass)` / `RemoveHdrPass(IHdrRenderPass3D* pass) noexcept` — регистрация и удаление пользовательских игровых проходов, исполняемых в MSAA HDR-проходе.
- `GCK_ENGINE_API void SetPresentPass(IPresentPass3D* pass) noexcept` / `IPresentPass3D* PresentPass() const noexcept` — подключение пользовательского прохода презентации / полноэкранной постобработки, получающего offscreen LDR-текстуру вместо стандартного композита.
- `GCK_ENGINE_API void SetVertexSnapGrid(float gridX, float gridY) noexcept` / `float VertexSnapGridX() const noexcept` / `float VertexSnapGridY() const noexcept` — опциональная сетка квантования вершин в NDC (`0` = отключено).
- `GCK_ENGINE_API void SetTextureFilter(TextureFilter3D filter) noexcept` / `TextureFilter3D TextureFilter() const noexcept` — выбор фильтрации текстур материалов (`Linear` или `Nearest`).
- `GCK_ENGINE_API void SetShadowQuality(ShadowQuality quality)` / `GetShadowQuality()` — смена разрешения каскадов CSM и Far Shadow Map.
- `#ifndef NDEBUG`: `GCK_ENGINE_API` `SetDebugWireframe(bool)`, `DebugWireframe()`, `SetDebugView(DebugViewMode)`, `DebugView()`, `SetDebugPhysics(const Physics*)`, `DebugPhysics()` — прокси к `SceneDebugOverlay3D` для 15 режимов отладки.
- `GCK_ENGINE_API void RenderOffscreenPasses(...)` — координирует inline IBL-перепекание, подготовку таргетов, `ShadowSystem3D`, CPU-сборку кадра (`SceneFrameBuilder3D`), синхронизацию дескрипторов (`ScenePipelines3D`) и запись GPU-проходов 0–7 (`ExecuteSceneOffscreenPasses`).
- `GCK_ENGINE_API void Draw(nri::CommandBuffer& commands, nri::Format colorFormat)` — вызывает пользовательский `IPresentPass3D::DrawPresent` (если установлен) либо выводит итоговую композицию пост-обработки в swapchain.

---

## `src/engine/mid/SceneRenderer3D.cpp`

**Назначение:** Реализация PIMPL-координатора `SceneRenderer3D`, связывающего внутренние подсистемы из `src/engine/mid/renderer3d/` (`ScenePipelines3D`, `SceneFrameBuilder3D`, `StaticSceneBvh3D`, `LightCullingPass3D`, `SceneDebugOverlay3D`, `ScenePassExecutor3D`, `ResourceStore3D`, `ShadowSystem3D`, `ShadowMap3D`, `LocalShadowMap3D`, `TemporalShadowPass`, `IblBaker`, `PostProcess3D`, `ParticleRenderer3D`, `SkinningPass3D`) и `McpSceneInspector`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) std::uint8_t DetectMaxMsaaSamples(GpuContext& gpu) noexcept` — определяет максимальный общий уровень MSAA для `HdrFormat` и `DepthFormat`.
- `struct SceneRenderer3D::Impl` — владеет всеми подсистемами в строгом порядке уничтожения (`pipelines` уничтожается последним после всех дочерних проходов), а также хелперами `ShadowCascadeSrvs()`, `EnsureOffscreenTargets(...)` (устраняет дублирование между `Warmup` и `RenderOffscreenPasses`) и `SyncFrameDescriptors(...)`.

---

## `src/engine/mid/Shadow.hpp`

**Назначение:** Простое расширение для `Material`/`Object3D`, задающее параметры отбрасывания и приёма теней.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Shadow` — `{ bool cast = true; bool receive = true; float bias = 0.0008f; float normalBias = 0.02f; float strength = 0.85f; }`.
