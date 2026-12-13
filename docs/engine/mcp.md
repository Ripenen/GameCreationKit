# Подсистема MCP-сервера (`src/engine/mid/mcp/`)

Модульный отладочный и тестовый MCP JSON-RPC 2.0 сервер (компилируется исключительно в Debug при `GCK_ENABLE_MCP=ON`).

Подсистема разделена на транспорт, реестр инструментов с поддержкой игровых расширений, очередь главного потока, интервальный GPU/CPU-профилировщик (`McpProfiler`), контроллер детерминированной симуляции, захват кадров, запись видео, инспектор 3D-сцены и шесть модулей встроенных инструментов в `src/engine/mid/mcp/tools/`.

---

## `src/engine/mid/mcp/McpToolRegistry.hpp`

**Назначение:** Публичный реестр MCP-инструментов (`#ifdef GCK_ENABLE_MCP`), позволяющий движку и игре (`IGame::RegisterMcpTools`) регистрировать команды поверх `nlohmann::json` (публичной зависимости `Engine` в Debug+MCP).  
**Пространство имён:** `gck`, `gck::detail_mcp`  
**Ключевые типы / макросы:**
- `McpInvalidParamsError` (`std::invalid_argument`) — исключение для возврата JSON-RPC `-32602` (прочие `std::exception` преобразуются в результат инструмента с `isError: true`).
- `McpToolResult` — обёртка ответа MCP (`nlohmann::json payload`) со статическими фабриками `GCK_ENGINE_API static McpToolResult Text(std::string text)`, `Json(nlohmann::json data)`, `ImagePngBase64(std::string base64Png)`, `Error(std::string message)`.
- `McpGameToolHandler` — `std::function<McpToolResult(EngineContextView engine, const nlohmann::json& args)>` (выполняется на главном потоке автоматически).
- `McpSimpleJsonHandler` — `std::function<nlohmann::json(EngineContextView engine, const nlohmann::json& args)>`.
- `McpToolSpec` — `{ std::string name; std::string description; nlohmann::json inputSchema; bool readOnly = false; std::string defaultArgKey; }`.
- `McpToolRegistry` — потокобезопасный (PIMPL + `std::shared_mutex`) реестр инструментов.

### Класс `McpToolRegistry`

- `GCK_ENGINE_API McpToolRegistry()` / `GCK_ENGINE_API ~McpToolRegistry()`.
- `GCK_ENGINE_API void Register(McpToolSpec spec, McpGameToolHandler handler)` и перегрузка `Register(std::string name, McpGameToolHandler handler, std::string description = {}, nlohmann::json inputSchema = ..., bool readOnly = false, std::string defaultArgKey = {})` — регистрирует игровой инструмент, выполняемый на главном потоке.
- `GCK_ENGINE_API void RegisterJson(McpToolSpec spec, McpSimpleJsonHandler handler)` и краткая перегрузка `RegisterJson(std::string name, ...)` — регистрирует игровой инструмент с автоматической упаковкой `nlohmann::json` в `McpToolResult::Json`.
- `[[nodiscard]] GCK_ENGINE_API bool HasTool(std::string_view name) const` — проверяет наличие зарегистрированного инструмента (O(1), без временных строк через `TransparentStringHash`).
- `GCK_ENGINE_API bool Unregister(std::string_view name)` — удаляет инструмент из реестра.
- `[[nodiscard]] GCK_ENGINE_API std::size_t ToolCount() const` — возвращает число активных инструментов.
- Внутренние методы движка: `void RegisterWorkerTool(McpToolSpec spec, detail_mcp::McpWorkerToolHandler handler)`, `nlohmann::json BuildToolListJson() const`, `std::string ResolveDefaultArgKey(std::string_view name) const`, `bool IsReadOnly(std::string_view name) const`, `McpToolResult Dispatch(std::string_view name, const nlohmann::json& args, detail_mcp::McpToolContext& ctx, std::stop_token stop) const`.

---

## `src/engine/mid/mcp/McpToolRegistry.cpp`

