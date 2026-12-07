#!/usr/bin/env python3
"""
Blender Headless Model Adapter for GameCreationKit.

Imports an external 3D asset (.glb, .gltf, .obj, .fbx, .stl), cleans geometry,
optionally decimates to a triangle budget, normalizes orientation/scale/pivot
for GameCreationKit (+X right, +Y up, -Z forward after glTF export), ensures
UVs & normals, optionally applies a GameCreationKit PBR/ORM texture set, and
exports a clean binary .glb.

Run via blender_runner.py:
  python .agents/skills/blender-3d-model/scripts/blender_runner.py \
      .agents/skills/blender-3d-model/scripts/adapt_model.py -- \
      input.fbx --out assets/models/props/MyProp.glb --height 1.8 --ground
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import bpy

import gck_blender_lib as gck


def import_any(path: Path) -> None:
    ext = path.suffix.lower()
    if ext in (".glb", ".gltf"):
        bpy.ops.import_scene.gltf(filepath=str(path))
    elif ext == ".fbx":
        bpy.ops.import_scene.fbx(filepath=str(path))
    elif ext == ".obj":
        if hasattr(bpy.ops.wm, "obj_import"):
            bpy.ops.wm.obj_import(filepath=str(path))
        else:
            bpy.ops.import_scene.obj(filepath=str(path))
    elif ext == ".stl":
        if hasattr(bpy.ops.wm, "stl_import"):
            bpy.ops.wm.stl_import(filepath=str(path))
        else:
            bpy.ops.import_mesh.stl(filepath=str(path))
    else:
        raise RuntimeError(f"Unsupported input format '{ext}'. Supported: .glb, .gltf, .fbx, .obj, .stl")


def count_tris(mesh_objs) -> int:
    total = 0
    for obj in mesh_objs:
        for poly in obj.data.polygons:
            total += max(1, len(poly.vertices) - 2)
    return total


def parse_args() -> argparse.Namespace:
    argv = sys.argv
    if "--" in argv:
        argv = argv[argv.index("--") + 1 :]
    else:
        argv = []

    parser = argparse.ArgumentParser(description="Adapt an external 3D model into a GameCreationKit-ready .glb.")
    parser.add_argument("input", help="Input 3D model path (.glb/.gltf/.obj/.fbx/.stl).")
    parser.add_argument("--out", required=True, help="Output .glb path.")
    parser.add_argument("--height", type=float, help="Normalize total Z height (Y in GCK) to this value in meters.")
    parser.add_argument("--max-dim", type=float, help="Normalize largest bounding dimension to this value in meters.")
    parser.add_argument("--rotate-z", type=float, default=0.0, help="Rotate around up axis in degrees so front faces Blender +Y (GCK -Z).")
    parser.add_argument("--ground", action="store_true", help="Place bottom of bounding box at Z=0 (GCK Y=0).")
    parser.add_argument("--no-center", action="store_true", help="Do not center XY bounding box at origin.")
    parser.add_argument("--max-tris", type=int, help="Optional triangle budget; applies Decimate modifier if exceeded.")
    parser.add_argument("--auto-uv", action="store_true", help="Run Smart UV Project on meshes missing UVs (or all if --force-uv).")
    parser.add_argument("--force-uv", action="store_true", help="Force Smart UV Project even if UVs exist.")
    parser.add_argument("--smooth-angle", type=float, default=35.0, help="Auto-smooth shading angle in degrees (default: 35, 0 to skip).")
    parser.add_argument("--texture-set", choices=["Paint", "Metal", "Rubber", "SandDunes", "SandRock"],
                        help="Optionally replace materials with a GameCreationKit Borderlands PBR/ORM texture set.")
    parser.add_argument("--color", help="Optional sRGB base tint as 'r,g,b' (0..1) when using --texture-set.")
    parser.add_argument("--join", action="store_true", help="Join all static meshes into a single mesh object.")
    return parser.parse_args(argv)


def main() -> int:
    args = parse_args()
    in_path = Path(args.input).resolve()
    if not in_path.is_file():
        raise SystemExit(f"Input file not found: {in_path}")

    gck.reset_scene()
    import_any(in_path)

    # Remove imported lights/cameras so only geometry & rigs remain
    for obj in list(bpy.data.objects):
        if obj.type in ("LIGHT", "CAMERA"):
            bpy.data.objects.remove(obj, do_unlink=True)

    mesh_objs = [o for o in bpy.data.objects if o.type == "MESH"]
    has_armature = any(o.type == "ARMATURE" for o in bpy.data.objects)
    if not mesh_objs:
        raise SystemExit("Imported scene contains no mesh objects.")

    if args.join and not has_armature and len(mesh_objs) > 1:
        gck.select_only(mesh_objs)
        bpy.ops.object.join()
        mesh_objs = [o for o in bpy.data.objects if o.type == "MESH"]

    # Normalize only static meshes automatically (armature transforms need careful root handling)
    if not has_armature:
        bounds = gck.normalize_asset(
            mesh_objs,
            target_height=args.height,
            target_max_dim=args.max_dim,
            ground_z=args.ground,
            center_xy=not args.no_center,
            rotate_z_deg=args.rotate_z,
        )
    else:
        bmin, bmax = gck.compute_world_bounds(mesh_objs)
        size = bmax - bmin
        bounds = {
            "min": [round(float(bmin.x), 4), round(float(bmin.y), 4), round(float(bmin.z), 4)],
            "max": [round(float(bmax.x), 4), round(float(bmax.y), 4), round(float(bmax.z), 4)],
            "size": [round(float(size.x), 4), round(float(size.y), 4), round(float(size.z), 4)],
        }

    # Optional decimation to triangle budget
    tris_before = count_tris(mesh_objs)
    if args.max_tris and tris_before > args.max_tris:
        ratio = max(0.05, min(1.0, float(args.max_tris) / float(tris_before)))
        for obj in mesh_objs:
            mod = obj.modifiers.new(name="GCK_Decimate", type="DECIMATE")
            mod.ratio = ratio
            gck.select_only([obj])
            bpy.ops.object.modifier_apply(modifier=mod.name)

    gck.recalculate_normals(mesh_objs)

    if args.smooth_angle > 0.0:
        for obj in mesh_objs:
            gck.set_smooth_by_angle(obj, args.smooth_angle)

    if args.force_uv:
        gck.smart_uv_unwrap(mesh_objs)
    elif args.auto_uv:
        missing_uv = [o for o in mesh_objs if not o.data.uv_layers]
        if missing_uv:
            gck.smart_uv_unwrap(missing_uv)

    if args.texture_set:
        tint = (0.85, 0.85, 0.85)
        if args.color:
            parts = [float(x.strip()) for x in args.color.split(",")]
            if len(parts) == 3:
                tint = (parts[0], parts[1], parts[2])
        mat = gck.create_gck_material(
            name=f"GCK_{args.texture_set}",
            base_color_srgb=tint,
            metallic=0.85 if args.texture_set == "Metal" else (0.35 if args.texture_set == "Paint" else 0.0),
            roughness=0.55 if args.texture_set == "Metal" else (0.65 if args.texture_set == "Paint" else 0.90),
            texture_set=args.texture_set,
        )
        for obj in mesh_objs:
            gck.assign_material(obj, mat)

    out_path = gck.export_gck_glb(args.out)
    tris_after = count_tris(mesh_objs)
    print(f"Adapted {in_path.name} -> {out_path} ({out_path.stat().st_size:,} bytes)")
    print(f"  Meshes: {len(mesh_objs)} | Tris: {tris_before} -> {tris_after} | Rigged: {has_armature}")
    print(f"  Blender bounds (Z-up): min={bounds['min']} max={bounds['max']} size={bounds['size']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
