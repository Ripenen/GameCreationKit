# Слой Core (`src/engine/core/`)

Базовые утилиты, математика, ввод, многопоточный пул задач, аллокатор диапазонов и вспомогательные структуры данных без обратных зависимостей от верхних слоёв движка.

---

## `src/engine/core/AssetFormat.hpp`

**Назначение:** Чистый C++20 header-only бинарный контракт всех приготовленных форматов движка (`.gtex`, `.gmdl`, `.gskel`, `.ganim`, `.gpack`) без зависимостей от NRI, Win32 и сторонних библиотек — используется одновременно `Engine.dll` и офлайн-кукером `GckCooker.exe`.  
**Пространство имён:** `gck`, `gck::detail`  
**Ключевые типы / константы:**
- Версии и magic: `kGtexFormatVersion`, `kGmdlFormatVersion`, `kGskelFormatVersion`, `kGanimFormatVersion`, `kGpackFormatVersion` (`1`), `kGtexMagic` (`GTEX`), `kGmdlMagic` (`GMDL`), `kGskelMagic` (`GSKL`), `kGanimMagic` (`GANM`), `kGpackMagic` (`GPCK`), `kAssetInvalidOffset`, `kAssetInvalidIndex` (`0xFFFFFFFFu`).
- `AssetHeader` (16 Б): `magic[4]`, `version`, `flags`, `headerSize`.
- `.gtex`: `GtexPixelFormat` (`Unknown`, `RGBA8_SRGB`, `RGBA8_UNORM`, `BC1_RGBA_SRGB`, `BC1_RGBA_UNORM`, `BC4_UNORM`, `BC5_UNORM`, `BC7_RGBA_SRGB`, `BC7_RGBA_UNORM`), `GtexFlags` (`None`, `NormalMapBC5`, `Srgb`, `PremultipliedAlpha`), `GtexHeader` (40 Б), `GtexMipDesc` (32 Б).
- `.gmdl`: `kGmdlMaxLods = 4`, `kGmdlVertexStride = 48`, `kGmdlSkinWeightStride = 12`, `kGmdlIndexStride = 4`, `GmdlFlags` (`None`, `MeshoptCompressed`), `GmdlHeader` (136 Б), `GmdlMaterial` (68 Б), `GmdlPart` (56 Б), `GmdlLodRange` (12 Б), `GmdlMesh` (128 Б).
- `.gskel`: `GskelHeader` (64 Б — `skeletonHash`, `skinJointCount`, смещения `skinJointIndices`, `inverseBindMatrices`, `ozzBlob`).
- `.ganim`: `GanimEvent` (8 Б), `GanimHeader` (80 Б — `skeletonHash`, `duration`, `eventCount`, `nameOffset`, смещения `events`, `stringTable`, `ozzBlob`).
- `.gpack`: `kGpackDefaultAlignment = 16`, `GpackEntryFlags`, `GpackHeader` (48 Б), `GpackEntry` (40 Б).

### Свободные функции