**Назначение:** Реализация `McpToolResult` и `McpToolRegistry` с хранением записей через `std::shared_ptr<Entry>` (диспетчеризация без копирования `std::function` и без удержания `std::shared_mutex` во время вызова обработчика) и выводом `defaultArgKey` из `inputSchema` для сокращённого синтаксиса `run_sequence`.  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) std::string InferDefaultArgKey(const McpToolSpec& spec)` — определяет ключ аргумента по умолчанию из `defaultArgKey`, единственного `required`-поля или единственного свойства схемы (фолбэк `"value"`).

---

## `src/engine/mid/mcp/McpServer.hpp`

**Назначение:** Интерфейс жизненного цикла MCP JSON-RPC 2.0 сервера, интегрированный в главный цикл `RunEngine` (`#ifdef GCK_ENABLE_MCP`).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `McpServer` (PIMPL).

### Класс `McpServer`

- `GCK_ENGINE_API McpServer(GpuContext& gpu, void* windowHandle, IGame& game)` — регистрирует встроенные инструменты движка, вызывает `game.RegisterMcpTools(registry)` и при подключённых stdio-каналах запускает фоновый рабочий поток `std::jthread`.
- `GCK_ENGINE_API ~McpServer()` — сигнализирует остановку очереди/симуляции/профилировщика, отменяет синхронный `ReadFile` через `McpStdioTransport::CancelBlockingIo`, дожидается завершения потока и останавливает запись видео.
- `[[nodiscard]] GCK_ENGINE_API McpToolRegistry& Registry() noexcept` — доступ к реестру инструментов.
- `[[nodiscard]] GCK_ENGINE_API bool IsProfilingActive() const noexcept` — быстрая lock-free проверка активности интервального профилирования (`profile_frames`).
- `[[nodiscard]] GCK_ENGINE_API McpFramePlan BeginFrame(EngineContextView engine, IGame& game, float wallDt)` — при активном подключении выполняет до одной задачи главного потока, подготавливает `McpProfilerSession::PrepareFrameOnMainThread` и формирует план кадра (`runUpdate`, `simDt`, детерминированные клавиши); без подключения мгновенно возвращает `{true, wallDt}` без блокировок.
- `GCK_ENGINE_API void EndFrame(EngineContextView engine, IGame& game, bool ranUpdate, float simDt, double frameWallMs = 0.0, double gameUpdateMs = 0.0, double renderAndPresentMs = 0.0) noexcept` — продвигает счётчики симуляции/удержаний, передаёт замеры кадра и `RenderStats3D` в активный `McpProfilerSession`, обновляет `McpSceneInspector::EndFrame` и сигнализирует завершение отрендеренного кадра.

---

## `src/engine/mid/mcp/McpServer.cpp`

**Назначение:** Маршрутизация JSON-RPC 2.0 (`server/discover`, `initialize`, `ping`, `tools/list`, `tools/call`) поверх `McpToolRegistry` и `McpStdioTransport`, регистрация встроенных и игровых инструментов, и управление потоком сервера.  
**Пространство имён:** `gck`

### Ключевые внутренние сущности

- `struct McpServer::Impl` — объединяет `McpMainThreadQueue`, `McpSimulationControl`, `McpProfilerSession`, `McpFrameCapture`, `McpVideoRecorder`, `McpSceneInspector`, `McpToolRegistry`, `McpToolContext` и метод `nlohmann::json HandleRequest(std::string_view line, std::stop_token stop, bool& initialized)`.

---

## `src/engine/mid/mcp/McpTransport.hpp`

**Назначение:** Строчно-разделённый Win32 stdio pipe-транспорт для MCP JSON-RPC (`MaxLineBytes = 64 KiB`).  
**Пространство имён:** `gck::detail_mcp`  
**Ключевые типы / макросы:** `McpStdioTransport` (`LineHandler`).

### Класс `McpStdioTransport`

- `[[nodiscard]] static bool IsPipeAttached() noexcept` — проверяет, что `STD_INPUT_HANDLE` и `STD_OUTPUT_HANDLE` являются `FILE_TYPE_PIPE`.
- `static void Serve(std::stop_token stop, const LineHandler& handler)` — читает строки из stdin-пайпа, отбрасывает сообщения > 64 КиБ с ошибкой `-32600` и записывает ненулевые JSON-ответы в stdout.
- `static void CancelBlockingIo(void* nativeThreadHandle) noexcept` — прерывает блокирующий `ReadFile` через `CancelSynchronousIo` при остановке сервера.

