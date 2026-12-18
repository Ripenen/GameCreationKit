# Renderer3D — Отладочная геометрия и оверлей (`src/engine/mid/renderer3d/`)

Векторная 3D-отладка (Aabb/collision/skeleton) и оверлей профилировщика/режимов визуализации.

*Назад: [Оглавление Renderer3D](../renderer3d.md) · [Справочник Engine](../README.md)*

---

## `src/engine/mid/renderer3d/DebugDraw3D.hpp`

**Назначение:** Лёгкий Debug-рендерер векторных 3D-линий (`#ifndef NDEBUG`) для режимов `bounding_boxes`, `collision` и `skeleton` с персистентно замапленными покадровыми вершинными буферами (`DeferRelease`) и раздельными проходами с тестом глубины (`LESS_EQUAL` + depth bias) и X-ray (`ALWAYS`).  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `DebugLineVertex` (`position`, `color`), `DebugDraw3D`.

### Класс `DebugDraw3D`

- `DebugDraw3D(GpuContext& gpu, std::uint8_t msaaSamples)` / `~DebugDraw3D()`.
- `void SetMsaaSamples(std::uint8_t msaaSamples)` — пересоздаёт пайплайны линий при смене MSAA с отложенным освобождением прежних PSO.
- `void BeginFrame() noexcept` — очищает вершинные массивы без освобождения памяти.
- `void AddLine(...)`, `AddDualDepthLine(...)`, `AddBox(...)`, `AddOrientedBox(...)`, `AddSphere(...)`, `AddCapsule(...)`, `AddJointMarker(...)`, `AddBone(...)` — построение примитивов отладки (для `bounding_boxes`/`collision` поддерживается двухпроходный dual-depth вывод: приглушённые X-ray линии за геометрией + яркие линии поверх).
- `[[nodiscard]] bool Empty() const noexcept`, `void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj)`.

---

## `src/engine/mid/renderer3d/DebugDraw3D.cpp`

**Назначение:** Реализация `DebugDraw3D` (80-байтные root-константы без дескрипторных наборов, шейдеры `DebugLineVS`/`DebugLinePS`, геометрический рост покадровых upload-буферов).  
**Пространство имён:** `gck::detail3d`

---

## `src/engine/mid/renderer3d/SceneDebugOverlay3D.hpp`

**Назначение:** Изоляция всей отладочной 3D-визуализации (`bounding_boxes`, `collision`, `skeleton`, `wireframe`, `overdraw`, `lod`, `object_id`) поверх `DebugDraw3D`; в Release (`NDEBUG`) раскрывается в пустую zero-cost заглушку, избавляя основной конвейер от `#ifndef NDEBUG` ветвлений.  
**Пространство имён:** `gck::detail3d`  
**Ключевые типы / макросы:** `SceneDebugOverlay3D`.

### Класс `SceneDebugOverlay3D`

- `SceneDebugOverlay3D(GpuContext& gpu, std::uint8_t msaaSamples) noexcept` / `~SceneDebugOverlay3D()`.
- `#ifndef NDEBUG`: `SetWireframe`, `Wireframe`, `SetViewMode`, `ViewMode`, `SetPhysics`, `PhysicsWorld`.
- `void SetMsaaSamples(std::uint8_t samples)` / `void BeginFrame()` — синхронизация MSAA и ленивое создание `worldDraw_` / `viewmodelDraw_`.
- `void PackObjectMeta(GpuObjectData& dst, const Object3D& obj, std::uint32_t objIdx, std::uint32_t lodIdx, std::uint32_t lodCount) const noexcept` — упаковка LOD и ID объекта для отладочных режимов шейдера.
- `void CollectWorldObject(...)`, `void CollectViewmodelObject(...)`, `void CollectPhysicsColliders(Vec3 cameraPos)` — сбор AABB/сфер, скелетов (`Animator::CollectDebugSkeleton`) и коллайдеров (`Physics::CollectDebugColliders`) в `DebugDraw3D`.
- `float ShaderDebugViewIndex() const noexcept`, `bool UseOverdrawPipeline() const noexcept`, `bool DrawSkyboxAndParticles() const noexcept`, `void DrawWorld(...)`, `void DrawViewmodel(...)`.

---

## `src/engine/mid/renderer3d/SceneDebugOverlay3D.cpp`

**Назначение:** Реализация `SceneDebugOverlay3D` (`#ifndef NDEBUG`, компилируется только в Debug): цветовая схема коллайдеров по слоям и типу движения, дедупликация скелетов `seenAnimators_` и профилируемый вывод `"Debug Overlay"`.  
**Пространство имён:** `gck::detail3d`