- `constexpr AssetHeader MakeAssetHeader(const char (&magic)[4], std::uint32_t version, std::uint32_t flags, std::uint32_t headerSize) noexcept` — формирует общий 16-байтный заголовок.
- `constexpr bool ValidateAssetHeader(const AssetHeader& hdr, const char (&expectedMagic)[4], std::uint32_t expectedVersion, std::uint32_t minHeaderSize) noexcept` — проверяет magic, версию и минимальный размер заголовка.
- `constexpr std::uint64_t AssetAlignUp(std::uint64_t value, std::uint64_t alignment) noexcept` — выравнивает смещение вверх по степени двойки.
- `constexpr std::uint64_t HashAssetPath(std::string_view path) noexcept` / `constexpr bool AssetPathsEqual(std::string_view a, std::string_view b) noexcept` — FNV-1a 64-bit хеш и сравнение нормализованных путей (`\` → `/`, без ведущего `/` и `./`, схлопывание `//`, ASCII lowercase) без аллокаций.
- `inline std::string NormalizeAssetPath(std::string_view path)` / `inline std::string CleanAssetPath(std::string_view path)` — нормализация логического пути (в нижнем регистре или с сохранением регистра).
- `constexpr bool IsConfigJsonPath(std::string_view path) noexcept` — проверяет, подлежит ли `.json` компиляции в `.gcfg` (исключая `.ik.json`, `.scene.json`, `.cutscene.json`).
- `inline std::string MapSourceToCookedPath(std::string_view logicalPath)` — отображает исходные расширения (`.png/.jpg/.jpeg/.tga/.bmp` → `.gtex`, `.glb/.gltf/.fbx/.obj/.blend` → `.gmdl`, конфиг `.json` без `.ik.json`/`.scene.json`/`.cutscene.json` → `.gcfg`).
- `inline std::string_view ReadAssetString(std::span<const std::uint8_t> fileBytes, std::uint64_t stringTableOffset, std::uint64_t stringTableSize, std::uint32_t strOffset) noexcept` — безопасное чтение null-terminated UTF-8 строки из таблицы строк.
- `inline std::uint64_t ComputeSkeletonHash(const char* const* jointNames, const std::int16_t* jointParents, std::size_t jointCount) noexcept` — детерминированный 64-битный хеш совместимости иерархии скелета.
- `constexpr bool GtexIsBlockCompressed(GtexPixelFormat) noexcept`, `GtexIsSrgb(GtexPixelFormat) noexcept`, `GtexBlockBytes(GtexPixelFormat) noexcept`, `GtexRowPitch(GtexPixelFormat, std::uint32_t) noexcept`, `GtexRowCount(GtexPixelFormat, std::uint32_t) noexcept`, `GtexSliceSize(GtexPixelFormat, std::uint32_t, std::uint32_t) noexcept` — утилиты расчёта раскладки мипов `.gtex`.

---

## `src/engine/core/AssetPack.hpp`

**Назначение:** Memory-mapped Win32 RAII-ридер архивов `.gpack` (`AssetPack`) для `Engine.dll` и header-only писатели `.gpack` для `GckCooker.exe`.  
**Пространство имён:** `gck`, `gck::detail`  
**Ключевые типы / макросы:** `AssetPack`, `AssetPackSpanEntry`, `AssetPackMemoryEntry`, `AssetPackFileEntry`.

### Класс `AssetPack`

- `AssetPack() = default`, `GCK_ENGINE_API ~AssetPack()`, `GCK_ENGINE_API AssetPack(AssetPack&& other) noexcept`, `GCK_ENGINE_API AssetPack& operator=(AssetPack&& other) noexcept` — RAII-управление Win32 file mapping.
- `GCK_ENGINE_API bool Open(const std::filesystem::path& packPath, std::string* outError = nullptr) noexcept` — открывает, отображает в память и валидирует заголовок, отсортированный TOC и границы секций `.gpack`.
- `GCK_ENGINE_API void Close() noexcept`, `bool IsOpen() const noexcept`, `std::uint32_t EntryCount() const noexcept`, `std::size_t FileSize() const noexcept` — закрытие и инспекция архива.
- `GCK_ENGINE_API bool Contains(std::string_view logicalPath) const noexcept` — проверка наличия записи за O(log N) без аллокаций.
- `GCK_ENGINE_API bool FindEntry(std::string_view logicalPath, std::span<const std::uint8_t>& outView) const noexcept` / `GCK_ENGINE_API std::span<const std::uint8_t> ViewEntry(std::string_view logicalPath) const noexcept` — zero-copy представление полезной нагрузки внутри отображённого архива.
- `GCK_ENGINE_API bool ReadEntry(std::string_view logicalPath, std::vector<std::uint8_t>& outBytes) const` — копирование записи в `outBytes`.
- `GCK_ENGINE_API std::string_view EntryPath(std::uint32_t index) const noexcept` / `GCK_ENGINE_API const GpackEntry* EntryDesc(std::uint32_t index) const noexcept` — диагностический обход TOC.

### Свободные функции (header-only писатели `.gpack`)

- `inline void WriteAssetPack(const std::filesystem::path& outPath, std::span<const AssetPackSpanEntry> entries, std::uint32_t dataAlignment = kGpackDefaultAlignment)` — запись архива из байтовых срезов в памяти.
- `inline void WriteAssetPack(const std::filesystem::path& outPath, std::span<const AssetPackMemoryEntry> entries, std::uint32_t dataAlignment = kGpackDefaultAlignment)` — перегрузка для владеющих векторов байт.
- `inline void WriteAssetPackFromFiles(const std::filesystem::path& outPath, std::span<const AssetPackFileEntry> entries, std::uint32_t dataAlignment = kGpackDefaultAlignment)` — потоковая упаковка файлов с диска (64 КБ буфер) с сортировкой по `pathHash` и выравниванием записей.

---

## `src/engine/core/AssetPack.cpp`

**Назначение:** Win32-реализация memory-mapped ридера `AssetPack` (`CreateFileW`, `CreateFileMappingW`, `MapViewOfFile`) с полной проверкой границ и O(log N) двоичным поиском по `pathHash` + верификацией коллизий.  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует все методы `AssetPack` (`Open`, `Close`, `Contains`, `FindEntry`, `ViewEntry`, `ReadEntry`, `EntryPath`, `EntryDesc`, приватный `FindEntryDesc`).

---

## `src/engine/core/AssetPath.hpp`

**Назначение:** Потокобезопасная единая VFS-система чтения ассетов: разрешение свободных файлов в `assets/` и монтирование/чтение из архива `assets.gpack`.  
**Пространство имён:** `gck`

### Свободные функции

- `GCK_ENGINE_API std::filesystem::path ResolveAssetPath(std::string_view resourceName)` — преобразует относительное имя ресурса в путь к существующему файлу в `<exe>/assets/` или `./assets/` (бросает исключение при отсутствии или побеге за пределы каталога).
- `GCK_ENGINE_API std::optional<std::filesystem::path> TryResolveLooseAssetPath(std::string_view resourceName) noexcept` — небросающий поиск свободного файла на диске.
- `GCK_ENGINE_API bool MountAssetPack(const std::filesystem::path& packPath)` / `GCK_ENGINE_API bool TryMountDefaultAssetPack()` / `GCK_ENGINE_API void UnmountAssetPack() noexcept` / `GCK_ENGINE_API bool IsAssetPackMounted() noexcept` — потокобезопасное управление смонтированным `.gpack` (`TryMountDefaultAssetPack` ищет `<exe>/assets.gpack`, затем `./assets.gpack`).
- `GCK_ENGINE_API bool ReadAssetBytes(std::string_view logicalPath, std::vector<std::uint8_t>& outBytes)` / `GCK_ENGINE_API std::vector<std::uint8_t> ReadAssetBytesOrThrow(std::string_view logicalPath)` — чтение байт ассета с приоритетом свободного файла в `assets/` поверх смонтированного `.gpack`.
- `GCK_ENGINE_API bool AssetExists(std::string_view logicalPath) noexcept` — проверяет наличие ресурса в `assets/` или в смонтированном `.gpack`.

---

## `src/engine/core/AssetPath.cpp`

**Назначение:** Реализация `ResolveAssetPath`, `TryResolveLooseAssetPath`, `MountAssetPack`/`UnmountAssetPack` и `ReadAssetBytes` с потокобезопасной блокировкой `std::shared_mutex` и защитой от выхода за пределы `assets/`.  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует все функции `AssetPath.hpp`.
- `(anon) std::filesystem::path ExecutableDirectory()` — получает каталог исполняемого файла через `GetModuleFileNameW`.
- Глобальное состояние VFS (`AssetPack` + `std::shared_mutex`) для конкурентного чтения ассетов из рабочих потоков.

---

## `src/engine/core/ExtensionSet.hpp`

**Назначение:** DLL-безопасный типобезопасный контейнер расширений объектов/материалов с inline small-buffer optimization (`InlineSlotCount = 2`, 64 байта на слот).  
**Пространство имён:** `gck`, `gck::detail`  
**Ключевые типы / макросы:** `ExtensionSet` (хранит 2 inline-слота `inlineSlots_` с `InlineSize = 64`, `InlineAlign = alignof(std::max_align_t)` и вектор переполнения `overflowSlots_`).

### Свободные и вспомогательные функции (`gck::detail`)

- `GCK_ENGINE_API std::size_t ResolveExtensionTypeId(const char* rawTypeName) noexcept` — возвращает единый числовой ID типа по `typeid(T).raw_name()` (общий для `Engine.dll` и `Game.dll`).
- `template <typename T> std::size_t ExtensionTypeId() noexcept` — кэширует в локальной `static` переменной результат `ResolveExtensionTypeId(typeid(T).raw_name())`.

### Класс `ExtensionSet`

- `template <typename T, typename... Args> std::remove_cvref_t<T>& Add(Args&&... args)` — добавляет или пересоздаёт на месте расширение типа `T` (требует copy- и move-конструктор; при размере ≤ 64 байт, выравнивании ≤ `max_align_t` и `is_nothrow_move_constructible_v<T>` размещается inline без аллокаций в куче).
- `template <typename T> std::remove_cvref_t<T>* Get() noexcept` — возвращает указатель на расширение типа `T` или `nullptr`, если оно отсутствует.
- `template <typename T> const std::remove_cvref_t<T>* Get() const noexcept` — константная перегрузка `Get<T>()`.
- `template <typename T> bool Has() const noexcept` — проверяет наличие расширения типа `T`.
- `template <typename T> bool Remove() noexcept` — удаляет расширение типа `T`, возвращая `true`, если оно было найдено и удалено.
- `std::size_t Size() const noexcept` — возвращает текущее количество расширений в контейнере.

---

## `src/engine/core/ExtensionSet.cpp`

**Назначение:** Реализация межмодульного реестра идентификаторов типов расширений `ResolveExtensionTypeId`.  
**Пространство имён:** `gck::detail`

### Реализуемые сущности и ключевые внутренние детали

- Реализует `std::size_t ResolveExtensionTypeId(const char* rawTypeName) noexcept` с потокобезопасным (`std::mutex`) статическим отображением `std::unordered_map<std::string, std::size_t, TransparentStringHash, std::equal_to<>>` и последовательным счётчиком `nextId` (начиная с `1`, возвращая `0` для `nullptr`).

---

## `src/engine/core/Input.hpp`

**Назначение:** Платформонезависимое состояние клавиатуры и мыши за кадр без динамических аллокаций.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Key` (`enum class Key : std::uint8_t`) — перечень клавиш (`Escape`, `Enter`, `Space`, навигация, модификаторы, `F1`–`F12`, `A`–`Z`, `Digit0`–`Digit9`, `Count`).
- `MouseButton` (`enum class MouseButton : std::uint8_t`) — кнопки мыши (`Left`, `Right`, `Middle`, `X1`, `X2`, `Count`).
- `MousePosition` — структура `{ float x = 0.0f; float y = 0.0f; }`.
- `SyntheticMouseEvent` — структура для инъекции синтетических событий мыши (`hasDelta`, `dx`, `dy`, `hasPosition`, `x`, `y`, `hasButton`, `button`, `buttonDown`, `wheel`; объявлена безусловно для сохранения ABI `Window`).
- `InputState` — класс хранения состояния клавиш/кнопок (на базе `std::bitset` с проверкой границ индексов `Key`/`MouseButton`), позиции курсора, накопленной raw-дельты и колеса мыши.

### Класс `InputState`

- `void BeginFrame() noexcept` — сбрасывает однокадровые флаги нажатий/отпусканий, raw-дельту и дельту колеса мыши.
- `void OnKeyDown(Key key, bool isRepeat) noexcept` — фиксирует нажатие клавиши (устанавливает флаг `pressed_` только при `!isRepeat`).
- `void OnKeyUp(Key key) noexcept` — фиксирует отпускание клавиши (`released_`) и снимает флаг удержания.
- `void OnMouseButtonDown(MouseButton button) noexcept` — фиксирует нажатие кнопки мыши.
- `void OnMouseButtonUp(MouseButton button) noexcept` — фиксирует отпускание кнопки мыши.
- `void OnMouseMove(float x, float y) noexcept` — обновляет экранные координаты курсора `mousePosition_`.
- `void OnMouseRawDelta(float dx, float dy) noexcept` — накапливает относительное смещение мыши `mouseDelta_` за кадр.
- `void OnMouseWheel(float wheelNotches) noexcept` — накапливает прокрутку колеса мыши за кадр.
- `void ClearAll() noexcept` — полностью сбрасывает состояние всех клавиш, кнопок и дельт (используется, например, при потере фокуса).
- `bool IsDown(Key key) const noexcept` — удерживается ли клавиша в текущем кадре.
- `bool WasPressed(Key key) const noexcept` — была ли клавиша нажата в этом кадре (без автоповтора).
- `bool WasReleased(Key key) const noexcept` — была ли клавиша отпущена в этом кадре.
- `bool IsMouseDown(MouseButton button) const noexcept` — удерживается ли кнопка мыши.
- `bool WasMousePressed(MouseButton button) const noexcept` — была ли кнопка мыши нажата в этом кадре.
- `bool WasMouseReleased(MouseButton button) const noexcept` — была ли кнопка мыши отпущена в этом кадре.
- `MousePosition CursorPosition() const noexcept` — возвращает текущие координаты курсора.
- `MousePosition MouseDelta() const noexcept` — возвращает накопленное за кадр raw-смещение мыши.
- `float MouseWheelDelta() const noexcept` — возвращает накопленную за кадр прокрутку колеса.

---

## `src/engine/core/JobSystem.hpp`

**Назначение:** Многопоточный пул задач движка с приоритетными очередями, SBO-дескриптором задачи без аллокаций в куче и `ParallelFor`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `JobPriority` (`enum class JobPriority : std::uint8_t`) — приоритеты `Frame = 0` и `Background = 1`.
- `JobCounter` (`alignas(64)`) — атомарный счётчик активных задач с выравниванием под 64-байтную кэш-линию и методом `bool IsComplete() const noexcept`.
- `Job` (`alignas(64)`) — 64-байтный SBO-дескриптор задачи (`EntryFn`, `JobCounter*`, `payload[48]`, `MaxPayloadBytes = 48`).
- `JobSystem` — класс управления рабочими потоками и очередями задач (PIMPL).

### Структура `JobCounter`

- `bool IsComplete() const noexcept` — возвращает `true`, когда `remaining` достигает `0` (`memory_order_acquire`).

### Класс `JobSystem`

- `GCK_ENGINE_API explicit JobSystem(std::uint32_t workerCount = 0)` — создаёт пул из `workerCount` потоков (при `0` выбирает `max(1, hardware_concurrency - 1)`).
- `GCK_ENGINE_API ~JobSystem()` — останавливает рабочие потоки и дожидается их завершения.
- `GCK_ENGINE_API std::uint32_t WorkerCount() const noexcept` — возвращает количество фоновых рабочих потоков.
- `GCK_ENGINE_API std::uint32_t TotalThreadCount() const noexcept` — возвращает `WorkerCount() + 1` (включая главный поток).
- `GCK_ENGINE_API static std::uint32_t CurrentWorkerIndex() noexcept` — возвращает `0` на главном/внешнем потоке или `1..WorkerCount()` на рабочем потоке.
- `GCK_ENGINE_API void SubmitRaw(const Job& job, JobPriority priority = JobPriority::Frame)` — ставит подготовленную `Job` в очередь указанного приоритета (при переполнении или остановке выполняет inline).
- `GCK_ENGINE_API void SubmitBatchRaw(std::span<const Job> jobs, JobPriority priority = JobPriority::Frame)` — пакетно инкрементирует счётчики и ставит пачку задач в очередь с минимизацией захватов мьютекса и пробуждений потоков.
- `GCK_ENGINE_API void Wait(JobCounter& counter, JobPriority maxPriority = JobPriority::Frame)` — ожидает обнуления `counter`, попутно помогая выполнять задачи из очередей не ниже `maxPriority` (work-helping).
- `GCK_ENGINE_API bool TryHelpOne(JobPriority maxPriority = JobPriority::Background)` — пытается извлечь и выполнить одну задачу приоритета ≤ `maxPriority` на вызывающем потоке; возвращает `true`, если задача была выполнена.
- `template <typename Fn> static Job MakeJob(Fn&& fn, JobCounter* counter = nullptr) noexcept` — упаковывает тривиально копируемый/разрушаемый функтор размером ≤ 48 байт (поддерживающий `fn()` или `fn(workerIndex)`) в SBO-структуру `Job` через `std::bit_cast`.
- `template <typename Fn> void Submit(Fn&& fn, JobCounter* counter = nullptr, JobPriority priority = JobPriority::Frame)` — шаблонная обёртка над `MakeJob` + `SubmitRaw`.
- `template <typename Fn> void ParallelFor(std::uint32_t count, std::uint32_t batchSize, Fn&& fn, JobPriority priority = JobPriority::Frame)` — разбивает `[0, count)` на динамические чанки и параллельно выполняет `fn(begin, end)` или `fn(begin, end, workerIndex)` с RAII-ожиданием счётчика и пробросом первого исключения из рабочего потока.
- `(private) template <typename Fn> static void InvokeRange(Fn& fn, std::uint32_t begin, std::uint32_t end, std::uint32_t workerIdx)` — унифицированный вызов `fn(begin, end, workerIdx)` или `fn(begin, end)`.

---

## `src/engine/core/JobSystem.cpp`

**Назначение:** Реализация `JobSystem` (PIMPL, фиксированные кольцевые буферы, приоритеты `Frame`/`Background`, work-helping).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует все не-inline методы `JobSystem` (`JobSystem`, `~JobSystem`, `WorkerCount`, `TotalThreadCount`, `CurrentWorkerIndex`, `SubmitRaw`, `SubmitBatchRaw`, `Wait`, `TryHelpOne`).
- `(anon) void CpuRelax() noexcept` — выполняет инструкцию `_mm_pause()` на x86/x64 при активном ожидании.
- `(anon) template <std::size_t Capacity> class FixedJobRing` — кольцевая очередь задач фиксированной ёмкости (`QueueCapacity = 4096`) с методами `Empty()`, `Full()`, `Push(const Job&)`, `Pop(Job&)`.
- `(anon) void ExecuteJob(Job& job, std::uint32_t workerIndex)` — вызывает `job.entry` и атомарно декрементирует `job.counter->remaining` (`memory_order_release`).
- `struct JobSystem::Impl` — хранит мьютекс, `std::condition_variable`, очереди `frameQueue` и `backgroundQueue`, атомарные счётчики `pendingCounts_[2]` (lock-free fast-path в `TryExecuteOne`) и вектор рабочих потоков; содержит `PopNextLocked(Job& outJob, JobPriority maxPriority)`, `QueueFor(JobPriority priority)`, `WorkerLoop(std::uint32_t workerIndex)` и `TryExecuteOne(std::uint32_t workerIndex, JobPriority maxPriority)`.

---

## `src/engine/core/Math3D.hpp`

**Назначение:** Header-only библиотека правосторонней 3D-математики (column-major `Mat4`, кватернионы, проекции для D3D12 с глубиной `[0, 1]` и фрустум-плоскости).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Vec3`, `Vec4`, `Quat`, `Mat4`, `FrustumPlanes`.

### Операторы и векторные функции

- `inline constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept` — покомпонентное сложение векторов.
- `inline constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept` — покомпонентное вычитание векторов.
- `inline constexpr Vec3 operator-(Vec3 v) noexcept` — унарный минус (инверсия вектора).
- `inline constexpr Vec3 operator*(Vec3 v, float s) noexcept` — умножение вектора на скаляр.
- `inline constexpr Vec3 operator*(float s, Vec3 v) noexcept` — умножение скаляра на вектор.
- `inline constexpr Vec3 operator/(Vec3 v, float s) noexcept` — деление вектора на скаляр.
- `inline constexpr Vec3& operator+=(Vec3& a, Vec3 b) noexcept` — сложение с присваиванием.
- `inline constexpr Vec3& operator-=(Vec3& a, Vec3 b) noexcept` — вычитание с присваиванием.
- `inline constexpr float Dot(Vec3 a, Vec3 b) noexcept` — скалярное произведение.
- `inline constexpr Vec3 Cross(Vec3 a, Vec3 b) noexcept` — векторное произведение (правостороннее).
- `inline constexpr float LengthSq(Vec3 v) noexcept` — квадрат длины вектора.
- `inline float Length(Vec3 v) noexcept` — евклидова длина вектора.
- `inline Vec3 Normalize(Vec3 v, Vec3 fallback = {0.0f, 1.0f, 0.0f}) noexcept` — нормализация вектора с возвратом `fallback` при длине ≤ `1e-12f`.

### Матричные функции (`Mat4`)

- `inline constexpr Vec4 operator*(const Mat4& m, Vec4 v) noexcept` — умножение column-major матрицы `4x4` на вектор `Vec4`.
- `inline constexpr Mat4 operator*(const Mat4& a, const Mat4& b) noexcept` — произведение двух матриц `4x4`.
- `inline constexpr Mat4 Mat4Identity() noexcept` — единичная матрица.
- `inline constexpr Mat4 Mat4Translation(Vec3 t) noexcept` — матрица переноса на вектор `t`.
- `inline constexpr Mat4 Mat4Scale(Vec3 s) noexcept` — матрица масштабирования по осям `s`.
- `inline Mat4 Mat4RotationX(float radians) noexcept` — матрица поворота вокруг оси X.
- `inline Mat4 Mat4RotationY(float radians) noexcept` — матрица поворота вокруг оси Y.
- `inline Mat4 Mat4RotationZ(float radians) noexcept` — матрица поворота вокруг оси Z.
- `inline Mat4 Mat4RotationEulerYXZ(Vec3 eulerRadians) noexcept` — матрица поворота по углам Эйлера в порядке `Y * X * Z`.
- `inline Mat4 Mat4RotationQuat(Quat q) noexcept` — преобразование кватерниона в матрицу вращения.
- `inline Mat4 Mat4LookAtRH(Vec3 eye, Vec3 target, Vec3 worldUp) noexcept` — правосторонняя матрица вида (камера смотрит вдоль `-Z`).
- `inline Mat4 Mat4PerspectiveRH_ZO(float fovYRadians, float aspect, float nearZ, float farZ) noexcept` — правосторонняя перспективная проекция для диапазона глубины D3D12 `[0, 1]`.
- `inline Mat4 Mat4OrthoRH_ZO(float left, float right, float bottom, float top, float nearZ, float farZ) noexcept` — правосторонняя ортографическая проекция для диапазона глубины D3D12 `[0, 1]`.
- `inline Mat4 Mat4Inverse(const Mat4& m) noexcept` — обращение матрицы `4x4` через кофакторы (возвращает единичную при определителе ≤ `1e-12f`).

- `inline float Lerp(float a, float b, float t) noexcept` / `inline Vec3 LerpVec3(Vec3 a, Vec3 b, float t) noexcept` — линейная интерполяция скаляра и `Vec3`.
- `inline Quat NlerpQuat(Quat a, Quat b, float t) noexcept` — кратчайшая нормализованная линейная интерполяция кватернионов.
- `inline Vec3 MoveTowardsXZ(Vec3 current, Vec3 target, float maxDelta) noexcept` — шаг к цели в плоскости XZ без изменения высоты `y`.
- `inline float SrgbToLinearChannel(float c) noexcept` / `inline Vec3 SrgbToLinearVec3(Vec3 c) noexcept` — точное преобразование IEC 61966-2-1 из sRGB в линейное пространство.

### Кватернионы (`Quat`)

- `inline constexpr Quat QuatIdentity() noexcept` — единичный кватернион `{0, 0, 0, 1}`.
- `inline constexpr Quat QuatConjugate(Quat q) noexcept` — сопряжённый кватернион.
- `inline Quat QuatNormalize(Quat q) noexcept` — нормализация кватерниона с фолбэком на `QuatIdentity()`.
- `inline constexpr Quat operator*(Quat a, Quat b) noexcept` — композиция вращений двух кватернионов.
- `inline Quat QuatFromAxisAngle(Vec3 axis, float radians) noexcept` — создание кватерниона по оси и углу.
- `inline Quat QuatFromEulerYXZ(Vec3 eulerRadians) noexcept` — создание нормализованного кватерниона из углов Эйлера `Y * X * Z`.
- `inline Vec3 QuatRotate(Quat q, Vec3 v) noexcept` — поворот 3D-вектора единичным кватернионом.
- `inline Quat QuatFromRotationColumns(Vec3 c0, Vec3 c1, Vec3 c2) noexcept` — преобразование ортонормированных столбцов матрицы вращения в нормализованный кватернион.
- `inline Quat QuatFromLookDirection(Vec3 forward, Vec3 worldUp = {0.0f, 1.0f, 0.0f}) noexcept` — строит ориентацию, направляющую локальную ось `-Z` вдоль `forward`.

### Фрустум (`FrustumPlanes`)

- `inline FrustumPlanes ExtractFrustumPlanes(const Mat4& vp) noexcept` — извлекает 6 нормализованных плоскостей отсечения (Gribb–Hartmann) для правостороннего пространства клиппинга D3D12 `[0, 1]`.
- `inline bool SphereIntersectsFrustum(const FrustumPlanes& frustum, Vec3 center, float radius) noexcept` — проверяет пересечение ограничивающей сферы со всеми 6 плоскостями фрустума.
- `inline bool SphereIntersectsShadowFrustum(const FrustumPlanes& frustum, Vec3 center, float radius) noexcept` — проверяет пересечение сферы со всеми плоскостями, кроме ближней (`i == 4`), чтобы учитывать кастеров теней за ближней плоскостью при включённом `depthClamp`.
- `inline bool AabbIntersectsFrustum(const FrustumPlanes& frustum, Vec3 boundsMin, Vec3 boundsMax) noexcept` — проверяет пересечение AABB со всеми 6 плоскостями фрустума (p-vertex тест).
- `inline bool AabbIntersectsShadowFrustum(const FrustumPlanes& frustum, Vec3 boundsMin, Vec3 boundsMax) noexcept` — проверяет пересечение AABB с фрустумом тени (без ближней плоскости `i == 4`).
- `inline bool SphereIntersectsAabb(Vec3 center, float radius, Vec3 boundsMin, Vec3 boundsMax) noexcept` — проверяет пересечение сферы и AABB (используется при отсечении локальных теней в BVH).

---

## `src/engine/core/PerfMonitor.hpp`

**Назначение:** Сбор метрик производительности (FPS, время кадра, загрузка CPU и GPU, кольцевая история времени кадра) без аллокаций.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `PerfSnapshot` — снимок метрик: `fps`, `frameTimeMs`, `cpuProcessPercent`, `cpuSystemPercent`, `gpuFrameMs`, `gpuUsagePercent`.
- `PerfMonitor` — класс с фиксированной историей на `HistoryCount = 60` кадров.

### Класс `PerfMonitor`

- `GCK_ENGINE_API PerfMonitor() noexcept` — инициализирует базовые отсчёты Win32-таймеров.
- `GCK_ENGINE_API void Update(float frameDeltaSeconds, float gpuFrameMs) noexcept` — обновляет кольцевую историю времени кадра и раз в 0.25 с пересчитывает усреднённые FPS, CPU и GPU показатели.
- `const PerfSnapshot& Snapshot() const noexcept` — возвращает последний вычисленный снимок производительности.
- `std::span<const float> FrameTimeHistoryMs() const noexcept` — возвращает упорядоченный буфер истории времени последних 60 кадров в миллисекундах.

---

## `src/engine/core/PerfMonitor.cpp`

**Назначение:** Реализация `PerfMonitor` с опросом системного и процессного времени CPU через Win32 API.  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует `PerfMonitor::PerfMonitor()` и `PerfMonitor::Update(float frameDeltaSeconds, float gpuFrameMs)`.
- `(anon) std::uint64_t FileTimeToU64(const FILETIME& ft) noexcept` — упаковывает Win32 `FILETIME` в 64-битное целое.
- `(anon) bool SampleWin32Times(std::uint64_t& sysIdle, std::uint64_t& sysKernel, std::uint64_t& sysUser, std::uint64_t& procKernel, std::uint64_t& procUser) noexcept` — запрашивает текущие счётчики времени через `GetSystemTimes` и `GetProcessTimes`.

---

## `src/engine/core/Random.hpp`

**Назначение:** Детерминированный ГПСЧ `Random` (Xoshiro256**, инициализируемый через SplitMix64) без аллокаций и глобальное хранилище сида для воспроизводимых прогонов.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Random` (`DefaultSeed = 0x5EED123456789ABCu`).

### Класс `Random`

- `constexpr explicit Random(std::uint64_t seed = DefaultSeed) noexcept`, `constexpr void Seed(std::uint64_t seed) noexcept` — инициализация состояния через SplitMix64.
- `[[nodiscard]] constexpr std::uint64_t NextU64() noexcept`, `NextU32() noexcept`, `NextFloat01() noexcept` (`[0, 1)`), `NextSigned01() noexcept` (`[-1, 1)`), `RangeFloat(float a, float b) noexcept`, `RangeInt(std::int32_t minInclusive, std::int32_t maxInclusive) noexcept` — генерация детерминированных значений.

### Свободные функции

- `GCK_ENGINE_API void SetRandomSeed(std::uint64_t seed) noexcept` — переинициализирует `GlobalRandom()`, обновляет `CurrentRandomSeed()` и увеличивает `RandomSeedEpoch()`.
- `[[nodiscard]] GCK_ENGINE_API std::uint64_t CurrentRandomSeed() noexcept`, `RandomSeedEpoch() noexcept`, `Random& GlobalRandom() noexcept` — доступ к текущему сиду, эпохе переинициализации и общему генератору.

---

## `src/engine/core/Random.cpp`

**Назначение:** Реализация `SetRandomSeed`, `CurrentRandomSeed`, `RandomSeedEpoch` и `GlobalRandom` (атомарное хранение сида и эпохи).  
**Пространство имён:** `gck`

---

## `src/engine/core/RangeAllocator.hpp`

**Назначение:** Линейный first-fit аллокатор диапазонов с объединением смежных свободных блоков (используется в `SpriteRenderer` и `ResourceStore3D`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `RangeAllocator` (с приватной структурой `FreeRange { uint32_t offset; uint32_t count; }`).

### Класс `RangeAllocator`

- `std::uint32_t Allocate(std::uint32_t count)` — выделяет непрерывный диапазон длиной `count` (из списка свободных или расширяя `used_`) и возвращает его начальное смещение.
- `void Free(std::uint32_t offset, std::uint32_t count)` — освобождает диапазон `[offset, offset + count)`, объединяет его с соседними свободными блоками и при возможности сдвигает `used_` назад.
- `void Clear() noexcept` — сбрасывает аллокатор и очищает список свободных блоков.
- `std::uint32_t HighWaterMark() const noexcept` — возвращает текущий верхний предел занятого пространства (`used_`).

---

## `src/engine/core/ResourceHandle.hpp`

**Назначение:** Лёгкие поколенческие числовые дескрипторы (handles) для O(1)-доступа к мешам, текстурам и аудиоресурсам на горячем пути.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `MeshHandle` — `{ uint32_t index = Invalid; uint32_t generation = 0; }`, `Invalid = 0xFFFFFFFFu`.
- `TextureHandle` — `{ uint32_t slot = Invalid; uint32_t generation = 0; }`, `Invalid = 0xFFFFFFFFu`.
- `AudioClipHandle` — `{ uint32_t index = Invalid; uint32_t generation = 0; }`, `Invalid = 0xFFFFFFFFu`.
- `AudioVoiceHandle` — `{ uint32_t index = Invalid; uint32_t generation = 0; }`, `Invalid = 0xFFFFFFFFu`.

### Методы хендлов

- `constexpr bool IsValid() const noexcept` — у каждого из четырёх хендлов проверяет, что `index`/`slot != Invalid`.
- `constexpr bool operator==(const <Handle>&) const noexcept = default` — сравнение по индексу/слоту и поколению.

---

## `src/engine/core/SimulationClock.hpp`

**Назначение:** Общие детерминированные часы симуляции для визуальных эффектов движка (`PostProcess3D` film grain, `TemporalShadowPass`), управляемые из главного цикла `RunEngine`.  
**Пространство имён:** `gck`

### Свободные функции

- `GCK_ENGINE_API void SetSimulationClockActive(bool active) noexcept` — включает или сбрасывает режим часов движка (при `false` обнуляет накопленное время и счётчик кадров).
- `GCK_ENGINE_API void AdvanceSimulationClock(float simDt) noexcept` — продвигает накопленное время симуляции на `simDt` и увеличивает счётчик кадров симуляции.
- `GCK_ENGINE_API void ResetSimulationVisualClock() noexcept` — обнуляет накопленное время симуляции и увеличивает эпоху сброса `SimulationVisualResetEpoch()`.
- `[[nodiscard]] GCK_ENGINE_API bool IsSimulationClockActive() noexcept`, `double SimulationElapsedSeconds() noexcept`, `std::uint64_t SimulationFrameCounter() noexcept`, `std::uint64_t SimulationVisualResetEpoch() noexcept` — lock-free чтение состояния часов.

---

## `src/engine/core/SimulationClock.cpp`

**Назначение:** Реализация атомарных счётчиков часов симуляции (запись только на главном потоке, чтение без блокировок).  
**Пространство имён:** `gck`

---

## `src/engine/core/StringHash.hpp`

**Назначение:** Прозрачный C++20-хешер для гетерогенного поиска по `std::string_view` в `std::unordered_map` без создания временных `std::string`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `TransparentStringHash`.

### Структура `TransparentStringHash`

- `std::size_t operator()(std::string_view value) const noexcept` — вычисляет хеш `std::hash<std::string_view>{}(value)` при наличии `using is_transparent = void`.

---

## `src/engine/core/Transform.hpp`

**Назначение:** Описание 2D-трансформации в долях области вывода (используется в `Sprite`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `Position2D` — `{ float x = 0.0f; float y = 0.0f; }`.
- `Size2D` — `{ float width; float height; }`.
- `Transform` — `{ Position2D position; std::optional<Size2D> size; float rotationRadians = 0.0f; }` (координаты центра и размеры в долях вьюпорта, угол по часовой стрелке).

---

## `src/engine/core/Transform3D.hpp`

**Назначение:** Описание 3D-трансформации (позиция, кватернион, масштаб), вычисление матриц модели/нормалей и композиция иерархий.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `Transform3D`.

### Структура `Transform3D`

- `void SetRotationEuler(Vec3 eulerRadians) noexcept` — задаёт `rotation` из углов Эйлера (`QuatFromEulerYXZ`).
- `Mat4 WorldMatrix() const noexcept` — вычисляет матрицу преобразования `T * R * S`.
- `Mat4 NormalMatrix() const noexcept` — аналитически вычисляет матрицу нормалей `(R * S)^(-T) = R * S^(-1)` с защитой от нулевого масштаба.

### Свободные функции

- `inline Transform3D CombineTransform3D(const Transform3D& parent, const Transform3D& local) noexcept` — объединяет родительскую и локальную 3D-трансформации (с масштабированием локальной позиции и нормализацией итогового кватерниона).
