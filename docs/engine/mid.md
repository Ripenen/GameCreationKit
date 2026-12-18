# Слой Mid (`src/engine/mid/`)

В `src/engine/mid/` находятся **53 C++-файла** высокоуровневых подсистем движка (анимация, аудио, физика, навигация, террейн, загрузчики ассетов, 3D-сцена/рендер, 2D-графика и UI). Справочник разбит на модульные файлы по подсистемам в [`mid/`](mid/scene_render.md).

*(Внутренние компоненты 3D-рендерера из `src/engine/mid/renderer3d/` вынесены в [renderer3d.md](renderer3d.md), а подсистема MCP-сервера из `src/engine/mid/mcp/` — в [mcp.md](mcp.md).)*

## Модульные справочники

| Модуль | Файлов | Исходные файлы | Ключевые классы и API |
| --- | --- | --- | --- |
| [Анимации](mid/animation.md) | 2 | `Animation.hpp/.cpp` | `SkeletonAsset`, `AnimationClipAsset`, `AnimationMask`, `Animator` (`ozz-animation`) |
| [Аудио](mid/audio.md) | 3 | `Audio.hpp/.cpp`, `MiniaudioImpl.cpp` | `Audio` (`miniaudio`: 2D/3D-звуки, стриминг музыки, шины громкости) |
| [Физика, персонаж, навигация и террейн](mid/physics_nav.md) | 12 | `CharacterController.*`, `Navigation.*`, `Physics.hpp/.cpp`, `PhysicsInternal.hpp`, `PhysicsCharacter.cpp`, `PhysicsVehicle.cpp`, `PhysicsRagdoll.cpp`, `Terrain.*` | `Physics`, `PhysicsCharacter`, `PhysicsVehicle`, `PhysicsRagdoll`, `CharacterController`, `NavMesh`, `NavMeshGeometry`, `Terrain` |
| [Загрузчики ассетов и геометрия](mid/assets_geometry.md) | 10 | `AsyncLoader.*`, `FontLoader.*`, `Mesh3D.*`, `Model3D.*`, `TextureLoader.*` | `AsyncLoader`, `Vertex3D`, `SkinVertexWeights`, `Model3D`, загрузчики `.gmdl`/`.gtex`/шрифтов |
| [3D-сцена, свет, частицы и рендер](mid/scene_render.md) | 16 | `Camera3D.hpp`, `GraphicsSettings.*`, `HdrRenderPass3D.hpp`, `Illumination.hpp`, `Material.hpp`, `McpDebug.hpp`, `Object3D.hpp`, `Particles.*`, `PostProcessConfig.*`, `PresentPass3D.hpp`, `SceneRenderer3D.*`, `Shadow.hpp` | `Camera3D`, `GraphicsSettings`, `IHdrRenderPass3D`, `IPresentPass3D`, `Illumination`, `LocalLight`, `AtmosphereSettings`, `PostProcessSettings`, `ApplyPostProcessConfig`, `Material`, `Object3D`, `ParticleSystem`, `SceneRenderer3D`, `Shadow` |
| [2D-графика, текст и UI](mid/ui_2d.md) | 10 | `Sprite.hpp`, `SpriteMesh.*`, `SpriteRenderer.*`, `Text.hpp`, `TextRenderer.*`, `Ui.*` | `Sprite`, `SpriteRenderer`, `Text`, `TextRenderer`, `UiContext` |

*Назад: [Справочник Engine](README.md) · [Карта репозитория](../NAVIGATION.md)*
