# Зависимости GameCreationKit (`deps/`)

Библиотеки в `deps/` хранятся завендоренными в обрезанном виде (без сэмплов, тестов и лишних ассетов), а сборка всех таргетов описана в [`deps/CMakeLists.txt`](CMakeLists.txt).

При обновлении любой библиотеки обязательно обновляйте её версию/коммит и заметки в этом файле.

## Завендоренные библиотеки

| Библиотека | Версия | Лицензия | Upstream | Что взято и особенности интеграции |
| --- | --- | --- | --- | --- |
| **NRI** | `v192+` (`b42df21`, `2026-12-07`) | MIT | https://github.com/NVIDIA-RTX/NRI | `Include/`, `Resources/`, `Shaders/`, `Source/`, `CMakeLists.txt`, `LICENSE.txt`, `nri.natvis`. Собирается статически только с D3D12 и Agility SDK; файл `deps/NRI/Include/NRIAgilitySDK.h` генерируется на этапе CMake и игнорируется в корневом `.gitignore`. |
| **JoltPhysics** | `5.7.0+` (`6c9f691`, `2026-12-10`) | MIT | https://github.com/jrouwe/JoltPhysics | Только `Build/{CMakeLists.txt,Config.cmake.in}`, `Jolt/`, `LICENSE` (вырезаны `Samples/`, `UnitTests/`, `Assets/`, `PerformanceTest/` и лишние платформенные скрипты). |
| **meshoptimizer** | `1.3+` (`c7d40a1`, `2026-12-08`) | MIT | https://github.com/zeux/meshoptimizer | `src/`, `CMakeLists.txt`, `LICENSE.md`. Собирается статически без демо и `gltfpack`. |
| **ozz-animation** | `0.17.0` (`744eb9d`, `2026-08-01`) | MIT | https://github.com/guillaumeblanc/ozz-animation | `include/`, `src/` (`base`, `animation/runtime`, `animation/offline`), `LICENSE.md`. **Важно:** используется собственный минимальный [`deps/ozz-animation/CMakeLists.txt`](ozz-animation/CMakeLists.txt) — сохранять его при обновлении. |
| **recastnavigation** | `1.6.0+` (`9f4ce64`, `2026-02-27`) | Zlib | https://github.com/recastnavigation/recastnavigation | Только `Recast/{Include,Source}`, `Detour/{Include,Source}`, `DetourCrowd/{Include,Source}`, `DetourTileCache/{Include,Source}` и `License.txt` (удалены `RecastDemo`, тесты, доки, метаданные и вложенные `CMakeLists.txt`). Таргет `RecastNav` собирается явным списком `.cpp` в `deps/CMakeLists.txt`. |
| **miniaudio** | `0.11.26` (`877ea4a`, `2026-10-31`) | Unlicense / MIT-0 | https://github.com/mackron/miniaudio | Single-header: `miniaudio.h`, `LICENSE`. |
| **bc7enc_rdo** | `rgbcx.h v1.13` (snapshot) | Public Domain / MIT | https://github.com/richgel999/bc7enc_rdo | Только ядро кодера/декодера: `bc7enc.{h,cpp}`, `bc7decomp.{h,cpp}`, `rgbcx.{h,cpp}`, `rgbcx_table4*.h`, `LICENSE` (без утилит, ISPC и тестовых картинок). |
| **stb** | `stb_image` `v2.34`, `stb_rect_pack` `v1.02`, `stb_truetype` `v1.28` | Public Domain / MIT | https://github.com/nothings/stb | Только 3 используемых заголовка: `stb_image.h`, `stb_rect_pack.h`, `stb_truetype.h`. |
| **cgltf** | `1.15+` (`85cd623`, `2026-02-02`) | MIT | https://github.com/jkuhlmann/cgltf | Single-header: `cgltf.h`, `LICENSE`. |
| **tinyobjloader** | `2.0.1+` (`b60d8be`, `2026-12-09`) | MIT | https://github.com/tinyobjloader/tinyobjloader | Single-header: `tiny_obj_loader.h`, `LICENSE`. В `deps/CMakeLists.txt` включён `TINYOBJLOADER_DISABLE_FAST_FLOAT` (встроенный shim не собирается под MSVC `/std:c++20`). |
| **ufbx** | `0.24.0` (`11d3539`, `2026-12-06`) | MIT / Public Domain | https://github.com/ufbx/ufbx | `ufbx.h`, `ufbx.c`, `LICENSE`. |
| **earcut** | snapshot (с `mapbox::refine` из `earcut v3.2.4`) | ISC | https://github.com/mapbox/earcut.hpp | Single-header: `mapbox/earcut.hpp`. |
| **smaa** | upstream (`SMAA.hlsl`) | MIT | https://github.com/iryoku/smaa | `SMAA.hlsl`, `AreaTex.h`, `SearchTex.h`. Обновлять все три файла строго вместе — таблицы привязаны к версии шейдера. |

## Зависимости, загружаемые на этапе CMake

| Библиотека | Версия | Лицензия | Источник | Когда загружается |
| --- | --- | --- | --- | --- |
| **DirectX 12 Agility SDK** | `1.621.0` | Microsoft Software License | NuGet (`Microsoft.Direct3D.D3D12`) через `deps/NRI/CMakeLists.txt` | Всегда при `NRI_ENABLE_AGILITY_SDK_SUPPORT=ON`. |
| **nlohmann/json** | `3.12.0` | MIT | https://github.com/nlohmann/json (`FetchContent`, проверка `SHA256`) | Только в Debug при `GCK_ENABLE_MCP=ON`. |

## Памятка по обновлению

1. Скачать нужный тег/коммит апстрима во временную папку вне репозитория.
2. Заменить только перечисленные в таблице файлы/каталоги (не затирать кастомный [`deps/ozz-animation/CMakeLists.txt`](ozz-animation/CMakeLists.txt) и не коммитить сгенерированный `deps/NRI/Include/NRIAgilitySDK.h`).
3. Проверить списки исходников в [`deps/CMakeLists.txt`](CMakeLists.txt) (для `RecastNav`, `bc7enc_rdo`, `ufbx`) и [`deps/ozz-animation/CMakeLists.txt`](ozz-animation/CMakeLists.txt).
4. Обновить строку таблицы выше (указав точную версию/SHA коммита) и выполнить полную пересборку.
