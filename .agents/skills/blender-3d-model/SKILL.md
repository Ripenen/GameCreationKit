---
name: blender-3d-model
description: >-
  Use this skill when the user wants to create, modify, clean up, rig, or
  preview 3D models (.glb) for GameCreationKit using Blender headless Python
  (bpy) — including stylized hard-surface props, weapons, vehicle parts,
  environment assets, adapting external .fbx/.obj/.glb/.stl meshes, and
  rendering multi-view studio/wireframe previews.
---

# Blender 3D Asset Pipeline for GameCreationKit

Build or adapt production-ready `.glb` 3D assets for GameCreationKit (`cgltf` +
`meshoptimizer` + PBR/ORM + `StylizedCel` outline rendering) using headless
Blender Python scripts and mandatory multi-view visual inspection.

## Prerequisites Check

Check whether Blender is installed and discoverable:

```powershell
python .agents/skills/blender-3d-model/scripts/blender_runner.py --check
```

If Blender is missing, ask the user before installing (or let them run):

```powershell
winget install BlenderFoundation.Blender
```

> **Note:** Even without Blender installed, [inspect_and_preview_glb.py](./scripts/inspect_and_preview_glb.py) works immediately for validating `.glb`/`.obj` files and rendering fast 4-view previews.

---

## Mode 1 — Creating a New 3D Model (Blender `bpy`)

Best suited for **hard-surface props, weapons, vehicle modules, structures, crates, barricades, targets, and stylized environment pieces**.

1. **Review engine conventions** in [gck-asset-spec.md](./references/gck-asset-spec.md) and Blender 4.x/5.x safe idioms in [blender-bpy-recipes.md](./references/blender-bpy-recipes.md):
   - Author in Blender with **`+X` right, `+Y` forward, `+Z` up**, `1 unit = 1 meter`.
   - `gck.export_gck_glb()` automatically exports `export_yup=True`, mapping straight to GameCreationKit **`+X` right, `+Y` up, `-Z` forward**.
   - Keep silhouettes bold with readable bevels (`add_bevel`) so `StylizedOutline` + `StylizedCel` read cleanly in-game.
2. **Write a deterministic generator script** (e.g. `tools/generate_<asset>.py`) importing `gck_blender_lib as gck`. See [wasteland_crate.py](./examples/wasteland_crate.py) as a complete template.
   - Reuse project ORM textures via `gck.create_gck_material(..., texture_set="Paint" | "Metal" | "Rubber" | "SandDunes" | "SandRock")`.
   - Unwrap with `gck.smart_uv_unwrap(...)`, normalize scale & bottom-center pivot with `gck.normalize_asset(..., ground_z=True)`, and optionally bind articulated parts/sockets with `gck.build_rigid_rig(...)`.
3. **Run the generator via Blender headless runner**:
   ```powershell
   python .agents/skills/blender-3d-model/scripts/blender_runner.py tools/generate_<asset>.py -- --out assets/models/<category>/<Name>.glb
   ```

---

## Mode 2 — Adapting an External 3D Model (`.fbx`/`.obj`/`.glb`/`.stl`)

Use [adapt_model.py](./scripts/adapt_model.py) to convert downloaded, sculpted, or AI-generated (Image-to-3D) meshes into clean GameCreationKit `.glb` assets:

```powershell
python .agents/skills/blender-3d-model/scripts/blender_runner.py .agents/skills/blender-3d-model/scripts/adapt_model.py -- <input.fbx> --out assets/models/<category>/<Name>.glb --height 1.8 --ground --auto-uv --max-tris 15000
```

Useful flags:
- `--height <m>` or `--max-dim <m>` — normalize real-world scale in meters.
- `--rotate-z <deg>` — align model front with Blender `+Y` (GCK `-Z`).
- `--ground` — place bottom of AABB at `Z = 0` (GCK `Y = 0`).
- `--max-tris <N>` — apply `Decimate` to stay inside triangle budget.
- `--texture-set Paint|Metal|Rubber` + `--color 0.85,0.45,0.18` — apply GameCreationKit Borderlands PBR/ORM material set.

---

## Mandatory Visual Verification & Iteration Loop

Never ship a generated or adapted model without inspecting it visually!

### 1. Validate `.glb` Geometry, Bounds & Materials

```powershell
python .agents/skills/blender-3d-model/scripts/inspect_and_preview_glb.py assets/models/<category>/<Name>.glb
```

Verify: zero errors, sane meter dimensions (`WxHxD`), non-zero UVs/normals, reasonable triangle budget, and clean material/texture slots.

### 2. Render 6-View Blender Studio + Wireframe Preview

```powershell
python .agents/skills/blender-3d-model/scripts/blender_runner.py .agents/skills/blender-3d-model/scripts/render_preview.py -- assets/models/<category>/<Name>.glb --out scratch/preview_<Name>.png
```

Produces a labeled 3×2 contact sheet (`3/4 FRONT`, `FRONT`, `SIDE RIGHT`, `BACK`, `TOP`, `WIREFRAME`) with exact `WxHxD` meters and triangle count.

*(If Blender is unavailable, pass `--preview scratch/preview_<Name>.png` to `inspect_and_preview_glb.py` for a fast 4-view fallback.)*

### 3. Inspect Preview via `read_file` and Iterate

Open `scratch/preview_<Name>.png` with `read_file` and check:
- Overall proportions, silhouette readability, and ground contact.
- Intersecting/floating parts, flipped faces, pinched shading, or overly dense wireframe.
- Facing direction (`FRONT` view should show the front of the object).

Fix issues in the generator script (or `adapt_model.py` flags), re-export, and re-render until clean.

### 4. Next Step for Animated Assets

If the `.glb` includes an Armature/skin (`gck.build_rigid_rig(...)` or imported skeleton), hand it off to the **`video-to-3d-anim`** skill to author or capture 3D skeletal animations directly into the same `.glb`.