---

## `src/engine/mid/mcp/McpTransport.cpp`

**Назначение:** Реализация `McpStdioTransport` и пакетной записи ответов `WriteResponse(HANDLE output, const nlohmann::json& response)`.  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpMainThreadQueue.hpp`

**Назначение:** Безопасная синхронизация между рабочим потоком MCP и главным потоком движка с гарантией времени жизни аргументов задачи и прогресс-таймаутом ожидания кадров.  
**Пространство имён:** `gck::detail_mcp`  
**Ключевые типы / макросы:** `McpMainThreadQueue` (`MainThreadTimeout = 5s`, `FrameStallTimeout = 10s`).

### Класс `McpMainThreadQueue`

- `explicit McpMainThreadQueue(void* windowHandle) noexcept`.
- `void RunOnMainThread(std::stop_token stop, std::function<void(EngineContextView, IGame&)> fn)` — ставит задачу в очередь, будит окно (`WM_NULL`) и ждёт завершения (если главный поток уже начал исполнение, ожидает его до освобождения стека вызывающего потока).
- `void WaitRenderedFrames(std::stop_token stop, std::uint64_t count)` — ждёт завершения `count` отрендеренных кадров (работает даже на паузе симуляции; сбрасывает 10-секундный таймаут при каждом новом кадре).
- `void WakeWindow() noexcept`, `void ProcessMainThread(EngineContextView engine, IGame& game)`, `void NotifyFramePresented() noexcept`, `void Shutdown() noexcept`, `std::uint64_t RenderedFrameCount() const noexcept`.

---

## `src/engine/mid/mcp/McpMainThreadQueue.cpp`

**Назначение:** Реализация `McpMainThreadQueue`.  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpProfiler.hpp`

**Назначение:** Интервальный GPU/CPU-профилировщик для `profile_frames` и публичные RAII-обёртки для разметки пользовательских GPU-проходов и CPU-секций (вне `GCK_ENABLE_MCP` раскрываются в пустые inline-заглушки без накладных расходов).  
**Пространство имён:** `gck`, `gck::detail_mcp`  
**Ключевые типы / макросы:**
- `ScopedGpuProfileScope` — RAII-метка GPU timestamp-прохода (`ScopedGpuProfileScope(GpuContext& gpu, nri::CommandBuffer& commands, const char* name) noexcept`, `GCK_ENGINE_API` при `GCK_ENABLE_MCP`); вложенные области автоматически вычитаются из родительской.
- `ScopedCpuProfileScope` — RAII-метка пользовательской CPU-секции (`explicit ScopedCpuProfileScope(const char* name) noexcept`, `GCK_ENGINE_API` при `GCK_ENABLE_MCP`); вне активного профилирования выполняет одну проверку `thread_local bool`.
- `#ifdef GCK_ENABLE_MCP` (`gck::detail_mcp`): `ScopedPhysicsCpuTimer` (внутренний таймер `Physics::Step`), `ProfileConfig` (`frames`, `warmupFrames`, `gpuPasses`), `FrameCpuTimingInput`, `McpProfilerSession` (PIMPL).

### Класс `McpProfilerSession` (`#ifdef GCK_ENABLE_MCP`)

- `explicit McpProfilerSession(GpuContext& gpu)` / `~McpProfilerSession()`.
- `[[nodiscard]] bool IsActive() const noexcept` — быстрая lock-free проверка активности сессии.
- `void StartOnMainThread(const ProfileConfig& config)` — предварительно выделяет буферы сэмплов и включает `GpuContext::SetGpuProfiling(true, config.gpuPasses)`.
- `void PrepareFrameOnMainThread() noexcept` / `void EndFrameOnMainThread(const FrameCpuTimingInput& cpuTiming, const std::optional<RenderStats3D>& renderStats, const McpSimulationControl& simControl) noexcept` — покадровый сбор CPU/GPU-таймингов, пользовательских CPU-скоупов и `RenderStats3D` без кучных аллокаций на горячем пути; на финальном кадре вызывает `GpuContext::FlushGpuProfileTimings` для точного 1-к-1 сопоставления кадров в полёте и снимает RAM/VRAM-снимок.
- `[[nodiscard]] nlohmann::json WaitAndBuildReport(std::stop_token stop)` — ждёт завершения на рабочем потоке с 10-секундным прогресс-таймаутом и собирает отчёт (P50/P95/P99/avg/min/max, `fps`, `cpuBreakdownMs`, отсортированные `gpuPasses`, `memory`, `render`, `simulation`).
- `void Cancel() noexcept`, `void Shutdown() noexcept`.

