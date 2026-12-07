#!/usr/bin/env python3
"""
Blender Headless 3D Animation Video Preview Renderer (.mp4) for GameCreationKit.

Renders an animated .glb clip as a smooth H.264 .mp4 video (EEVEE studio-lit
shaded 3D model + optional timestamp/frame stamp) so both the agent (`read_file`)
and the user can directly watch and evaluate motion timing, easing, arcs, and
skinning before testing in-engine.

Self-launching: run directly with host Python; automatically locates blender.exe
and re-invokes itself inside Blender headlessly.

Example:
  python .agents/skills/video-to-3d-anim/scripts/render_anim_video.py \
      assets/models/weapons/WastelandPistolViewmodel.glb \
      --clip Reload --out scratch/reload_preview.mp4 --view fps --fps 30
"""

from __future__ import annotations

import argparse
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import List, Optional, Tuple


# ==============================================================================
# Host-Side Blender Auto-Discovery & Self-Relaunch
# ==============================================================================

def _version_sort_key(path: Path) -> Tuple[int, ...]:
    nums = [int(x) for x in re.findall(r"\d+", str(path))]
    return tuple(nums) if nums else (0,)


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

    search_roots = [
        Path(r"C:\Program Files\Blender Foundation"),
        Path(r"C:\Program Files (x86)\Steam\steamapps\common\Blender"),
        Path(r"D:\SteamLibrary\steamapps\common\Blender"),
        Path(r"F:\SteamLibrary\steamapps\common\Blender"),
        Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Blender Foundation",
        Path.home() / "scoop" / "apps" / "blender",
    ]
    found: List[Path] = []
    for root in search_roots:
        if not root or not root.exists():
            continue
        direct = root / "blender.exe"
        if direct.is_file():
            found.append(direct)
        for cand in root.glob("*/blender.exe"):
            if cand.is_file():
                found.append(cand)
        for cand in root.glob("current/blender.exe"):
            if cand.is_file():
                found.append(cand)
    if not found:
        return None
    found.sort(key=_version_sort_key, reverse=True)
    return found[0]


def host_relaunch() -> int:
    # Peek at --blender argument if provided
    explicit_blender = None
    argv = sys.argv[1:]
    for i, tok in enumerate(argv):
        if tok == "--blender" and i + 1 < len(argv):
            explicit_blender = argv[i + 1]
        elif tok.startswith("--blender="):
            explicit_blender = tok.split("=", 1)[1]

    blender_exe = find_blender(explicit_blender)
    if not blender_exe:
        print("[ERROR] Blender executable not found for MP4 video preview.", file=sys.stderr)
        print("Install with:  winget install BlenderFoundation.Blender", file=sys.stderr)
        print("Or use static contact-sheet preview: glb_tool.py preview ...", file=sys.stderr)
        return 2

    cmd = [
        str(blender_exe),
        "--background",
        "--factory-startup",
        "--python-exit-code", "1",
        "--python", str(Path(__file__).resolve()),
        "--",
        *argv,
    ]
    return int(subprocess.run(cmd).returncode)


# ==============================================================================
# Blender-Side Studio Animation Video Renderer
# ==============================================================================

