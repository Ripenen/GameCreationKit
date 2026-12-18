# Слой Mid — 2D-графика, текст и UI (`src/engine/mid/`)

2D-спрайты, батчинг спрайтов и текста, а также SDF-контекст пользовательского интерфейса.

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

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