---

## `src/engine/mid/mcp/McpProfiler.cpp`

**Назначение:** Реализация `ScopedGpuProfileScope`, `ScopedCpuProfileScope`, `ScopedPhysicsCpuTimer` и `McpProfilerSession` (`SampleMemoryUsage` через `K32GetProcessMemoryInfo` и `nri::HelperInterface::QueryVideoMemoryInfo`, линейно-интерполированные перцентили `PercentileSorted`, агрегация по именованным GPU/CPU-сериям).  
**Пространство имён:** `gck`, `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpSimulationControl.hpp`

**Назначение:** Контроллер времени симуляции и покадрового ввода для автоматизированного тестирования: `pause`/`resume`, `step_frames`, `timeScale`, `fixedDt`, покадровые `hold_key`/`press_key` и детерминированная область `run_sequence`.  
**Пространство имён:** `gck`, `gck::detail_mcp`  
**Ключевые типы / макросы:** `McpFramePlan` (`runUpdate`, `simDt`), `McpSimulationSnapshot`, `DeterministicScopeState`, `ProfileSimulationScope`, `McpSimulationControl` (`DefaultFixedDt = 1/60s`).

### Класс `McpSimulationControl`

- `explicit McpSimulationControl(McpMainThreadQueue& queue) noexcept`.
- `[[nodiscard]] McpFramePlan BeginFrame(EngineContextView engine, float wallDt) noexcept` — решает, выполнять ли `game.Update`, рассчитывает `simDt` и синхронно инъецирует запланированные нажатия/удержания/отпускания клавиш через `Window::InjectKeyInput`.
- `void EndFrame(bool ranUpdate, float simDt) noexcept` — обновляет счётчики кадров/времени, декрементирует активные `hold_key` и будит ожидающие команды.
- `McpSimulationSnapshot Pause()`, `Resume()`, `SetTimeScale(std::optional<float> scale, std::optional<std::optional<float>> fixedDt)`, `void RecordRandomSeed(std::uint64_t seed) noexcept`.
- `McpSimulationSnapshot StepFrames(std::stop_token stop, std::uint32_t count, std::optional<float> fixedDtOverride)` — переводит симуляцию в паузу и выполняет ровно `count` шагов с фиксированным шагом.
- `McpSimulationSnapshot WaitSimulationFrames(std::stop_token stop, std::uint32_t count, std::optional<float> fixedDtOverride = std::nullopt)` — ждёт `count` живых кадров либо автоматически шагает на паузе.
- `void SetPersistentKey(Key key, bool down) noexcept`, `void QueueTapKey(Key key) noexcept`, `McpSimulationSnapshot HoldKey(std::stop_token stop, Key key, std::uint32_t frames, std::optional<float> fixedDtOverride = std::nullopt)` — детерминированный клавиатурный ввод с защитой от потери фокуса и RAII-отпусканием при отмене.
- `DeterministicScopeState EnterDeterministicScope(std::optional<float> fixedDtOverride)` / `void LeaveDeterministicScope(const DeterministicScopeState& saved) noexcept` — замораживает симуляцию между шагами `run_sequence` и восстанавливает исходное состояние по завершении (если внутри последовательности явно не вызывались `pause`/`resume`/`set_time_scale`).
- `ProfileSimulationScope EnterProfileRun(std::uint32_t totalFrames, std::optional<float> fixedDtOverride)` / `void LeaveProfileRun(const ProfileSimulationScope& scope, bool cancelled) noexcept` — управляет пошаговым прогоном `profile_frames` на паузе или временным `fixed_dt` в живом режиме с восстановлением состояния при завершении или отмене.
- `[[nodiscard]] McpSimulationSnapshot Snapshot() const`, `void Shutdown() noexcept`.

