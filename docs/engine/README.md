# Справочник файлов и API Engine (`src/engine/`)

Подробная документация всех **108 C++-файлов** (`*.hpp` и `*.cpp`) модуля `Engine.dll` в каталоге `src/engine/`, сгруппированная по слоям архитектуры. Для каждого заголовочного файла приведены назначение, пространство имён, ключевые типы и точные сигнатуры функций/методов; для каждого `.cpp`-файла — реализуемые сущности, важные детали реализации и ключевые внутренние функции.

*(HLSL-шейдеры в `src/engine/shaders/` и файлы конфигурации сборки `CMakeLists.txt` в данный справочник не включены; их обзор см. в [NAVIGATION.md](../NAVIGATION.md).)*

## Оглавление по слоям

| Раздел | Каталог исходников | Файлов | Содержание |
| --- | --- | --- | --- |
| [Корневые файлы и точка входа](api_entry.md) | `src/engine/` | 3 | `Export.hpp`, `GameApi.hpp`, `EngineRunner.cpp` — граница `Engine.dll`, `IGame`, `RunEngine`. |
| [Слой Core](core.md) | `src/engine/core/` | 18 | Бинарные форматы ассетов (`AssetFormat`), `.gpack` VFS (`AssetPack`, `AssetPath`), `ExtensionSet`, `InputState`, `JobSystem`, `Math3D`, `PerfMonitor`, `RangeAllocator`, хендлы, трансформации. |
| [Слои Platform и Low](platform_low.md) | `src/engine/platform/`, `src/engine/low/` | 5 | `Window`, `Win32Window`, `NriUnique`, `GpuContext` (NRI D3D12, swapchain, deferred release, BCn/буферный upload, GPU timestamps, MCP capture). |
| [Слой Mid](mid.md) | `src/engine/mid/` | 60 | Flecs ECS (`mid/ecs/*`), асинхронный загрузчик (`AsyncLoader`), анимации (`ozz_animation`), аудио (`miniaudio` + `MiniaudioImpl`), разделённая физика (`Jolt`: ядро, персонаж, транспорт, рэгдолл), навигация (`Recast/Detour`), террейн, персонаж, загрузчики `.gmdl`/`.gtex`/шрифтов, частицы, интерфейсы `IHdrRenderPass3D`/`IPresentPass3D`, 2D-спрайты/текст/UI, `SceneRenderer3D`, `McpServer`. |
| [Подсистемы 3D-рендерера](renderer3d.md) | `src/engine/mid/renderer3d/` | 22 | Внутренние проходы и хранилища `SceneRenderer3D`: ring-буферы, IBL, `ResourceStore3D`, тени и `ShadowSystem3D`/`LocalShadowMap3D`, Temporal Shadow, compute-скиннинг, SSAO/Bloom/SMAA/FXAA, частицы. |

## Правила поддержания актуальности

Чтобы документация в `docs/engine/` оставалась достоверным источником правды, при любых изменениях в `src/engine/` соблюдайте следующие требования:

1. **При изменении сигнатур или публичного API** (добавление, удаление или изменение классов, структур, перечислений, макросов, параметров/типов возврата/квалификаторов функций и методов в `.hpp`, либо ключевых внутренних хелперов/архитектурных механизмов в `.cpp`) **обязательно обновляйте** соответствующую секцию `## \`src/engine/...\`` в файле справочника в рамках той же задачи и коммита.
2. **При добавлении, удалении или переименовании `.hpp`/`.cpp` файлов в `src/engine/`**:
   - добавьте, удалите или переименуйте соответствующую секцию `## \`src/engine/...\`` (заголовок второго уровня должен точно совпадать с относительным путём файла от корня репозитория);
   - обновите счётчики и описания в таблице оглавления этого `README.md`;
   - при изменении состава модулей обновите также карту файлов в [docs/NAVIGATION.md](../NAVIGATION.md).
3. **Точность сигнатур:** указывайте сигнатуры строго по исходному коду (включая `GCK_ENGINE_API`, `template<...>`, `virtual`, `const`, `noexcept`, значения по умолчанию и директивы условной компиляции вроде `#ifdef GCK_ENABLE_MCP`).
