# Blender `bpy` Modeling Recipes (Blender 3.6 / 4.x / 5.x Safe)

Concise patterns for writing reliable headless Blender Python generators without
hitting removed/deprecated APIs.

## 1. Always Start From `gck_blender_lib`

`blender_runner.py` automatically adds `.agents/skills/blender-3d-model/scripts/`
to `PYTHONPATH`, so every generator script can simply do:

```python
import bpy
import gck_blender_lib as gck

gck.reset_scene()
```

## 2. Version-Safe Pitfalls to Avoid

| Deprecated (Blender 3.x) | Use Instead (3.6 / 4.x / 5.x Safe) |
| --- | --- |
| `mesh.use_auto_smooth = True` (removed in 4.1) | `gck.set_smooth_by_angle(obj, 35.0)` |
| `ShaderNodeMixRGB` (removed in 4.0) | `ShaderNodeMix` with `data_type = "RGBA"` |
| `bsdf.inputs["Emission"]` (renamed in 4.0) | `bsdf.inputs.get("Emission Color") or bsdf.inputs.get("Emission")` |
| `bpy.ops.import_scene.obj` (removed in 4.0) | `bpy.ops.wm.obj_import` (with fallback) |
| `export_scene.gltf(export_colors=...)` | `gck.export_gck_glb(out_path)` (auto-filters supported kwargs) |

## 3. Clean Primitive & Hard-Surface Construction

```python
import math
import bmesh
from mathutils import Vector

# Box with exact dimensions centered at (x, y, z)
def make_box(name, size_xyz, loc=(0, 0, 0), rot_deg=(0, 0, 0), bevel=0.01):
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=loc)
    obj = bpy.context.active_object
    obj.name = name
    obj.scale = size_xyz
    obj.rotation_euler = tuple(math.radians(a) for a in rot_deg)
    gck.apply_transforms([obj], rotation=True, scale=True)
    if bevel > 0.0:
        gck.add_bevel(obj, width=bevel, segments=2)
    return obj

# Cylinder aligned along Z (pass rot_deg=(90, 0, 0) for Y-forward barrel)
def make_cyl(name, radius, depth, verts=24, loc=(0, 0, 0), rot_deg=(0, 0, 0), bevel=0.0):
    bpy.ops.mesh.primitive_cylinder_add(vertices=verts, radius=radius, depth=depth, location=loc)
    obj = bpy.context.active_object
    obj.name = name
    obj.rotation_euler = tuple(math.radians(a) for a in rot_deg)
    gck.apply_transforms([obj], rotation=True, scale=True)
    if bevel > 0.0:
        gck.add_bevel(obj, width=bevel, segments=2)
    return obj
```

## 4. Booleans, Mirrors & Arrays

- **Boolean cutout** (recessed panels, vents, barrel bores):
  ```python
  gck.boolean_op(body, cutter, operation="DIFFERENCE", delete_cutter=True)
  ```
- **Mirror symmetry** (left/right brackets, wheels, armor plates):
  ```python
  mod = obj.modifiers.new("Mirror", "MIRROR")
  mod.use_axis = (True, False, False)
  mod.mirror_object = center_empty  # optional
  gck.select_only([obj])
  bpy.ops.object.modifier_apply(modifier=mod.name)
  ```
- **Finalize every mesh before export**:
  1. `gck.recalculate_normals(parts)`
  2. `gck.set_smooth_by_angle(part, 35.0)`
  3. `gck.smart_uv_unwrap(parts)`
  4. `gck.normalize_asset(parts, ground_z=True, center_xy=True)`
  5. `gck.export_gck_glb(output_path)`
