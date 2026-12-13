# Справочник файлов и API Engine (`src/engine/`)

В `src/engine/` находятся **151 C++-файл** (`*.hpp` и `*.cpp`). Справочник сгруппирован по слоям архитектуры `Engine.dll` и описывает назначение файлов, ключевые типы, сигнатуры методов и внутренние функции.

*(HLSL-шейдеры в `src/engine/shaders/` и файлы конфигурации сборки `CMakeLists.txt` в данный справочник не включены; их обзор см. в [NAVIGATION.md](../NAVIGATION.md).)*

## Оглавление по слоям

| Раздел | Каталог исходников | Файлов | Содержание |
| --- | --- | --- | --- |
| [Корневые файлы и точка входа](api_entry.md) | `src/engine/` | 3 | `Export.hpp`, `GameApi.hpp`, `EngineRunner.cpp` — граница `Engine.dll`, `IGame`, `RunEngine`. |
| [Слой Core](core.md) | `src/engine/core/` | 26 | Бинарные форматы ассетов (`AssetFormat`), `.gpack` VFS (`AssetPack`, `AssetPath`), `ExtensionSet`, `InputState`, `JobSystem`, `Math3D`, `PerfMonitor`, `Random`, `RangeAllocator`, `SimulationClock`, хендлы, трансформации. |
| [Слои Platform и Low](platform_low.md) | `src/engine/platform/`, `src/engine/low/` | 5 | `Window`, `Win32Window`, `NriUnique`, `GpuContext` (NRI D3D12, swapchain, deferred release, асинхронный кольцевой staging-буфер, GPU timestamps, MCP capture). |
| [Слой Mid](mid.md) | `src/engine/mid/` | 53 | Асинхронный загрузчик (`AsyncLoader`), анимации (`ozz_animation`), аудио (`miniaudio` + `MiniaudioImpl`), разделённая физика (`Jolt`: ядро, персонаж, транспорт, рэгдолл), навигация (`Recast/Detour`), террейн, персонаж, загрузчики `.gmdl`/`.gtex`/шрифтов, частицы, интерфейсы `IHdrRenderPass3D`/`IPresentPass3D`, 2D-спрайты/текст/UI, `SceneRenderer3D`, `McpDebug.hpp`. |
| [Подсистема MCP-сервера](mcp.md) | `src/engine/mid/mcp/` | 27 | Модульный Debug-сервер MCP (`GCK_ENABLE_MCP`): транспорт (`McpTransport`), реестр инструментов с расширениями игры (`McpToolRegistry`), очередь главного потока, интервальный GPU/CPU-профилировщик (`McpProfiler` / `profile_frames`), контроллер симуляции (`pause`/`resume`/`step_frames`/`set_time_scale`/`set_random_seed`/`hold_key`/`wait_until`/`run_sequence`), захват кадров, видеорекордер, инспектор сцены и `tools/*.cpp`. |
| [Подсистемы 3D-рендерера](renderer3d.md) | `src/engine/mid/renderer3d/` | 37 | Внутренние подсистемы и проходы `SceneRenderer3D`: `ScenePipelines3D` (NRI layouts/pool/PSO), `SceneFrameBuilder3D` (culling/LOD/приоритизация света/batching/SceneConstants), `StaticSceneBvh3D` (SAH BVH статики), `LightCullingPass3D` (Tiled 2.5D Forward+), `ScenePassExecutor3D` (запись проходов 0–7), `SceneDebugOverlay3D` + `DebugDraw3D`, кольцевые буферы, IBL, `ObjectGeometry`, `ResourceStore3D`, тени и `ShadowSystem3D`/`LocalShadowMap3D`, Temporal Shadow, compute-скиннинг, SSAO/Bloom/SMAA/FXAA, частицы. |

## Правила поддержания актуальности

Чтобы документация в `docs/engine/` оставалась достоверным источником правды, при любых изменениях в `src/engine/` соблюдайте следующие требования:

1. **При изменении сигнатур или публичного API** (добавление, удаление или изменение классов, структур, перечислений, макросов, параметров/типов возврата/квалификаторов функций и методов в `.hpp`, либо ключевых внутренних хелперов/архитектурных механизмов в `.cpp`) **обязательно обновляйте** соответствующую секцию `## \`src/engine/...\`` в файле справочника в рамках той же задачи и коммита.
2. **При добавлении, удалении или переименовании `.hpp`/`.cpp` файлов в `src/engine/`**:
   - добавьте, удалите или переименуйте соответствующую секцию `## \`src/engine/...\`` (заголовок второго уровня должен точно совпадать с относительным путём файла от корня репозитория);
   - обновите счётчики и описания в таблице оглавления этого `README.md`;
   - при изменении состава модулей обновите также карту файлов в [docs/NAVIGATION.md](../NAVIGATION.md).
3. **Точность сигнатур:** указывайте сигнатуры строго по исходному коду (включая `GCK_ENGINE_API`, `template<...>`, `virtual`, `const`, `noexcept`, значения по умолчанию и директивы условной компиляции вроде `#ifdef GCK_ENABLE_MCP`).
