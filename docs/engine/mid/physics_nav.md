# Слой Mid — Физика, персонаж, навигация и террейн (`src/engine/mid/`)

Физика (`JoltPhysics`), контроллер персонажа, навигационная сетка (`Recast/Detour`) и heightfield-террейн.

*Назад: [Оглавление слоя Mid](../mid.md) · [Справочник Engine](../README.md)*

---

## `src/engine/mid/CharacterController.hpp`

**Назначение:** Контроллер персонажа от первого лица поверх `PhysicsCharacter` (`Jolt CharacterVirtual`) и `InputState` с буферизацией прыжка, coyote-time, приседанием с проверкой потолка и синхронизацией `Camera3D`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `CharacterControllerConfig`, `CharacterController`.

### Класс `CharacterController`

- `GCK_ENGINE_API CharacterController(Physics& physics, Vec3 spawnFeetPosition, float initialYawRadians = 0.0f, float initialPitchRadians = 0.0f, const CharacterControllerConfig& config = {})` — создаёт физического персонажа в мире `physics`.
- `GCK_ENGINE_API void UpdateInput(const InputState& input, bool mouselookEnabled, float deltaTime, float sensitivityScale = 1.0f)` — обновляет углы обзора от Raw Input/стрелок, фиксирует намерение движения (`WASD`), бега, приседания (`C`/`Ctrl`), буфера прыжка (`Space`) и рывка (`Alt`) с частотой рендера.
- `GCK_ENGINE_API void FixedUpdate(float fixedDeltaTime)` — выполняет шаг кинематики и логики прыжка/рывка (2 перезаряжаемых заряда на земле и в воздухе)/приседания/ускорения с фиксированным шагом в связке с `Physics::Step`.
- `GCK_ENGINE_API void SyncCamera(Camera3D& camera, float interpolationAlpha, float deltaTime)` — сглаживает высоту глаз и переносит интерполированную позицию/углы в `Camera3D`.
- `GCK_ENGINE_API void Teleport(Vec3 feetPosition, float yawRadians, float pitchRadians, Camera3D& camera)` — мгновенно перемещает персонажа, сбрасывает таймеры ввода (восстанавливая заряды рывка) и синхронизирует камеру.
- `Vec3 FeetPosition() const noexcept`, `Vec3 EyePosition() const noexcept`, `Vec3 Velocity() const noexcept`, `GCK_ENGINE_API float HorizontalSpeed() const noexcept` — запросы позиции и скорости.
- `float YawRadians() const noexcept`, `float PitchRadians() const noexcept`, `CharacterGroundState GroundState() const noexcept`, `bool IsGrounded() const noexcept`, `bool IsOnSteepSlope() const noexcept`, `bool IsCrouched() const noexcept`, `bool IsSprinting() const noexcept`, `bool IsSliding() const noexcept`, `float SlideProgress() const noexcept`, `bool IsWallRunning() const noexcept`, `float WallRunSide() const noexcept`, `Vec3 WallNormal() const noexcept`, `bool ConsumeWallJumpTriggered() noexcept`, `bool ConsumeSlideTriggered() noexcept` — запросы состояния и паркур-событий персонажа.
- `bool IsDashing() const noexcept`, `float DashProgress() const noexcept`, `float DashLateralSign() const noexcept`, `Vec3 DashDirection() const noexcept`, `int DashCharges() const noexcept`, `int DashMaxCharges() const noexcept`, `float DashRechargeFraction() const noexcept`, `bool ConsumeDashTriggered() noexcept` — состояние и счётчик зарядов рывка персонажа.
- `void SetMoveSpeedScale(float scale) noexcept`, `float MoveSpeedScale() const noexcept`, `Vec3 MoveInput() const noexcept` — множитель скорости передвижения (`[0.2, 2.5]`) и текущий мировой вектор намерения движения (`WASD`); флаги `CharacterControllerConfig::allowClimbDynamicBodies`, `dynamicStandableMinMass` и `enableParkour` управляют взаимодействием с динамическими телами, подкатом, бегом и отскоком от стен.