---

## `src/engine/mid/mcp/McpSimulationControl.cpp`

**Назначение:** Реализация `McpSimulationControl` с битовыми масками (`timedHoldActive_`, `pendingTapKeys_`, `persistentHeldKeys_`) без циклов на горячем пути в отсутствие активного ввода и прогресс-таймаутом `WaitForSimFrameLocked`.  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpFrameCapture.hpp`

**Назначение:** Захват кадра из `GpuContext` с опциональной обрезкой (`CropRect`), целочисленным масштабированием `1×..4×`, кодированием в PNG/Base64 через WIC и сборкой маркированного contact sheet (`ComposeContactSheet`) для `capture_debug_set`.  
**Пространство имён:** `gck::detail_mcp`  
**Ключевые типы / макросы:** `CropRect`, `RawRgbaImage`, `McpFrameCapture`.

### Класс `McpFrameCapture`

- `explicit McpFrameCapture(GpuContext& gpu) noexcept`.
- `[[nodiscard]] std::vector<std::uint8_t> CapturePngBytes(...)` и `[[nodiscard]] std::string CapturePngBase64(...)` — при активной записи видео копирует выбранный прямоугольник в `scratchRows_` и освобождает `captureMutex_` до кодирования PNG; вне записи кодирует напрямую из GPU readback.
- `[[nodiscard]] RawRgbaImage CaptureRawRgba(...)` — захват обрезанных и масштабированных RGBA8-пикселей в память CPU.
- `[[nodiscard]] static std::vector<std::uint8_t> EncodePngBytes(const FramePixels& pixels, std::uint32_t scale)`, `[[nodiscard]] static std::string Base64Encode(std::span<const std::uint8_t> bytes)`, `[[nodiscard]] static RawRgbaImage ComposeContactSheet(std::span<const RawRgbaImage> tiles, std::span<const std::string> labels, std::uint32_t columns = 0)` — кодирование PNG/Base64 и склейка сетки с растровыми подписями режимов 5×7.
- `[[nodiscard]] std::mutex& CaptureMutex() noexcept`.

---

## `src/engine/mid/mcp/McpFrameCapture.cpp`

**Назначение:** Реализация `McpFrameCapture` (`ComApartment`, `EncodePngBytes` в 24bpp BGR PNG через WIC, `Base64Encode` через `CryptBinaryToStringA` и `ComposeContactSheet` с встроенным растровым шрифтом 5×7).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpVideoRecorder.hpp`

**Назначение:** Фоновый H.264/AAC MP4-рекордер поверх Windows Media Foundation и аудиотапа `Audio.cpp`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `VideoRecordOptions`, `VideoRecordStats`, `McpVideoRecorder`.

### Класс `McpVideoRecorder`

- `void Start(GpuContext& gpu, std::mutex& captureMutex, const VideoRecordOptions& options)` — запускает фоновую запись.
- `VideoRecordStats Stop()` — завершает запись и возвращает итоговую статистику.
- `[[nodiscard]] VideoRecordStats Status() const`, `[[nodiscard]] bool IsRecording() const`.

---

## `src/engine/mid/mcp/McpVideoRecorder.cpp`

**Назначение:** Реализация `McpVideoRecorder::RecordLoop`, `DownscaleRgbaToTopDownBgrx`, `InitSinkWriter`, `TryAddAacAudioStream`, `WriteVideoFrame`, `WriteAudioPcm`, `ScopedMf` и `ScopedAudioTap`.  
**Пространство имён:** `gck`

---

## `src/engine/mid/mcp/McpSceneInspector.hpp`

**Назначение:** Внутренний инспектор 3D-сцены (`SceneRenderer3D`) и реализации по умолчанию `IGame::ApplyMcpCamera`/`ApplyMcpSettings`/`ApplyMcpSun`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `McpSceneRequest`, `McpSceneInspector`.

### Основные функции и методы

