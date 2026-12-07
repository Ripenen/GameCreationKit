#!/usr/bin/env python3
"""
Synchronized Reference-vs-3D Animation Visual Comparator for GameCreationKit.

Extracts N evenly spaced normalized timestamps (0%..100%) from a reference video
(or image sequence folder) and renders the EXACT matching timestamps of a baked
.glb animation clip in Blender EEVEE, stitching them into:
  - A high-contrast 2-row comparison PNG (Top: Reference, Bottom: 3D Animation)
  - Optionally (--out-video) a synchronized Side-by-Side H.264 .mp4 video!

Zero external video dependencies: uses Blender's built-in FFmpeg/VSE decoder
for reference videos and Pillow on host Python for crisp contact-sheet stitching.

Example:
  python .agents/skills/video-to-3d-anim/scripts/compare_with_ref.py \
      assets/models/weapons/WastelandPistolViewmodel.glb \
      --clip ReloadEmpty --ref reference_reload.mp4 \
      --out scratch/compare_reload.png --view fps --frames 8
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import List, Optional, Tuple

IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".bmp"}


def find_blender(explicit: Optional[str] = None) -> Optional[Path]:
    if explicit:
        p = Path(explicit)
        return p if p.is_file() else None
    env_path = os.environ.get("BLENDER_PATH")
    if env_path:
        p = Path(env_path)
        if p.is_dir():
            p = p / "blender.exe"
        if p.is_file():
            return p
    which = shutil.which("blender")
    if which:
        return Path(which)
    roots = [
        Path(r"C:\Program Files\Blender Foundation"),
        Path(r"C:\Program Files (x86)\Steam\steamapps\common\Blender"),
        Path(r"D:\SteamLibrary\steamapps\common\Blender"),
        Path(r"F:\SteamLibrary\steamapps\common\Blender"),
        Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Blender Foundation",
        Path.home() / "scoop" / "apps" / "blender",
    ]
    found: List[Path] = []
    for r in roots:
        if not r or not r.exists():
            continue
        if (r / "blender.exe").is_file():
            found.append(r / "blender.exe")
        found.extend(p for p in r.glob("*/blender.exe") if p.is_file())
        found.extend(p for p in r.glob("current/blender.exe") if p.is_file())
    if not found:
        return None
    found.sort(key=lambda p: tuple(int(x) for x in re.findall(r"\d+", str(p))) or (0,), reverse=True)
    return found[0]


def parse_args(argv: List[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Build synchronized Reference vs 3D Animation comparison sheet (and optional side-by-side MP4).")
    parser.add_argument("glb", help="Target rigged & animated .glb file.")
    parser.add_argument("--clip", required=True, help="Animation clip name inside .glb.")
    parser.add_argument("--ref", required=True, help="Reference video file (.mp4/.mov/.webm/...) or folder of image frames.")
    parser.add_argument("--out", required=True, help="Output stitched comparison PNG path.")
    parser.add_argument("--out-video", help="Optional output synchronized Side-by-Side H.264 .mp4 path.")
    parser.add_argument("--frames", type=int, default=8, help="Number of synchronized comparison columns (default: 8).")
    parser.add_argument("--ref-start", type=float, default=0.0, help="Reference video segment start in seconds (default: 0).")
    parser.add_argument("--ref-end", type=float, help="Reference video segment end in seconds (default: end of video).")
    parser.add_argument("--view", choices=["three_quarter", "fps", "front", "back", "side", "side_left", "top"],
                        default="three_quarter", help="3D camera preset matching the reference angle (default: three_quarter).")
    parser.add_argument("--facing", default="auto",
                        help="Model forward axis: `auto` (detects from L/R limbs, toes, or muzzle), `+y`/`-z`, `-y`/`+z`, `+x`, `-x`, or yaw degrees.")
    parser.add_argument("--azim", type=float, help="Custom 3D camera azimuth in degrees.")
    parser.add_argument("--elev", type=float, help="Custom 3D camera elevation in degrees.")
    parser.add_argument("--dist-scale", type=float, default=1.0, help="3D camera distance multiplier (default: 1.0).")
    parser.add_argument("--tile-width", type=int, default=320, help="Width of each tile in comparison PNG (default: 320).")
    parser.add_argument("--tile-height", type=int, default=240, help="Height of each tile in comparison PNG (default: 240).")
    parser.add_argument("--video-fps", type=int, default=24, help="FPS for optional --out-video side-by-side MP4 (default: 24).")
    parser.add_argument("--samples", type=int, default=12, help="EEVEE samples per rendered frame (default: 12).")
    parser.add_argument("--blender", help="Optional explicit path to blender.exe.")
    parser.add_argument("--_work-dir", help=argparse.SUPPRESS)
    return parser.parse_args(argv)


# ==============================================================================
# Blender-Side Worker (Extracts Ref Video Frames + Renders 3D Clip + Optional SBS MP4)
# ==============================================================================

def blender_worker() -> int:
    import bpy
    from mathutils import Vector

    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    args = parse_args(argv)
    work = Path(args._work_dir)
    ref_path = Path(args.ref).resolve()
    glb_path = Path(args.glb).resolve()
    n_frames = max(2, int(args.frames))
    tw = max(64, int(args.tile_width) & ~1)
    th = max(64, int(args.tile_height) & ~1)

    meta: dict = {"ref_times": [], "anim_times": [], "ref_duration": 0.0, "anim_duration": 0.0}

    # ------------------------------------------------------------------
    # 1. Extract reference frames from video via Blender VSE (if video file)
    # ------------------------------------------------------------------
    if ref_path.is_file() and ref_path.suffix.lower() not in IMAGE_EXTS:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        mc = bpy.data.movieclips.load(str(ref_path))
        ref_fps = float(mc.fps) if mc.fps > 0 else 30.0
        ref_total_frames = max(1, int(mc.frame_duration))
        ref_w, ref_h = int(mc.size[0]), int(mc.size[1])
        bpy.data.movieclips.remove(mc)

        ref_total_dur = max(1e-3, (ref_total_frames - 1) / ref_fps)
        t0 = max(0.0, float(args.ref_start))
        t1 = ref_total_dur if args.ref_end is None else min(ref_total_dur, float(args.ref_end))
        if t1 <= t0:
            t1 = ref_total_dur
        seg_dur = max(1e-3, t1 - t0)
        meta["ref_duration"] = round(seg_dur, 4)

        sc = bpy.context.scene
        sc.render.fps = max(1, int(round(ref_fps)))
        sc.render.resolution_x = max(64, ref_w & ~1)
        sc.render.resolution_y = max(64, ref_h & ~1)
        sc.render.resolution_percentage = 100
        sc.render.image_settings.file_format = "PNG"
        sc.render.use_sequencer = True
        sc.sequence_editor_create()
        strips = sc.sequence_editor.strips if hasattr(sc.sequence_editor, "strips") else sc.sequence_editor.sequences
        strips.new_movie("RefVideo", str(ref_path), 1, 1)

        for k in range(n_frames):
            frac = k / max(1, n_frames - 1)
            ts = t0 + seg_dur * frac
            f_idx = max(1, min(ref_total_frames, int(round(ts * ref_fps)) + 1))
            sc.frame_set(f_idx)
            sc.render.filepath = str(work / f"ref_{k:03d}.png")
            bpy.ops.render.render(write_still=True)
            meta["ref_times"].append(round(ts - t0, 3))

    # ------------------------------------------------------------------
    # 2. Import GLB & Render Matching 3D EEVEE Frames
    # ------------------------------------------------------------------
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    render_fps = max(1, int(args.video_fps))
    scene.render.fps = render_fps
    scene.render.fps_base = 1.0

    bpy.ops.import_scene.gltf(filepath=str(glb_path))
    actions = list(bpy.data.actions)
    target = next((a for a in actions if a.name == args.clip), None) or next(
        (a for a in actions if a.name.lower() == args.clip.lower()), None
    )
    if target is None:
        raise SystemExit(f"Clip '{args.clip}' not found in {glb_path.name}. Available: {[a.name for a in actions]}")

    scene_objs = list(scene.objects)
    arms = [o for o in scene_objs if o.type == "ARMATURE"]
    anim_targets = arms if arms else [o for o in scene_objs if o.animation_data]

    for o in scene_objs:
        if o.animation_data:
            o.animation_data.use_nla = False
            for tr in list(o.animation_data.nla_tracks):
                o.animation_data.nla_tracks.remove(tr)

    for o in anim_targets:
        if not o.animation_data:
            o.animation_data_create()
        o.animation_data.use_nla = False
        o.animation_data.action = target
        if hasattr(o.animation_data, "action_slot") and hasattr(target, "slots") and len(target.slots) > 0:
            slot = next((s for s in target.slots if s.identifier == f"OB{o.name}"), target.slots[0])
            o.animation_data.action_slot = slot

    f0 = float(target.frame_range[0])
    f1 = max(f0 + 1.0, float(target.frame_range[1]))
    anim_dur = (f1 - f0) / render_fps
    meta["anim_duration"] = round(anim_dur, 4)

    # Compute smart bounds across animation
    mesh_objs = [o for o in scene_objs if o.type == "MESH"]
    deps = bpy.context.evaluated_depsgraph_get()

    def eval_bounds():
        bmin = Vector((1e18, 1e18, 1e18))
        bmax = Vector((-1e18, -1e18, -1e18))
        deps.update()
        for o in mesh_objs:
            ev = o.evaluated_get(deps)
            for corner in ev.bound_box:
                w = ev.matrix_world @ Vector(corner)
                bmin.x, bmin.y, bmin.z = min(bmin.x, w.x), min(bmin.y, w.y), min(bmin.z, w.z)
                bmax.x, bmax.y, bmax.z = max(bmax.x, w.x), max(bmax.y, w.y), max(bmax.z, w.z)
        return bmin, bmax

    scene.frame_set(int(round(f0)))
    rest_min, rest_max = eval_bounds()
    mins, maxs = rest_min.copy(), rest_max.copy()
    for k in range(1, 8):
        scene.frame_set(int(round(f0 + (f1 - f0) * k / 7.0)))
        smin, smax = eval_bounds()
        mins.x, mins.y, mins.z = min(mins.x, smin.x), min(mins.y, smin.y), min(mins.z, smin.z)
        maxs.x, maxs.y, maxs.z = max(maxs.x, smax.x), max(maxs.y, smax.y), max(maxs.z, smax.z)

    if args.view == "fps":
        size = (rest_max - rest_min) * 0.75 + (maxs - mins) * 0.25
        center = (0.5 * (rest_min + rest_max)) * 0.75 + (0.5 * (mins + maxs)) * 0.25
    else:
        size = maxs - mins
        center = 0.5 * (mins + maxs)
    radius = max(0.05, float(size.length) * 0.52)

    # Studio lighting + EEVEE setup
    enum_items = [it.identifier for it in scene.render.bl_rna.properties["engine"].enum_items]
    engine = next((c for c in ("BLENDER_EEVEE_NEXT", "BLENDER_EEVEE", "CYCLES") if c in enum_items), enum_items[0])
    scene.render.engine = engine
    if engine in ("BLENDER_EEVEE", "BLENDER_EEVEE_NEXT") and hasattr(scene.eevee, "taa_render_samples"):
        scene.eevee.taa_render_samples = args.samples
    elif engine == "CYCLES":
        scene.cycles.device = "CPU"
        scene.cycles.samples = args.samples

    world = bpy.data.worlds.new("GCK_CmpWorld")
    scene.world = world
    if bpy.app.version < (5, 0, 0):
        world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs[0].default_value = (0.075, 0.085, 0.105, 1.0)
        bg.inputs[1].default_value = 1.1

    def add_area(name, offset, energy_mul, color, size_mul):
        ld = bpy.data.lights.new(name=name, type="AREA")
        ld.energy = energy_mul * (radius * radius)
        ld.color = color
        ld.size = radius * size_mul
        lo = bpy.data.objects.new(name, ld)
        scene.collection.objects.link(lo)
        lo.location = center + Vector(offset) * radius
        lo.rotation_euler = (center - lo.location).normalized().to_track_quat("-Z", "Y").to_euler()

    add_area("Key", (2.0, -2.2 if args.view == "fps" else 2.2, 2.4), 95.0, (1.0, 0.94, 0.86), 1.6)
    add_area("Fill", (-2.4, -1.5 if args.view == "fps" else 1.6, 1.4), 45.0, (0.76, 0.86, 1.0), 2.2)
    add_area("Rim", (-0.5, 2.5 if args.view == "fps" else -2.5, 2.0), 65.0, (1.0, 0.90, 0.78), 1.4)

    if args.view != "fps":
        bpy.ops.mesh.primitive_circle_add(
            vertices=48, radius=radius * 2.4, fill_type="NGON",
            location=(center.x, center.y, mins.z - radius * 0.005),
        )
        fl = bpy.context.active_object
        fmat = bpy.data.materials.new("GCK_CmpFloorMat")
        if bpy.app.version < (5, 0, 0):
            fmat.use_nodes = True
        bsdf = fmat.node_tree.nodes.get("Principled BSDF")
        if bsdf:
            bsdf.inputs["Base Color"].default_value = (0.11, 0.12, 0.14, 1.0)
            bsdf.inputs["Roughness"].default_value = 0.88
        fl.data.materials.append(fmat)

    def detect_facing_yaw_deg() -> float:
        f_arg = str(args.facing).strip().lower()
        fixed_map = {"+y": 0.0, "-z": 0.0, "-y": 180.0, "+z": 180.0, "+x": -90.0, "-x": 90.0}
        if f_arg in fixed_map:
            return fixed_map[f_arg]
        if f_arg != "auto":
            try:
                return float(f_arg)
            except ValueError:
                pass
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
                        return snapped if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0 else ang
            b_toe = next((b for b in bones if "toe" in b.name.lower()), None)
            b_foot = next((b for b in bones if "foot" in b.name.lower() and "toe" not in b.name.lower()), None)
            if b_toe and b_foot:
                fwd = (arm0.matrix_world @ b_toe.head_local) - (arm0.matrix_world @ b_foot.head_local)
                fwd.z = 0.0
                if fwd.length > 0.02:
                    ang = math.degrees(math.atan2(-fwd.x, fwd.y))
                    snapped = round(ang / 90.0) * 90.0
                    return snapped if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0 else ang
        return 0.0

    facing_yaw = detect_facing_yaw_deg()
    view_presets = {
        "three_quarter": (142.0, 20.0, 2.55, 50.0),
        "fps": (10.0, 14.0, 1.50, 38.0),
        "front": (180.0, 8.0, 2.55, 50.0),
        "back": (0.0, 10.0, 2.55, 50.0),
        "side": (90.0, 8.0, 2.55, 50.0),
        "side_left": (-90.0, 8.0, 2.55, 50.0),
        "top": (180.0, 82.0, 2.75, 50.0),
    }
    az, el, dmul, lens = view_presets[args.view]
    az = az + facing_yaw
    if args.azim is not None:
        az = float(args.azim)
    if args.elev is not None:
        el = float(args.elev)

    cam_d = bpy.data.cameras.new("GCK_CmpCam")
    cam_d.lens = lens
    cam_d.clip_start = max(0.001, radius * 0.01)
    cam_d.clip_end = max(100.0, radius * 50.0)
    cam = bpy.data.objects.new("GCK_CmpCam", cam_d)
    scene.collection.objects.link(cam)
    scene.camera = cam

    dist = radius * dmul * float(args.dist_scale)
    az_r, el_r = math.radians(az), math.radians(el)
    cam.location = center + Vector((
        math.cos(el_r) * math.sin(az_r),
        -math.cos(el_r) * math.cos(az_r),
        math.sin(el_r),
    )) * dist
    cam.rotation_euler = (center - cam.location).normalized().to_track_quat("-Z", "Y").to_euler()

    scene.render.resolution_x = tw
    scene.render.resolution_y = th
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"

    # Render N normalized key frames (supports subframe accuracy via scene.frame_set(int, subframe=...))
    for k in range(n_frames):
        frac = k / max(1, n_frames - 1)
        f_exact = f0 + (f1 - f0) * frac
        f_int = int(math.floor(f_exact))
        sub = max(0.0, min(0.9999, f_exact - f_int))
        scene.frame_set(f_int, subframe=sub)
        scene.render.filepath = str(work / f"anim_{k:03d}.png")
        bpy.ops.render.render(write_still=True)
        meta["anim_times"].append(round(anim_dur * frac, 3))

    # Optional: render full 3D clip to temp MP4 and composite Side-by-Side MP4 in VSE!
    if args.out_video and ref_path.is_file() and ref_path.suffix.lower() not in IMAGE_EXTS:
        anim_mp4 = work / "anim_only.mp4"
        scene.frame_start = int(math.floor(f0))
        scene.frame_end = max(scene.frame_start + 1, int(math.ceil(f1)))
        scene.render.resolution_x = 480
        scene.render.resolution_y = 360
        scene.render.filepath = str(anim_mp4)
        if "media_type" in scene.render.image_settings.bl_rna.properties:
            scene.render.image_settings.media_type = "VIDEO"
        scene.render.image_settings.file_format = "FFMPEG"
        scene.render.ffmpeg.format = "MPEG4"
        scene.render.ffmpeg.codec = "H264"
        scene.render.ffmpeg.constant_rate_factor = "MEDIUM"
        scene.render.ffmpeg.ffmpeg_preset = "REALTIME"
        scene.render.ffmpeg.audio_codec = "NONE"
        bpy.ops.render.render(animation=True)

        # Compose Side-by-Side MP4 (960x360: Left=Ref, Right=3D Anim)
        n_out = max(2, scene.frame_end - scene.frame_start + 1)
        bpy.ops.wm.read_factory_settings(use_empty=True)
        vsc = bpy.context.scene
        vsc.render.fps = render_fps
        vsc.render.resolution_x = 960
        vsc.render.resolution_y = 360
        vsc.render.resolution_percentage = 100
        vsc.frame_start = 1
        vsc.frame_end = n_out
        vsc.render.use_sequencer = True
        vsc.sequence_editor_create()
        strips = vsc.sequence_editor.strips if hasattr(vsc.sequence_editor, "strips") else vsc.sequence_editor.sequences

        s_ref = strips.new_movie("RefSide", str(ref_path), 1, 1)
        s_ref.blend_type = "ALPHA_OVER"
        # Time-sync reference strip to match exact duration of our 3D clip via SPEED effect
        ref_len = max(1, int(getattr(s_ref, "length", getattr(s_ref, "frame_duration", n_out))))
        rw = max(1, s_ref.elements[0].orig_width)
        rh = max(1, s_ref.elements[0].orig_height)
        ref_scale = min(480.0 / rw, 360.0 / rh)
        if abs(ref_len - n_out) > 1:
            try:
                spd = strips.new_effect("RefSpeed", "SPEED", 3, frame_start=1, length=n_out, input1=s_ref)
            except TypeError:
                spd = strips.new_effect("RefSpeed", "SPEED", 3, frame_start=1, frame_end=n_out + 1, input1=s_ref)
            spd.speed_control = "MULTIPLY"
            spd.speed_factor = float(ref_len) / float(n_out)
            spd.blend_type = "ALPHA_OVER"
            spd.transform.scale_x = ref_scale
            spd.transform.scale_y = ref_scale
            spd.transform.offset_x = -240.0
            spd.transform.offset_y = 0.0
            s_ref.mute = True
        else:
            s_ref.transform.scale_x = ref_scale
            s_ref.transform.scale_y = ref_scale
            s_ref.transform.offset_x = -240.0
            s_ref.transform.offset_y = 0.0

        s_anim = strips.new_movie("AnimSide", str(anim_mp4), 2, 1)
        s_anim.blend_type = "ALPHA_OVER"
        s_anim.transform.scale_x = 1.0
        s_anim.transform.scale_y = 1.0
        s_anim.transform.offset_x = 240.0
        s_anim.transform.offset_y = 0.0

        out_vid = Path(args.out_video).resolve()
        out_vid.parent.mkdir(parents=True, exist_ok=True)
        vsc.render.filepath = str(out_vid)
        if "media_type" in vsc.render.image_settings.bl_rna.properties:
            vsc.render.image_settings.media_type = "VIDEO"
        vsc.render.image_settings.file_format = "FFMPEG"
        vsc.render.ffmpeg.format = "MPEG4"
        vsc.render.ffmpeg.codec = "H264"
        vsc.render.ffmpeg.constant_rate_factor = "MEDIUM"
        vsc.render.ffmpeg.ffmpeg_preset = "REALTIME"
        vsc.render.ffmpeg.audio_codec = "NONE"
        vsc.render.use_stamp = True
        vsc.render.use_stamp_frame = True
        vsc.render.use_stamp_time = True
        vsc.render.use_stamp_note = True
        vsc.render.use_stamp_date = False
        vsc.render.use_stamp_render_time = False
        vsc.render.use_stamp_camera = False
        vsc.render.use_stamp_scene = False
        vsc.render.use_stamp_filename = False
        vsc.render.stamp_note_text = f"LEFT: REFERENCE ({ref_path.name})   |   RIGHT: 3D ANIM ({args.clip})"
        vsc.render.stamp_font_size = 15
        bpy.ops.render.render(animation=True)
        meta["out_video"] = str(out_vid)

    (work / "meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    return 0


# ==============================================================================
# Host-Side Orchestration & Crisp 2-Row Contact Sheet Stitching
# ==============================================================================

def load_ref_images_host(ref_path: Path, n_frames: int) -> Tuple[List["Image.Image"], List[float]]:
    from PIL import Image
    if ref_path.is_dir():
        files = sorted(p for p in ref_path.iterdir() if p.is_file() and p.suffix.lower() in IMAGE_EXTS)
        if not files:
            raise SystemExit(f"No images found in reference folder: {ref_path}")
        idxs = [round((len(files) - 1) * k / max(1, n_frames - 1)) for k in range(n_frames)]
        return [Image.open(files[i]).convert("RGB") for i in idxs], [round(i / 30.0, 3) for i in idxs]
    img = Image.open(ref_path).convert("RGB")
    return [img.copy() for _ in range(n_frames)], [0.0] * n_frames


def fit_tile(img, tw: int, th: int):
    from PIL import Image
    w, h = img.size
    scale = min(tw / max(1, w), th / max(1, h))
    nw, nh = max(1, int(round(w * scale))), max(1, int(round(h * scale)))
    resized = img.resize((nw, nh), Image.Resampling.LANCZOS)
    tile = Image.new("RGB", (tw, th), (18, 20, 25))
    tile.paste(resized, ((tw - nw) // 2, (th - nh) // 2))
    return tile


def host_main() -> int:
    from PIL import Image, ImageDraw, ImageFont

    args = parse_args(sys.argv[1:])
    blender_exe = find_blender(args.blender)
    if not blender_exe:
        raise SystemExit("Blender not found. Install with: winget install BlenderFoundation.Blender")

    ref_path = Path(args.ref).resolve()
    glb_path = Path(args.glb).resolve()
    if not ref_path.exists():
        raise SystemExit(f"Reference path not found: {ref_path}")
    if not glb_path.is_file():
        raise SystemExit(f"GLB file not found: {glb_path}")

    n_frames = max(2, int(args.frames))
    tw = max(64, int(args.tile_width) & ~1)
    th = max(64, int(args.tile_height) & ~1)

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        work = Path(tmp)
        cmd = [
            str(blender_exe), "--background", "--factory-startup",
            "--python-exit-code", "1",
            "--python", str(Path(__file__).resolve()),
            "--",
            *sys.argv[1:],
            "--_work-dir", str(work),
        ]
        proc = subprocess.run(cmd)
        if proc.returncode != 0:
            return int(proc.returncode)

        meta = json.loads((work / "meta.json").read_text(encoding="utf-8"))

        # Load reference tiles (either extracted by Blender VSE or from image folder)
        if ref_path.is_dir() or ref_path.suffix.lower() in IMAGE_EXTS:
            ref_imgs, ref_times = load_ref_images_host(ref_path, n_frames)
        else:
            ref_imgs = [Image.open(work / f"ref_{k:03d}.png").convert("RGB") for k in range(n_frames)]
            ref_times = meta.get("ref_times", [0.0] * n_frames)

        anim_imgs = [Image.open(work / f"anim_{k:03d}.png").convert("RGB") for k in range(n_frames)]
        anim_times = meta.get("anim_times", [0.0] * n_frames)

        # Build crisp stacked comparison grid: wrap into pairs of rows (max 4 columns per visual row-pair!)
        cols_per_band = min(4, n_frames)
        n_bands = math.ceil(n_frames / cols_per_band)
        pad = 8
        banner_h = 36
        label_h = 22
        band_h = 2 * (th + label_h) + pad * 2

        sheet_w = pad + cols_per_band * (tw + pad)
        sheet_h = banner_h + pad + n_bands * (band_h + pad)
        sheet = Image.new("RGB", (sheet_w, sheet_h), (16, 18, 22))
        draw = ImageDraw.Draw(sheet)
        font = ImageFont.load_default()

        draw.rectangle([0, 0, sheet_w, banner_h], fill=(26, 30, 38))
        header = (
            f"COMPARE: REF ({ref_path.name}, {meta.get('ref_duration', 0):.2f}s)  vs  "
            f"3D ({glb_path.name} :: {args.clip}, {meta.get('anim_duration', 0):.2f}s, view={args.view})"
        )
        draw.text((10, 12), header, fill=(240, 244, 250), font=font)

        for k in range(n_frames):
            band = k // cols_per_band
            col = k % cols_per_band
            pct = 100.0 * k / max(1, n_frames - 1)
            x0 = pad + col * (tw + pad)
            y_band = banner_h + pad + band * (band_h + pad)

            # Top tile: Reference
            y_ref = y_band
            draw.rectangle([x0, y_ref, x0 + tw, y_ref + label_h], fill=(38, 54, 78))
            draw.text((x0 + 6, y_ref + 5), f"REF   #{k:02d} ({pct:3.0f}%)  t={ref_times[k]:.2f}s", fill=(195, 225, 255), font=font)
            sheet.paste(fit_tile(ref_imgs[k], tw, th), (x0, y_ref + label_h))

            # Bottom tile: 3D Animation
            y_anim = y_band + label_h + th + 4
            draw.rectangle([x0, y_anim, x0 + tw, y_anim + label_h], fill=(34, 64, 48))
            draw.text((x0 + 6, y_anim + 5), f"3D    #{k:02d} ({pct:3.0f}%)  t={anim_times[k]:.2f}s", fill=(185, 250, 210), font=font)
            sheet.paste(fit_tile(anim_imgs[k], tw, th), (x0, y_anim + label_h))

        out_png = Path(args.out).resolve()
        out_png.parent.mkdir(parents=True, exist_ok=True)
        sheet.save(out_png)
        print(f"Saved Reference-vs-3D comparison sheet ({n_frames} synchronized pairs) -> {out_png}")
        if meta.get("out_video"):
            print(f"Saved Side-by-Side MP4 -> {meta['out_video']}")
    return 0


def main() -> int:
    try:
        import bpy  # noqa: F401
        in_blender = True
    except ImportError:
        in_blender = False
    return blender_worker() if in_blender else host_main()


if __name__ == "__main__":
    sys.exit(main())