---

## `src/engine/mid/CharacterController.cpp`

**Назначение:** Реализация `CharacterController` (разделение кадрового ввода, фиксированного физического шага и сглаженной синхронизации камеры).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует конструктор и методы `CharacterController` (`Teleport` — предварительно переводит позу в стоячую до телепортации, `HorizontalSpeed`, `UpdateInput`, `FixedUpdate`, `SyncCamera`), используя `Math3D::MoveTowardsXZ` и `std::numbers::pi_v<float>`.
- `(anon) float WrapAnglePi(float radians) noexcept` — нормализует угол в диапазон `[-π, π)`.

---

## `src/engine/mid/Navigation.hpp`

**Назначение:** RAII-подсистема навигации поверх Recast & Detour (PIMPL скрывает заголовки Recast/Detour): сбор геометрии уровня (`NavMeshGeometry`), тайловый NavMesh с динамическими OBB-препятствиями (`DetourTileCache`), многоагентный steering/RVO (`DetourCrowd`) и прямые запросы пути без аллокаций.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `NavMeshBuildSettings`, `NavObstacleId`, `NavAgentId`, `NavAgentDesc`, `NavAgentState`, `NavMeshGeometry`, `NavMesh`.

### Хендлы `NavObstacleId` / `NavAgentId`

- `NavObstacleId` — `{ uint32_t value = 0; }`, `IsValid() const noexcept`.
- `NavAgentId` — `{ int32_t value = Invalid; uint32_t generation = 0; }`, `IsValid() const noexcept` (`value >= 0 && generation != 0`).
- `constexpr bool operator==(const NavObstacleId&) const noexcept = default` / `operator==(const NavAgentId&) const noexcept = default`.

### Класс `NavMeshGeometry`

- `GCK_ENGINE_API NavMeshGeometry() = default` / `GCK_ENGINE_API ~NavMeshGeometry() = default`.
- `GCK_ENGINE_API void AddTerrain(const Terrain& terrain, std::uint32_t sampleStride = 2)` — делегирует в `AddHeightfield(...)` для готового `Terrain`.
- `GCK_ENGINE_API void AddHeightfield(std::span<const float> heights, std::uint32_t resolution, float worldSizeX, float worldSizeZ, Vec3 origin, std::uint32_t sampleStride = 2)` — потокобезопасная триангуляция heightfield по сырым высотам с шагом `sampleStride` (пригодна для фоновой сборки NavMesh).
- `GCK_ENGINE_API void AddBox(Vec3 center, Vec3 halfExtents, Quat rotation = QuatIdentity())` — добавляет ориентированный бокс в геометрию запекания.
- `GCK_ENGINE_API void AddMesh(std::span<const Vec3> vertices, std::span<const std::uint32_t> indices, const Mat4& worldTransform = Mat4Identity())` — добавляет индексированный меш с мировой матрицей.
- `GCK_ENGINE_API void Clear() noexcept` — очищает накопленные вершины и индексы.
- `std::span<const float> Vertices() const noexcept`, `std::span<const int> Indices() const noexcept`, `bool Empty() const noexcept`.

### Класс `NavMesh`

