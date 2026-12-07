# GameCreationKit 3D Asset Specification

Standards for `.glb` models loaded by `Model3D::Load()` (`src/engine/mid/Model3D.cpp`)
and rendered by `SceneRenderer3D` (PBR + `StylizedCel` + `StylizedOutline`).

## 1. Axes, Units & Pivot Mapping

| Space | Right | Up | Forward |
| --- | --- | --- | --- |
| **Blender authoring** | `+X` | `+Z` | `+Y` |
| **GameCreationKit runtime (glTF `export_yup=True`)** | `+X` | `+Y` | `-Z` |

- **Units**: `1.0 = 1 meter`.
  - Props / crates / barrels: `0.5–1.5 m`.
  - Humanoid characters: `~1.75–1.85 m` tall.
  - Vehicles (buggy): `~3.8–4.5 m` long.
- **Pivot / Origin**:
  - Standing props / characters / vehicles: **bottom-center at `(0, 0, 0)`** (`ground_z=True, center_xy=True`).
  - Weapons / rotating turrets / wheels: pivot at the **mechanical grip or hinge axis**.

## 2. Materials & PBR/ORM Packing

`Model3D.cpp` reads glTF 2.0 `pbrMetallicRoughness` + `normalTexture` + `occlusionTexture` + `KHR_materials_emissive_strength`:
- **ORM texture layout**: `R = Ambient Occlusion`, `G = Roughness`, `B = Metallic`.
- When `metallicRoughnessTexture` and `occlusionTexture` reference the same image (wired via `gck.create_gck_material`), `Model3D.cpp` uploads it **once** without repacking overhead.
- **Emissive**: `SceneRenderer3D` multiplies `albedo * scalar emissive` (no separate emissive texture slot). Set `emissive > 0` with solid `base_color_srgb` and `texture_set=None` for glowing lights, sights, or screens.
- **Reusable project texture sets** (under `assets/textures/`):
  - `"Paint"` — painted wasteland metal/panels (`vehicles/Paint_{Albedo,Normal,ORM}.png`)
  - `"Metal"` — raw/gunmetal/steel (`vehicles/Metal_{Albedo,Normal,ORM}.png`)
  - `"Rubber"` — tires, grips, straps, leather (`vehicles/Rubber_{Albedo,Normal,ORM}.png`)
  - `"SandDunes"` / `"SandRock"` — desert terrain surfaces

## 3. Stylized Cel-Shading & Outline Guidelines

GameCreationKit supports a Borderlands-inspired stylized pass (`StylizedCel.hlsl` + `StylizedOutline.hlsli`):
- **Bevel sharp 90° edges** (`width ≈ 0.008–0.025 m`, `segments = 2`) so specular highlights and depth/normal outlines read cleanly instead of aliasing.
- **Separate chunky silhouette parts** (brackets, bolts, rails, ribs, handles) rather than relying purely on flat normal maps.
- **Avoid paper-thin single-sided planes** — give panels real thickness (`Solidify` or extruded boxes) to prevent backface culling artifacts and shadow acne.

## 4. Recommended Triangle Budgets

| Asset Class | Target Triangles | Max Materials / Draw Calls |
| --- | --- | --- |
| Small prop (crate, barrel, sign, target) | `400 – 3,000` | `1 – 3` |
| First-person weapon viewmodel | `3,000 – 15,000` | `2 – 8` |
| Hero vehicle / modular structure | `10,000 – 45,000` | `3 – 8` |
| Humanoid character | `8,000 – 25,000` | `2 – 5` |

## 5. Rigs & Sockets

- Max **4 bone influences per vertex** (`export_all_influences=False` in `export_gck_glb`).
- Name attachment sockets clearly as bones (`Muzzle`, `EjectPort`, `Seat`, `WheelFL`) so C++ code can query them via `SkeletonAsset::FindJoint("...")` + `Animator::GetJointWorldTransform(...)`.