- `std::optional<Vec3> ParseMcpVec3(const nlohmann::json& arr)` — проверка трёх конечных чисел.
- `McpSceneRequest`: `static void AppendTools(nlohmann::json& tools)`, `static std::shared_ptr<McpSceneRequest> Parse(std::string_view name, const nlohmann::json& args)`, `nlohmann::json Result() const`.
- `McpSceneInspector`: `static thread_local McpSceneInspector* current`, `bool Begin(..., std::span<const detail3d::StaticSceneItem> staticItems = {})` (инспектирует как статические объекты BVH, так и динамические `objects`), `void EndFrame(float gpuMs, float simDt) noexcept` (вращение солнца по `simDt`, метрики `PerfMonitor` по wall-clock), `void Detach(SceneRenderer3D& renderer) noexcept`, `static McpSceneInspector& Active()`, `bool ReadState(Window& window, McpGameState& state) const`, `std::optional<RenderStats3D> LastRenderStats() const noexcept`, `void SetCamera(...)`, `void SetSettings(...)`, `void SetSun(...)`, `[[nodiscard]] bool HasEdits() const noexcept`, `const Edit* Find(std::uint64_t id) noexcept`.

---

## `src/engine/mid/mcp/McpSceneInspector.cpp`

**Назначение:** Реализация `McpSceneRequest` (выбрасывает `McpInvalidParamsError` при некорректных аргументах), `McpSceneInspector`, `McpObjectId::McpObjectId()` и дефолтных `IGame::ApplyMcp*`.  
**Пространство имён:** `gck`

---

## `src/engine/mid/mcp/McpToolContext.hpp`

**Назначение:** Агрегат ссылок на внутренние сервисы MCP (`gpu`, `queue`, `sim`, `profiler`, `capture`, `video`, `scene`, `registry`), передаваемый встроенным модулям инструментов.  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/McpJsonHelpers.hpp`

**Назначение:** Общие inline-хелперы парсинга и валидации JSON-аргументов (`ToLowerAscii`, `ParseKeyName`, `DebugViewToStr`, `ParseDebugView`, `DebugViewNamesJson`, `ParseFiniteFloat`, `ParseFiniteDouble`, `ParseFixedDt`, `ParseIntInRange`, `ParseBool`, `ParseString`, `SimulationSnapshotToJson`, `JsonRpcError`).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/BuiltinTools.hpp`

**Назначение:** Объявления функций регистрации шести модулей встроенных MCP-инструментов движка (`RegisterInputTools`, `RegisterCameraTools`, `RegisterSceneTools`, `RegisterRenderTools`, `RegisterProfilerTools`, `RegisterSimulationTools`).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/InputTools.cpp`

**Назначение:** Регистрация инструментов ввода: `press_key` (`press`/`down`/`up` через `McpSimulationControl` и `Window::InjectKeyInput`), `hold_key` (точное удержание на `1..6000` кадров симуляции) и `mouse_input`.  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/CameraTools.cpp`

**Назначение:** Регистрация инструмента `set_camera` (режимы `free`/`player`/`vehicle`, позиция, `lookAt`, `yaw`, `pitch`, `fovYRadians`).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/SceneTools.cpp`

**Назначение:** Регистрация 8 инструментов инспектора 3D-сцены из `McpSceneInspector`: `list_objects`, `find_object`, `get_object`, `set_transform`, `set_visibility`, `highlight_object`, `pick_object`, `list_lights` (синхронизируются по `WaitRenderedFrames(1)` и работают даже на паузе).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/RenderTools.cpp`