- `GCK_ENGINE_API static std::unique_ptr<NavMesh> Build(const NavMeshGeometry& geometry, const NavMeshBuildSettings& settings = {})` — запекает тайловый `dtNavMesh` + `dtTileCache` + `dtCrowd` из накопленной геометрии.
- `GCK_ENGINE_API ~NavMesh()` — деструктор.
- `GCK_ENGINE_API NavObstacleId AddBoxObstacle(Vec3 center, Vec3 halfExtents, float yawRadians)` — добавляет динамическое ориентированное препятствие в `DetourTileCache`.
- `GCK_ENGINE_API void RemoveObstacle(NavObstacleId id)` — удаляет динамическое препятствие.
- `GCK_ENGINE_API NavAgentId AddAgent(const NavAgentDesc& desc)` — регистрирует агента `DetourCrowd` и возвращает стабильный `NavAgentId`.
- `GCK_ENGINE_API void RemoveAgent(NavAgentId id) noexcept` — удаляет агента.
- `GCK_ENGINE_API void SetAgentActive(NavAgentId id, bool active, Vec3 teleportPosition = {}) noexcept` — деактивирует агента или переактивирует/телепортирует его в новую позицию.
- `GCK_ENGINE_API void SyncAgentPosition(NavAgentId id, Vec3 position, bool resetVelocity = false) noexcept` — синхронизирует позицию активного агента `DetourCrowd` без удаления из RVO (при необходимости сбрасывая скорость, чтобы остановленные враги оставались препятствиями).
- `GCK_ENGINE_API void SetAgentTarget(NavAgentId id, Vec3 targetPosition) noexcept` — задаёт целевую точку движения агенту, выбирая кратчайший беспетлевой коридор по прямой видимости или боковому обходу препятствий без лишних круговых петель.
- `GCK_ENGINE_API void StopAgent(NavAgentId id) noexcept` — сбрасывает текущую цель движения агента и обнуляет его векторы скорости.
- `GCK_ENGINE_API void SetAgentMaxSpeed(NavAgentId id, float maxSpeed) noexcept` — обновляет максимальную скорость агента.
- `GCK_ENGINE_API NavAgentState GetAgentState(NavAgentId id) const noexcept` — возвращает текущую позицию, скорость и флаги активности агента.
- `GCK_ENGINE_API void Update(float dt)` — обновляет пересборку тайлов `DetourTileCache` (до 4 шагов за кадр) и симулирует `DetourCrowd`.
- `GCK_ENGINE_API std::size_t FindPath(Vec3 start, Vec3 end, std::span<Vec3> outWaypoints) const noexcept` — строит сглажённый путь в буфер вызывающей стороны без аллокаций.
- `GCK_ENGINE_API std::optional<Vec3> FindNearestPoint(Vec3 position, Vec3 searchExtents = {4.0f, 8.0f, 4.0f}) const noexcept` — проецирует точку на ближайший полигон NavMesh.
- `GCK_ENGINE_API std::uint32_t TileCount() const noexcept` / `GCK_ENGINE_API std::uint32_t ActiveObstacleCount() const noexcept` — число построенных тайлов и активных динамических препятствий.

---

## `src/engine/mid/Navigation.cpp`

**Назначение:** Реализация `NavMeshGeometry` и `NavMesh` поверх `Recast`, `Detour`, `DetourTileCache` и `DetourCrowd`: пространственное распределение треугольников по тайлам при запекании, линейный арена-аллокатор тайлов без аллокаций в кадре, поколенческие агенты, потокобезопасный пул `dtNavMeshQuery` и O(N) RVO-обход препятствий.  
**Пространство имён:** `gck`

### Ключевые внутренние функции и вспомогательные сущности

- `(anon) struct LinearTileCacheAlloc final : dtTileCacheAlloc` — переиспользуемый линейный буфер памяти для `DetourTileCache` с UB-безопасной проверкой принадлежности указателя через `std::less<>`.
- `(anon) struct PassthroughCompressor final : dtTileCacheCompressor` — копирующий in-memory компрессор слоёв тайлов без внешних зависимостей.
- `(anon) struct DefaultTileCacheMeshProcess final : dtTileCacheMeshProcess` — помечает проходимые полигоны флагом `kWalkableFlag` при сборке тайлов.
- `(anon) dtCrowdAgentParams BuildCrowdParams(const NavAgentDesc& desc) noexcept` — заполнение параметров агента `DetourCrowd` с флагами сглаживания пути и RVO-сепарации.
- `NavMeshGeometry::AddHeightfield` добавляет `origin.y` к высотам и триангулирует по диагонали `(0,0)-(1,1)`; `NavMeshGeometry::AddMesh` проверяет границы индексов и инвертирует обход вершин при отрицательном определителе матрицы трансформации.
- `NavMesh::Impl` — хранит RAII-обёртки `dtNavMesh`, `dtNavMeshQuery`, `dtTileCache`, `dtCrowd`, поколенческие слоты агентов (`ResolveAgent`), множество `activeObstacles`, защищённый мьютексом пул `queryPool` для потокобезопасных `FindPath`/`FindNearestPoint`, а также стек/таблицу O(N)-схлопывания петель коридора в `SetAgentTarget` без аллокаций на горячем пути (в `NavMesh::Build` проверяет 14-битный лимит тайлов и согласует `walkableClimb` с `agentMaxSlopeDegrees`).

