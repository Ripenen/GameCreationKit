# Слой Mid — Загрузчики ассетов и 3D-геометрия (`src/engine/mid/`)

Асинхронная загрузка ресурсов, шрифты, текстуры, 3D-меши и модели (`.gmdl`/`.gtex`).

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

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
