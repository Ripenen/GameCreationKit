# Корневые файлы и точка входа Engine (`src/engine/`)

Документация корневых заголовков и раннера `Engine.dll`, определяющих границу экспорта и главный цикл движка.

---

## `src/engine/Export.hpp`

**Назначение:** Макрос экспорта/импорта символов `Engine.dll` на Windows и пустой макрос на других платформах.  
**Пространство имён:** глобальное  
**Ключевые типы / макросы:**
- `GCK_ENGINE_API` — при `#ifdef _WIN32`: `__declspec(dllexport)`, если определено `GCK_ENGINE_EXPORTS`, иначе `__declspec(dllimport)`; на прочих платформах раскрывается в пустую строку.

---

## `src/engine/GameApi.hpp`

**Назначение:** Контракт взаимодействия между `Engine.dll` и игровым модулем (`Game.dll`), а также точка входа запуска движка.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `EngineContextView` — лёгкая структура ссылок на подсистемы движка: `Window& window`, `GpuContext& gpu`, `JobSystem& jobs`.
- `IGame` — абстрактный интерфейс игры, реализуемый в `Game.dll` и управляемый из `Engine.dll`.

### Класс `IGame`

- `virtual ~IGame() = default` — виртуальный деструктор интерфейса.
- `virtual void Initialize(EngineContextView engine) = 0` — вызывается один раз после создания `JobSystem`, `Window` и `GpuContext` для инициализации игровых систем и ресурсов.
- `virtual void Update(EngineContextView engine, float dt) = 0` — вызывается каждый кадр с ограниченным шагом времени `dt` (в секундах) для обновления игровой логики.
- `virtual void RenderOffscreen(nri::CommandBuffer& commands, WindowSize size) = 0` — запись команд offscreen-рендера (например, 3D-сцены и теней) перед основным проходом в swapchain.
- `virtual void DrawOverlay(nri::CommandBuffer& commands, WindowSize size, nri::Format colorFormat) = 0` — запись команд отрисовки 2D-оверлея (UI, текст, спрайты) в целевой буфер с форматом `colorFormat`.
- `virtual void Shutdown() noexcept = 0` — вызывается при выходе (через RAII-гард) для освобождения игровых ресурсов до уничтожения `GpuContext` и `Window`.
- `virtual void OnSuspensionChanged(bool suspended) noexcept` — уведомляет игру один раз при переходе в ожидание или выходе из него. Позволяет приостановить и возобновить звук независимо от паузы MCP.
- `virtual bool QueryMcpState(EngineContextView /*engine*/, McpGameState& /*out*/) const` — опциональный снимок игрового состояния для MCP-сервера (всегда присутствует в vtable для сохранения ABI; по умолчанию возвращает `false`).
- `virtual void RegisterMcpTools(McpToolRegistry& /*registry*/)` — опциональная регистрация игровых MCP-инструментов (вызывается в `McpServer` при `#ifdef GCK_ENABLE_MCP`; по умолчанию пустая реализация).
- `virtual void ApplyMcpRandomSeed(EngineContextView /*engine*/, std::uint64_t /*seed*/)` — опциональный хук сброса игровых генераторов случайных чисел по команде MCP `set_random_seed`.

При `GCK_ENABLE_MCP` движок экспортирует реализации по умолчанию. Игра может переопределять их независимо. Если `QueryMcpState` вернул `false`, сервер читает статистику активного `SceneRenderer3D`. При отсутствии сцены команды возвращают ошибку. В остальных конфигурациях сохраняются пустые виртуальные методы с теми же сигнатурами без экспорта.

- `GCK_ENGINE_API virtual void ApplyMcpCamera(EngineContextView engine, const McpCameraCommand& cmd)` — переопределение камеры рендера.
- `GCK_ENGINE_API virtual void ApplyMcpSettings(EngineContextView engine, const McpSettingsCommand& cmd)` — настройки рендерера, включая режимы диагностики.
- `GCK_ENGINE_API virtual void ApplyMcpSun(const McpSunCommand& cmd)` — азимут и вращение глобального источника.

### Свободные функции

- `GCK_ENGINE_API int RunEngine(IGame& game, const wchar_t* windowTitle)` — создаёт основные подсистемы движка, запускает главный цикл и возвращает код завершения процесса (`0`).

---

## `src/engine/EngineRunner.cpp`

**Назначение:** Реализация `RunEngine` из `GameApi.hpp`, управляющая порядком жизни подсистем и главным игровым циклом.  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние детали

- Реализует `int RunEngine(IGame& game, const wchar_t* windowTitle)`.
- **Порядок создания:** `TryMountDefaultAssetPack()` + локальный RAII-гард `AssetPackGuard` → активация детерминированных часов симуляции `SetSimulationClockActive(true)` + RAII-гард `SimClockGuard` → `JobSystem` → `CreatePlatformWindow(windowTitle)` → `GpuContext::Create(*window)` → `game.Initialize(engine)` → локальный RAII-гард `ShutdownGuard` → `McpServer(*gpu, window->NativeHandle(), game)` (только `#ifdef GCK_ENABLE_MCP`).
- **Главный цикл:** вызывает `window->PollEvents()`. При потере фокуса (`window->IsInactive()`), сворачивании или нулевой клиентской области вызывает `game.OnSuspensionChanged(true)`, останавливает симуляцию и рендер, ждёт событий через `window->WaitForEvents()` и сбрасывает отсчёт `steady_clock`. Когда окно снова активно и имеет ненулевой размер, вызывает `game.OnSuspensionChanged(false)` перед первым кадром. Иначе вычисляет полную длительность кадра `rawWallMs` и ограниченный `wallDt` (`[0, 0.05f]`). При `GCK_ENABLE_MCP` вызывает `mcp.BeginFrame(engine, game, wallDt)`, при `frame.runUpdate == true` продвигает `AdvanceSimulationClock(frame.simDt)` и вызывает `game.Update(engine, frame.simDt)`, затем `gpu->RenderAndPresent(size, draw, prePass, false)` и `mcp.EndFrame(engine, game, frame.runUpdate, frame.simDt, rawWallMs, gameUpdateMs, renderAndPresentMs)` (таймеры `gameUpdateMs`/`renderAndPresentMs` включаются только когда `mcp.IsProfilingActive() == true`). Без MCP продвигает `AdvanceSimulationClock(wallDt)` и вызывает `game.Update(engine, wallDt)` и `RenderAndPresent`. Завершение цикла управляется игрой через `window->RequestClose()` или закрытием окна ОС.
- Локальные RAII-гарды `ShutdownGuard` (`gpu.WaitIdle()`, затем `game.Shutdown()` перед уничтожением `GpuContext`, `Window` и `JobSystem`) и `AssetPackGuard` (`~AssetPackGuard()` размонтирует `assets.gpack` в самом конце).