---

## `src/engine/mid/Physics.hpp`

**Назначение:** RAII-обёртка над Jolt Physics (PIMPL скрывает заголовки Jolt): твёрдые тела (`Box`/`Sphere`/`HeightField`), `Raycast`, виртуальный контроллер персонажа `PhysicsCharacter`, колёсный транспорт `PhysicsVehicle` и сочленённые физические рэгдоллы `PhysicsRagdoll`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `MotionType` (`Static`, `Kinematic`, `Dynamic`), `ColliderLayer` (`Default`, `Sensor`, `CharacterOnly`, `Ragdoll`), `BodyId` (`Invalid = 0xFFFFFFFFu`, `IsValid()`).
- `RigidBody` — расширение `Object3D` (`bodyId`, `motionType`, `colliderOffset`, `syncTransform`).
- Описания коллайдеров и запросов: `BoxColliderDesc` (с полем `ColliderLayer layer`), `SphereColliderDesc` (с полем `ColliderLayer layer`), `ConvexHullColliderDesc` (выпуклая оболочка по набору точек `points`, опциональный `maxConvexRadius`), `HeightFieldColliderDesc`, `RaycastHit`.
- Персонаж: `CharacterGroundState` (`OnGround`, `OnSteepGround`, `InAir`), `CharacterPhysicsDesc` (с флагом `allowClimbDynamicBodies` и `dynamicStandableMinMass`), `CharacterPhysicsState`, `PhysicsCharacter`.
- Транспорт: `VehicleDesc` (чистая физическая модель шасси/подвески/шин без аркадных помощников), `VehicleWheelContact`, `VehicleCollisionImpact`, `VehicleTelemetry`, `PhysicsVehicle`.
- Рэгдолл: `RagdollJointType` (`SwingTwist`, `Hinge`), `RagdollPartDesc` (поддерживает асимметричные конусы `parentTwistAxis`/`parentPlaneAxis` и шарнирные пределы `hingeMinRadians`/`hingeMaxRadians`), `RagdollDesc`, `PhysicsRagdoll`.
- Настройки и мир: `PhysicsSettings`, `Physics`.

### Класс `PhysicsCharacter`

- `GCK_ENGINE_API ~PhysicsCharacter()` — деструктор (освобождает `JPH::CharacterVirtual`).
- `GCK_ENGINE_API CharacterPhysicsState State() const noexcept` — возвращает позицию стоп, скорость, состояние/нормаль/скорость опоры и флаг приседа.
- `GCK_ENGINE_API Vec3 InterpolatedPosition(float alpha) const noexcept` — линейно интерполирует позицию между предыдущим и текущим фиксированным шагом.
- `GCK_ENGINE_API Vec3 CancelVelocityTowardsSteepSlopes(Vec3 desiredVelocity) const noexcept` — обнуляет компоненту скорости, направленную вверх по слишком крутому склону.
- `GCK_ENGINE_API void Update(Vec3 desiredVelocity, float deltaTime)` — продвигает `CharacterVirtual::ExtendedUpdate` с учётом ступенек и прилипания к полу.
- `GCK_ENGINE_API bool SetCrouched(bool crouched)` — переключает капсулу стоя/сидя; при вставании проверяет свободное место над головой и возвращает `false`, если мешает потолок.
- `GCK_ENGINE_API void Teleport(Vec3 feetPosition)` — мгновенно перемещает персонажа, сбрасывает скорость и обновляет контакты.

