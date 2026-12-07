#!/usr/bin/env python3
"""
Blender Headless IK + FK Keyframe Animation Solver & Lossless GLB Baker
for GameCreationKit.

Takes any rigged .glb model and an editable IK+FK JSON recipe (.ik.json),
sets up exact proxy IK chains (with pole targets, FK/IK influence blending,
optional bone attachment, and effector rotation matching) inside Blender,
evaluates & bakes the solved animation via Blender's native IK solver, and
losslessly merges ONLY the newly baked clip into the target .glb (preserving
all original meshes, textures, materials, skins, extensions, and other clips
with zero binary bloat).

Self-launching: run directly with host Python; auto-locates blender.exe.

Example:
  python .agents/skills/video-to-3d-anim/scripts/blender_ik_bake.py \
      assets/models/characters/Hero.glb \
      --recipe scratch/Walk.ik.json \
      --mode replace --fps 30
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
from typing import Any, Dict, List, Optional, Sequence, Tuple

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))


# ==============================================================================
# Host-Side Blender Auto-Discovery & Orchestration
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


def parse_args(argv: List[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Solve IK+FK keyframes in Blender and losslessly bake the clip into a GameCreationKit .glb."
    )
    parser.add_argument("glb", help="Target rigged .glb model.")
    parser.add_argument("--recipe", required=True, help="Path to IK+FK JSON recipe (.ik.json).")
    parser.add_argument("--out", help="Output .glb path (defaults to in-place update of input .glb).")
    parser.add_argument("--mode", choices=["replace", "append", "overwrite-all"], default="replace",
                        help="replace: overwrite matching clip name (default); append: always add; overwrite-all: clear existing clips.")
    parser.add_argument("--fps", type=float, default=30.0, help="Bake sample rate in FPS (default: 30; use 60 for snappy actions).")
    parser.add_argument("--save-blend", help="Optional .blend output path (preserves live IK targets & constraints for GUI tweaking).")
    parser.add_argument("--out-recipe", help="Optional output path to save the baked FK animation recipe JSON.")
    parser.add_argument("--blender", help="Optional explicit path to blender.exe.")
    parser.add_argument("--_temp-glb", help=argparse.SUPPRESS)
    return parser.parse_args(argv)


def host_main() -> int:
    from glb_tool import (
        FLOAT_COMP,
        GlbAsset,
        animation_duration,
        collect_skin_nodes,
        ensure_quat_continuity,
        node_rest_trs,
        quat_conj,
        quat_mul,
        quat_to_euler_xyz_deg,
        resolve_node_index,
        sample_gltf_animation_at,
    )

    args = parse_args(sys.argv[1:])
    blender_exe = find_blender(args.blender)
    if not blender_exe:
        print("[ERROR] Blender executable not found for IK baking.", file=sys.stderr)
        print("Install with:  winget install BlenderFoundation.Blender", file=sys.stderr)
        return 2

    in_glb = Path(args.glb).resolve()
    out_glb = Path(args.out).resolve() if args.out else in_glb
    recipe_path = Path(args.recipe).resolve()
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))

    clip_name = str(recipe["name"])
    duration = float(recipe["duration"])
    fps = float(recipe.get("fps", args.fps))
    loop = bool(recipe.get("loop", False))
    events = recipe.get("events", [])

    with tempfile.TemporaryDirectory() as tmp:
        temp_glb = Path(tmp) / "blender_ik_solved.glb"
        inject_expr = f"import sys; sys.path.insert(0, {str(SCRIPT_DIR)!r})"
        cmd = [
            str(blender_exe),
            "--background",
            "--factory-startup",
            "--python-exit-code", "1",
            "--python-expr", inject_expr,
            "--python", str(Path(__file__).resolve()),
            "--",
            str(in_glb),
            "--recipe", str(recipe_path),
            "--fps", str(fps),
            "--_temp-glb", str(temp_glb),
        ]
        if args.save_blend:
            cmd.extend(["--save-blend", str(Path(args.save_blend).resolve())])

        proc = subprocess.run(cmd)
        if proc.returncode != 0:
            return int(proc.returncode)
        if not temp_glb.is_file():
            print("[ERROR] Blender did not produce solved temporary GLB.", file=sys.stderr)
            return 1

        # Losslessly extract solved animation tracks from temp_glb and merge into original GLB
        solved = GlbAsset.load(temp_glb)
        solved_anims = solved.gltf.get("animations", [])
        if not solved_anims:
            print("[ERROR] Solved GLB contains no animations.", file=sys.stderr)
            return 1

        # Pick matching animation by name (or first)
        s_idx = next((i for i, a in enumerate(solved_anims) if a.get("name") == clip_name), 0)
        s_anim = solved_anims[s_idx]
        s_nodes = solved.gltf.get("nodes", [])
        s_dur = animation_duration(solved, s_idx)

        # Build time grid across [0, duration]
        n_frames = max(2, int(round(duration * fps)))
        out_times = np.array([duration * i / n_frames for i in range(n_frames + 1)], dtype=np.float32)

        # Find all animated node names in solved GLB
        s_anim_nodes = sorted({
            int(ch["target"]["node"])
            for ch in s_anim.get("channels", [])
            if "node" in ch.get("target", {})
        })

        # Sample solved TRS per frame
        solved_by_name: Dict[str, Tuple[List[np.ndarray], List[np.ndarray], List[np.ndarray]]] = {}
        for s_ni in s_anim_nodes:
            nm = s_nodes[s_ni].get("name")
            if nm:
                solved_by_name[nm] = ([], [], [])

        for t_out in out_times:
            # Map output time proportionally into solved duration (handles rounding cleanly)
            t_sample = min(s_dur, float(t_out))
            ov = sample_gltf_animation_at(solved, s_idx, t_sample)
            for s_ni in s_anim_nodes:
                nm = s_nodes[s_ni].get("name")
                if not nm:
                    continue
                if s_ni in ov:
                    p, q, s = ov[s_ni]
                else:
                    p, q, s = node_rest_trs(s_nodes[s_ni])
                solved_by_name[nm][0].append(p)
                solved_by_name[nm][1].append(q)
                solved_by_name[nm][2].append(s)

        # Merge into ORIGINAL GLB without altering meshes/materials/textures/skins
        orig = GlbAsset.load(in_glb)
        orig_gltf = orig.gltf
        orig_nodes = orig_gltf.get("nodes", [])
        skin_idx = int(recipe.get("skin", 0))
        skin_nodes = set(collect_skin_nodes(orig_gltf, skin_idx)) if orig_gltf.get("skins") else None

        samplers: List[dict] = []
        channels: List[dict] = []
        exported_fk_tracks: Dict[str, List[dict]] = {}
        matched_joints = 0

        for jname, (plist, qlist, slist) in solved_by_name.items():
            try:
                orig_ni = resolve_node_index(orig_gltf, jname, allowed_nodes=skin_nodes)
            except KeyError:
                continue

            if loop and len(plist) >= 4:
                # Smoothly blend the last few frames toward frame 0 to prevent 1-frame IK hysteresis snap
                blend_k = min(6, max(2, len(plist) // 10))
                p0, q0, s0 = plist[0].copy(), qlist[0].copy(), slist[0].copy()
                for b in range(blend_k):
                    idx = len(plist) - blend_k + b
                    u = (b + 1) / float(blend_k)
                    w = u * u * (3.0 - 2.0 * u)
                    plist[idx] = plist[idx] * (1.0 - w) + p0 * w
                    slist[idx] = slist[idx] * (1.0 - w) + s0 * w
                    # Shortest-arc slerp toward q0
                    qa, qb = qlist[idx], q0
                    if float(np.dot(qa, qb)) < 0.0:
                        qb = -qb
                    dot = max(-1.0, min(1.0, float(np.dot(qa, qb))))
                    if dot > 0.9995:
                        qm = qa + w * (qb - qa)
                    else:
                        th = math.acos(dot)
                        st = math.sin(th)
                        qm = (math.sin((1.0 - w) * th) / st) * qa + (math.sin(w * th) / st) * qb
                    nrm = float(np.linalg.norm(qm))
                    qlist[idx] = qm / nrm if nrm > 1e-12 else q0.copy()
                plist[-1], qlist[-1], slist[-1] = p0, q0, s0

            qlist = ensure_quat_continuity(qlist)

            # Skip completely static tracks identical to rest pose (keeps GLB lean)
            rt, rr, rs = node_rest_trs(orig_nodes[orig_ni])
            pos_arr = np.asarray(plist, dtype=np.float32)
            rot_arr = np.asarray(qlist, dtype=np.float32)
            scl_arr = np.asarray(slist, dtype=np.float32)

            max_dp = float(np.max(np.linalg.norm(pos_arr - rt.astype(np.float32), axis=1)))
            max_ds = float(np.max(np.abs(scl_arr - rs.astype(np.float32))))
            min_rdot = float(np.min(np.abs(rot_arr @ rr.astype(np.float32))))
            if max_dp < 1e-5 and max_ds < 1e-5 and min_rdot > 0.999999:
                continue

            t_acc = orig.append_accessor(out_times, FLOAT_COMP, "SCALAR", include_minmax=True)
            p_acc = orig.append_accessor(pos_arr, FLOAT_COMP, "VEC3")
            r_acc = orig.append_accessor(rot_arr, FLOAT_COMP, "VEC4")
            s_acc = orig.append_accessor(scl_arr, FLOAT_COMP, "VEC3")

            s_t = len(samplers)
            samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": p_acc})
            channels.append({"sampler": s_t, "target": {"node": orig_ni, "path": "translation"}})

            s_r = len(samplers)
            samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": r_acc})
            channels.append({"sampler": s_r, "target": {"node": orig_ni, "path": "rotation"}})

            s_s = len(samplers)
            samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": s_acc})
            channels.append({"sampler": s_s, "target": {"node": orig_ni, "path": "scale"}})
            matched_joints += 1

            if args.out_recipe:
                rr_inv = quat_conj(rr)
                kfs = []
                for k, tk in enumerate(out_times):
                    dp = plist[k] - rt
                    dq = quat_mul(rr_inv, qlist[k])
                    ds = np.where(np.abs(rs) > 1e-8, slist[k] / rs, slist[k])
                    kf: Dict[str, Any] = {"t": round(float(tk), 4), "ease": "linear"}
                    if float(np.linalg.norm(dp)) > 1e-5:
                        kf["pos"] = [round(float(x), 5) for x in dp]
                    euler = quat_to_euler_xyz_deg(dq)
                    if any(abs(x) > 1e-2 for x in euler):
                        kf["rot_deg"] = [round(float(x), 2) for x in euler]
                    if float(np.max(np.abs(ds - 1.0))) > 1e-4:
                        kf["scale"] = [round(float(x), 5) for x in ds]
                    kfs.append(kf)
                exported_fk_tracks[jname] = kfs

        if matched_joints == 0:
            print("[ERROR] No animated joints matched between Blender bake and original GLB.", file=sys.stderr)
            return 1

        new_anim: Dict[str, Any] = {
            "name": clip_name,
            "samplers": samplers,
            "channels": channels,
        }
        if events:
            new_anim["extras"] = {"events": events}

        anims = orig_gltf.setdefault("animations", [])
        if args.mode == "overwrite-all":
            anims.clear()
        existing_idx = next((i for i, a in enumerate(anims) if a.get("name") == clip_name), None)
        if args.mode == "replace" and existing_idx is not None:
            anims[existing_idx] = new_anim
            action_tag = "replaced"
        else:
            anims.append(new_anim)
            action_tag = "added"

        orig.compact()
        orig.save(out_glb)

        if args.out_recipe:
            out_rec = {
                "name": clip_name,
                "duration": round(duration, 4),
                "fps": int(round(fps)),
                "space": "relative",
                "euler_order": "XYZ",
                "default_ease": "linear",
                "loop": loop,
                "tracks": exported_fk_tracks,
                "events": events,
            }
            rp = Path(args.out_recipe)
            rp.parent.mkdir(parents=True, exist_ok=True)
            rp.write_text(json.dumps(out_rec, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            print(f"Saved baked FK recipe -> {rp}")

        print(
            f"IK-baked [{action_tag}] '{clip_name}' ({duration:.3f}s, {len(out_times)} frames @ {fps:g}fps, "
            f"{matched_joints} joints) -> {out_glb} ({out_glb.stat().st_size:,} bytes)"
        )
        if events:
            print("  C++ event hook snippet:")
            for ev in events:
                print(f'    clip->AddEvent({float(ev["t"]):.3f}f, "{ev["name"]}");')
        return 0


# ==============================================================================
# Blender-Side IK + FK Setup & Visual Bake
# ==============================================================================

def gck_vec_to_blender(v: Sequence[float]):
    """Converts GameCreationKit RH (+X right, +Y up, -Z forward) -> Blender (+X right, +Y fwd, +Z up)."""
    from mathutils import Vector
    return Vector((float(v[0]), -float(v[2]), float(v[1])))


def gck_quat_to_blender(q_xyzw: Sequence[float]):
    """
    Converts GCK RH quaternion [x, y, z, w] -> Blender Quaternion(w, x, y, z)
    accounting for basis change B = Rx(+90 deg): v_b = (v_x, -v_z, v_y).
    """
    from mathutils import Matrix, Quaternion
    # GCK quaternion as 3x3 rotation matrix
    from glb_tool import quat_to_mat3
    R_gck = quat_to_mat3(np.asarray(q_xyzw, dtype=np.float64))
    # Change of basis P: v_b = P * v_gck
    P = np.array([
        [1.0, 0.0,  0.0],
        [0.0, 0.0, -1.0],
        [0.0, 1.0,  0.0],
    ], dtype=np.float64)
    R_b = P @ R_gck @ P.T
    mat = Matrix((
        (R_b[0, 0], R_b[0, 1], R_b[0, 2]),
        (R_b[1, 0], R_b[1, 1], R_b[1, 2]),
        (R_b[2, 0], R_b[2, 1], R_b[2, 2]),
    ))
    return mat.to_quaternion().normalized()


def eval_keyframe_scalar(keys: List[Tuple[float, float, Any]], t: float, loop: bool, duration: float) -> float:
    from glb_tool import eval_easing
    if not keys:
        return 1.0
    if len(keys) == 1 or t <= keys[0][0]:
        return keys[0][1]
    if t >= keys[-1][0]:
        return keys[0][1] if loop else keys[-1][1]
    for i in range(len(keys) - 1):
        t0, v0, ease = keys[i]
        t1, v1, _ = keys[i + 1]
        if t <= t1 + 1e-7:
            u = 0.0 if (t1 - t0) < 1e-8 else (t - t0) / (t1 - t0)
            w = eval_easing(u, ease)
            return v0 + (v1 - v0) * w
    return keys[-1][1]


def eval_keyframe_vec3(keys: List[Tuple[float, np.ndarray, Any]], t: float, loop: bool) -> np.ndarray:
    from glb_tool import catmull_rom_vec, eval_easing
    if len(keys) == 1 or t <= keys[0][0]:
        return keys[0][1].copy()
    if t >= keys[-1][0]:
        return keys[0][1].copy() if loop else keys[-1][1].copy()
    n = len(keys)
    for i in range(n - 1):
        t0, p0, ease = keys[i]
        t1, p1, _ = keys[i + 1]
        if t <= t1 + 1e-7:
            u = 0.0 if (t1 - t0) < 1e-8 else max(0.0, min(1.0, (t - t0) / (t1 - t0)))
            if isinstance(ease, str) and ease.lower() == "catmull_rom" and n >= 3:
                if loop:
                    m = n - 1
                    ip = (i - 1) % m
                    in2 = (i + 2) % m
                else:
                    ip = max(0, i - 1)
                    in2 = min(n - 1, i + 2)
                return catmull_rom_vec(keys[ip][1], p0, p1, keys[in2][1], u)
            w = eval_easing(u, ease)
            return p0 + (p1 - p0) * w
    return keys[-1][1].copy()


def eval_keyframe_quat(keys: List[Tuple[float, np.ndarray, Any]], t: float, loop: bool) -> np.ndarray:
    from glb_tool import eval_easing, quat_conj, quat_from_axis_angle, quat_mul, quat_slerp
    if len(keys) == 1 or t <= keys[0][0]:
        return keys[0][1].copy()
    if t >= keys[-1][0]:
        return keys[0][1].copy() if loop else keys[-1][1].copy()
    for i in range(len(keys) - 1):
        t0, q0, ease = keys[i]
        t1, q1, _ = keys[i + 1]
        if t <= t1 + 1e-7:
            u = 0.0 if (t1 - t0) < 1e-8 else max(0.0, min(1.0, (t - t0) / (t1 - t0)))
            w = eval_easing(u, ease if not (isinstance(ease, str) and ease.lower() == "catmull_rom") else "smoothstep")
            if 0.0 <= w <= 1.0:
                return quat_slerp(q0, q1, w)
            qd = quat_mul(quat_conj(q0), q1)
            if qd[3] < 0.0:
                qd = -qd
            ang = 2.0 * math.acos(max(-1.0, min(1.0, float(qd[3]))))
            axis = qd[:3]
            an = float(np.linalg.norm(axis))
            if an < 1e-8 or ang < 1e-8:
                return q0.copy()
            return quat_mul(q0, quat_from_axis_angle(axis / an, math.degrees(ang * w)))
    return keys[-1][1].copy()


def resolve_bone_name(arm_obj, wanted: str) -> str:
    bones = arm_obj.data.bones
    if wanted in bones:
        return wanted
    low = wanted.lower()
    for b in bones:
        if b.name.lower() == low:
            return b.name
    raise KeyError(f"Bone '{wanted}' not found in Armature '{arm_obj.name}'. Available: {[b.name for b in bones]}")


def parse_rotation_gck(kf: dict, euler_order: str) -> Optional[np.ndarray]:
    from glb_tool import quat_from_axis_angle, quat_from_euler_deg, quat_normalize
    if "quat" in kf and kf["quat"] is not None:
        return quat_normalize(np.asarray(kf["quat"], dtype=np.float64))
    if "axis_angle" in kf and kf["axis_angle"] is not None:
        aa = kf["axis_angle"]
        return quat_from_axis_angle(aa[:3], float(aa[3]))
    if "rot_deg" in kf and kf["rot_deg"] is not None:
        e = kf["rot_deg"]
        return quat_from_euler_deg(float(e[0]), float(e[1]), float(e[2]), order=euler_order)
    return None


def blender_main() -> int:
    import bpy
    from mathutils import Euler, Matrix, Quaternion, Vector

    from glb_tool import ensure_quat_continuity, quat_identity

    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    args = parse_args(argv)

    glb_path = Path(args.glb).resolve()
    recipe = json.loads(Path(args.recipe).read_text(encoding="utf-8"))

    clip_name = str(recipe["name"])
    duration = float(recipe["duration"])
    fps = float(recipe.get("fps", args.fps))
    euler_order = str(recipe.get("euler_order", "XYZ")).upper()
    default_ease = recipe.get("default_ease", "smoothstep")
    loop = bool(recipe.get("loop", False))

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps = max(1, int(round(fps)))
    scene.render.fps_base = 1.0

    bpy.ops.import_scene.gltf(filepath=str(glb_path))

    armatures = [o for o in bpy.context.scene.objects if o.type == "ARMATURE"]
    if not armatures:
        raise SystemExit(f"No Armature found in {glb_path.name}. IK baking requires a rigged .glb.")
    arm = armatures[0]

    # Reset existing animations/NLA so we author cleanly from bind/rest pose
    for obj in bpy.context.scene.objects:
        if obj.animation_data:
            obj.animation_data.action = None
            obj.animation_data.use_nla = False
            for tr in list(obj.animation_data.nla_tracks):
                obj.animation_data.nla_tracks.remove(tr)
    for act in list(bpy.data.actions):
        bpy.data.actions.remove(act)

    n_frames = max(2, int(round(duration * fps)))
    scene.frame_start = 0
    scene.frame_end = n_frames

    # Create fresh action on Armature
    arm.animation_data_create()
    action = bpy.data.actions.new(name=clip_name)
    arm.animation_data.action = action
    if hasattr(arm.animation_data, "action_slot") and hasattr(action, "slots"):
        slot = action.slots.new(id_type="OBJECT", name=arm.name)
        arm.animation_data.action_slot = slot

    # Normalize IK chains spec
    raw_ik = recipe.get("ik_chains", [])
    ik_specs: List[dict] = []
    if isinstance(raw_ik, dict):
        for cname, cval in raw_ik.items():
            spec = dict(cval)
            spec.setdefault("name", cname)
            ik_specs.append(spec)
    elif isinstance(raw_ik, list):
        for idx, cval in enumerate(raw_ik):
            spec = dict(cval)
            spec.setdefault("name", f"IK_{idx}")
            ik_specs.append(spec)

    # ------------------------------------------------------------------
    # 1. Build Proxy IK Helper Bones (H_i + F_i) in Edit Mode
    #    Guarantees sub-millimeter IK precision on ANY glTF rig regardless
    #    of bone tail orientation or roll!
    # ------------------------------------------------------------------
    helper_bone_names: List[str] = []
    ik_runtime_chains: List[dict] = []

    if ik_specs:
        bpy.ops.object.select_all(action="DESELECT")
        arm.select_set(True)
        bpy.context.view_layer.objects.active = arm
        bpy.ops.object.mode_set(mode="EDIT")
        ebones = arm.data.edit_bones

        for spec in ik_specs:
            cname = re.sub(r"[^A-Za-z0-9_]", "_", str(spec["name"]))
            eff_name = resolve_bone_name(arm, str(spec["effector"]))
            chain_count = max(1, int(spec.get("chain_count", 2)))

            # Walk ancestors from effector upward: chain_bones = [root, ..., parent, effector]
            chain_bones: List[str] = [eff_name]
            cur_eb = ebones[eff_name]
            for _ in range(chain_count):
                if cur_eb.parent is None:
                    break
                cur_eb = cur_eb.parent
                chain_bones.append(cur_eb.name)
            chain_bones.reverse()
            actual_len = len(chain_bones) - 1
            if actual_len < 1:
                raise SystemExit(f"IK chain '{cname}' effector '{eff_name}' has no parent bones.")

            # Determine initial pole direction (in armature local space) to align helper bone roll cleanly
            mid_eb = ebones[chain_bones[max(1, actual_len // 2)]]
            rest_eff_world = arm.matrix_world @ ebones[eff_name].head.copy()
            arm_inv = arm.matrix_world.inverted()

            pole_hint_world = None
            if "pole" in spec and spec["pole"] is not None:
                pole_hint_world = gck_vec_to_blender(spec["pole"])
            elif "pole_keys" in spec and spec["pole_keys"]:
                pole_hint_world = gck_vec_to_blender(spec["pole_keys"][0]["pos"])

            prev_h = None
            h_names = []
            f_names = []
            for i in range(actual_len):
                eb_cur = ebones[chain_bones[i]]
                eb_nxt = ebones[chain_bones[i + 1]]
                h_name = f"_GCK_IKH_{cname}_{i}"
                f_name = f"_GCK_IKF_{cname}_{i}"

                h = ebones.new(h_name)
                h.use_deform = False
                h.head = eb_cur.head.copy()
                h.tail = eb_nxt.head.copy()
                if (h.tail - h.head).length < 1e-5:
                    h.tail = h.head + Vector((0.0, 0.05, 0.0))
                if pole_hint_world is not None:
                    pole_local = arm_inv @ pole_hint_world
                    pole_dir = pole_local - mid_eb.head
                    if pole_dir.length > 1e-5:
                        h.align_roll(pole_dir.normalized())

                if i == 0:
                    h.parent = eb_cur.parent
                    h.use_connect = False
                else:
                    h.parent = prev_h
                    h.use_connect = True

                f = ebones.new(f_name)
                f.use_deform = False
                f.head = eb_cur.head.copy()
                f.tail = eb_cur.tail.copy()
                f.roll = eb_cur.roll
                f.parent = h
                f.use_connect = False

                prev_h = h
                h_names.append(h_name)
                f_names.append(f_name)
                helper_bone_names.extend([h_name, f_name])

            ik_runtime_chains.append({
                "spec": spec,
                "name": cname,
                "effector": eff_name,
                "chain_bones": chain_bones,
                "actual_len": actual_len,
                "h_names": h_names,
                "f_names": f_names,
                "rest_eff_world": rest_eff_world,
                "rest_eff_rot_world": (arm.matrix_world.to_3x3() @ ebones[eff_name].matrix.to_3x3()).to_quaternion().normalized(),
            })

        bpy.ops.object.mode_set(mode="OBJECT")

    # ------------------------------------------------------------------
    # 2. Apply FK Tracks (in exact glTF rest-relative space)
    # ------------------------------------------------------------------
    fk_raw = recipe.get("fk_tracks", recipe.get("tracks", {}))
    fk_items: List[Tuple[str, List[dict], dict]] = []
    if isinstance(fk_raw, dict):
        for jname, val in fk_raw.items():
            if isinstance(val, list):
                fk_items.append((jname, val, {}))
            elif isinstance(val, dict):
                fk_items.append((jname, val.get("keyframes", []), val))
    elif isinstance(fk_raw, list):
        for item in fk_raw:
            fk_items.append((item["joint"], item.get("keyframes", []), item))

    # Build per-bone sampled FK curves (frame -> local pose bone delta)
    for j_ref, kfs, opts in fk_items:
        if not kfs:
            continue
        bname = resolve_bone_name(arm, str(j_ref))
        pb = arm.pose.bones[bname]
        pb.rotation_mode = "QUATERNION"
        tr_ease = opts.get("default_ease", default_ease)
        tr_euler = str(opts.get("euler_order", euler_order)).upper()

        sorted_kfs = sorted(kfs, key=lambda k: float(k["t"]))
        pos_keys: List[Tuple[float, np.ndarray, Any]] = []
        rot_keys: List[Tuple[float, np.ndarray, Any]] = []
        scl_keys: List[Tuple[float, np.ndarray, Any]] = []

        for kf in sorted_kfs:
            tk = max(0.0, min(duration, float(kf["t"])))
            ease = kf.get("ease", tr_ease)
            pv = np.asarray(kf["pos"], dtype=np.float64) if kf.get("pos") is not None else np.zeros(3)
            qv = parse_rotation_gck(kf, tr_euler)
            if qv is None:
                qv = quat_identity()
            if kf.get("hide", False):
                sv = np.array([1e-5, 1e-5, 1e-5], dtype=np.float64)
            elif kf.get("scale") is not None:
                sv_raw = kf["scale"]
                sv = np.array([float(sv_raw)] * 3) if isinstance(sv_raw, (int, float)) else np.asarray(sv_raw, dtype=np.float64)
            else:
                sv = np.ones(3, dtype=np.float64)
            pos_keys.append((tk, pv, ease))
            rot_keys.append((tk, qv, ease))
            scl_keys.append((tk, sv, ease))

        if loop and pos_keys[-1][0] < duration - 1e-5:
            pos_keys.append((duration, pos_keys[0][1].copy(), tr_ease))
            rot_keys.append((duration, rot_keys[0][1].copy(), tr_ease))
            scl_keys.append((duration, scl_keys[0][1].copy(), tr_ease))

        cont_quats = ensure_quat_continuity([r[1] for r in rot_keys])
        rot_keys = [(rot_keys[i][0], cont_quats[i], rot_keys[i][2]) for i in range(len(rot_keys))]

        # Convert GCK bone-parent-space delta -> Blender PoseBone local delta using bone rest matrix
        rest_bone_mat3 = pb.bone.matrix_local.to_3x3()
        rest_parent_mat3 = pb.parent.bone.matrix_local.to_3x3() if pb.parent else Matrix.Identity(3)
        # In Blender, PoseBone.location & rotation_quaternion are expressed in the bone's own rest frame
        bone_rest_inv = rest_bone_mat3.inverted()

        for f_idx in range(n_frames + 1):
            t_sec = duration * f_idx / n_frames
            dp_gck = eval_keyframe_vec3(pos_keys, t_sec, loop)
            dq_gck = eval_keyframe_quat(rot_keys, t_sec, loop)
            ds_val = eval_keyframe_vec3(scl_keys, t_sec, loop)

            # Convert delta translation from parent-frame GCK -> Blender armature -> bone local
            dp_arm = rest_parent_mat3 @ gck_vec_to_blender(dp_gck)
            pb.location = bone_rest_inv @ dp_arm

            # Convert delta rotation from GCK local -> Blender bone local
            dq_b = gck_quat_to_blender(dq_gck)
            # Conjugate into bone local frame: R_local = rest_inv * (rest * dq_b) -> for local post-multiply, dq_b directly in bone space if bone aligns with rest
            # Use similarity transform from armature space into bone rest space so rotations match GCK +X/+Y/-Z intuition!
            R_delta_arm = dq_b.to_matrix()
            R_delta_bone = bone_rest_inv @ (rest_parent_mat3 @ R_delta_arm @ rest_parent_mat3.inverted()) @ rest_bone_mat3
            pb.rotation_quaternion = R_delta_bone.to_quaternion().normalized()
            pb.scale = Vector((float(ds_val[0]), float(ds_val[1]), float(ds_val[2])))

            pb.keyframe_insert(data_path="location", frame=f_idx)
            pb.keyframe_insert(data_path="rotation_quaternion", frame=f_idx)
            pb.keyframe_insert(data_path="scale", frame=f_idx)

    # ------------------------------------------------------------------
    # 3. Create IK Targets, Pole Targets, Constraints & Keyframes
    # ------------------------------------------------------------------
    temp_empties: List[Any] = []
    for ch in ik_runtime_chains:
        spec = ch["spec"]
        cname = ch["name"]
        eff_name = ch["effector"]
        space = str(spec.get("space", "world")).lower()
        ch_ease = spec.get("default_ease", default_ease)
        ch_euler = str(spec.get("euler_order", euler_order)).upper()
        match_rot = bool(spec.get("match_rotation", False))
        iterations = int(spec.get("iterations", 500))

        # Target empty
        tgt = bpy.data.objects.new(f"_GCK_IKTgt_{cname}", None)
        tgt.empty_display_type = "SPHERE"
        tgt.empty_display_size = 0.04
        tgt.rotation_mode = "QUATERNION"
        scene.collection.objects.link(tgt)
        temp_empties.append(tgt)

        # Optional attachment to a moving bone in the same armature (e.g. Magazine, PistolRoot, SteeringWheel)
        attach_bone = spec.get("attach_to_bone")
        if attach_bone:
            ab_name = resolve_bone_name(arm, str(attach_bone))
            tgt.parent = arm
            tgt.parent_type = "BONE"
            tgt.parent_bone = ab_name

        # Parse target_keys
        tkeys_raw = sorted(spec.get("target_keys", []), key=lambda k: float(k["t"]))
        if not tkeys_raw:
            raise SystemExit(f"IK chain '{cname}' must specify at least one entry in `target_keys`.")

        t_pos_keys: List[Tuple[float, np.ndarray, Any]] = []
        t_rot_keys: List[Tuple[float, np.ndarray, Any]] = []
        t_inf_keys: List[Tuple[float, float, Any]] = []
        has_any_rot = False

        for kf in tkeys_raw:
            tk = max(0.0, min(duration, float(kf["t"])))
            ease = kf.get("ease", ch_ease)
            pv = np.asarray(kf.get("pos", [0.0, 0.0, 0.0]), dtype=np.float64)
            qv = parse_rotation_gck(kf, ch_euler)
            if qv is not None:
                has_any_rot = True
            else:
                qv = quat_identity()
            inf = float(kf.get("influence", 1.0))
            t_pos_keys.append((tk, pv, ease))
            t_rot_keys.append((tk, qv, ease))
            t_inf_keys.append((tk, inf, ease))

        if loop and t_pos_keys[-1][0] < duration - 1e-5:
            t_pos_keys.append((duration, t_pos_keys[0][1].copy(), ch_ease))
            t_rot_keys.append((duration, t_rot_keys[0][1].copy(), ch_ease))
            t_inf_keys.append((duration, t_inf_keys[0][1], ch_ease))

        cont_tquats = ensure_quat_continuity([r[1] for r in t_rot_keys])
        t_rot_keys = [(t_rot_keys[i][0], cont_tquats[i], t_rot_keys[i][2]) for i in range(len(t_rot_keys))]

        # Optional pole target empty
        pole_obj = None
        pole_keys: List[Tuple[float, np.ndarray, Any]] = []
        if spec.get("pole_keys"):
            for kf in sorted(spec["pole_keys"], key=lambda k: float(k["t"])):
                pole_keys.append((
                    max(0.0, min(duration, float(kf["t"]))),
                    np.asarray(kf["pos"], dtype=np.float64),
                    kf.get("ease", ch_ease),
                ))
        elif spec.get("pole") is not None:
            pole_keys.append((0.0, np.asarray(spec["pole"], dtype=np.float64), "linear"))

        if pole_keys:
            pole_obj = bpy.data.objects.new(f"_GCK_IKPole_{cname}", None)
            pole_obj.empty_display_type = "PLAIN_AXES"
            pole_obj.empty_display_size = 0.06
            scene.collection.objects.link(pole_obj)
            temp_empties.append(pole_obj)

        # Tiny pose pre-bend on middle helper bone(s) to break 180-degree collinear rest-pose singularity!
        for h_mid in ch["h_names"][1:]:
            hpb = arm.pose.bones[h_mid]
            hpb.rotation_mode = "XYZ"
            # Bend slightly toward local +Z (which we aligned with the pole direction!)
            hpb.rotation_euler = (math.radians(2.0), 0.0, 0.0)

        # Attach Blender IK constraint on the last helper bone H_{len-1}
        ik_pb = arm.pose.bones[ch["h_names"][-1]]
        ik_con = ik_pb.constraints.new("IK")
        ik_con.name = f"GCK_IK_{cname}"
        ik_con.target = tgt
        ik_con.chain_count = ch["actual_len"]
        ik_con.use_tail = True
        ik_con.iterations = iterations
        if pole_obj is not None:
            ik_con.pole_target = pole_obj

        # Attach COPY_TRANSFORMS from each follower F_i -> real deform bone B_i (with animated influence!)
        copy_cons = []
        for i, f_name in enumerate(ch["f_names"]):
            deform_name = ch["chain_bones"][i]
            dpb = arm.pose.bones[deform_name]
            con = dpb.constraints.new("COPY_TRANSFORMS")
            con.name = f"GCK_IKCopy_{cname}_{i}"
            con.target = arm
            con.subtarget = f_name
            copy_cons.append(con)

        # Optional effector orientation lock/matching on effector bone (e.g. flat foot on floor or held weapon grip)
        rot_con = None
        if match_rot or has_any_rot:
            eff_pb = arm.pose.bones[eff_name]
            rot_con = eff_pb.constraints.new("COPY_ROTATION")
            rot_con.name = f"GCK_IKRot_{cname}"
            rot_con.target = tgt
            rot_con.target_space = "WORLD"
            rot_con.owner_space = "WORLD"

        # Keyframe target, pole, and FK/IK blend influence across every frame
        rest_eff_w = ch["rest_eff_world"]
        rest_eff_rot_w = ch["rest_eff_rot_world"]
        for f_idx in range(n_frames + 1):
            t_sec = duration * f_idx / n_frames
            p_gck = eval_keyframe_vec3(t_pos_keys, t_sec, loop)
            q_gck = eval_keyframe_quat(t_rot_keys, t_sec, loop)
            inf_val = max(0.0, min(1.0, eval_keyframe_scalar(t_inf_keys, t_sec, loop, duration)))

            p_b = gck_vec_to_blender(p_gck)
            if attach_bone:
                tgt.location = p_b
            elif space == "relative":
                tgt.location = rest_eff_w + p_b
            else:
                tgt.location = p_b
            tgt.keyframe_insert(data_path="location", frame=f_idx)

            if rot_con is not None:
                q_delta_b = gck_quat_to_blender(q_gck)
                tgt.rotation_quaternion = (q_delta_b @ rest_eff_rot_w).normalized()
                tgt.keyframe_insert(data_path="rotation_quaternion", frame=f_idx)
                rot_con.influence = inf_val
                rot_con.keyframe_insert(data_path="influence", frame=f_idx)

            for con in copy_cons:
                con.influence = inf_val
                con.keyframe_insert(data_path="influence", frame=f_idx)

            if pole_obj is not None:
                pp_gck = eval_keyframe_vec3(pole_keys, t_sec, loop)
                pole_obj.location = gck_vec_to_blender(pp_gck)
                pole_obj.keyframe_insert(data_path="location", frame=f_idx)

        # Calibrate exact pole_angle for this specific chain (works on ANY limb/roll/rest-bend!)
        if pole_obj is not None:
            user_pa = spec.get("pole_angle_deg", "auto")
            if user_pa is not None and str(user_pa).lower() != "auto":
                ik_con.pole_angle = math.radians(float(user_pa))
            else:
                h_root_pb = arm.pose.bones[ch["h_names"][0]]
                h_mid_pb = arm.pose.bones[ch["h_names"][max(1, len(ch["h_names"]) // 2)]] if len(ch["h_names"]) >= 2 else h_root_pb
                h_end_pb = arm.pose.bones[ch["h_names"][-1]]

                # Find the most bent active frame across the clip to calibrate pole_angle accurately
                chain_full_len = sum((arm.data.bones[hn].tail_local - arm.data.bones[hn].head_local).length for hn in ch["h_names"])
                best_cal_frame = 0
                min_reach_ratio = 999.0
                for sf in sorted({round(n_frames * k / 12.0) for k in range(13)}):
                    scene.frame_set(sf)
                    bpy.context.view_layer.update()
                    r_pos = arm.matrix_world @ h_root_pb.head
                    t_pos = tgt.matrix_world.translation
                    ratio = (t_pos - r_pos).length / max(1e-5, chain_full_len)
                    if ratio < min_reach_ratio:
                        min_reach_ratio = ratio
                        best_cal_frame = sf

                scene.frame_set(best_cal_frame)
                bpy.context.view_layer.update()
                pole_w = pole_obj.matrix_world.translation.copy()

                def eval_pole_dot(pa_deg: float) -> float:
                    ik_con.pole_angle = math.radians(pa_deg)
                    bpy.context.view_layer.update()
                    rp = arm.matrix_world @ h_root_pb.head
                    mp = arm.matrix_world @ h_mid_pb.head
                    ep = arm.matrix_world @ h_end_pb.tail
                    chord = ep - rp
                    if chord.length < 1e-6:
                        return -2.0
                    cn = chord.normalized()
                    m_perp = (mp - rp) - cn * (mp - rp).dot(cn)
                    p_perp = (pole_w - rp) - cn * (pole_w - rp).dot(cn)
                    if m_perp.length < 1e-5 or p_perp.length < 1e-5:
                        return -2.0
                    return float(m_perp.normalized().dot(p_perp.normalized()))

                best_deg, best_dot = 0.0, -9.0
                for deg in range(-180, 180, 15):
                    d = eval_pole_dot(float(deg))
                    if d > best_dot:
                        best_dot, best_deg = d, float(deg)
                for deg in range(int(best_deg) - 14, int(best_deg) + 15):
                    d = eval_pole_dot(float(deg))
                    if d > best_dot:
                        best_dot, best_deg = d, float(deg)
                ik_con.pole_angle = math.radians(best_deg)
                print(f"Auto-calibrated IK pole_angle for '{cname}': {best_deg:+.1f} deg (frame={best_cal_frame}, dot={best_dot:+.5f})")
                scene.frame_set(0)

    # Optionally save editable .blend WITH live IK empties & constraints intact before baking!
    if args.save_blend:
        bpath = Path(args.save_blend).resolve()
        bpath.parent.mkdir(parents=True, exist_ok=True)
        bpy.ops.wm.save_as_mainfile(filepath=str(bpath))
        print(f"Saved live IK Blender scene -> {bpath}")

    # ------------------------------------------------------------------
    # 4. Visual-Bake Solved IK+FK Pose onto Real Deform Bones & Clean Up
    # ------------------------------------------------------------------
    bpy.ops.object.select_all(action="DESELECT")
    arm.select_set(True)
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.mode_set(mode="POSE")
    bpy.ops.pose.select_all(action="DESELECT")

    helper_set = set(helper_bone_names)
    for pb in arm.pose.bones:
        if pb.name not in helper_set:
            if hasattr(pb, "select"):
                pb.select = True
            else:
                pb.bone.select = True

    bpy.ops.nla.bake(
        frame_start=0,
        frame_end=n_frames,
        step=1,
        only_selected=True,
        visual_keying=True,
        clear_constraints=True,
        clear_parents=False,
        use_current_action=True,
        bake_types={"POSE"},
    )
    bpy.ops.object.mode_set(mode="OBJECT")

    # Remove temporary proxy IK bones and target/pole empties before exporting temp solved GLB
    if helper_bone_names:
        bpy.ops.object.mode_set(mode="EDIT")
        for hname in helper_bone_names:
            eb = arm.data.edit_bones.get(hname)
            if eb is not None:
                arm.data.edit_bones.remove(eb)
        bpy.ops.object.mode_set(mode="OBJECT")

    for emp in temp_empties:
        bpy.data.objects.remove(emp, do_unlink=True)

    # Export clean baked animation via Blender glTF exporter to temp_glb
    out_temp = Path(args._temp_glb).resolve()
    op_props = set(bpy.ops.export_scene.gltf.get_rna_type().properties.keys())
    desired = {
        "filepath": str(out_temp),
        "export_format": "GLB",
        "export_yup": True,
        "export_materials": "NONE",       # Only need solved skeleton + animation tracks!
        "export_texcoords": False,
        "export_normals": False,
        "export_skins": True,
        "export_animations": True,
        "export_animation_mode": "ACTIVE_ACTIONS",
        "export_bake_animation": True,
        "export_force_sampling": True,
        "export_optimize_animation_size": False,
    }
    filtered = {k: v for k, v in desired.items() if k in op_props}
    bpy.ops.export_scene.gltf(**filtered)
    return 0


def main() -> int:
    try:
        import bpy  # noqa: F401
        in_blender = True
    except ImportError:
        in_blender = False

    if not in_blender:
        return host_main()
    return blender_main()


if __name__ == "__main__":
    sys.exit(main())
