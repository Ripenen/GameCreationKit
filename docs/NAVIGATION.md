# Навигация по кодовой базе GameCreationKit

Обзор структуры репозитория, слоёв движка `Engine.dll`, HLSL-шейдеров, офлайн-кукера `GckCooker` и документации.

## Корневая структура

- [`CMakeLists.txt`](../CMakeLists.txt) — корень сборки CMake (Windows, C++20, опция `GCK_ENABLE_MCP`).
- [`deps/`](../deps/CMakeLists.txt) — внешние библиотеки ([реестр версий](../deps/VERSIONS.md)): `NRI`, `JoltPhysics`, `meshoptimizer`, `ozz-animation`, `recastnavigation`, `miniaudio`, `bc7enc_rdo`, `stb`, `cgltf`, `tinyobjloader`, `ufbx`, `earcut`, `smaa`, `nlohmann_json` (только в Debug при `GCK_ENABLE_MCP=ON`).
- [`src/engine/`](engine/README.md) — исходный код `Engine.dll` (**153 C++-файла**, см. [справочник API](engine/README.md)).
- [`src/engine/shaders/`](../src/engine/shaders/CMakeLists.txt) — HLSL-шейдеры Shader Model 6.0 и 6.5, компилируемые `dxc` на этапе сборки в C++-заголовки.
- [`src/tools/cooker/`](../src/tools/cooker/CMakeLists.txt) — консольный инструмент `GckCooker.exe` для приготовления ассетов в `.gtex`/`.gmdl`/`.gskel`/`.ganim` и упаковки в `.gpack`.
- [`docs/`](engine/README.md) — документация архитектуры и API движка.
- [MCP-сервер, управление временем/сценариями и инспектор сцены](engine/mcp.md) и [проверка через stdio](../tests/mcp_scene.py) на [тестовой сцене](../tests/McpTestHost.cpp).

## Архитектура `Engine.dll`

| Слой | Путь | Справочник | Роль |
| --- | --- | --- | --- |
| Entry & API | `src/engine/` | [api_entry.md](engine/api_entry.md) | Граница `Engine.dll`, интерфейс `IGame`, главный цикл `RunEngine`. |
| Core | `src/engine/core/` | [core.md](engine/core.md) | Бинарные форматы ассетов, `.gpack` VFS, `JobSystem`, математика `Math3D`, `ExtensionSet`, `InputState`, `Random`, `RangeAllocator`, `SimulationClock`, хендлы. |
| Platform & Low | `src/engine/platform/`, `src/engine/low/` | [platform_low.md](engine/platform_low.md) | Win32-окно (`WS_POPUP`, Raw Input, DPI, инъекция ввода), RAII `NriUnique` и `GpuContext` поверх NRI D3D12 (PIMPL, отложенное удаление ресурсов). |
| Mid | `src/engine/mid/` | [mid.md](engine/mid.md) | Модульный справочник: [анимации](engine/mid/animation.md), [аудио](engine/mid/audio.md), [физика/навигация/террейн](engine/mid/physics_nav.md), [ассеты/геометрия](engine/mid/assets_geometry.md), [сцена/рендер](engine/mid/scene_render.md), [2D/UI](engine/mid/ui_2d.md). |
| MCP | `src/engine/mid/mcp/` | [mcp.md](engine/mcp.md) | Модульный Debug-сервер MCP (`GCK_ENABLE_MCP`): транспорт, `McpToolRegistry` для игровых команд, очередь главного потока, интервальный GPU/CPU-профилировщик (`McpProfiler`), управление симуляцией/сценариями, захват кадров/видео и инспектор сцены. |
| Renderer3D | `src/engine/mid/renderer3d/` | [renderer3d.md](engine/renderer3d.md) | Модульный справочник `SceneRenderer3D`: [DXR](engine/renderer3d/core_pipeline.md#dxr), [ядро пайплайна/BVH](engine/renderer3d/core_pipeline.md), [освещение/IBL/тени](engine/renderer3d/lighting_shadows.md), [скиннинг/частицы/постобработка](engine/renderer3d/skinning_particles_post.md), [отладочный оверлей](engine/renderer3d/debug_overlay.md). |

## Шейдеры (`src/engine/shaders/`)

- `RayTracing.hlsl` — аппаратные запросы DXR 1.1 для RT и PT, профиль ps_6_5. Проверка — [RayTracingTest](../tests/RayTracingTest.cpp).
- `CommonMath.hlsli`, `FogCommon.hlsli` — общие математические утилиты (`SrgbToLinear`, `SafeNormalize`, затухание локального света) и экспоненциально-высотный туман.
- `Scene3DCommon.hlsli`, `Scene3D.hlsl` — forward+ PBR освещение (потайловая 256-битная маска локального света + фолбэк для viewmodel), IBL, локальные огни, тени, viewmodel и процедурное небо/облака (в Debug с `GCK_DEBUG_VIEW=1` и `OverdrawPixelMain`).
- `LightCull.hlsl` — compute-шейдер Tiled 2.5D Forward+ отсечения локальных источников света (тайлы 16×16, min/max и 32-битная маска глубины из MSAA/односэмплового Depth Pre-pass).
- `DebugLine.hlsl` — Debug-only шейдер 3D-линий отладки (`bounding_boxes`, `collision`, `skeleton`).
- `Skinning.hlsl` — compute-скиннинг с корректным учётом знака определителя для тангента.
- `Ssao.hlsl`, `TemporalShadow.hlsl`, `IblBake.hlsl`, `Particle.hlsl`, `PostProcess.hlsl`, `SmaaPost.hlsl` — проходы SSAO, временной фильтрации теней, запекания IBL, 3D-частиц, bloom/tonemap и SMAA.
- `Sprite.hlsl`, `Text.hlsl`, `Ui.hlsl` — 2D-шейдеры спрайтов, шрифтовых атласов и SDF UI.

## Офлайн-кукер (`src/tools/cooker/`)

- `Main.cpp`, `CookCache.*`, `CookerCommon.*` — CLI, многопоточный запуск, инкрементальный бинарный кеш, упаковка `.gpack`, атомарная запись и парсер `.import`.
- `TextureCooker.*` — сжатие в `.gtex` (`BC7`/`BC5`/`BC4`/`BC1`/`RGBA8`) и генерация мипов с пере-нормализацией нормалей и sRGB LUT.
- `MeshCooking.*`, `AnimationCooking.*`, `ModelImporters.*`, `ModelCooker.*` — импорт `glTF`/`GLB`/`FBX`/`OBJ`, оптимизация через `meshoptimizer`, генерация LOD и скелетов/клипов `ozz_animation` в `.gmdl`/`.gskel`/`.ganim`.