### Класс `PhysicsVehicle`

Порядок колёс: `0 = Front-Left`, `1 = Front-Right`, `2 = Rear-Left`, `3 = Rear-Right`.

- `GCK_ENGINE_API ~PhysicsVehicle()` — удаляет `VehicleConstraint`, step-listener и тело из `PhysicsSystem`.
- `GCK_ENGINE_API void SetDriverInput(float forward, float right, float brake, float handBrake)` — передаёт газ, руль, тормоз и ручник в контроллер (пробуждает спящее авто только при газе или рулении).
- `GCK_ENGINE_API Transform3D InterpolatedChassisTransform(float alpha) const noexcept` — интерполированная мировая трансформация шасси.
- `GCK_ENGINE_API Transform3D InterpolatedWheelTransform(std::size_t wheelIndex, float alpha) const noexcept` — интерполированная мировая трансформация колеса (`0..3`).
- `GCK_ENGINE_API VehicleTelemetry Telemetry() const noexcept` — возвращает позицию, вращение, скорость (м/с и км/ч), текущую передачу, обороты двигателя и флаг касания земли.
- `GCK_ENGINE_API VehicleWheelContact WheelContact(std::size_t wheelIndex) const noexcept` — возвращает контакт, проскальзывания, сжатие подвески и силу опоры для колеса.
- `GCK_ENGINE_API std::optional<VehicleCollisionImpact> ConsumeCollisionImpact() noexcept` — потокобезопасно забирает сильнейшее зафиксированное столкновение кузова с предыдущего чтения.
- `GCK_ENGINE_API BodyId ChassisBodyId() const noexcept` — возвращает `BodyId` шасси (для игнорирования в `Raycast`).
- `GCK_ENGINE_API void Teleport(Vec3 position, Quat rotation = QuatIdentity())` — перемещает авто, сбрасывает скорости, обороты, трансмиссию и warm-start.

### Класс `PhysicsRagdoll`

- `GCK_ENGINE_API ~PhysicsRagdoll()` — деструктор (при активности снимает рэгдолл с `PhysicsSystem` до уничтожения тел и ограничений).
- `GCK_ENGINE_API void Activate(std::span<const Transform3D> initialPartWorldTransforms, Vec3 initialLinearVelocity = {})` — размещает капсулы рэгдолла в стартовой позе, сбрасывает warm-start ограничений и включает симуляцию.
- `GCK_ENGINE_API void Deactivate()` — снимает тела и ограничения рэгдолла из `PhysicsSystem` без освобождения настроек (для респавна).
- `GCK_ENGINE_API bool IsActive() const noexcept` / `GCK_ENGINE_API std::size_t PartCount() const noexcept` — состояние активности и число звеньев.
- `GCK_ENGINE_API void AddImpulse(Vec3 impulse)` / `GCK_ENGINE_API void AddPartImpulse(std::size_t partIndex, Vec3 impulse, Vec3 worldPoint)` / `GCK_ENGINE_API void AddImpulseAtWorldPoint(Vec3 impulse, Vec3 worldPoint)` — прикладывает импульс ко всему рэгдоллу, к конкретной части или к ближайшей к точке попадания кости с частичным распределением по телу.
- `GCK_ENGINE_API void ReadPartWorldTransforms(std::span<Transform3D> outTransforms, float alpha = 1.0f) const noexcept` / `GCK_ENGINE_API Vec3 RootPosition(float alpha = 1.0f) const noexcept` — читает интерполированные мировые позы звеньев и позицию корня без аллокаций.

### Класс `Physics`

