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
- `#ifdef GCK_ENABLE_MCP` `virtual bool QueryMcpState(EngineContextView /*engine*/, McpGameState& /*out*/) const` — опциональный снимок игрового состояния для MCP-сервера (по умолчанию возвращает `false`).
- `#ifdef GCK_ENABLE_MCP` `virtual void ApplyMcpCamera(EngineContextView /*engine*/, const McpCameraCommand& /*cmd*/)` — опциональное применение команды установки камеры из MCP.
- `#ifdef GCK_ENABLE_MCP` `virtual void ApplyMcpSettings(EngineContextView /*engine*/, const McpSettingsCommand& /*cmd*/)` — опциональное применение графических настроек из MCP.
- `#ifdef GCK_ENABLE_MCP` `virtual void ApplyMcpSun(const McpSunCommand& /*cmd*/)` — опциональное применение параметров солнца из MCP.

### Свободные функции

- `GCK_ENGINE_API int RunEngine(IGame& game, const wchar_t* windowTitle)` — создаёт основные подсистемы движка, запускает главный цикл и возвращает код завершения процесса (`0`).

---

## `src/engine/EngineRunner.cpp`

**Назначение:** Реализация `RunEngine` из `GameApi.hpp`, управляющая порядком жизни подсистем и главным игровым циклом.  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние детали

- Реализует `int RunEngine(IGame& game, const wchar_t* windowTitle)`.
- **Порядок создания:** `TryMountDefaultAssetPack()` + локальный RAII-гард `AssetPackGuard` (вызывает `UnmountAssetPack()` при выходе) → `JobSystem` → `CreatePlatformWindow(windowTitle)` → `GpuContext::Create(*window)` → `game.Initialize(engine)` → локальный RAII-гард `ShutdownGuard` (вызывает `game.Shutdown()` при выходе из области видимости) → `McpServer` (только `#ifdef GCK_ENABLE_MCP`).
- **Главный цикл:** вызывает `window->PollEvents()`, вычисляет `dt` по `std::chrono::steady_clock` с ограничением сверху `0.05f`, при `GCK_ENABLE_MCP` вызывает `mcp.ProcessMainThread(engine, game)`, затем `game.Update(engine, dt)`. Завершение цикла управляется игрой через `window->RequestClose()` или закрытием окна ОС (`window->PollEvents()` возвращает `false`). Если клиентская область окна нулевая (`width == 0 || height == 0`), ждёт событий через `window->WaitForEvents()`. Иначе вызывает `gpu->RenderAndPresent(size, draw, prePass, false)` и (при `GCK_ENABLE_MCP`) `mcp.OnFramePresented()`.
- Локальные RAII-гарды `ShutdownGuard` (`IGame& target; ~ShutdownGuard()`) и `AssetPackGuard` (`~AssetPackGuard()`) гарантируют вызов `game.Shutdown()` до уничтожения `GpuContext`, `Window` и `JobSystem`, и размонтирование `assets.gpack` в самом конце.
