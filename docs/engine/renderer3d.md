# Внутренние подсистемы 3D-рендерера (`src/engine/mid/renderer3d/`)

В `src/engine/mid/renderer3d/` находятся **39 C++-файлов** внутренних RAII-компонентов и GPU-структур `SceneRenderer3D` (пространство имён `gck::detail3d`). Справочник разбит по этапам рендер-пайплайна в `renderer3d/`.

## Модульные справочники

| Модуль | Файлов | Исходные файлы | Ключевые классы и API |
| --- | --- | --- | --- |
| [Ядро пайплайна, буферы и BVH](renderer3d/core_pipeline.md) | 15 | `RayTracingPass3D.*`, `GpuRingBuffer.hpp`, `ObjectGeometry.hpp`, `ResourceStore3D.*`, `SceneGpuTypes.hpp`, `ScenePipelines3D.*`, `SceneFrameBuilder3D.*`, `ScenePassExecutor3D.*`, `StaticSceneBvh3D.*` | `RayTracingPass3D`, `GpuRingBuffer`, `ObjectGeometry`, `ResourceStore3D`, `ScenePipelines3D`, `SceneFrameBuilder3D`, `ScenePassExecutor3D`, `StaticSceneBvh3D` |
| [Освещение, IBL и тени](renderer3d/lighting_shadows.md) | 12 | `IblBaker.*`, `LightCullingPass3D.*`, `LocalShadowMap3D.*`, `ShadowMap3D.*`, `ShadowSystem3D.*`, `TemporalShadowPass.*` | `IblBaker`, `LightCullingPass3D`, `LocalShadowMap3D`, `ShadowMap3D`, `ShadowSystem3D`, `TemporalShadowPass` |
| [Скиннинг, частицы и постобработка](renderer3d/skinning_particles_post.md) | 8 | `SkinningPass3D.*`, `ParticleRenderer3D.*`, `PostProcess3D.*`, `SmaaPass.*` | `SkinningPass3D`, `ParticleRenderer3D`, `PostProcess3D`, `SmaaPass` |
| [Отладочная геометрия и оверлей](renderer3d/debug_overlay.md) | 4 | `DebugDraw3D.*`, `SceneDebugOverlay3D.*` | `DebugDraw3D`, `SceneDebugOverlay3D` |

*Назад: [Оглавление слоя Mid](mid.md) · [Справочник Engine](README.md) · [Карта репозитория](../NAVIGATION.md)*