- `GCK_ENGINE_API static std::unique_ptr<Physics> Create(const PhysicsSettings& settings = {})` — инициализирует Jolt `PhysicsSystem`, временный аллокатор и общий `JobSystem` (если передан).
- `GCK_ENGINE_API ~Physics()` — деструктор.
- `GCK_ENGINE_API BodyId AddBox(Object3D& object, const BoxColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddSphere(Object3D& object, const SphereColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddConvexHull(Object3D& object, const ConvexHullColliderDesc& desc)` — создают `BoxShape` / `SphereShape` / `ConvexHullShape` (с фолбэком на `BoxShape` для слишком тонких фрагментов), прикрепляя `RigidBody` к `object`.
- `GCK_ENGINE_API BodyId AddBox(const Transform3D& transform, const BoxColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddSphere(const Transform3D& transform, const SphereColliderDesc& desc)` / `GCK_ENGINE_API BodyId AddConvexHull(const Transform3D& transform, const ConvexHullColliderDesc& desc)` — ECS-совместимые перегрузки без `Object3D`.
- `GCK_ENGINE_API BodyId AddHeightField(const HeightFieldColliderDesc& desc)` — создаёт статический коллайдер `HeightFieldShape` для сетки `N × N`.
- `GCK_ENGINE_API void RemoveBody(BodyId id)` и `GCK_ENGINE_API void RemoveBody(Object3D& object)` — удаляет и уничтожает тело (вторая перегрузка также снимает `RigidBody` с `object`).
- `GCK_ENGINE_API void SetBodyTransform(BodyId id, Vec3 position, Quat rotation, Vec3 linearVelocity = {}, Vec3 angularVelocity = {})` — устанавливает позицию, ориентацию, скорости и синхронизирует снимок интерполяции.
- `GCK_ENGINE_API bool TryGetBodyVelocity(BodyId id, Vec3& outLinearVelocity, Vec3& outAngularVelocity) const noexcept` — читает текущую линейную и угловую скорость тела под read-lock.
- `GCK_ENGINE_API void ActivateBodiesInBounds(Vec3 boundsMin, Vec3 boundsMax)` — пробуждает спящие тела (слои `NonMoving`/`Moving`) внутри заданного AABB.
- `GCK_ENGINE_API void AddImpulse(BodyId id, Vec3 impulse)` / `GCK_ENGINE_API void AddImpulseAtPoint(BodyId id, Vec3 impulse, Vec3 worldPoint)` — прикладывает импульс к телу (в центр масс или в точку).
- `GCK_ENGINE_API std::optional<RaycastHit> Raycast(Vec3 origin, Vec3 direction, float maxDistance, BodyId ignoreBody = {}, bool hitSensors = true) const noexcept` — выполняет луч-запрос в узкой фазе Jolt с опциональным исключением одного тела и фильтрацией сенсорных хитбоксов (`hitSensors`).
- `GCK_ENGINE_API std::unique_ptr<PhysicsCharacter> CreateCharacter(const CharacterPhysicsDesc& desc)` — создаёт виртуальный коллайдер персонажа.
- `GCK_ENGINE_API std::unique_ptr<PhysicsVehicle> CreateVehicle(const VehicleDesc& desc)` — создаёт колёсный автомобиль с 4-колёсным `WheeledVehicleController`.
- `GCK_ENGINE_API std::unique_ptr<PhysicsRagdoll> CreateRagdoll(const RagdollDesc& desc)` — создаёт неактивный сочленённый `PhysicsRagdoll` со звеньями `SwingTwistConstraint` и/или `HingeConstraint` и стабилизацией масс/инерций.
- `GCK_ENGINE_API void OptimizeBroadPhase()` — оптимизирует дерево broad-phase после массового добавления статических тел.
- `GCK_ENGINE_API void Step(float deltaTime, const std::function<void(float)>& onFixedStep = {})` — выполняет фиксированные шаги физического симулятора с колбэком `onFixedStep` на каждом шаге и сохранением снимков для интерполяции.
- `GCK_ENGINE_API float InterpolationAlpha() const noexcept` — возвращает долю оставшегося в аккумуляторе времени `[0, 1]`.
- `GCK_ENGINE_API bool TryGetInterpolatedTransform(BodyId id, Vec3& outPosition, Quat& outRotation) const noexcept` — читает интерполированную мировую позу тела по `BodyId` без `Object3D` (используется `PhysicsSyncSystem`).
- `GCK_ENGINE_API void SyncToObjects(std::span<Object3D> objects) const noexcept` — записывает интерполированные позы твёрдых тел в `Object3D::transform`.
- `GCK_ENGINE_API std::uint32_t BodyCount() const noexcept` / `GCK_ENGINE_API std::uint32_t ActiveBodyCount() const noexcept` — общее число тел и число активных тел.
- `#ifndef NDEBUG`: `DebugColliderShape` (`Box`/`Sphere`/`Capsule`/`WireSegment`), `GCK_ENGINE_API void CollectDebugColliders(std::vector<DebugColliderShape>& outShapes, Vec3 cameraPos, float maxDistance = 120.0f) const` (распаковывает Jolt-формы включая рёбра `ConvexHullShape`, составные коллайдеры, heightfield вокруг камеры и капсулы `PhysicsCharacter`) и `GCK_ENGINE_API static const Physics* ActiveDebugInstance() noexcept`.

