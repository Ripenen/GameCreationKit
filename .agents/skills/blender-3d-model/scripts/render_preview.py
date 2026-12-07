#!/usr/bin/env python3
"""
Blender Headless 6-View Studio Preview Renderer for GameCreationKit.

Imports a .glb / .obj / .fbx (or renders the currently open .blend scene),
frames it cleanly across 6 views:
  [3/4 FRONT]  [FRONT]  [SIDE RIGHT]
  [BACK]       [TOP]    [WIREFRAME]
burns crisp labels and exact GCK dimensions (W x H x D m, triangles) onto a
single stitched contact-sheet PNG using only Blender's bundled numpy + bpy.

Run via blender_runner.py:
  python .agents/skills/blender-3d-model/scripts/blender_runner.py \
      .agents/skills/blender-3d-model/scripts/render_preview.py -- \
      assets/models/props/MyProp.glb --out scratch/preview.png
"""

from __future__ import annotations

import argparse
import math
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Tuple

import bpy
import numpy as np
from mathutils import Vector

import gck_blender_lib as gck


# Minimal 5x7 bitmap font for crisp zero-dependency HUD labels inside Blender
FONT_5X7: Dict[str, List[str]] = {
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".####", "#....", "#....", "#....", "#....", "#....", ".####"],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".####", "#....", "#....", "#..##", "#...#", "#...#", ".###."],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": [".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "J": ["..###", "...#.", "...#.", "...#.", "#..#.", "#..#.", ".##.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#...#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".####", "#....", "#....", ".###.", "....#", "....#", "####."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#...#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
    "0": [".###.", "#..##", "#.#.#", "#.#.#", "##..#", "#...#", ".###."],
    "1": ["..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "2": [".###.", "#...#", "....#", "..##.", ".#...", "#....", "#####"],
    "3": ["####.", "....#", "....#", ".###.", "....#", "....#", "####."],
    "4": ["#...#", "#...#", "#...#", "#####", "....#", "....#", "....#"],
    "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
    "6": [".###.", "#....", "####.", "#...#", "#...#", "#...#", ".###."],
    "7": ["#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."],
    "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
    "9": [".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."],
    ".": [".....", ".....", ".....", ".....", ".....", "..#..", "..#.."],
    ",": [".....", ".....", ".....", ".....", ".....", "..#..", ".#..."],
    ":": [".....", "..#..", "..#..", ".....", "..#..", "..#..", "....."],
    "-": [".....", ".....", ".....", "#####", ".....", ".....", "....."],
    "/": ["....#", "...#.", "...#.", "..#..", ".#...", ".#...", "#...."],
    "(": ["...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#."],
    ")": [".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..."],
    "|": ["..#..", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "_": [".....", ".....", ".....", ".....", ".....", ".....", "#####"],
    " ": [".....", ".....", ".....", ".....", ".....", ".....", "....."],
}


def draw_text(canvas: np.ndarray, text: str, x: int, y: int, scale: int = 2, color=(0.94, 0.96, 0.98, 1.0)) -> None:
    """Draws crisp bitmap text into an RGBA float32 canvas (top-down row indexing)."""
    H, W, _ = canvas.shape
    cx = x
    for ch in text.upper():
        glyph = FONT_5X7.get(ch, FONT_5X7[" "])
        for row_i, row_str in enumerate(glyph):
            for col_i, bit in enumerate(row_str):
                if bit == "#":
                    y0 = y + row_i * scale
                    x0 = cx + col_i * scale
                    if 0 <= y0 and y0 + scale <= H and 0 <= x0 and x0 + scale <= W:
                        canvas[y0 : y0 + scale, x0 : x0 + scale, :] = color
        cx += 6 * scale


def load_rgba_topdown(png_path: Path) -> np.ndarray:
    img = bpy.data.images.load(str(png_path), check_existing=False)
    w, h = img.size[0], img.size[1]
    arr = np.array(img.pixels[:], dtype=np.float32).reshape((h, w, 4))
    bpy.data.images.remove(img)
    return np.flipud(arr).copy()


def save_rgba_topdown(canvas: np.ndarray, out_path: Path) -> None:
    H, W, _ = canvas.shape
    flipped = np.flipud(np.clip(canvas, 0.0, 1.0))
    img = bpy.data.images.new("GCK_PreviewSheet", width=W, height=H, alpha=True)
    img.pixels.foreach_set(flipped.ravel())
    img.filepath_raw = str(out_path)
    img.file_format = "PNG"
    img.save()
    bpy.data.images.remove(img)


def import_model(path: Path) -> None:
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
        raise RuntimeError(f"Unsupported model extension: {ext}")


def choose_engine(preferred: str) -> str:
    scene = bpy.context.scene
    # Discover available render engine identifiers in this Blender build
    enum_items = [it.identifier for it in scene.render.bl_rna.properties["engine"].enum_items]
    if preferred == "cycles" and "CYCLES" in enum_items:
        return "CYCLES"
    if preferred == "workbench" and "BLENDER_WORKBENCH" in enum_items:
        return "BLENDER_WORKBENCH"
    if preferred == "eevee":
        for cand in ("BLENDER_EEVEE_NEXT", "BLENDER_EEVEE"):
            if cand in enum_items:
                return cand
    # Auto: prefer Cycles CPU (most reliable headless without OpenGL window on Windows), fallback to EEVEE/Workbench
    for cand in ("CYCLES", "BLENDER_EEVEE_NEXT", "BLENDER_EEVEE", "BLENDER_WORKBENCH"):
        if cand in enum_items:
            return cand
    return enum_items[0]


def setup_studio(center: Vector, radius: float, engine: str, samples: int) -> bpy.types.Object:
    scene = bpy.context.scene
    scene.render.engine = engine
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGBA"

    if engine == "CYCLES":
        scene.cycles.device = "CPU"
        scene.cycles.samples = samples
        scene.cycles.use_denoising = False
        scene.cycles.max_bounces = 4
        scene.cycles.diffuse_bounces = 2
        scene.cycles.glossy_bounces = 2
    elif engine in ("BLENDER_EEVEE", "BLENDER_EEVEE_NEXT"):
        if hasattr(scene.eevee, "taa_render_samples"):
            scene.eevee.taa_render_samples = samples

    # Neutral dark studio world with subtle warm ambient bounce
    world = bpy.data.worlds.new("GCK_StudioWorld")
    scene.world = world
    if bpy.app.version < (5, 0, 0):
        world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs[0].default_value = (0.075, 0.082, 0.098, 1.0)
        bg.inputs[1].default_value = 1.0

    # 3-point studio lighting scaled to object radius (key light positioned toward +Y front face)
    def add_area(name: str, offset: Tuple[float, float, float], energy_mul: float, color: Tuple[float, float, float], size_mul: float):
        ldata = bpy.data.lights.new(name=name, type="AREA")
        ldata.energy = energy_mul * (radius * radius)
        ldata.color = color
        ldata.size = radius * size_mul
        lobj = bpy.data.objects.new(name, ldata)
        scene.collection.objects.link(lobj)
        lobj.location = center + Vector(offset) * radius
        direction = (center - lobj.location).normalized()
        lobj.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()

    add_area("KeyLight", (2.2, 2.4, 2.6), 95.0, (1.0, 0.94, 0.86), 1.6)
    add_area("FillLight", (-2.6, 1.6, 1.4), 38.0, (0.76, 0.86, 1.0), 2.2)
    add_area("RimLight", (-0.6, -2.8, 2.2), 65.0, (1.0, 0.90, 0.78), 1.4)

    # Camera
    cam_data = bpy.data.cameras.new("GCK_PreviewCam")
    cam_data.lens = 50.0
    cam_data.clip_start = max(0.001, radius * 0.01)
    cam_data.clip_end = max(100.0, radius * 50.0)
    cam_obj = bpy.data.objects.new("GCK_PreviewCam", cam_data)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj
    return cam_obj


def add_ground_disc(bmin: Vector, center: Vector, radius: float) -> bpy.types.Object:
    bpy.ops.mesh.primitive_circle_add(vertices=48, radius=radius * 2.2, fill_type="NGON",
                                      location=(center.x, center.y, bmin.z - radius * 0.004))
    disc = bpy.context.active_object
    disc.name = "GCK_PreviewFloor"
    mat = bpy.data.materials.new("GCK_PreviewFloorMat")
    if bpy.app.version < (5, 0, 0):
        mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    if bsdf:
        bsdf.inputs["Base Color"].default_value = (0.11, 0.12, 0.14, 1.0)
        bsdf.inputs["Roughness"].default_value = 0.88
    disc.data.materials.append(mat)
    return disc


def place_camera(cam: bpy.types.Object, center: Vector, radius: float, azim_deg: float, elev_deg: float) -> None:
    dist = radius * 2.95
    az = math.radians(azim_deg)
    el = math.radians(elev_deg)
    offset = Vector((
        math.cos(el) * math.sin(az),
        -math.cos(el) * math.cos(az),
        math.sin(el),
    )) * dist
    cam.location = center + offset
    direction = (center - cam.location).normalized()
    up_axis = "Y" if abs(elev_deg) < 88.0 else "Y"
    cam.rotation_euler = direction.to_track_quat("-Z", up_axis).to_euler()


def parse_args() -> argparse.Namespace:
    argv = sys.argv
    if "--" in argv:
        argv = argv[argv.index("--") + 1 :]
    else:
        argv = []

    parser = argparse.ArgumentParser(description="Render 6-view studio contact sheet PNG in Blender.")
    parser.add_argument("input", nargs="?", help="Path to .glb/.obj/.fbx/.stl (omit if launched with --blend).")
    parser.add_argument("--out", required=True, help="Output stitched PNG path.")
    parser.add_argument("--tile-size", type=int, default=420, help="Per-view tile resolution in px (default: 420).")
    parser.add_argument("--engine", choices=["auto", "cycles", "eevee", "workbench"], default="auto",
                        help="Render engine (default: auto -> Cycles CPU).")
    parser.add_argument("--samples", type=int, default=20, help="Render samples per tile (default: 20).")
    parser.add_argument("--facing", default="auto",
                        help="Model forward axis: `auto` (detects from rigged L/R limbs or toes), `+y`/`-z`, `-y`/`+z`, `+x`, `-x`, or yaw degrees.")
    return parser.parse_args(argv)


def main() -> int:
    args = parse_args()
    if args.input:
        gck.reset_scene()
        import_model(Path(args.input).resolve())
        model_label = Path(args.input).name
    else:
        model_label = Path(bpy.data.filepath).name if bpy.data.filepath else "Scene"

    mesh_objs = [o for o in bpy.data.objects if o.type == "MESH"]
    if not mesh_objs:
        raise SystemExit("No mesh objects found to render.")

    total_tris = sum(max(1, len(p.vertices) - 2) for o in mesh_objs for p in o.data.polygons)
    total_verts = sum(len(o.data.vertices) for o in mesh_objs)
    bmin, bmax = gck.compute_world_bounds(mesh_objs)
    size = bmax - bmin
    center = 0.5 * (bmin + bmax)
    radius = max(0.05, float(size.length) * 0.52)

    engine = choose_engine(args.engine)
    cam = setup_studio(center, radius, engine, args.samples)
    floor = add_ground_disc(bmin, center, radius)

    tile = int(args.tile_size)
    scene = bpy.context.scene
    scene.render.resolution_x = tile
    scene.render.resolution_y = tile
    scene.render.resolution_percentage = 100

    # Detect model forward axis automatically for rigged characters/weapons (handles both GCK -Z and standard glTF +Z)
    facing_yaw = 0.0
    f_arg = str(args.facing).strip().lower()
    fixed_map = {"+y": 0.0, "-z": 0.0, "-y": 180.0, "+z": 180.0, "+x": -90.0, "-x": 90.0}
    if f_arg in fixed_map:
        facing_yaw = fixed_map[f_arg]
    elif f_arg != "auto":
        try:
            facing_yaw = float(f_arg)
        except ValueError:
            pass
    else:
        arms = [o for o in bpy.context.scene.objects if o.type == "ARMATURE"]
        if arms:
            arm0 = arms[0]
            bones = arm0.data.bones
            for stem in ("upperarm", "shoulder", "thigh", "upperleg", "hand", "foot"):
                b_l = next((b for b in bones if stem in b.name.lower() and any(t in b.name.lower() for t in ("left", ".l", "_l"))), None)
                b_r = next((b for b in bones if stem in b.name.lower() and any(t in b.name.lower() for t in ("right", ".r", "_r"))), None)
                if b_l and b_r:
                    lr = (arm0.matrix_world @ b_l.head_local) - (arm0.matrix_world @ b_r.head_local)
                    lr.z = 0.0
                    if lr.length > 0.02:
                        fwd = lr.cross(Vector((0.0, 0.0, 1.0)))
                        ang = math.degrees(math.atan2(-fwd.x, fwd.y))
                        snapped = round(ang / 90.0) * 90.0
                        facing_yaw = snapped if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0 else ang
                        break

    # Camera presets rotated automatically by detected facing_yaw
    views = [
        ("3/4 FRONT", 142.0 + facing_yaw, 22.0, False),
        ("FRONT", 180.0 + facing_yaw, 6.0, False),
        ("SIDE RIGHT", 90.0 + facing_yaw, 6.0, False),
        ("BACK", 0.0 + facing_yaw, 12.0, False),
        ("TOP", 180.0 + facing_yaw, 82.0, False),
        ("WIREFRAME", 142.0 + facing_yaw, 22.0, True),
    ]

    tiles: List[Tuple[str, np.ndarray]] = []
    with tempfile.TemporaryDirectory() as tmp:
        for idx, (label, az, el, is_wire) in enumerate(views):
            place_camera(cam, center, radius, az, el)
            out_tile = Path(tmp) / f"tile_{idx}.png"
            scene.render.filepath = str(out_tile)

            wire_clones = []
            if is_wire:
                floor.hide_render = True
                # Overlay crisp wireframe copies for topology inspection
                wire_mat = bpy.data.materials.new("GCK_WireOverlay")
                if bpy.app.version < (5, 0, 0):
                    wire_mat.use_nodes = True
                bsdf = wire_mat.node_tree.nodes.get("Principled BSDF")
                if bsdf:
                    bsdf.inputs["Base Color"].default_value = (0.04, 0.05, 0.06, 1.0)
                    em = bsdf.inputs.get("Emission Color") or bsdf.inputs.get("Emission")
                    if em:
                        em.default_value = (1.0, 0.62, 0.16, 1.0)
                    es = bsdf.inputs.get("Emission Strength")
                    if es:
                        es.default_value = 2.0
                for o in mesh_objs:
                    dup = o.copy()
                    dup.data = o.data.copy()
                    scene.collection.objects.link(dup)
                    mod = dup.modifiers.new("GCK_Wire", type="WIREFRAME")
                    mod.thickness = max(0.0008, radius * 0.0045)
                    mod.use_replace = True
                    dup.data.materials.clear()
                    dup.data.materials.append(wire_mat)
                    wire_clones.append(dup)
            else:
                floor.hide_render = False

            bpy.ops.render.render(write_still=True)
            tiles.append((label, load_rgba_topdown(out_tile)))

            for dup in wire_clones:
                bpy.data.objects.remove(dup, do_unlink=True)

    # Stitch 3x2 contact sheet with header HUD
    cols, rows = 3, 2
    pad = 10
    banner_h = 44
    label_h = 26
    sheet_w = pad + cols * (tile + pad)
    sheet_h = banner_h + pad + rows * (tile + label_h + pad)

    canvas = np.zeros((sheet_h, sheet_w, 4), dtype=np.float32)
    canvas[:, :, :] = (0.075, 0.082, 0.098, 1.0)

    # Top HUD bar (convert Blender size [X, Y_fwd, Z_up] -> GCK [W=X, H=Z, D=Y])
    canvas[:banner_h, :, :] = (0.11, 0.125, 0.15, 1.0)
    header = f"{model_label} | GCK WxHxD: {size.x:.2f}x{size.z:.2f}x{size.y:.2f}M | TRIS: {total_tris} | VERTS: {total_verts}"
    draw_text(canvas, header, x=14, y=15, scale=2)

    for idx, (label, img_arr) in enumerate(tiles):
        r = idx // cols
        c = idx % cols
        x0 = pad + c * (tile + pad)
        y0 = banner_h + pad + r * (tile + label_h + pad)
        canvas[y0 : y0 + label_h, x0 : x0 + tile, :] = (0.13, 0.145, 0.175, 1.0)
        draw_text(canvas, label, x=x0 + 8, y=y0 + 6, scale=2, color=(1.0, 0.78, 0.36, 1.0))
        canvas[y0 + label_h : y0 + label_h + tile, x0 : x0 + tile, :] = img_arr

    out_path = Path(args.out).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    save_rgba_topdown(canvas, out_path)
    print(f"Rendered 6-view Blender preview ({engine}) -> {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
