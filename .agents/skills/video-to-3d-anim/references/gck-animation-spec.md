# GameCreationKit 3D Animation Specification

Reference for how `GameCreationKit` (`src/engine/mid/Model3D.cpp`, `Animation.cpp`,
`SkinningPass3D.cpp`) imports and evaluates glTF 2.0 (`.glb`) skeletal animations.

## 1. Coordinate System & Units

- **Handedness**: Right-handed (`+X` right, `+Y` up, `-Z` forward), identical to glTF 2.0.
- **Units**: Meters (`1.0 = 1 m`). For first-person viewmodels, check runtime scale (e.g. `FirstPersonPistol.cpp` uses `kViewmodelScale = 0.52f`).
- **Quaternions**: `[x, y, z, w]` unit quaternions.
- **Rotations**: Positive angles follow the right-hand rule around each axis:
  - `+X` pitch: tilts nose (`-Z` forward) **up** toward `+Y` (e.g. pistol recoil kick is `+12.5°` around `+X`).
  - `-X` pitch: tilts nose (`-Z` forward) **down** toward `-Y`.
  - `+Y` yaw: turns counter-clockwise when viewed from above (`-Z` rotates toward `-X` left).
  - `+Z` roll: tilts counter-clockwise facing `-Z` (`+X` rotates toward `+Y`).

## 2. How `Model3D::Load()` Imports glTF Animations

1. **Skin required**: `ImportGltfSkeletonsAndAnimations()` exits early if `data.skins_count == 0`. Every animated `.glb` must have at least one `skin` with `JOINTS_0` and `WEIGHTS_0` mesh attributes.
2. **Ancestor nodes included**: The engine collects every node in `skin.joints` plus `skin.skeleton` and their parent chain up to root. Animation channels targeting any of those nodes are imported; channels targeting unrelated nodes are ignored.
3. **Linear sampling in `ozz-animation`**:
   - `cgltf` reads keyframes and compiles them into `ozz::animation::Animation`.
   - `ozz` interpolates linearly (LERP for translation/scale, NLerp for rotation) between consecutive keys.
   - Because `CUBICSPLINE` tangents are not preserved by `ozz` runtime sampling, **always bake non-linear easing curves at 30–60 FPS as `LINEAR` samplers** (which `glb_tool.py bake` does automatically).
4. **Rest-pose channel seeding**: Any un-animated channel (T, R, or S) on a joint is automatically seeded with that joint's rest pose in `AnimationClipAsset::CreateFromRaw()`.
5. **Clip duration**: Computed as `max(maxTime, 1e-4f)` across all imported channels. Always include keyframes spanning `[0.0, duration]`.
6. **Optimization flag**: `ModelLoadOptions::optimizeAnimations` runs `ozz::animation::offline::AnimationOptimizer`. For snappy micro-motions (like FPS viewmodel slides/triggers), `FirstPersonPistol.cpp` sets `.optimizeAnimations = false` to preserve crisp high-frequency keys.

## 3. Wiring Clips & Events in C++ (`Game.dll`)

```cpp
// Load rigged .glb with embedded animation clips
model_ = Model3D::Load(renderer, "models/weapons/WastelandPistolViewmodel.glb", ModelLoadOptions{
    .optimizeMeshes = true,
    .optimizeAnimations = false,
});

// Create per-instance Animator and look up clips by exact glTF animation name
animator_ = std::make_unique<Animator>(model_.CreateAnimator(0));
auto clipInspect = model_.FindAnimation("Inspect");

// Attach gameplay/audio events (printed automatically by `glb_tool.py bake`)
if (clipInspect) {
    clipInspect->AddEvent(0.45f, "MagOut");
    clipInspect->AddEvent(1.20f, "MagIn");
}

// Play with cross-fade
animator_->Play(clipInspect, /*fadeSeconds=*/0.12f, /*loop=*/false, /*speed=*/1.0f);

// Per frame: advance & bind skinning palette to Object3D instances
std::vector<FiredAnimationEvent> events;
animator_->Update(dt, &events);
model_.BindAnimator(objects, firstObjectIndex, *animator_, /*skinIndex=*/0, /*boundsPadding=*/0.5f);
```

## 4. Existing Rig Reference: `WastelandPistolViewmodel.glb`

Joint hierarchy (10 joints):
- `Root` (0) → `ReloadPivot` (1)
  - `PistolRoot` (2)
    - `Slide` (3) — blowback along `+Z` (max `0.044 m`)
    - `Magazine` (4) — drops along `-Y` / hides via `scale = 1e-5`
    - `Trigger` (5) — pivot at `(0, -0.010, -0.040)`
    - `Muzzle` (6) — socket at `(0, 0.026, -0.242)`
    - `EjectPort` (7) — socket at `(0.020, 0.036, -0.062)`
  - `RightHand` (8)
  - `LeftHand` (9)

Existing clips: `Idle`, `IdleEmpty`, `Fire`, `FireEmpty`, `Reload`, `ReloadEmpty`, `Equip`.