---

## `src/engine/mid/PhysicsInternal.hpp`

**Назначение:** Общий внутренний заголовок подсистемы физики: слои/фильтры Jolt (`ObjectLayers`, `BroadPhaseLayers`), адаптер `JoltJobSystemAdapter` (поверх `gck::JobSystem` без strict-aliasing нарушений), отслеживание динамических снимков (`DynamicBodySnapshot`), lock-free список затронутых сферических тел (`groundedDirtyIndices`/`groundedDirtyCount`, `MarkSphereGrounded`/`ClearSphereGroundedFlags`), а также определения `Physics::Impl`, `PhysicsCharacter::Impl`, `PhysicsVehicle::Impl` и `PhysicsRagdoll::Impl`.  
**Пространство имён:** `gck::detail_phys`, `gck`

---

## `src/engine/mid/Physics.cpp`

**Назначение:** Реализация ядра `Physics` поверх Jolt Physics v5.7.0 (`JoltRuntimeLease`, `TempAllocatorImplWithMallocFallback`, твёрдые тела `Box`/`Sphere`/`ConvexHull`/`HeightField` с проверкой `BodyId` и повёрнутым `colliderOffset`, проверка `EPhysicsUpdateError`, контакты шасси/сфер с O(K)-сбросом только затронутых `sphereGroundedFlags` через `MarkSphereGrounded`/`ClearSphereGroundedFlags`, raycast, чтение скоростей/пробуждение тел в AABB и интерполяция активных тел без обновления спящих). При `GCK_ENABLE_MCP` `Physics::Step` инструментирован легковесным `detail_mcp::ScopedPhysicsCpuTimer` для учёта времени физики в `profile_frames`.  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsCharacter.cpp`

**Назначение:** Реализация виртуального контроллера персонажа `PhysicsCharacter` поверх `JPH::CharacterVirtual` (`CharacterContactListenerImpl`, `OnContactSolve` с запретом восхождения на динамические тела при `!allowClimbDynamicBodies` и поддержкой ходьбы сверху по тяжёлым динамическим объектам с массой `>= dynamicStandableMinMass`, обновление с учётом `CharacterPhysicsDesc::mass`, присед, телепорт и интерполяция позиции).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsVehicle.cpp`

**Назначение:** Реализация физической 4-колёсной модели транспорта `PhysicsVehicle` поверх Jolt `WheeledVehicleController` и `SlopeFilteredWheelTester` (честная симуляция подвески, дифференциала и трения шин без аркадных оверрайдов).  
**Пространство имён:** `gck`

