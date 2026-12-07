#!/usr/bin/env python3
"""
Example GameCreationKit Blender 3D Asset Generator: Wasteland Supply Crate.

Demonstrates the recommended `blender-3d-model` workflow:
  - Stylized hard-surface geometry with chunky bevels & metal straps
  - Reusable GameCreationKit Borderlands PBR/ORM texture sets (`Paint`, `Metal`, `Rubber`)
  - Clean Smart UV unwrap, smooth-by-angle normals, grounded bottom-center pivot
  - Export to GameCreationKit-ready binary .glb (+X right, +Y up, -Z forward)

Run via blender_runner.py:
  python .agents/skills/blender-3d-model/scripts/blender_runner.py \
      .agents/skills/blender-3d-model/examples/wasteland_crate.py -- \
      --out scratch/WastelandSupplyCrate.glb
"""

from __future__ import annotations

import argparse
import math
import sys
from pathlib import Path
from typing import List, Tuple

import bpy

import gck_blender_lib as gck


def make_box(
    name: str,
    size: Tuple[float, float, float],
    loc: Tuple[float, float, float],
    rot_deg: Tuple[float, float, float] = (0.0, 0.0, 0.0),
    bevel: float = 0.008,
) -> bpy.types.Object:
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=loc)
    obj = bpy.context.active_object
    obj.name = name
    obj.scale = size
    obj.rotation_euler = tuple(math.radians(a) for a in rot_deg)
    gck.apply_transforms([obj], rotation=True, scale=True)
    if bevel > 0.0:
        gck.add_bevel(obj, width=bevel, segments=2)
    return obj


def make_cyl(
    name: str,
    radius: float,
    depth: float,
    loc: Tuple[float, float, float],
    rot_deg: Tuple[float, float, float] = (0.0, 0.0, 0.0),
    verts: int = 16,
) -> bpy.types.Object:
    bpy.ops.mesh.primitive_cylinder_add(vertices=verts, radius=radius, depth=depth, location=loc)
    obj = bpy.context.active_object
    obj.name = name
    obj.rotation_euler = tuple(math.radians(a) for a in rot_deg)
    gck.apply_transforms([obj], rotation=True, scale=True)
    return obj


def build_wasteland_crate(out_path: Path) -> None:
    gck.reset_scene()

    # GameCreationKit Borderlands PBR/ORM materials
    mat_paint = gck.create_gck_material(
        "CratePaintOrange", base_color_srgb=(0.86, 0.44, 0.17),
        metallic=0.35, roughness=0.60, texture_set="Paint", normal_scale=0.80,
    )
    mat_metal = gck.create_gck_material(
        "CrateDarkMetal", base_color_srgb=(0.22, 0.24, 0.28),
        metallic=0.88, roughness=0.52, texture_set="Metal", normal_scale=0.85,
    )
    mat_rubber = gck.create_gck_material(
        "CrateRubberBumper", base_color_srgb=(0.14, 0.14, 0.15),
        metallic=0.00, roughness=0.92, texture_set="Rubber", normal_scale=1.05,
    )
    mat_glow = gck.create_gck_material(
        "CrateStatusLed", base_color_srgb=(0.25, 0.96, 0.52),
        metallic=0.0, roughness=0.25, texture_set=None, emissive=2.8,
    )

    W, D, H = 0.92, 0.54, 0.44  # meters (X width, Y forward depth, Z height)
    parts: List[bpy.types.Object] = []

    # 1. Main body with recessed side panels
    body = make_box("CrateBody", (W, D, H * 0.78), (0.0, 0.0, H * 0.39), bevel=0.016)
    for sy in (-1.0, 1.0):
        cutter = make_box("SideRecess", (W * 0.72, 0.05, H * 0.48), (0.0, sy * (D * 0.5), H * 0.39), bevel=0.0)
        gck.boolean_op(body, cutter, operation="DIFFERENCE", delete_cutter=True)
    gck.assign_material(body, mat_paint)
    parts.append(body)

    # 2. Heavy overhanging lid
    lid = make_box("CrateLid", (W + 0.04, D + 0.04, H * 0.24), (0.0, 0.0, H * 0.88), bevel=0.014)
    gck.assign_material(lid, mat_paint)
    parts.append(lid)

    # 3. Structural reinforcement ribs across lid & body
    for sx in (-0.30, 0.0, 0.30):
        strap = make_box(f"MetalStrap_{sx:+.2f}", (0.055, D + 0.055, H + 0.015), (sx, 0.0, H * 0.50), bevel=0.005)
        gck.assign_material(strap, mat_metal)
        parts.append(strap)

    # 4. Corner rubber shock bumpers (8 corners)
    for sx in (-1.0, 1.0):
        for sy in (-1.0, 1.0):
            for sz, z_pos in ((0, 0.045), (1, H - 0.035)):
                bump = make_box(
                    f"CornerBumper_{int(sx)}_{int(sy)}_{sz}",
                    (0.11, 0.11, 0.08),
                    (sx * (W * 0.5 - 0.025), sy * (D * 0.5 - 0.025), z_pos),
                    bevel=0.010,
                )
                gck.assign_material(bump, mat_rubber)
                parts.append(bump)

    # 5. Front heavy latches (+Y front in Blender -> -Z forward in GCK)
    for sx in (-0.18, 0.18):
        latch = make_box(f"Latch_{sx:+.2f}", (0.07, 0.045, 0.13), (sx, D * 0.5 + 0.02, H * 0.74), bevel=0.005)
        gck.assign_material(latch, mat_metal)
        parts.append(latch)

    # 6. Side carry handles
    for sx in (-1.0, 1.0):
        bar = make_cyl(f"HandleBar_{int(sx)}", 0.014, 0.22, (sx * (W * 0.5 + 0.045), 0.0, H * 0.45), rot_deg=(90, 0, 0))
        gck.assign_material(bar, mat_metal)
        parts.append(bar)
        for sy in (-0.09, 0.09):
            post = make_box(f"HandlePost_{int(sx)}_{sy:+.2f}", (0.055, 0.026, 0.032),
                            (sx * (W * 0.5 + 0.02), sy, H * 0.45), bevel=0.003)
            gck.assign_material(post, mat_metal)
            parts.append(post)

    # 7. Small glowing status indicator on front lid
    led = make_box("StatusLed", (0.045, 0.018, 0.018), (0.0, D * 0.5 + 0.024, H * 0.88), bevel=0.002)
    gck.assign_material(led, mat_glow)
    parts.append(led)

    # Finalize: normals, smooth shading, Smart UVs, grounded bottom-center pivot
    gck.recalculate_normals(parts)
    for p in parts:
        gck.set_smooth_by_angle(p, 35.0)
    gck.smart_uv_unwrap(parts, uv_scale=1.5)
    bounds = gck.normalize_asset(parts, ground_z=True, center_xy=True)

    exported = gck.export_gck_glb(out_path)
    print(f"Built WastelandSupplyCrate -> {exported} ({exported.stat().st_size:,} bytes) bounds={bounds}")


def main() -> int:
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description="Generate Wasteland Supply Crate .glb in Blender.")
    parser.add_argument("--out", required=True, help="Output .glb path.")
    args = parser.parse_args(argv)
    build_wasteland_crate(Path(args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
