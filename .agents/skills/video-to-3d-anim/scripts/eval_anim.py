#!/usr/bin/env python3
"""
Objective 3D Animation Realism & Technical Quality Evaluator for GameCreationKit.

Evaluates a baked glTF (.glb) animation clip across physical and kinematic criteria:
  1. Smoothness & Dynamics : velocity/acceleration/jerk, pops/teleports, high-freq jitter, robotic linear motion
  2. Ground & Foot Contact : ground penetration & foot skating (auto-enabled for humanoid rigs)
  3. Anatomy & Joint Range : extreme twists, spine/neck limits, backward knee bends
  4. Loop Continuity       : start/end pose & velocity seamlessness (for cyclic clips)
  5. Event Alignment       : verifies audio/gameplay events fall cleanly on motion beats
  6. Mesh Clipping (opt.)  : --check-clipping runs Blender BVHTree overlap checks across frames

Outputs a 0-100 (and 0-10) score, PASS / NEEDS_POLISH / FAIL verdict, hard-fail flags,
and timestamped actionable fix recommendations (text or --json).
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
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from glb_tool import (  # noqa: E402
    GlbAsset,
    animation_duration,
    build_parent_map,
    collect_skin_nodes,
    compute_world_matrices,
    node_rest_trs,
    quat_conj,
    quat_mul,
    quat_normalize,
    sample_gltf_animation_at,
)

LOOP_NAME_RE = re.compile(r"(idle|walk|run|jog|sprint|strafe|loop|cycle|breathe|hover)", re.I)


def quat_angle_deg(q0: np.ndarray, q1: np.ndarray) -> float:
    a = quat_normalize(q0)
    b = quat_normalize(q1)
    dot = min(1.0, abs(float(np.dot(a, b))))
    return math.degrees(2.0 * math.acos(dot))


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


# ==============================================================================
# Optional Blender BVHTree Clipping Check (runs inside Blender when --check-clipping)
# ==============================================================================

BLENDER_CLIPPING_SNIPPET = r"""
import json, math, sys
from pathlib import Path
import bpy
from mathutils.bvhtree import BVHTree

argv = sys.argv[sys.argv.index("--") + 1:]
glb_path, clip_name, n_samples = argv[0], argv[1], int(argv[2])

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.fps = 30
bpy.ops.import_scene.gltf(filepath=glb_path)

actions = list(bpy.data.actions)
target = next((a for a in actions if a.name == clip_name), None) or next((a for a in actions if a.name.lower() == clip_name.lower()), None)
if target is None:
    print("CLIPPING_JSON:" + json.dumps({"error": f"Clip {clip_name} not found"}))
    sys.exit(0)

scene_objs = list(scene.objects)
arms = [o for o in scene_objs if o.type == "ARMATURE"]
for o in scene_objs:
    if o.animation_data:
        o.animation_data.use_nla = False
        for tr in list(o.animation_data.nla_tracks):
            o.animation_data.nla_tracks.remove(tr)
for o in (arms if arms else [o for o in scene_objs if o.animation_data]):
    if not o.animation_data:
        o.animation_data_create()
    o.animation_data.action = target
    if hasattr(o.animation_data, "action_slot") and hasattr(target, "slots") and len(target.slots) > 0:
        slot = next((s for s in target.slots if s.identifier == f"OB{o.name}"), target.slots[0])
        o.animation_data.action_slot = slot

mesh_objs = [
    o for o in scene_objs
    if o.type == "MESH" and len(o.data.polygons) > 0 and not o.hide_render and not o.hide_viewport and o.name != "Icosphere"
]
if len(mesh_objs) < 2:
    print("CLIPPING_JSON:" + json.dumps({"checked_meshes": len(mesh_objs), "note": "Single merged mesh; part-vs-part clipping skipped", "new_overlaps": []}))
    sys.exit(0)

# Build parent-child bone adjacency map so natural joint sockets (e.g. Chest <-> Spine, Chest <-> UpperArm) aren't false positives
bone_parent = {}
if arms:
    for b in arms[0].data.bones:
        bone_parent[b.name] = b.parent.name if b.parent else None

mesh_primary_bone = {}
for o in mesh_objs:
    if len(o.vertex_groups) == 1:
        mesh_primary_bone[o.name] = o.vertex_groups[0].name
    elif len(o.vertex_groups) > 1:
        counts = {}
        for v in o.data.vertices:
            for g in v.groups:
                if g.weight > 0.5:
                    bn = o.vertex_groups[g.group].name
                    counts[bn] = counts.get(bn, 0) + 1
        if counts:
            mesh_primary_bone[o.name] = max(counts, key=counts.get)

def is_adjacent_bones(na, nb):
    ba = mesh_primary_bone.get(na)
    bb = mesh_primary_bone.get(nb)
    if not ba or not bb:
        return False
    return ba == bb or bone_parent.get(ba) == bb or bone_parent.get(bb) == ba

deps = bpy.context.evaluated_depsgraph_get()

def get_overlaps():
    trees = {}
    for o in mesh_objs:
        ev = o.evaluated_get(deps)
        dims = ev.dimensions
        if max(dims.x, dims.y, dims.z) < 0.002:
            continue
        trees[o.name] = BVHTree.FromObject(ev, deps)
    names = sorted(trees.keys())
    pairs = {}
    for i in range(len(names)):
        for j in range(i + 1, len(names)):
            a, b = names[i], names[j]
            if is_adjacent_bones(a, b):
                continue
            hits = trees[a].overlap(trees[b])
            if len(hits) >= 4:
                pairs[f"{a} <-> {b}"] = len(hits)
    return pairs