---

## `src/engine/mid/PhysicsRagdoll.cpp`

**Назначение:** Реализация сочленённых рэгдоллов `PhysicsRagdoll` поверх `JPH::Ragdoll` (`SwingTwist`/`Hinge` ограничения, стабилизация масс/инерций, импульсы и zero-allocation интерполяция поз).  
**Пространство имён:** `gck`

---

## `src/engine/mid/Terrain.hpp`

**Назначение:** Чанковый террейн со ступенчатыми LOD-сетками, сшивкой границ и физическим `HeightFieldShape`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:** `TerrainDesc`, `PreparedTerrain`, `Terrain`.

### Класс `Terrain`

- `GCK_ENGINE_API static PreparedTerrain PrepareCpu(TerrainDesc desc)` — потокобезопасная подготовка нормалей и всех чанковых LOD-мешей на CPU (`PreparedTerrain::SetMaterial(...)` позволяет задать материал позже перед созданием `Terrain`).
- `Terrain() = default`, `GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects, TerrainDesc desc)` и перегрузка `GCK_ENGINE_API Terrain(SceneRenderer3D& renderer, Physics& physics, std::vector<Object3D>& objects, PreparedTerrain&& prepared)` — создают статический коллайдер `HeightFieldShape`, регистрируют чанковые меши (синхронно через `PrepareCpu` или из готового `PreparedTerrain`) и добавляют `Object3D` с расширением `Shadow` в `objects`.
- `GCK_ENGINE_API ~Terrain()`, `Terrain(Terrain&&) noexcept`, `Terrain& operator=(Terrain&&) noexcept` — RAII-управление мешами и физическим телом.
- `GCK_ENGINE_API float SampleHeight(float worldX, float worldZ) const noexcept` — точная интерполяция высоты в точке мира с диагональю треугольников, согласованной с Jolt `HeightFieldShape`.
- `GCK_ENGINE_API Vec3 SampleNormal(float worldX, float worldZ) const noexcept` — точная нормаль треугольника террейна в мировых координатах `(worldX, worldZ)`.
- `std::uint32_t Resolution() const noexcept`, `float WorldSizeX() const noexcept`, `float WorldSizeZ() const noexcept`, `Vec3 Origin() const noexcept`, `std::span<const float> Heights() const noexcept`, `BodyId ColliderBody() const noexcept`, `std::span<const MeshHandle> ChunkMeshes() const noexcept` — геттеры параметров террейна, коллайдера и зарегистрированных чанковых мешей.

---

## `src/engine/mid/Terrain.cpp`

**Назначение:** Реализация чанкового `Terrain` (бесшовные 2:1 transition rings между уровнями LOD, согласованная с Jolt диагональ триангуляции).  
**Пространство имён:** `gck`

### Ключевые внутренние функции

- `(anon) Vec4 ComputeTerrainTangent(...) noexcept` и `std::vector<Vec3> ComputeGridNormals(...)` — расчёт нормалей центральными разностями и тангентов по сетке высот.
- `(anon) void AppendTransitionRing(...)`, `std::vector<std::uint32_t> BuildChunkIndicesForStep(...)`, `TerrainChunkMeshData BuildChunkMeshWithLods(...)` — построение индексных буферов (с кешированием по `(quadsX, quadsZ)` в `PrepareCpu`) для шагов 1, 2 и 4 с кольцами переходов и смещением вершин на `origin.y`.
- `(anon) TerrainCellSample SampleTerrainCell(...) noexcept` — выборка 4 вершин ячейки с проверкой `std::isfinite` и `origin.y` в `SampleHeight`.
- `Terrain::PrepareCpu`, `Terrain::BuildFromPrepared` (с откатом `outObjects` и `ReleaseResources()` при исключении), `void Terrain::ReleaseResources() noexcept`.