def parse_args(argv: List[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Render an animated .glb clip as an H.264 .mp4 preview video in Blender.")
    parser.add_argument("glb", help="Path to rigged & animated .glb file.")
    parser.add_argument("--clip", required=True, help="Exact glTF animation clip name (or `LIST` to print available clips).")
    parser.add_argument("--out", help="Output .mp4 file path.")
    parser.add_argument("--view", choices=["three_quarter", "fps", "front", "back", "side", "side_left", "top", "tri", "tri_fps"],
                        default="three_quarter",
                        help="Camera preset (default: three_quarter; `tri` = FRONT|3/4|SIDE, `tri_fps` = FPS|3/4|SIDE in one frame!).")
    parser.add_argument("--views", help="Optional comma-separated custom multi-view split-screen list (e.g. `front,three_quarter,side`).")
    parser.add_argument("--facing", default="auto",
                        help="Model forward axis in Blender/glTF: `auto` (detects from L/R limbs, toes, or muzzle), `+y` (GCK -Z), `-y` (glTF +Z / Mixamo), `+x`, `-x`, or yaw degrees.")
    parser.add_argument("--azim", type=float, help="Custom camera azimuth in degrees.")
    parser.add_argument("--elev", type=float, help="Custom camera elevation in degrees.")
    parser.add_argument("--dist-scale", type=float, default=1.0, help="Camera distance multiplier (default: 1.0; <1 zooms in).")
    parser.add_argument("--fps", type=int, default=30, help="Output video frame rate (default: 30).")
    parser.add_argument("--width", type=int, default=768, help="Video width in px (single-view) or per-panel width if <= 512 in multi-view (default: 768).")
    parser.add_argument("--height", type=int, default=576, help="Video height in px (default: 576; auto-clamped to 384 per panel in tri-view unless specified).")
    parser.add_argument("--slowmo", type=float, default=1.0,
                        help="Playback speed multiplier (e.g. 0.5 = half-speed slow motion; default: 1.0).")
    parser.add_argument("--loops", type=int, default=1, help="Number of times to play the clip in the video (default: 1).")
    parser.add_argument("--orbit", action="store_true", help="Slowly orbit camera around model during playback.")
    parser.add_argument("--engine", choices=["eevee", "cycles", "workbench"], default="eevee",
                        help="Render engine (default: eevee for fast shaded preview).")
    parser.add_argument("--samples", type=int, default=12, help="Render samples per frame (default: 12).")
    parser.add_argument("--no-stamp", action="store_true", help="Disable burned-in timestamp/frame HUD overlay.")
    parser.add_argument("--no-floor", action="store_true", help="Disable studio floor disc (automatically disabled for `fps` view).")
    parser.add_argument("--blender", help="Optional explicit path to blender.exe.")
    return parser.parse_args(argv)


def blender_main() -> int:
    import bpy
    from mathutils import Vector

    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    args = parse_args(argv)

    glb_path = Path(args.glb).resolve()
    if not glb_path.is_file():
        raise SystemExit(f"GLB file not found: {glb_path}")

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene

    # Set scene FPS BEFORE glTF import so keyframes map cleanly to output FPS (scaled by slowmo)
    speed = max(0.05, float(args.slowmo))
    effective_fps = max(1, int(round(args.fps / speed)))
    scene.render.fps = effective_fps
    scene.render.fps_base = 1.0

    bpy.ops.import_scene.gltf(filepath=str(glb_path))

    actions = list(bpy.data.actions)
    if args.clip.upper() == "LIST":
        print("Available animation clips:", [a.name for a in actions])
        return 0

    if not args.out:
        raise SystemExit("--out <output.mp4> is required.")

    # Match requested animation clip (exact first, then case-insensitive)
    target_action = next((a for a in actions if a.name == args.clip), None)
    if target_action is None:
        target_action = next((a for a in actions if a.name.lower() == args.clip.lower()), None)
    if target_action is None:
        raise SystemExit(f"Clip '{args.clip}' not found in {glb_path.name}. Available: {[a.name for a in actions]}")

    # Bind ONLY the requested action to all animated objects / armatures (handling Blender 4.4+/5.x slotted actions)
    scene_objs = list(bpy.context.scene.objects)
    armatures = [o for o in scene_objs if o.type == "ARMATURE"]
    anim_targets = armatures if armatures else [o for o in scene_objs if o.animation_data is not None]

    for obj in scene_objs:
        if obj.animation_data:
            obj.animation_data.use_nla = False
            for tr in list(obj.animation_data.nla_tracks):
                obj.animation_data.nla_tracks.remove(tr)

    for obj in anim_targets:
        if not obj.animation_data:
            obj.animation_data_create()
        obj.animation_data.use_nla = False
        obj.animation_data.action = target_action
        # Blender 4.4+ / 5.x slotted action assignment
        if hasattr(obj.animation_data, "action_slot") and hasattr(target_action, "slots") and len(target_action.slots) > 0:
            wanted_id = f"OB{obj.name}"
            slot = next((s for s in target_action.slots if s.identifier == wanted_id), target_action.slots[0])
            obj.animation_data.action_slot = slot

    f_start = int(math.floor(target_action.frame_range[0]))
    f_end = max(f_start + 1, int(math.ceil(target_action.frame_range[1])))
    clip_frames = f_end - f_start

    # Support multiple playback loops via NLA strip if --loops > 1
    loops = max(1, int(args.loops))
    if loops > 1 and anim_targets:
        for obj in anim_targets:
            ad = obj.animation_data
            ad.action = None
            ad.use_nla = True
            track = ad.nla_tracks.new()
            track.name = f"Preview_{target_action.name}"
            strip = track.strips.new(target_action.name, f_start, target_action)
            strip.repeat = float(loops)
        f_end = f_start + clip_frames * loops

    scene.frame_start = f_start
    scene.frame_end = f_end
    scene.frame_set(f_start)

    # Compute both frame-0 rest bounds and animated union bounds for clean framing
    mesh_objs = [o for o in scene_objs if o.type == "MESH"]
    if not mesh_objs:
        raise SystemExit("No visible mesh objects found in scene.")

    depsgraph = bpy.context.evaluated_depsgraph_get()

    def eval_bounds() -> Tuple[Vector, Vector]:
        bmin = Vector((1e18, 1e18, 1e18))
        bmax = Vector((-1e18, -1e18, -1e18))
        depsgraph.update()
        for obj in mesh_objs:
            ev = obj.evaluated_get(depsgraph)
            for corner in ev.bound_box:
                w = ev.matrix_world @ Vector(corner)
                bmin.x = min(bmin.x, w.x)
                bmin.y = min(bmin.y, w.y)
                bmin.z = min(bmin.z, w.z)
                bmax.x = max(bmax.x, w.x)
                bmax.y = max(bmax.y, w.y)
                bmax.z = max(bmax.z, w.z)
        return bmin, bmax

    # Resolve single vs multi-view split-screen list
    if args.views:
        view_list = [v.strip().lower() for v in args.views.split(",") if v.strip()]
    elif args.view == "tri":
        view_list = ["front", "three_quarter", "side"]
    elif args.view == "tri_fps":
        view_list = ["fps", "three_quarter", "side"]
    else:
        view_list = [args.view]

    is_multi = len(view_list) > 1
    primary_fps = (view_list[0] == "fps")

    scene.frame_set(f_start)
    rest_min, rest_max = eval_bounds()
    mins, maxs = rest_min.copy(), rest_max.copy()

    sample_frames = sorted({f_start + round(clip_frames * k / 7.0) for k in range(1, 8)})
    for sf in sample_frames:
        scene.frame_set(sf)
        smin, smax = eval_bounds()
        mins.x = min(mins.x, smin.x)
        mins.y = min(mins.y, smin.y)
        mins.z = min(mins.z, smin.z)
        maxs.x = max(maxs.x, smax.x)
        maxs.y = max(maxs.y, smax.y)
        maxs.z = max(maxs.z, smax.z)

    scene.frame_set(f_start)

    def framing_for_view(vname: str) -> Tuple[Vector, float]:
        if vname == "fps":
            sz = (rest_max - rest_min) * 0.75 + (maxs - mins) * 0.25
            ctr = (0.5 * (rest_min + rest_max)) * 0.75 + (0.5 * (mins + maxs)) * 0.25
        else:
            sz = maxs - mins
            ctr = 0.5 * (mins + maxs)
        return ctr, max(0.05, float(sz.length) * 0.52)

    center, radius = framing_for_view(view_list[0])

    # Render engine selection (EEVEE preferred for fast 30fps video)
    enum_items = [it.identifier for it in scene.render.bl_rna.properties["engine"].enum_items]
    if args.engine == "cycles" and "CYCLES" in enum_items:
        engine = "CYCLES"
    elif args.engine == "workbench" and "BLENDER_WORKBENCH" in enum_items:
        engine = "BLENDER_WORKBENCH"
    else:
        engine = next((c for c in ("BLENDER_EEVEE_NEXT", "BLENDER_EEVEE", "CYCLES") if c in enum_items), enum_items[0])

    scene.render.engine = engine
    if engine == "CYCLES":
        scene.cycles.device = "CPU"
        scene.cycles.samples = args.samples
        scene.cycles.use_denoising = False
        scene.cycles.max_bounces = 3
    elif engine in ("BLENDER_EEVEE", "BLENDER_EEVEE_NEXT"):
        if hasattr(scene.eevee, "taa_render_samples"):
            scene.eevee.taa_render_samples = args.samples

    # Studio world & balanced 3-point lighting
    world = bpy.data.worlds.new("GCK_AnimWorld")
    scene.world = world
    if bpy.app.version < (5, 0, 0):
        world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs[0].default_value = (0.075, 0.085, 0.105, 1.0)
        bg.inputs[1].default_value = 1.15

    def add_area(name: str, offset: Tuple[float, float, float], energy_mul: float, color: Tuple[float, float, float], size_mul: float):
        ldata = bpy.data.lights.new(name=name, type="AREA")
        ldata.energy = energy_mul * (radius * radius)
        ldata.color = color
        ldata.size = radius * size_mul
        lobj = bpy.data.objects.new(name, ldata)
        scene.collection.objects.link(lobj)
        lobj.location = center + Vector(offset) * radius
        lobj.rotation_euler = (center - lobj.location).normalized().to_track_quat("-Z", "Y").to_euler()

    # Balanced 4-point lighting so front, back, and side views are all cleanly lit regardless of model facing
    add_area("KeyFrontPosY", (2.0,  2.2, 2.4), 75.0, (1.0, 0.94, 0.86), 1.8)
    add_area("KeyFrontNegY", (-2.0, -2.2, 2.4), 75.0, (1.0, 0.94, 0.86), 1.8)
    add_area("FillLeft",     (-2.4,  1.4, 1.5), 42.0, (0.78, 0.88, 1.0), 2.2)
    add_area("FillRight",    ( 2.4, -1.4, 1.5), 42.0, (0.78, 0.88, 1.0), 2.2)

    # Optional studio floor (skip if any view is `fps` or --no-floor)
    floor_obj = None
    if not args.no_floor and "fps" not in view_list:
        bpy.ops.mesh.primitive_circle_add(
            vertices=48, radius=radius * 2.4, fill_type="NGON",
            location=(center.x, center.y, mins.z - radius * 0.005),
        )
        floor_obj = bpy.context.active_object
        floor_obj.name = "GCK_AnimFloor"
        fmat = bpy.data.materials.new("GCK_AnimFloorMat")
        if bpy.app.version < (5, 0, 0):
            fmat.use_nodes = True
        bsdf = fmat.node_tree.nodes.get("Principled BSDF")
        if bsdf:
            bsdf.inputs["Base Color"].default_value = (0.11, 0.12, 0.14, 1.0)
            bsdf.inputs["Roughness"].default_value = 0.88
        floor_obj.data.materials.append(fmat)

    def detect_forward_yaw_offset_deg() -> Tuple[float, str]:
        """
        Detects the model's canonical front direction in Blender XY plane relative to
        Blender +Y (GCK -Z) so `FRONT` / `3/4` / `SIDE` cameras always face the model's
        true front — works for both GCK -Z-forward rigs AND standard glTF/Mixamo +Z-forward rigs!
        Returns (yaw_offset_deg, source_description).
        """
        f_arg = str(args.facing).strip().lower()
        fixed_map = {"+y": 0.0, "-z": 0.0, "-y": 180.0, "+z": 180.0, "+x": -90.0, "-x": 90.0}
        if f_arg in fixed_map:
            return fixed_map[f_arg], f"manual({f_arg})"
        if f_arg != "auto":
            try:
                return float(f_arg), f"manual({f_arg}deg)"
            except ValueError:
                pass

        # Inspect rest/bind pose bones on the primary armature
        if armatures:
            arm0 = armatures[0]
            bones = arm0.data.bones

            def bone_world_head(b) -> Vector:
                return arm0.matrix_world @ b.head_local

            # Priority 1: Left vs Right paired limbs -> Forward = (Left - Right) x Up(+Z)
            pair_patterns = [
                ("upperarm", ("left", ".l", "_l"), ("right", ".r", "_r")),
                ("shoulder", ("left", ".l", "_l"), ("right", ".r", "_r")),
                ("thigh",    ("left", ".l", "_l"), ("right", ".r", "_r")),
                ("upperleg", ("left", ".l", "_l"), ("right", ".r", "_r")),
                ("hand",     ("left", ".l", "_l"), ("right", ".r", "_r")),
                ("foot",     ("left", ".l", "_l"), ("right", ".r", "_r")),
            ]
            for stem, l_tags, r_tags in pair_patterns:
                b_l = next((b for b in bones if stem in b.name.lower() and any(t in b.name.lower() for t in l_tags)), None)
                b_r = next((b for b in bones if stem in b.name.lower() and any(t in b.name.lower() for t in r_tags)), None)
                if b_l and b_r:
                    lr = bone_world_head(b_l) - bone_world_head(b_r)
                    lr.z = 0.0
                    if lr.length > 0.02:
                        fwd = lr.cross(Vector((0.0, 0.0, 1.0)))
                        if fwd.length > 1e-5:
                            # Camera offset uses (sin(az), -cos(az)), so +Y forward corresponds to yaw_offset=0,
                            # -Y forward corresponds to yaw_offset=180. Snap to nearest 90 deg if within 20 deg.
                            ang = math.degrees(math.atan2(-fwd.x, fwd.y))
                            snapped = round(ang / 90.0) * 90.0
                            if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0:
                                ang = snapped
                            return ang, f"bones({b_l.name}/{b_r.name})"

            # Priority 2: Toe - Foot direction
            b_toe = next((b for b in bones if "toe" in b.name.lower()), None)
            b_foot = next((b for b in bones if "foot" in b.name.lower() and "toe" not in b.name.lower()), None)
            if b_toe and b_foot:
                fwd = bone_world_head(b_toe) - bone_world_head(b_foot)
                fwd.z = 0.0
                if fwd.length > 0.02:
                    ang = math.degrees(math.atan2(-fwd.x, fwd.y))
                    snapped = round(ang / 90.0) * 90.0
                    if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0:
                        ang = snapped
                    return ang, f"toes({b_toe.name}-{b_foot.name})"

            # Priority 3: Weapon muzzle socket
            b_muz = next((b for b in bones if "muzzle" in b.name.lower()), None)
            if b_muz:
                fwd = bone_world_head(b_muz) - (arm0.matrix_world @ bones[0].head_local)
                fwd.z = 0.0
                if fwd.length > 0.02:
                    ang = math.degrees(math.atan2(-fwd.x, fwd.y))
                    snapped = round(ang / 90.0) * 90.0
                    if abs((ang - snapped + 180.0) % 360.0 - 180.0) < 20.0:
                        ang = snapped
                    return ang, f"muzzle({b_muz.name})"

        return 0.0, "default(+Y_blender/-Z_gck)"

    facing_yaw_deg, facing_src = detect_forward_yaw_offset_deg()
    print(f"Detected model facing yaw offset: {facing_yaw_deg:+.1f} deg ({facing_src})")

    # Camera presets defined for canonical Blender +Y forward (auto-rotated by facing_yaw_deg!)
    view_presets = {
        "three_quarter": (142.0, 20.0, 2.55, 50.0),
        "fps": (10.0, 14.0, 1.50, 38.0),
        "front": (180.0, 8.0, 2.55, 50.0),
        "back": (0.0, 10.0, 2.55, 50.0),
        "side": (90.0, 8.0, 2.55, 50.0),
        "side_left": (-90.0, 8.0, 2.55, 50.0),
        "top": (180.0, 82.0, 2.75, 50.0),
    }

    cam_data = bpy.data.cameras.new("GCK_AnimCam")
    cam_obj = bpy.data.objects.new("GCK_AnimCam", cam_data)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj

    def position_camera_for(vname: str, allow_custom: bool) -> None:
        if vname not in view_presets:
            raise SystemExit(f"Unknown view '{vname}'. Valid: {sorted(view_presets.keys())}")
        azim_deg, elev_deg, base_dist_mul, lens_mm = view_presets[vname]
        azim_deg = azim_deg + facing_yaw_deg
        if allow_custom and args.azim is not None:
            azim_deg = float(args.azim)
        if allow_custom and args.elev is not None:
            elev_deg = float(args.elev)
        vc, vr = framing_for_view(vname)
        cam_data.lens = lens_mm
        cam_data.clip_start = max(0.001, vr * 0.01)
        cam_data.clip_end = max(100.0, vr * 50.0)
        dist = vr * base_dist_mul * float(args.dist_scale)
        az0 = math.radians(azim_deg)
        el0 = math.radians(elev_deg)
        cam_offset = Vector((
            math.cos(el0) * math.sin(az0),
            -math.cos(el0) * math.cos(az0),
            math.sin(el0),
        )) * dist
        cam_obj.parent = None
        if args.orbit and not is_multi:
            pivot = bpy.data.objects.new("GCK_CamOrbitPivot", None)
            pivot.location = vc
            scene.collection.objects.link(pivot)
            cam_obj.parent = pivot
            cam_obj.location = cam_offset
            cam_obj.rotation_euler = (-cam_offset).normalized().to_track_quat("-Z", "Y").to_euler()
            pivot.rotation_euler = (0.0, 0.0, 0.0)
            pivot.keyframe_insert(data_path="rotation_euler", frame=f_start)
            pivot.rotation_euler = (0.0, 0.0, math.tau)
            pivot.keyframe_insert(data_path="rotation_euler", frame=f_end)
        else:
            cam_obj.location = vc + cam_offset
            cam_obj.rotation_euler = (vc - cam_obj.location).normalized().to_track_quat("-Z", "Y").to_euler()

    def configure_mp4_output(sc, filepath: Path, width: int, height: int, stamp_note: Optional[str]) -> None:
        sc.render.resolution_x = max(64, int(width) & ~1)
        sc.render.resolution_y = max(64, int(height) & ~1)
        sc.render.resolution_percentage = 100
        sc.render.fps = int(args.fps)
        sc.render.fps_base = 1.0
        sc.render.filepath = str(filepath)
        if "media_type" in sc.render.image_settings.bl_rna.properties:
            sc.render.image_settings.media_type = "VIDEO"
        sc.render.image_settings.file_format = "FFMPEG"
        sc.render.ffmpeg.format = "MPEG4"
        sc.render.ffmpeg.codec = "H264"
        sc.render.ffmpeg.constant_rate_factor = "MEDIUM"
        sc.render.ffmpeg.ffmpeg_preset = "REALTIME"
        sc.render.ffmpeg.audio_codec = "NONE"

        if stamp_note and not args.no_stamp:
            sc.render.use_stamp = True
            sc.render.use_stamp_frame = True
            sc.render.use_stamp_time = True
            sc.render.use_stamp_note = True
            sc.render.use_stamp_date = False
            sc.render.use_stamp_render_time = False
            sc.render.use_stamp_camera = False
            sc.render.use_stamp_scene = False
            sc.render.use_stamp_filename = False
            sc.render.stamp_note_text = stamp_note
            sc.render.stamp_font_size = 16
            sc.render.stamp_foreground = (0.95, 0.96, 0.98, 1.0)
            sc.render.stamp_background = (0.06, 0.07, 0.09, 0.72)
        else:
            sc.render.use_stamp = False

    out_path = Path(args.out).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    speed_txt = f" ({speed:g}x)" if abs(speed - 1.0) > 1e-4 else ""
    action_name = str(target_action.name)

    if not is_multi:
        position_camera_for(view_list[0], allow_custom=True)
        w = max(64, int(args.width) & ~1)
        h = max(64, int(args.height) & ~1)
        note = f"{glb_path.name} | Clip: {action_name}{speed_txt} | View: {view_list[0]}"
        configure_mp4_output(scene, out_path, w, h, note)
        bpy.ops.render.render(animation=True)
        out_w, out_h = w, h
    else:
        # Render each angle cleanly to a temp clip, then composite side-by-side in VSE!
        n_views = len(view_list)
        panel_w = max(160, (int(args.width) if args.width <= 512 else 384) & ~1)
        panel_h = max(160, (int(args.height) if args.height <= 480 else 384) & ~1)
        gap = 4
        out_w = (panel_w * n_views + gap * (n_views - 1)) & ~1
        out_h = panel_h
        n_frames_total = max(2, f_end - f_start + 1)

        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            panel_paths: List[Path] = []
            for idx, vname in enumerate(view_list):
                position_camera_for(vname, allow_custom=False)
                p_mp4 = Path(tmp) / f"view_{idx}_{vname}.mp4"
                configure_mp4_output(scene, p_mp4, panel_w, panel_h, None)
                bpy.ops.render.render(animation=True)
                panel_paths.append(p_mp4)

            # Composite all N panels side-by-side into one synchronized MP4 via VSE
            bpy.ops.wm.read_factory_settings(use_empty=True)
            vsc = bpy.context.scene
            vsc.frame_start = 1
            vsc.frame_end = n_frames_total
            vsc.render.use_sequencer = True
            vsc.sequence_editor_create()
            strips = vsc.sequence_editor.strips if hasattr(vsc.sequence_editor, "strips") else vsc.sequence_editor.sequences

            for idx, p_mp4 in enumerate(panel_paths):
                st = strips.new_movie(f"Panel_{idx}", str(p_mp4), idx + 1, 1)
                st.blend_type = "ALPHA_OVER"
                st.transform.scale_x = 1.0
                st.transform.scale_y = 1.0
                # Center-relative horizontal offset
                x_center = (idx - 0.5 * (n_views - 1)) * (panel_w + gap)
                st.transform.offset_x = float(x_center)
                st.transform.offset_y = 0.0

            slot_names = ["LEFT", "CENTER", "RIGHT"] if n_views == 3 else [f"#{i+1}" for i in range(n_views)]
            views_tag = "   |   ".join(f"{slot_names[i]}: {v.upper()}" for i, v in enumerate(view_list))
            master_note = f"{glb_path.name} ({action_name}{speed_txt})   ||   {views_tag}"
            configure_mp4_output(vsc, out_path, out_w, out_h, master_note)
            bpy.ops.render.render(animation=True)
            vsc.sequence_editor_clear()

    dur_sec = (f_end - f_start + 1) / max(1, int(args.fps))
    print(
        f"Rendered MP4 animation preview ({engine}, views={view_list}, {out_w}x{out_h} @ {args.fps}fps, "
        f"{f_end - f_start + 1} frames / {dur_sec:.2f}s) -> {out_path} ({out_path.stat().st_size:,} bytes)"
    )
    return 0


def main() -> int:
    try:
        import bpy  # noqa: F401
        in_blender = True
    except ImportError:
        in_blender = False

    if not in_blender:
        return host_relaunch()
    return blender_main()


if __name__ == "__main__":
    sys.exit(main())