# Baseline overlaps in bind pose (action cleared)
for o in arms:
    o.animation_data.action = None
    for pb in o.pose.bones:
        pb.matrix_basis.identity()
deps.update()
baseline = get_overlaps()

# Rebind action and sample across animation
for o in arms:
    o.animation_data.action = target
    if hasattr(o.animation_data, "action_slot") and hasattr(target, "slots") and len(target.slots) > 0:
        slot = next((s for s in target.slots if s.identifier == f"OB{o.name}"), target.slots[0])
        o.animation_data.action_slot = slot

f0 = int(math.floor(target.frame_range[0]))
f1 = max(f0 + 1, int(math.ceil(target.frame_range[1])))
frames = sorted({f0 + round((f1 - f0) * k / max(1, n_samples - 1)) for k in range(n_samples)})

new_overlaps = []
for f in frames:
    scene.frame_set(f)
    deps.update()
    ov = get_overlaps()
    for pair, cnt in ov.items():
        base_cnt = baseline.get(pair, 0)
        # Flag only genuinely new overlaps (not touching at rest pose)
        if base_cnt == 0 and cnt >= 6:
            new_overlaps.append({"t": round((f - f0) / 30.0, 3), "pair": pair, "poly_hits": cnt})

print("CLIPPING_JSON:" + json.dumps({
    "checked_meshes": len(mesh_objs),
    "baseline_touching_pairs": len(baseline),
    "new_overlaps": new_overlaps,
}))
"""


def run_blender_clipping_check(glb_path: Path, clip_name: str, samples: int, explicit_blender: Optional[str]) -> dict:
    blender_exe = find_blender(explicit_blender)
    if not blender_exe:
        return {"skipped": True, "reason": "Blender not found"}
    cmd = [
        str(blender_exe), "--background", "--factory-startup",
        "--python-expr", BLENDER_CLIPPING_SNIPPET,
        "--", str(glb_path.resolve()), clip_name, str(samples),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    for line in proc.stdout.splitlines():
        if line.startswith("CLIPPING_JSON:"):
            return json.loads(line[len("CLIPPING_JSON:") :])
    return {"error": f"Blender clipping check failed (rc={proc.returncode})", "stderr": proc.stderr[-400:]}


# ==============================================================================
# Core Kinematic & Physical Evaluation
# ==============================================================================

def evaluate_clip(
    glb_path: Path,
    clip_name: str,
    sample_fps: float = 60.0,
    is_loop: Optional[bool] = None,
    in_place: bool = False,
    foot_joints_override: Optional[List[str]] = None,
    recipe_path: Optional[Path] = None,
    check_clipping: bool = False,
    clipping_samples: int = 12,
    explicit_blender: Optional[str] = None,
) -> dict:
    asset = GlbAsset.load(glb_path)
    gltf = asset.gltf
    nodes = gltf.get("nodes", [])
    parents = build_parent_map(gltf)

    anims = gltf.get("animations", [])
    anim_idx = next((i for i, a in enumerate(anims) if a.get("name") == clip_name), None)
    if anim_idx is None:
        anim_idx = next((i for i, a in enumerate(anims) if str(a.get("name", "")).lower() == clip_name.lower()), None)
    if anim_idx is None:
        avail = [a.get("name", f"Anim_{i}") for i, a in enumerate(anims)]
        raise SystemExit(f"Clip '{clip_name}' not found in {glb_path.name}. Available: {avail}")

    anim = anims[anim_idx]
    actual_name = anim.get("name", clip_name)
    dur = animation_duration(asset, anim_idx)

    if is_loop is None:
        is_loop = bool(LOOP_NAME_RE.search(actual_name))

    # Gather skeleton nodes & rest poses
    skin_nodes = collect_skin_nodes(gltf, 0) if gltf.get("skins") else list(range(len(nodes)))
    anim_node_ids = sorted({
        int(ch["target"]["node"])
        for ch in anim.get("channels", [])
        if "node" in ch.get("target", {})
    })
    eval_nodes = sorted(set(skin_nodes) | set(anim_node_ids))

    rest_local = {ni: node_rest_trs(nodes[ni]) for ni in eval_nodes}
    rest_world_mats = compute_world_matrices(gltf)
    rest_world_pos = {ni: rest_world_mats[ni][:3, 3].copy() for ni in eval_nodes}

    # Dense temporal sampling
    n_steps = max(16, int(round(dur * sample_fps)))
    times = np.linspace(0.0, dur, n_steps + 1, dtype=np.float64)
    dt = dur / n_steps

    local_pos: Dict[int, np.ndarray] = {ni: np.zeros((n_steps + 1, 3)) for ni in eval_nodes}
    local_rot: Dict[int, np.ndarray] = {ni: np.zeros((n_steps + 1, 4)) for ni in eval_nodes}
    local_scl: Dict[int, np.ndarray] = {ni: np.ones((n_steps + 1, 3)) for ni in eval_nodes}
    world_pos: Dict[int, np.ndarray] = {ni: np.zeros((n_steps + 1, 3)) for ni in eval_nodes}

    for k, t in enumerate(times):
        ov = sample_gltf_animation_at(asset, anim_idx, float(t))
        wmats = compute_world_matrices(gltf, ov)
        for ni in eval_nodes:
            p, q, s = ov.get(ni, rest_local[ni])
            local_pos[ni][k] = p
            local_rot[ni][k] = quat_normalize(q)
            local_scl[ni][k] = s
            world_pos[ni][k] = wmats[ni][:3, 3]

    hard_fails: List[dict] = []
    warnings: List[dict] = []
    recommendations: List[str] = []

    # ------------------------------------------------------------------
    # 1. Smoothness, Pops, Jitter & Robotic-Linear Detection
    # ------------------------------------------------------------------
    pops: List[dict] = []
    jitter_joints: List[dict] = []
    robotic_joints: List[dict] = []
    joint_peak_speeds: Dict[str, dict] = {}

    for ni in anim_node_ids:
        jname = nodes[ni].get("name", f"node_{ni}")
        p_w = world_pos[ni]
        q_l = local_rot[ni]
        s_l = local_scl[ni]

        # Detect intentional hide/unhide toggles (tiny scale < 0.01)
        hidden = np.min(s_l, axis=1) < 0.01
        hide_transition = np.zeros(n_steps, dtype=bool)
        hide_transition |= hidden[:-1] | hidden[1:]

        step_ang = np.array([quat_angle_deg(q_l[i], q_l[i + 1]) for i in range(n_steps)], dtype=np.float64)
        ang_vel = step_ang / dt  # deg/s

        disp_vec = np.diff(p_w, axis=0)
        step_disp = np.linalg.norm(disp_vec, axis=1)
        lin_vel = step_disp / dt  # m/s

        total_rot = float(np.sum(step_ang[~hide_transition])) if np.any(~hide_transition) else 0.0
        total_disp = float(np.sum(step_disp[~hide_transition])) if np.any(~hide_transition) else 0.0
        if total_rot < 0.5 and total_disp < 0.002:
            continue

        valid_mask = ~hide_transition
        max_ang_v = float(np.max(ang_vel[valid_mask])) if np.any(valid_mask) else 0.0
        max_lin_v = float(np.max(lin_vel[valid_mask])) if np.any(valid_mask) else 0.0
        joint_peak_speeds[jname] = {
            "max_ang_deg_s": round(max_ang_v, 1),
            "max_lin_m_s": round(max_lin_v, 3),
            "total_rot_deg": round(total_rot, 1),
            "total_disp_m": round(total_disp, 3),
        }

        # Pop check: sudden massive angular or positional jump in a single frame
        p90_ang = float(np.percentile(ang_vel[valid_mask], 90)) if np.any(valid_mask) else 0.0
        for i in range(n_steps):
            if hide_transition[i]:
                continue
            if step_ang[i] > 28.0 or (ang_vel[i] > 1400.0 and ang_vel[i] > max(600.0, 5.0 * p90_ang)):
                pops.append({
                    "t": round(float(times[i + 1]), 3),
                    "joint": jname,
                    "type": "angular_pop",
                    "step_deg": round(float(step_ang[i]), 1),
                    "deg_s": round(float(ang_vel[i]), 1),
                })
                break  # Report worst/first pop per joint to keep report readable
            if step_disp[i] > 0.18 and lin_vel[i] > 9.5:
                pops.append({
                    "t": round(float(times[i + 1]), 3),
                    "joint": jname,
                    "type": "position_teleport",
                    "step_m": round(float(step_disp[i]), 3),
                    "m_s": round(float(lin_vel[i]), 2),
                })
                break

        # High-frequency jitter check (frequent velocity reversals on active motion)
        if n_steps >= 10:
            active_steps = (lin_vel > 0.18) & valid_mask
            if int(np.sum(active_steps)) >= 8:
                reversals = 0
                pairs_checked = 0
                for i in range(n_steps - 1):
                    if active_steps[i] and active_steps[i + 1]:
                        pairs_checked += 1
                        v0, v1 = disp_vec[i], disp_vec[i + 1]
                        cos_v = float(np.dot(v0, v1) / max(1e-9, np.linalg.norm(v0) * np.linalg.norm(v1)))
                        if cos_v < -0.25:
                            reversals += 1
                if pairs_checked >= 6 and (reversals / pairs_checked) > 0.25:
                    jitter_joints.append({
                        "joint": jname,
                        "reversal_ratio": round(reversals / pairs_checked, 2),
                    })

        # Robotic linear easing check (only for slower/longer motions >= 0.5s)
        if dur >= 0.5 and total_rot >= 25.0:
            moving = (ang_vel > max(15.0, max_ang_v * 0.2)) & valid_mask
            if int(np.sum(moving)) >= 12:
                mv = ang_vel[moving]
                cv = float(np.std(mv) / max(1e-6, np.mean(mv)))
                if cv < 0.06:
                    robotic_joints.append({"joint": jname, "speed_cv": round(cv, 3)})

    smoothness_score = 100.0
    if pops:
        smoothness_score -= min(55.0, 25.0 * len(pops))
        for p in pops:
            hard_fails.append({"category": "smoothness", "detail": f"Pop/teleport on {p['joint']} at t={p['t']}s ({p})"})
        recommendations.append("Smooth out sudden 1-frame pops/teleports by adding intermediate keyframes or easing curves.")
    if jitter_joints:
        smoothness_score -= min(30.0, 12.0 * len(jitter_joints))
        warnings.append({"category": "smoothness", "detail": f"High-frequency jitter detected on {[j['joint'] for j in jitter_joints]}"})
        recommendations.append("Increase Savitzky-Golay smoothing (--smooth 9 or 11) or reduce dense noisy keyframes.")
    if robotic_joints:
        smoothness_score -= min(18.0, 6.0 * len(robotic_joints))
        warnings.append({"category": "smoothness", "detail": f"Constant linear (robotic) angular speed on {[r['joint'] for r in robotic_joints]}"})
        recommendations.append("Replace linear segments with ease_in_out / smoothstep / ease_out_cubic for natural weight and inertia.")
    smoothness_score = max(0.0, smoothness_score)

    # ------------------------------------------------------------------
    # 2. Ground Contact & Foot Skating (auto-enabled if foot joints exist)
    # ------------------------------------------------------------------
    foot_nodes: List[int] = []
    if foot_joints_override:
        wanted = {x.lower() for x in foot_joints_override}
        foot_nodes = [ni for ni in eval_nodes if str(nodes[ni].get("name", "")).lower() in wanted]
    else:
        for ni in eval_nodes:
            nm = str(nodes[ni].get("name", "")).lower()
            if ("foot" in nm or "ankle" in nm) and "toe" not in nm:
                foot_nodes.append(ni)

    ground_report: Optional[dict] = None
    ground_score: Optional[float] = None
    if foot_nodes:
        penetrations: List[dict] = []
        skating_events: List[dict] = []
        foot_summaries: Dict[str, dict] = {}

        for fni in foot_nodes:
            fname = nodes[fni].get("name", f"node_{fni}")
            p_w = world_pos[fni]
            rest_y = float(rest_world_pos[fni][1])
            ys = p_w[:, 1]
            min_y = float(np.min(ys))
            max_y = float(np.max(ys))

            # Ground penetration below standing rest ankle height
            pen_depth = rest_y - min_y
            if pen_depth > 0.03:
                t_min = float(times[int(np.argmin(ys))])
                penetrations.append({"joint": fname, "t": round(t_min, 3), "depth_m": round(pen_depth, 4)})

            # Contact frames (within 2.5cm of lowest / rest standing height)
            contact_thresh = min(rest_y, min_y) + 0.025
            in_contact = ys <= contact_thresh
            xz_vel = np.linalg.norm(np.diff(p_w[:, [0, 2]], axis=0), axis=1) / dt
            x_vel = np.abs(np.diff(p_w[:, 0])) / dt
            contact_steps = in_contact[:-1] & in_contact[1:]

            if np.any(contact_steps):
                if in_place:
                    # For treadmill in-place locomotion, check lateral X slip only (Z sweeps backward intentionally)
                    max_slip = float(np.max(x_vel[contact_steps]))
                    mean_slip = float(np.mean(x_vel[contact_steps]))
                else:
                    max_slip = float(np.max(xz_vel[contact_steps]))
                    mean_slip = float(np.mean(xz_vel[contact_steps]))
                if max_slip > 0.16:
                    worst_i = int(np.argmax(np.where(contact_steps, x_vel if in_place else xz_vel, 0.0)))
                    skating_events.append({
                        "joint": fname,
                        "t": round(float(times[worst_i]), 3),
                        "peak_slip_m_s": round(max_slip, 3),
                        "mean_slip_m_s": round(mean_slip, 3),
                    })
            else:
                max_slip, mean_slip = 0.0, 0.0

            foot_summaries[fname] = {
                "rest_y_m": round(rest_y, 4),
                "min_y_m": round(min_y, 4),
                "max_y_m": round(max_y, 4),
                "contact_ratio": round(float(np.mean(in_contact)), 2),
                "peak_contact_slip_m_s": round(max_slip, 3),
            }

        ground_score = 100.0
        for pen in penetrations:
            ground_score -= min(40.0, 20.0 + pen["depth_m"] * 200.0)
            if pen["depth_m"] > 0.05:
                hard_fails.append({"category": "ground_contact", "detail": f"Foot {pen['joint']} sinks {pen['depth_m']:.3f}m below ground at t={pen['t']}s"})
            else:
                warnings.append({"category": "ground_contact", "detail": f"Minor foot penetration on {pen['joint']} ({pen['depth_m']:.3f}m) at t={pen['t']}s"})
        for sk in skating_events:
            ground_score -= min(40.0, 15.0 + sk["peak_slip_m_s"] * 35.0)
            if sk["peak_slip_m_s"] > 0.40:
                hard_fails.append({"category": "ground_contact", "detail": f"Severe foot skating on {sk['joint']} ({sk['peak_slip_m_s']:.2f} m/s) at t={sk['t']}s"})
            else:
                warnings.append({"category": "ground_contact", "detail": f"Foot skating on {sk['joint']} ({sk['peak_slip_m_s']:.2f} m/s) at t={sk['t']}s"})
        if penetrations or skating_events:
            recommendations.append("Pin planted feet with Blender IK (`blender_ik_bake.py` with `space: world` or `relative`, `match_rotation: true`).")
        ground_score = max(0.0, ground_score)
        ground_report = {
            "in_place_mode": in_place,
            "feet": foot_summaries,
            "penetrations": penetrations,
            "skating": skating_events,
            "score": round(ground_score, 1),
        }

    # ------------------------------------------------------------------
    # 3. Anatomy & Joint Limits (extreme twists, backward knees, flipped elbows, IK pole check)
    # ------------------------------------------------------------------
    anatomy_issues: List[dict] = []
    backward_knees: List[dict] = []
    elbow_issues: List[dict] = []
    ik_pole_issues: List[dict] = []

    # Auto-detect the rig's canonical horizontal forward & right vectors in glTF Y-up space!
    # Works for both GCK -Z-forward rigs AND standard glTF/Mixamo +Z-forward rigs (e.g. RaiderBruiser.glb).
    rig_forward = np.array([0.0, 0.0, -1.0], dtype=np.float64)
    rig_right = np.array([1.0, 0.0, 0.0], dtype=np.float64)
    for stem in ("upperarm", "shoulder", "thigh", "upperleg", "hand", "foot"):
        n_l = next((n for n in eval_nodes if stem in str(nodes[n].get("name", "")).lower() and any(t in str(nodes[n].get("name", "")).lower() for t in ("left", ".l", "_l"))), None)
        n_r = next((n for n in eval_nodes if stem in str(nodes[n].get("name", "")).lower() and any(t in str(nodes[n].get("name", "")).lower() for t in ("right", ".r", "_r"))), None)
        if n_l is not None and n_r is not None:
            r_to_l = rest_world_pos[n_l] - rest_world_pos[n_r]
            r_to_l[1] = 0.0
            ln = float(np.linalg.norm(r_to_l))
            if ln > 0.02:
                left_dir = r_to_l / ln
                # In Y-up RH: Forward = Left x Up(0,1,0); Right = -Left
                fwd = np.cross(left_dir, np.array([0.0, 1.0, 0.0]))
                fn = float(np.linalg.norm(fwd))
                if fn > 1e-5:
                    rig_forward = fwd / fn
                    rig_right = -left_dir
                    break

    head_ni = next((n for n in eval_nodes if "head" in str(nodes[n].get("name", "")).lower()), None)
    chest_ni = next((n for n in eval_nodes if any(k in str(nodes[n].get("name", "")).lower() for k in ("chest", "spine2", "spine"))), None)

    for ni in anim_node_ids:
        jname = nodes[ni].get("name", f"node_{ni}")
        low = jname.lower()
        rest_q = rest_local[ni][1]
        devs = np.array([quat_angle_deg(rest_q, local_rot[ni][k]) for k in range(n_steps + 1)])
        max_dev = float(np.max(devs))
        t_max = float(times[int(np.argmax(devs))])

        if any(tok in low for tok in ("head", "neck")):
            if max_dev > 125.0:
                anatomy_issues.append({"joint": jname, "t": round(t_max, 3), "max_deg": round(max_dev, 1), "severity": "error"})
            elif max_dev > 85.0:
                anatomy_issues.append({"joint": jname, "t": round(t_max, 3), "max_deg": round(max_dev, 1), "severity": "warn"})
        elif any(tok in low for tok in ("spine", "chest", "waist")):
            if max_dev > 115.0:
                anatomy_issues.append({"joint": jname, "t": round(t_max, 3), "max_deg": round(max_dev, 1), "severity": "error"})
            elif max_dev > 75.0:
                anatomy_issues.append({"joint": jname, "t": round(t_max, 3), "max_deg": round(max_dev, 1), "severity": "warn"})
        elif any(tok in low for tok in ("lowerleg", "calf", "shin", "knee", "lowerarm", "forearm", "elbow")):
            if max_dev > 170.0:
                anatomy_issues.append({"joint": jname, "t": round(t_max, 3), "max_deg": round(max_dev, 1), "severity": "error"})

        # Check knee bend direction relative to hip->ankle chord along detected rig_forward!
        if any(tok in low for tok in ("lowerleg", "calf", "shin", "knee")):
            hip_ni = parents.get(ni)
            foot_child = next((c for c in eval_nodes if parents.get(c) == ni), None)
            if hip_ni is not None and foot_child is not None:
                for k in range(n_steps + 1):
                    p_hip = world_pos[hip_ni][k]
                    p_knee = world_pos[ni][k]
                    p_foot = world_pos[foot_child][k]
                    mid_pt = 0.5 * (p_hip + p_foot)
                    # Negative dot with rig_forward means knee pokes BEHIND the hip-ankle line!
                    fwd_proj = float(np.dot(p_knee - mid_pt, rig_forward))
                    if fwd_proj < -0.06:
                        backward_knees.append({
                            "joint": jname,
                            "t": round(float(times[k]), 3),
                            "behind_m": round(-fwd_proj, 3),
                        })
                        break

        # Check elbow flip / chicken-wing / arm crossing head & midline
        if any(tok in low for tok in ("lowerarm", "forearm", "elbow")):
            sh_ni = parents.get(ni)
            hand_child = next((c for c in eval_nodes if parents.get(c) == ni), None)
            if sh_ni is not None and hand_child is not None:
                is_right = "right" in low or low.endswith("_r") or low.endswith(".r")
                is_left = "left" in low or low.endswith("_l") or low.endswith(".l")
                for k in range(n_steps + 1):
                    p_sh = world_pos[sh_ni][k]
                    p_el = world_pos[ni][k]
                    p_ha = world_pos[hand_child][k]
                    if p_el[1] > max(p_sh[1], p_ha[1]) + 0.07:
                        elbow_issues.append({
                            "joint": jname,
                            "t": round(float(times[k]), 3),
                            "type": "flipped_elbow_above_arm",
                            "elbow_y": round(float(p_el[1]), 3),
                            "max_sh_hand_y": round(float(max(p_sh[1], p_ha[1])), 3),
                        })
                        break
                    if chest_ni is not None and p_ha[1] > p_sh[1]:
                        lat = float(np.dot(p_el - world_pos[chest_ni][k], rig_right))
                        if (is_right and lat < -0.06) or (is_left and lat > 0.06):
                            elbow_issues.append({
                                "joint": jname,
                                "t": round(float(times[k]), 3),
                                "type": "elbow_crossed_midline",
                                "lateral_m": round(lat, 3),
                            })
                            break
                    # 3. Hand/elbow penetrating head clearance sphere
                    if head_ni is not None:
                        p_hd = world_pos[head_ni][k] + np.array([0.0, 0.10, 0.0])
                        if float(np.linalg.norm(p_el - p_hd)) < 0.11 or float(np.linalg.norm(p_ha - p_hd)) < 0.10:
                            elbow_issues.append({
                                "joint": jname,
                                "t": round(float(times[k]), 3),
                                "type": "arm_head_collision",
                            })
                            break

    # If an IK recipe (.ik.json) was provided, verify every IK chain's pole alignment (dot_perp > 0)!
    if recipe_path and recipe_path.is_file():
        rec_data = json.loads(recipe_path.read_text(encoding="utf-8"))
        raw_ik = rec_data.get("ik_chains", [])
        ik_list = list(raw_ik.values()) if isinstance(raw_ik, dict) else (raw_ik if isinstance(raw_ik, list) else [])
        name_to_node = {str(nodes[n].get("name", "")).lower(): n for n in eval_nodes}
        for ch in ik_list:
            eff_name = str(ch.get("effector", ""))
            eff_ni = name_to_node.get(eff_name.lower())
            pole_pos = ch.get("pole")
            if eff_ni is None or pole_pos is None:
                continue
            mid_ni = parents.get(eff_ni)
            root_ni = parents.get(mid_ni) if mid_ni is not None else None
            if mid_ni is None or root_ni is None:
                continue
            pole_v = np.asarray(pole_pos, dtype=np.float64)
            worst_dot = 1.0
            worst_t = 0.0
            for k in range(n_steps + 1):
                rp, mp, ep = world_pos[root_ni][k], world_pos[mid_ni][k], world_pos[eff_ni][k]
                chord = ep - rp
                cl = float(np.linalg.norm(chord))
                if cl < 1e-5:
                    continue
                cn = chord / cl
                m_perp = (mp - rp) - cn * float(np.dot(mp - rp, cn))
                p_perp = (pole_v - rp) - cn * float(np.dot(pole_v - rp, cn))
                ml, pl = float(np.linalg.norm(m_perp)), float(np.linalg.norm(p_perp))
                if ml < 0.03 or pl < 1e-4:
                    continue  # Chain nearly straight at rest; skip
                dot = float(np.dot(m_perp / ml, p_perp / pl))
                if dot < worst_dot:
                    worst_dot = dot
                    worst_t = float(times[k])
            if worst_dot < 0.25:
                ik_pole_issues.append({
                    "chain": ch.get("name", eff_name),
                    "mid_joint": nodes[mid_ni].get("name", str(mid_ni)),
                    "t": round(worst_t, 3),
                    "pole_dot": round(worst_dot, 3),
                })

    anatomy_score = 100.0
    for iss in anatomy_issues:
        if iss["severity"] == "error":
            anatomy_score -= 30.0
            hard_fails.append({"category": "anatomy", "detail": f"Extreme joint rotation on {iss['joint']}: {iss['max_deg']}° at t={iss['t']}s"})
        else:
            anatomy_score -= 10.0
            warnings.append({"category": "anatomy", "detail": f"Large joint rotation on {iss['joint']}: {iss['max_deg']}° at t={iss['t']}s"})
    for bk in backward_knees:
        anatomy_score -= 45.0
        hard_fails.append({"category": "anatomy", "detail": f"Backward knee bend on {bk['joint']} (+{bk['behind_m']}m behind hip-ankle line) at t={bk['t']}s"})
        recommendations.append("Check knee IK pole target direction along the character's forward axis.")
    for ei in elbow_issues:
        anatomy_score -= 40.0
        hard_fails.append({"category": "anatomy", "detail": f"Unnatural arm/elbow pose on {ei['joint']} at t={ei['t']}s ({ei['type']})"})
        recommendations.append("Check arm IK pole target position (elbow pole should sit outward & behind shoulder, e.g. [±0.6, 0.9, +0.5]) and re-bake with auto pole_angle.")
    for pi in ik_pole_issues:
        if pi["pole_dot"] < -0.1:
            anatomy_score -= 45.0
            hard_fails.append({"category": "anatomy", "detail": f"IK chain '{pi['chain']}' ({pi['mid_joint']}) bends AWAY from pole target (dot={pi['pole_dot']}) at t={pi['t']}s"})
        else:
            anatomy_score -= 15.0
            warnings.append({"category": "anatomy", "detail": f"IK chain '{pi['chain']}' ({pi['mid_joint']}) deviates from pole target (dot={pi['pole_dot']}) at t={pi['t']}s"})
    anatomy_score = max(0.0, anatomy_score)

    # ------------------------------------------------------------------
    # 4. Loop Seamlessness (pose + velocity at t=0 vs t=duration)
    # ------------------------------------------------------------------
    loop_report: Optional[dict] = None
    loop_score: Optional[float] = None
    if is_loop:
        max_rot_gap = 0.0
        max_pos_gap = 0.0
        max_vel_gap = 0.0
        worst_joint = ""
        for ni in anim_node_ids:
            jname = nodes[ni].get("name", f"node_{ni}")
            rg = quat_angle_deg(local_rot[ni][0], local_rot[ni][-1])
            pg = float(np.linalg.norm(world_pos[ni][0] - world_pos[ni][-1]))
            v_start = (world_pos[ni][1] - world_pos[ni][0]) / dt
            v_end = (world_pos[ni][-1] - world_pos[ni][-2]) / dt
            vg = float(np.linalg.norm(v_start - v_end))
            if rg > max_rot_gap:
                max_rot_gap = rg
                worst_joint = jname
            max_pos_gap = max(max_pos_gap, pg)
            max_vel_gap = max(max_vel_gap, vg)

        loop_score = 100.0
        if max_rot_gap > 10.0 or max_pos_gap > 0.04:
            loop_score -= 50.0
            hard_fails.append({"category": "loop", "detail": f"Broken loop seam: rot_gap={max_rot_gap:.1f}° ({worst_joint}), pos_gap={max_pos_gap:.3f}m"})
            recommendations.append("Enable `\"loop\": true` in recipe so end pose matches start pose seamlessly.")
        elif max_rot_gap > 2.5 or max_pos_gap > 0.015:
            loop_score -= 20.0
            warnings.append({"category": "loop", "detail": f"Noticeable loop seam: rot_gap={max_rot_gap:.1f}°, pos_gap={max_pos_gap:.3f}m"})
        if max_vel_gap > 1.2:
            loop_score -= 15.0
            warnings.append({"category": "loop", "detail": f"Loop velocity hitch at wrap boundary ({max_vel_gap:.2f} m/s jump)"})
            recommendations.append("Use cyclic `catmull_rom` or matched ease-in/out slopes at t=0 and t=duration to smooth loop wrap.")
        loop_score = max(0.0, loop_score)
        loop_report = {
            "max_rot_gap_deg": round(max_rot_gap, 2),
            "max_pos_gap_m": round(max_pos_gap, 4),
            "max_vel_gap_m_s": round(max_vel_gap, 3),
            "worst_joint": worst_joint,
            "score": round(loop_score, 1),
        }

    # ------------------------------------------------------------------
    # 5. Events Alignment Check
    # ------------------------------------------------------------------
    events = list(anim.get("extras", {}).get("events", []))
    if recipe_path and recipe_path.is_file():
        rec = json.loads(recipe_path.read_text(encoding="utf-8"))
        if not events and rec.get("events"):
            events = rec["events"]

    event_checks: List[dict] = []
    events_score = 100.0
    for ev in events:
        et = float(ev.get("t", -1.0))
        ename = str(ev.get("name", "unnamed"))
        in_range = 0.0 <= et <= dur + 1e-4
        if not in_range:
            events_score -= 30.0
            warnings.append({"category": "events", "detail": f"Event '{ename}' at t={et:.3f}s is outside clip duration {dur:.3f}s"})
        # Find most active joint near event timestamp
        idx_c = int(np.argmin(np.abs(times - et)))
        i0, i1 = max(0, idx_c - 2), min(n_steps - 1, idx_c + 2)
        top_joint = None
        top_activity = 0.0
        for ni in anim_node_ids:
            ang_slice = [quat_angle_deg(local_rot[ni][k], local_rot[ni][k + 1]) / dt for k in range(i0, i1 + 1)]
            lin_slice = [float(np.linalg.norm(world_pos[ni][k + 1] - world_pos[ni][k])) / dt for k in range(i0, i1 + 1)]
            act = max(ang_slice) / 180.0 + max(lin_slice)
            if act > top_activity:
                top_activity = act
                top_joint = nodes[ni].get("name", f"node_{ni}")
        event_checks.append({
            "name": ename,
            "t": round(et, 3),
            "pct": round(100.0 * et / max(dur, 1e-6), 1),
            "in_range": in_range,
            "nearest_active_joint": top_joint,
        })
    events_score = max(0.0, events_score)

    # ------------------------------------------------------------------
    # 6. Optional Blender BVHTree Clipping Check
    # ------------------------------------------------------------------
    clipping_report: Optional[dict] = None
    clipping_score: Optional[float] = None
    if check_clipping:
        clipping_report = run_blender_clipping_check(glb_path, actual_name, clipping_samples, explicit_blender)
        if "new_overlaps" in clipping_report:
            ov = clipping_report["new_overlaps"]
            clipping_score = max(0.0, 100.0 - min(70.0, 20.0 * len(ov)))
            if ov:
                unique_pairs = sorted({x["pair"] for x in ov})
                hard_fails.append({"category": "clipping", "detail": f"New mesh intersections detected ({len(ov)} hits): {unique_pairs[:4]}"})
                recommendations.append("Adjust IK target/pole clearances or FK offsets to eliminate mesh part clipping.")
            clipping_report["score"] = round(clipping_score, 1)

    # ------------------------------------------------------------------
    # Weighted Final Score & Verdict
    # ------------------------------------------------------------------
    weighted_parts: List[Tuple[str, float, float]] = [
        ("smoothness", smoothness_score, 0.35),
        ("anatomy", anatomy_score, 0.25),
    ]
    if ground_score is not None:
        weighted_parts.append(("ground_contact", ground_score, 0.25))
    if loop_score is not None:
        weighted_parts.append(("loop", loop_score, 0.15))
    if clipping_score is not None:
        weighted_parts.append(("clipping", clipping_score, 0.20))
    if events:
        weighted_parts.append(("events", events_score, 0.05))

    w_sum = sum(w for _, _, w in weighted_parts)
    overall_100 = sum(s * w for _, s, w in weighted_parts) / max(1e-6, w_sum)
    if hard_fails:
        overall_100 = min(overall_100, 64.0)

    verdict = "PASS" if (overall_100 >= 80.0 and not hard_fails) else ("NEEDS_POLISH" if overall_100 >= 65.0 else "FAIL")

    return {
        "file": str(glb_path),
        "clip": actual_name,
        "duration_s": round(dur, 4),
        "animated_joints": len(anim_node_ids),
        "is_loop_checked": is_loop,
        "verdict": verdict,
        "score_100": round(overall_100, 1),
        "score_10": round(overall_100 / 10.0, 2),
        "category_scores": {k: round(s, 1) for k, s, _ in weighted_parts},
        "hard_fails": hard_fails,
        "warnings": warnings,
        "recommendations": list(dict.fromkeys(recommendations)),
        "details": {
            "pops": pops,
            "jitter_joints": jitter_joints,
            "robotic_joints": robotic_joints,
            "ground_contact": ground_report,
            "anatomy_issues": anatomy_issues,
            "backward_knees": backward_knees,
            "elbow_issues": elbow_issues,
            "ik_pole_issues": ik_pole_issues,
            "loop": loop_report,
            "events": event_checks,
            "clipping": clipping_report,
            "joint_peak_speeds": joint_peak_speeds,
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Evaluate 3D animation realism & kinematic quality in a GameCreationKit .glb.")
    parser.add_argument("glb", help="Path to rigged & animated .glb file.")
    parser.add_argument("--clip", required=True, help="Animation clip name.")
    parser.add_argument("--fps", type=float, default=60.0, help="Evaluation sampling FPS (default: 60).")
    parser.add_argument("--loop", dest="loop", action="store_true", default=None, help="Force loop continuity check.")
    parser.add_argument("--no-loop", dest="loop", action="store_false", help="Disable auto-detected loop check.")
    parser.add_argument("--in-place", action="store_true", help="Treat clip as in-place treadmill locomotion (checks lateral X slip & Y penetration).")
    parser.add_argument("--foot-joints", help="Comma-separated foot joint names (auto-detected if omitted).")
    parser.add_argument("--recipe", help="Optional recipe JSON path (to also check events if not embedded).")
    parser.add_argument("--check-clipping", action="store_true", help="Run Blender BVHTree mesh self-intersection check across frames.")
    parser.add_argument("--clipping-samples", type=int, default=12, help="Frames sampled for clipping check (default: 12).")
    parser.add_argument("--blender", help="Optional explicit path to blender.exe.")
    parser.add_argument("--json", action="store_true", help="Print full machine-readable JSON report.")
    parser.add_argument("--out-json", help="Save JSON report to file.")
    args = parser.parse_args()

    foot_override = [x.strip() for x in args.foot_joints.split(",") if x.strip()] if args.foot_joints else None
    report = evaluate_clip(
        glb_path=Path(args.glb),
        clip_name=args.clip,
        sample_fps=args.fps,
        is_loop=args.loop,
        in_place=args.in_place,
        foot_joints_override=foot_override,
        recipe_path=Path(args.recipe) if args.recipe else None,
        check_clipping=args.check_clipping,
        clipping_samples=args.clipping_samples,
        explicit_blender=args.blender,
    )

    if args.out_json:
        p = Path(args.out_json)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(f"=== ANIMATION EVALUATION: {report['clip']} ({report['duration_s']:.3f}s) ===")
        print(f"  Verdict : {report['verdict']}  |  Score: {report['score_100']:.1f}/100 ({report['score_10']:.1f}/10)")
        print(f"  Scores  : {report['category_scores']}")
        if report["hard_fails"]:
            print("  HARD FAILS:")
            for hf in report["hard_fails"]:
                print(f"    [FAIL] [{hf['category']}] {hf['detail']}")
        if report["warnings"]:
            print("  WARNINGS:")
            for w in report["warnings"]:
                print(f"    [WARN] [{w['category']}] {w['detail']}")
        if report["recommendations"]:
            print("  RECOMMENDATIONS:")
            for rec in report["recommendations"]:
                print(f"    -> {rec}")
        if report["details"]["events"]:
            print("  EVENTS:")
            for ev in report["details"]["events"]:
                print(f"    - {ev['name']} @ t={ev['t']}s ({ev['pct']}%) nearest_active={ev['nearest_active_joint']}")

    return 0 if report["verdict"] != "FAIL" else 1


if __name__ == "__main__":
    sys.exit(main())