**Назначение:** Регистрация инструментов рендера и записи: `capture_frame` (crop, scale 1–4, временный `debug_view` с RAII-восстановлением), `capture_debug_set` (пакетный захват нескольких представлений одного замороженного кадра симуляции в режиме `separate` или маркированного `grid` contact sheet с опциональным `output_dir`), `set_settings` (поддерживает все 15 `DebugViewMode`), `set_sun`, `record_video` (`start`/`stop`/`status`).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/ProfilerTools.cpp`

**Назначение:** Регистрация инструментов профилирования: `get_stats` (мгновенный снимок `perf`, `render`, `settings`, `camera`, `sun`, `simulation` и игровых полей `player`/`vehicle`) и `profile_frames` (интервальный сбор за `1..3600` кадров после `0..1200` кадров прогрева с опциональными `gpu_passes` и `fixed_dt`: распределения `avg`/`min`/`max`/`p50`/`p95`/`p99` для `frameTimeMs`, `cpuWorkMs`, `gpuFrameMs`, `presentWaitMs` и `cpuBreakdownMs`, пошаговые GPU-проходы включая `IHdrRenderPass3D`/`IPresentPass3D::DebugName()`, пользовательские CPU-скоупы, RAM/VRAM и сводка `render` с `culledObjects`, `totalDrawCalls`, `skinnedVertices`).  
**Пространство имён:** `gck::detail_mcp`

---

## `src/engine/mid/mcp/tools/SimulationTools.cpp`

**Назначение:** Регистрация 8 инструментов управления временем и сценариями: `pause`, `resume`, `step_frames`, `wait_frames`, `set_time_scale`, `set_random_seed`, `wait_until`, `run_sequence`.  
**Пространство имён:** `gck::detail_mcp`

### Инструменты управления симуляцией и сценариями

| Команда | Назначение | Ключевые аргументы |
| --- | --- | --- |
| `pause` | Приостановить `game.Update` (рендер и MCP продолжают работать) | `{}` |
| `resume` | Возобновить симуляцию | `{}` |
| `step_frames` | Выполнить ровно `N` шагов симуляции с фиксированным `dt` и остаться на паузе | `count` (`1..6000`), `fixed_dt` |
| `wait_frames` | Дождаться `N` кадров симуляции (на паузе автоматически шагает кадры) | `count` (`1..6000`), `fixed_dt` |
| `set_time_scale` | Изменить масштаб времени и/или фиксированный шаг `fixed_dt` (`null`/`0` — сброс) | `scale` (`0..100`), `fixed_dt` |
| `set_random_seed` | Установить сид `gck::SetRandomSeed`, вызвать `IGame::ApplyMcpRandomSeed` и сбросить визуальные часы | `seed` (`>= 0`), `reset_visual_clocks` |
| `hold_key` | Удерживать клавишу ровно `frames` кадров симуляции, затем отпустить | `key`, `frames` (`1..6000`), `fixed_dt` |
| `wait_until` | Опрашивать `get_stats` или другой инструмент и ждать выполнения предиката по JSON-пути | `path`, `tool`, `arguments`, `exists`/`eq`/`ne`/`gt`/`gte`/`lt`/`lte`/`contains`, `epsilon`, `timeout_frames`, `poll_interval_frames`, `fixed_dt` |
| `run_sequence` | Выполнить последовательность шагов (явный и краткий синтаксис) с заморозкой симуляции между шагами по умолчанию | `steps` (`1..256`), `deterministic` (`true`), `fixed_dt`, `stop_on_error` (`true`) |

### Инструменты инспектора

Команды работают с массивом `objects` первого прохода `SceneRenderer3D`. Интерфейс, частицы и `viewmodelObjects` в выборку не входят. Изменения действуют только на рендер, пока экземпляр присутствует в кадрах.

| Команда | Пример аргументов | Результат |
| --- | --- | --- |
| `list_objects` | `{"offset":0,"limit":32,"visible":true}` | Объекты, `offset` и общее число совпадений `total`. |
| `find_object` | `{"query":"stone"}` | Поиск подстроки в имени части, пути `.gmdl` и материале (без учёта регистра ASCII). |
| `get_object` | `{"id":1}` | Дескриптор меша, материал, цвета, позиция, кватернион XYZW, масштаб и мировая сфера. |
| `set_transform` | `{"id":1,"position":[1,2,3],"rotation":[0,1,0]}` | Фиксирует мировую трансформацию (`scale`, углы XYZ YXZ) или сбрасывает через `reset:true`. |
| `set_visibility` | `{"id":1,"visible":false}` | Скрывает/показывает экземпляр в рендере и тенях. |
| `highlight_object` | `{"id":1,"enabled":true}` | Оранжевая подсветка без изменения общего материала. |
| `pick_object` | `{"x":640,"y":360}` | Приближённое пересечение луча со сферой (`id: null` при промахе). |
| `list_lights` | `{"offset":0,"limit":16}` | Глобальный и локальные источники до отсечения. |

Проверка из корня самостоятельной сборки с MCP требует D3D12: соберите `cmake --build build --config Debug --target McpTestHost` и запустите `python tests/mcp_scene.py`.
