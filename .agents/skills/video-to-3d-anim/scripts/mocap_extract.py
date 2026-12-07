#!/usr/bin/env python3
"""
Optional Computer-Vision 3D Mocap Extractor for GameCreationKit.

Extracts 3D skeletal motion from humanoid video using OpenCV + MediaPipe Pose,
smooths trajectories with SciPy Savitzky-Golay filtering, solves hierarchical
local joint rotations aligned to a target .glb skeleton's rest pose, and writes
an editable JSON animation recipe ready for `glb_tool.py bake`.

Optional dependencies (installed only when CV mocap mode is needed):
  python -m pip install opencv-python mediapipe
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np

# Reuse GLB skeleton utilities from sibling glb_tool.py
SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from glb_tool import (  # noqa: E402
    GlbAsset,
    build_parent_map,
    collect_skin_nodes,
    compute_world_matrices,
    ensure_quat_continuity,
    mat3_to_quat,
    node_rest_trs,
    quat_conj,
    quat_identity,
    quat_mul,
    quat_normalize,
    quat_to_mat3,
)

# MediaPipe Pose 33-landmark indices
MP = {
    "nose": 0,
    "left_shoulder": 11,
    "right_shoulder": 12,
    "left_elbow": 13,
    "right_elbow": 14,
    "left_wrist": 15,
    "right_wrist": 16,
    "left_index": 19,
    "right_index": 20,
    "left_hip": 23,
    "right_hip": 24,
    "left_knee": 25,
    "right_knee": 26,
    "left_ankle": 27,
    "right_ankle": 28,
    "left_foot_index": 31,
    "right_foot_index": 32,
}

# Canonical humanoid bone slots -> common name aliases across Mixamo / Unity / Rigify / UE / GCK
CANONICAL_ALIASES: Dict[str, List[str]] = {
    "Hips": ["hips", "pelvis", "mixamorig:hips", "root_hips", "bip01_pelvis"],
    "Spine": ["spine", "spine1", "spine_01", "mixamorig:spine", "abdomen"],
    "Chest": ["spine2", "chest", "upperchest", "spine_02", "spine_03", "mixamorig:spine2"],
    "Neck": ["neck", "neck_01", "mixamorig:neck"],
    "Head": ["head", "mixamorig:head"],
    "LeftUpperArm": ["leftarm", "leftupperarm", "upperarm_l", "upper_arm.l", "mixamorig:leftarm", "l_upperarm"],
    "LeftLowerArm": ["leftforearm", "leftlowerarm", "lowerarm_l", "forearm.l", "mixamorig:leftforearm", "l_forearm"],
    "LeftHand": ["lefthand", "hand_l", "hand.l", "mixamorig:lefthand", "l_hand"],
    "RightUpperArm": ["rightarm", "rightupperarm", "upperarm_r", "upper_arm.r", "mixamorig:rightarm", "r_upperarm"],
    "RightLowerArm": ["rightforearm", "rightlowerarm", "lowerarm_r", "forearm.r", "mixamorig:rightforearm", "r_forearm"],
    "RightHand": ["righthand", "hand_r", "hand.r", "mixamorig:righthand", "r_hand"],
    "LeftUpperLeg": ["leftupleg", "leftupperleg", "thigh_l", "thigh.l", "mixamorig:leftupleg", "l_thigh"],
    "LeftLowerLeg": ["leftleg", "leftlowerleg", "calf_l", "shin.l", "mixamorig:leftleg", "l_calf"],
    "LeftFoot": ["leftfoot", "foot_l", "foot.l", "mixamorig:leftfoot", "l_foot"],
    "RightUpperLeg": ["rightupleg", "rightupperleg", "thigh_r", "thigh.r", "mixamorig:rightupleg", "r_thigh"],
    "RightLowerLeg": ["rightleg", "rightlowerleg", "calf_r", "shin.r", "mixamorig:rightleg", "r_calf"],
    "RightFoot": ["rightfoot", "foot_r", "foot.r", "mixamorig:rightfoot", "r_foot"],
}

# Direction pairs (start -> end landmark) defining each canonical bone's aim vector
BONE_LANDMARK_SEGMENTS: Dict[str, Tuple[str, str]] = {
    "Spine": ("hip_mid", "shoulder_mid"),
    "Chest": ("hip_mid", "shoulder_mid"),
    "Neck": ("shoulder_mid", "nose"),
    "Head": ("shoulder_mid", "nose"),
    "LeftUpperArm": ("left_shoulder", "left_elbow"),
    "LeftLowerArm": ("left_elbow", "left_wrist"),
    "LeftHand": ("left_wrist", "left_index"),
    "RightUpperArm": ("right_shoulder", "right_elbow"),
    "RightLowerArm": ("right_elbow", "right_wrist"),
    "RightHand": ("right_wrist", "right_index"),
    "LeftUpperLeg": ("left_hip", "left_knee"),
    "LeftLowerLeg": ("left_knee", "left_ankle"),
    "LeftFoot": ("left_ankle", "left_foot_index"),
    "RightUpperLeg": ("right_hip", "right_knee"),
    "RightLowerLeg": ("right_knee", "right_ankle"),
    "RightFoot": ("right_ankle", "right_foot_index"),
}

# Parent-to-child evaluation order (top-down)
EVAL_ORDER = [
    "Hips", "Spine", "Chest", "Neck", "Head",
    "LeftUpperArm", "LeftLowerArm", "LeftHand",
    "RightUpperArm", "RightLowerArm", "RightHand",
    "LeftUpperLeg", "LeftLowerLeg", "LeftFoot",
    "RightUpperLeg", "RightLowerLeg", "RightFoot",
]


def check_dependencies() -> Tuple[bool, List[str]]:
    missing = []
    for mod, pkg in (("cv2", "opencv-python"), ("mediapipe", "mediapipe"), ("scipy", "scipy")):
        try:
            __import__(mod)
        except ImportError:
            missing.append(pkg)
    return len(missing) == 0, missing


def quat_from_two_vectors(v_from: np.ndarray, v_to: np.ndarray) -> np.ndarray:
    a = np.asarray(v_from, dtype=np.float64)
    b = np.asarray(v_to, dtype=np.float64)
    na, nb = float(np.linalg.norm(a)), float(np.linalg.norm(b))
    if na < 1e-8 or nb < 1e-8:
        return quat_identity()
    a /= na
    b /= nb
    dot = float(np.clip(np.dot(a, b), -1.0, 1.0))
    if dot > 0.999999:
        return quat_identity()
    if dot < -0.999999:
        ortho = np.cross(np.array([1.0, 0.0, 0.0]), a)
        if float(np.linalg.norm(ortho)) < 1e-6:
            ortho = np.cross(np.array([0.0, 1.0, 0.0]), a)
        ortho /= float(np.linalg.norm(ortho))
        return np.array([ortho[0], ortho[1], ortho[2], 0.0], dtype=np.float64)
    c = np.cross(a, b)
    q = np.array([c[0], c[1], c[2], 1.0 + dot], dtype=np.float64)
    return quat_normalize(q)


def auto_map_skeleton(gltf: dict, custom_map: Optional[Dict[str, str]] = None) -> Dict[str, int]:
    nodes = gltf.get("nodes", [])
    skin_nodes = collect_skin_nodes(gltf, 0) if gltf.get("skins") else list(range(len(nodes)))
    name_to_node = {str(nodes[i].get("name", "")).lower(): i for i in skin_nodes}
    exact_to_node = {str(nodes[i].get("name", "")): i for i in skin_nodes}

    mapping: Dict[str, int] = {}
    if custom_map:
        for slot, bone_name in custom_map.items():
            if bone_name in exact_to_node:
                mapping[slot] = exact_to_node[bone_name]
            elif bone_name.lower() in name_to_node:
                mapping[slot] = name_to_node[bone_name.lower()]

    for slot, aliases in CANONICAL_ALIASES.items():
        if slot in mapping:
            continue
        for alias in aliases:
            if alias in name_to_node:
                mapping[slot] = name_to_node[alias]
                break
        if slot in mapping:
            continue
        # Substring fallback (e.g. Character_LeftUpperArm)
        for alias in aliases:
            found = next((ni for nm, ni in name_to_node.items() if nm.endswith(alias)), None)
            if found is not None:
                mapping[slot] = found
                break
    return mapping


def mp_to_gck_point(lm) -> np.ndarray:
    """
    Converts MediaPipe world coordinates (+X right in image, +Y down, +Z away from camera)
    into GameCreationKit RH (+X right, +Y up, -Z forward).
    """
    return np.array([-float(lm.x), -float(lm.y), -float(lm.z)], dtype=np.float64)


def extract_pose_sequence(
    video_path: Path,
    start: float,
    end: Optional[float],
    target_fps: float,
    model_complexity: int,
) -> Tuple[np.ndarray, np.ndarray]:
    import cv2
    import mediapipe as mp

    cap = cv2.VideoCapture(str(video_path))
    if not cap.isOpened():
        raise RuntimeError(f"Could not open video: {video_path}")

    src_fps = float(cap.get(cv2.CAP_PROP_FPS)) or 30.0
    total_frames = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    src_dur = total_frames / src_fps if total_frames > 0 else 0.0
    t0 = max(0.0, start)
    t1 = src_dur if end is None else min(src_dur, end)
    stride = max(1, int(round(src_fps / max(1.0, target_fps))))

    start_frame = int(round(t0 * src_fps))
    end_frame = int(round(t1 * src_fps)) if t1 > t0 else total_frames
    cap.set(cv2.CAP_PROP_POS_FRAMES, start_frame)

    times_list: List[float] = []
    pts_list: List[np.ndarray] = []
    last_valid: Optional[np.ndarray] = None

    with mp.solutions.pose.Pose(
        static_image_mode=False,
        model_complexity=model_complexity,
        smooth_landmarks=True,
        min_detection_confidence=0.5,
        min_tracking_confidence=0.5,
    ) as pose:
        f_idx = start_frame
        while f_idx <= end_frame:
            ok, bgr = cap.read()
            if not ok or bgr is None:
                break
            if (f_idx - start_frame) % stride == 0:
                rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
                res = pose.process(rgb)
                if res.pose_world_landmarks:
                    lms = res.pose_world_landmarks.landmark
                    pts = np.array([mp_to_gck_point(lm) for lm in lms], dtype=np.float64)
                    last_valid = pts
                elif last_valid is not None:
                    pts = last_valid.copy()
                else:
                    f_idx += 1
                    continue
                times_list.append((f_idx - start_frame) / src_fps)
                pts_list.append(pts)
            f_idx += 1

    cap.release()
    if len(times_list) < 2:
        raise RuntimeError("MediaPipe Pose detected fewer than 2 valid frames in the video.")
    return np.asarray(times_list, dtype=np.float64), np.asarray(pts_list, dtype=np.float64)


def smooth_landmarks(pts_seq: np.ndarray, window: int) -> np.ndarray:
    if window < 5 or len(pts_seq) < window:
        return pts_seq
    from scipy.signal import savgol_filter
    w = window if window % 2 == 1 else window + 1
    w = min(w, len(pts_seq) if len(pts_seq) % 2 == 1 else len(pts_seq) - 1)
    if w < 5:
        return pts_seq
    out = np.empty_like(pts_seq)
    for j in range(pts_seq.shape[1]):
        for c in range(3):
            out[:, j, c] = savgol_filter(pts_seq[:, j, c], window_length=w, polyorder=2)
    return out


def named_landmarks(pts: np.ndarray) -> Dict[str, np.ndarray]:
    d = {name: pts[idx] for name, idx in MP.items()}
    d["hip_mid"] = 0.5 * (d["left_hip"] + d["right_hip"])
    d["shoulder_mid"] = 0.5 * (d["left_shoulder"] + d["right_shoulder"])
    return d


def retarget_to_recipe(
    asset: GlbAsset,
    mapping: Dict[str, int],
    times: np.ndarray,
    pts_seq: np.ndarray,
    clip_name: str,
    in_place: bool,
    loop: bool,
) -> dict:
    gltf = asset.gltf
    nodes = gltf.get("nodes", [])
    parents = build_parent_map(gltf)
    bind_world = compute_world_matrices(gltf)

    # Precompute each mapped joint's rest bone direction in world space (toward its primary child)
    children_map: Dict[int, List[int]] = {}
    for idx, nd in enumerate(nodes):
        children_map[idx] = [int(c) for c in nd.get("children", [])]

    rest_dir_world: Dict[str, np.ndarray] = {}
    bind_rot_world: Dict[int, np.ndarray] = {
        i: mat3_to_quat(bind_world[i][:3, :3]) for i in range(len(nodes))
    }

    for slot, ni in mapping.items():
        if slot == "Hips":
            continue
        p0 = bind_world[ni][:3, 3]
        ch_list = children_map.get(ni, [])
        if ch_list:
            # Prefer a child that is also mapped
            mapped_children = [c for c in ch_list if c in mapping.values()]
            c_idx = mapped_children[0] if mapped_children else ch_list[0]
            v = bind_world[c_idx][:3, 3] - p0
            if float(np.linalg.norm(v)) > 1e-6:
                rest_dir_world[slot] = v / float(np.linalg.norm(v))
                continue
        # Fallback bone aim direction in GCK RH (+Y up, +X right)
        if "Arm" in slot or "Hand" in slot:
            rest_dir_world[slot] = np.array([-1.0, 0.0, 0.0] if "Left" in slot else [1.0, 0.0, 0.0])
        elif "Leg" in slot:
            rest_dir_world[slot] = np.array([0.0, -1.0, 0.0])
        elif "Foot" in slot:
            rest_dir_world[slot] = np.array([0.0, 0.0, -1.0])
        else:
            rest_dir_world[slot] = np.array([0.0, 1.0, 0.0])

    # Compute per-frame local rotations and hip translation
    per_slot_quats: Dict[str, List[np.ndarray]] = {s: [] for s in mapping}
    hip_deltas: List[np.ndarray] = []

    lm0 = named_landmarks(pts_seq[0])
    hip0 = lm0["hip_mid"]

    for f in range(len(times)):
        lm = named_landmarks(pts_seq[f])
        # Track live world rotations as we walk top-down
        cur_world_rot: Dict[int, np.ndarray] = dict(bind_rot_world)

        # 1. Hips orientation from pelvis basis (right = left->right hip, up = hip->shoulder)
        if "Hips" in mapping:
            hip_ni = mapping["Hips"]
            right = lm["right_hip"] - lm["left_hip"]
            up = lm["shoulder_mid"] - lm["hip_mid"]
            rn = float(np.linalg.norm(right))
            un = float(np.linalg.norm(up))
            if rn > 1e-6 and un > 1e-6:
                rx = right / rn
                ry = up / un
                rz = np.cross(rx, ry)
                rzn = float(np.linalg.norm(rz))
                if rzn > 1e-6:
                    rz /= rzn
                    ry = np.cross(rz, rx)
                    R_frame = np.column_stack([rx, ry, rz])
                    q_pelvis_world = mat3_to_quat(R_frame)
                else:
                    q_pelvis_world = quat_identity()
            else:
                q_pelvis_world = quat_identity()

            p_ni = parents.get(hip_ni)
            parent_rot = cur_world_rot[p_ni] if p_ni is not None else quat_identity()
            _, rest_r, _ = node_rest_trs(nodes[hip_ni])
            # Delta world rotation applied to bind pose
            q_world = quat_mul(q_pelvis_world, bind_rot_world[hip_ni])
            q_local = quat_mul(quat_conj(parent_rot), q_world)
            q_rel = quat_mul(quat_conj(rest_r), q_local)
            cur_world_rot[hip_ni] = q_world
            per_slot_quats["Hips"].append(q_rel)

            d_hip = lm["hip_mid"] - hip0
            if in_place:
                d_hip = np.array([0.0, d_hip[1], 0.0], dtype=np.float64)
            hip_deltas.append(d_hip)

        # 2. All child bones via aim-vector swing rotation
        for slot in EVAL_ORDER:
            if slot == "Hips" or slot not in mapping or slot not in BONE_LANDMARK_SEGMENTS:
                continue
            ni = mapping[slot]
            a_name, b_name = BONE_LANDMARK_SEGMENTS[slot]
            target_dir = lm[b_name] - lm[a_name]
            tn = float(np.linalg.norm(target_dir))
            if tn < 1e-6:
                per_slot_quats[slot].append(quat_identity())
                continue
            target_dir /= tn

            p_ni = parents.get(ni)
            parent_cur = cur_world_rot[p_ni] if p_ni is not None else quat_identity()
            parent_bind = bind_rot_world[p_ni] if p_ni is not None else quat_identity()
            # Current world direction of the bone before applying this joint's own delta rotation
            q_parent_delta = quat_mul(parent_cur, quat_conj(parent_bind))
            cur_bind_dir = quat_to_mat3(q_parent_delta) @ rest_dir_world[slot]

            q_swing_world = quat_from_two_vectors(cur_bind_dir, target_dir)
            q_world = quat_mul(q_swing_world, quat_mul(q_parent_delta, bind_rot_world[ni]))
            q_local = quat_mul(quat_conj(parent_cur), q_world)
            _, rest_r, _ = node_rest_trs(nodes[ni])
            q_rel = quat_mul(quat_conj(rest_r), q_local)

            cur_world_rot[ni] = q_world
            per_slot_quats[slot].append(q_rel)

    # Assemble editable JSON recipe
    duration = float(times[-1])
    tracks: Dict[str, List[dict]] = {}
    for slot, ni in mapping.items():
        jname = nodes[ni].get("name", f"node_{ni}")
        quats = ensure_quat_continuity(per_slot_quats[slot])
        kfs = []
        for f, t_val in enumerate(times):
            kf: Dict[str, Any] = {
                "t": round(float(t_val), 4),
                "quat": [round(float(x), 5) for x in quats[f]],
                "ease": "linear",
            }
            if slot == "Hips" and f < len(hip_deltas):
                kf["pos"] = [round(float(x), 5) for x in hip_deltas[f]]
            kfs.append(kf)
        tracks[jname] = kfs

    return {
        "name": clip_name,
        "duration": round(duration, 4),
        "fps": 30,
        "space": "relative",
        "rot_compose": "local",
        "default_ease": "linear",
        "loop": loop,
        "deduplicate": True,
        "tracks": tracks,
        "events": [],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Optional CV 3D humanoid mocap extractor -> GCK JSON animation recipe.")
    parser.add_argument("--check", action="store_true", help="Check whether opencv-python and mediapipe are installed.")
    parser.add_argument("video", nargs="?", help="Input video file path.")
    parser.add_argument("--glb", help="Target rigged humanoid .glb file.")
    parser.add_argument("--clip", default="MocapClip", help="Output animation clip name.")
    parser.add_argument("--out", help="Output JSON recipe path.")
    parser.add_argument("--start", type=float, default=0.0, help="Start time in seconds.")
    parser.add_argument("--end", type=float, help="End time in seconds.")
    parser.add_argument("--fps", type=float, default=30.0, help="Extraction sample rate (default: 30).")
    parser.add_argument("--smooth", type=int, default=7, help="Savitzky-Golay smoothing window in frames (odd >= 5, 0 to disable).")
    parser.add_argument("--complexity", type=int, choices=[0, 1, 2], default=1, help="MediaPipe Pose model complexity (default: 1).")
    parser.add_argument("--bone-map", help="Optional JSON file mapping canonical slots (Hips, Spine, LeftUpperArm...) to GLB joint names.")
    parser.add_argument("--in-place", action="store_true", help="Lock horizontal XZ root motion (keep vertical bounce for game locomotion).")
    parser.add_argument("--loop", action="store_true", help="Close start/end poses smoothly for looping clips.")
    args = parser.parse_args()

    ok, missing = check_dependencies()
    if args.check:
        if ok:
            print("CV mocap dependencies OK (opencv-python, mediapipe, scipy).")
            return 0
        print(f"Missing optional CV mocap packages: {', '.join(missing)}")
        print(f"Install with: python -m pip install {' '.join(missing)}")
        return 1

    if not ok:
        print(f"[ERROR] Missing optional packages: {', '.join(missing)}", file=sys.stderr)
        print(f"Install with: python -m pip install {' '.join(missing)}", file=sys.stderr)
        return 2

    if not args.video or not args.glb or not args.out:
        parser.error("video, --glb, and --out are required unless --check is passed.")

    asset = GlbAsset.load(Path(args.glb))
    custom_map = json.loads(Path(args.bone_map).read_text(encoding="utf-8")) if args.bone_map else None
    mapping = auto_map_skeleton(asset.gltf, custom_map)
    if not mapping:
        raise SystemExit(
            "Could not auto-map any humanoid bones in target GLB. "
            "Run `glb_tool.py inspect <model.glb>` and pass a custom `--bone-map` JSON, "
            "or use the Visual Keyframe Authoring workflow for non-humanoid rigs."
        )

    print(f"Mapped {len(mapping)} humanoid bones: { {k: asset.gltf['nodes'][v].get('name', v) for k, v in mapping.items()} }")
    times, pts_seq = extract_pose_sequence(Path(args.video), args.start, args.end, args.fps, args.complexity)
    if args.smooth > 0:
        pts_seq = smooth_landmarks(pts_seq, args.smooth)

    recipe = retarget_to_recipe(asset, mapping, times, pts_seq, args.clip, args.in_place, args.loop)
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(recipe, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Wrote mocap recipe '{args.clip}' ({recipe['duration']:.3f}s, {len(times)} samples, {len(recipe['tracks'])} tracks) -> {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
