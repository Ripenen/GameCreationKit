#!/usr/bin/env python3
"""
GameCreationKit glTF 2.0 (.glb) 3D Animation Tool.

Zero heavy dependencies: uses Python stdlib + numpy (and matplotlib only for `preview`).
Designed specifically for GameCreationKit's right-handed (+X right, +Y up, -Z forward)
cgltf + ozz-animation skeletal pipeline.

Subcommands:
  inspect      Dump skeleton hierarchy, rest poses, bounds, and existing animations.
  extract-clip Export an existing .glb animation clip to an editable JSON recipe.
  bake         Compile JSON animation recipe(s) and inject/replace/append into a .glb.
  validate     Verify glTF 2.0 & GameCreationKit cgltf/ozz compatibility.
  preview      Render a multi-frame 3D skinned-mesh + skeleton contact sheet PNG.
"""

from __future__ import annotations

import argparse
import copy
import json
import math
import struct
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

import numpy as np

# glTF 2.0 constants
GLB_MAGIC = 0x46546C67
GLB_VERSION = 2
CHUNK_JSON = 0x4E4F534A
CHUNK_BIN = 0x004E4942

COMP_TYPES: Dict[int, Tuple[np.dtype, int]] = {
    5120: (np.dtype("<i1"), 1),  # BYTE
    5121: (np.dtype("<u1"), 1),  # UNSIGNED_BYTE
    5122: (np.dtype("<i2"), 2),  # SHORT
    5123: (np.dtype("<u2"), 2),  # UNSIGNED_SHORT
    5125: (np.dtype("<u4"), 4),  # UNSIGNED_INT
    5126: (np.dtype("<f4"), 4),  # FLOAT
}

TYPE_NUM_COMPS: Dict[str, int] = {
    "SCALAR": 1,
    "VEC2": 2,
    "VEC3": 3,
    "VEC4": 4,
    "MAT2": 4,
    "MAT3": 9,
    "MAT4": 16,
}

FLOAT_COMP = 5126


# ==============================================================================
# Math Utilities (Right-Handed, Quaternions as [x, y, z, w])
# ==============================================================================

def quat_identity() -> np.ndarray:
    return np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)


def quat_normalize(q: np.ndarray) -> np.ndarray:
    q = np.asarray(q, dtype=np.float64)
    n = float(np.linalg.norm(q))
    if n < 1e-12:
        return quat_identity()
    return q / n


def quat_mul(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    ax, ay, az, aw = float(a[0]), float(a[1]), float(a[2]), float(a[3])
    bx, by, bz, bw = float(b[0]), float(b[1]), float(b[2]), float(b[3])
    return quat_normalize(np.array([
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ], dtype=np.float64))


def quat_conj(q: np.ndarray) -> np.ndarray:
    q = quat_normalize(q)
    return np.array([-q[0], -q[1], -q[2], q[3]], dtype=np.float64)


def quat_from_axis_angle(axis: Sequence[float], angle_deg: float) -> np.ndarray:
    v = np.asarray(axis, dtype=np.float64)
    n = float(np.linalg.norm(v))
    if n < 1e-12 or abs(angle_deg) < 1e-12:
        return quat_identity()
    v = v / n
    half = math.radians(angle_deg) * 0.5
    s = math.sin(half)
    return quat_normalize(np.array([v[0] * s, v[1] * s, v[2] * s, math.cos(half)], dtype=np.float64))


def quat_from_euler_deg(rx: float, ry: float, rz: float, order: str = "XYZ") -> np.ndarray:
    """Intrinsic Euler angles in degrees (e.g. 'XYZ' -> Rx * Ry * Rz, 'YXZ' -> Ry * Rx * Rz)."""
    qx = quat_from_axis_angle((1.0, 0.0, 0.0), rx)
    qy = quat_from_axis_angle((0.0, 1.0, 0.0), ry)
    qz = quat_from_axis_angle((0.0, 0.0, 1.0), rz)
    axis_map = {"X": qx, "Y": qy, "Z": qz}
    q = quat_identity()
    for ch in order.upper():
        if ch not in axis_map:
            raise ValueError(f"Unsupported euler_order '{order}' (expected permutation of XYZ)")
        q = quat_mul(q, axis_map[ch])
    return q


def quat_to_mat3(q: np.ndarray) -> np.ndarray:
    x, y, z, w = quat_normalize(q)
    return np.array([
        [1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - z * w),       2.0 * (x * z + y * w)],
        [2.0 * (x * y + z * w),       1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - x * w)],
        [2.0 * (x * z - y * w),       2.0 * (y * z + x * w),       1.0 - 2.0 * (x * x + y * y)],
    ], dtype=np.float64)


def mat3_to_quat(R: np.ndarray) -> np.ndarray:
    tr = float(R[0, 0] + R[1, 1] + R[2, 2])
    if tr > 0.0:
        s = math.sqrt(tr + 1.0) * 2.0
        q = np.array([(R[2, 1] - R[1, 2]) / s, (R[0, 2] - R[2, 0]) / s, (R[1, 0] - R[0, 1]) / s, 0.25 * s])
    elif R[0, 0] > R[1, 1] and R[0, 0] > R[2, 2]:
        s = math.sqrt(1.0 + R[0, 0] - R[1, 1] - R[2, 2]) * 2.0
        q = np.array([0.25 * s, (R[0, 1] + R[1, 0]) / s, (R[0, 2] + R[2, 0]) / s, (R[2, 1] - R[1, 2]) / s])
    elif R[1, 1] > R[2, 2]:
        s = math.sqrt(1.0 + R[1, 1] - R[0, 0] - R[2, 2]) * 2.0
        q = np.array([(R[0, 1] + R[1, 0]) / s, 0.25 * s, (R[1, 2] + R[2, 1]) / s, (R[0, 2] - R[2, 0]) / s])
    else:
        s = math.sqrt(1.0 + R[2, 2] - R[0, 0] - R[1, 1]) * 2.0
        q = np.array([(R[0, 2] + R[2, 0]) / s, (R[1, 2] + R[2, 1]) / s, 0.25 * s, (R[1, 0] - R[0, 1]) / s])
    return quat_normalize(q)


def quat_to_euler_xyz_deg(q: np.ndarray) -> Tuple[float, float, float]:
    """Converts quaternion to intrinsic XYZ Euler degrees (for human-readable inspection/export)."""
    R = quat_to_mat3(q)
    sy = max(-1.0, min(1.0, float(R[0, 2])))
    ry = math.asin(sy)
    if abs(sy) < 0.999999:
        rx = math.atan2(-R[1, 2], R[2, 2])
        rz = math.atan2(-R[0, 1], R[0, 0])
    else:
        rx = math.atan2(R[2, 1], R[1, 1])
        rz = 0.0
    return (math.degrees(rx), math.degrees(ry), math.degrees(rz))


def quat_slerp(q0: np.ndarray, q1: np.ndarray, u: float) -> np.ndarray:
    a = quat_normalize(q0)
    b = quat_normalize(q1)
    dot = float(np.dot(a, b))
    if dot < 0.0:
        b = -b
        dot = -dot
    dot = max(-1.0, min(1.0, dot))
    if dot > 0.9995:
        return quat_normalize(a + u * (b - a))
    theta = math.acos(dot)
    sin_t = math.sin(theta)
    s0 = math.sin((1.0 - u) * theta) / sin_t
    s1 = math.sin(u * theta) / sin_t
    return quat_normalize(s0 * a + s1 * b)


def trs_to_mat4(t: Sequence[float], q: Sequence[float], s: Sequence[float]) -> np.ndarray:
    M = np.eye(4, dtype=np.float64)
    R = quat_to_mat3(np.asarray(q, dtype=np.float64))
    M[:3, 0] = R[:, 0] * float(s[0])
    M[:3, 1] = R[:, 1] * float(s[1])
    M[:3, 2] = R[:, 2] * float(s[2])
    M[:3, 3] = [float(t[0]), float(t[1]), float(t[2])]
    return M


def decompose_mat4_colmajor(m16: Sequence[float]) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    M = np.asarray(m16, dtype=np.float64).reshape((4, 4), order="F")
    t = M[:3, 3].copy()
    c0, c1, c2 = M[:3, 0].copy(), M[:3, 1].copy(), M[:3, 2].copy()
    sx = float(np.linalg.norm(c0))
    sy = float(np.linalg.norm(c1))
    sz = float(np.linalg.norm(c2))
    if float(np.dot(np.cross(c0, c1), c2)) < 0.0:
        sx = -sx
        c0 = -c0
    R = np.eye(3, dtype=np.float64)
    R[:, 0] = c0 / abs(sx) if abs(sx) > 1e-8 else np.array([1.0, 0.0, 0.0])
    R[:, 1] = c1 / abs(sy) if abs(sy) > 1e-8 else np.array([0.0, 1.0, 0.0])
    R[:, 2] = c2 / abs(sz) if abs(sz) > 1e-8 else np.array([0.0, 0.0, 1.0])
    return t, mat3_to_quat(R), np.array([sx, sy, sz], dtype=np.float64)


# ==============================================================================
# GLB Reader / Writer with Dead-Data Compaction
# ==============================================================================

class GlbAsset:
    def __init__(self, gltf: dict, bin_data: bytes):
        self.gltf = gltf
        self.bin_data = bytearray(bin_data)

    @classmethod
    def load(cls, path: Path) -> "GlbAsset":
        raw = path.read_bytes()
        if len(raw) < 12:
            raise ValueError(f"File too small to be a valid GLB: {path}")
        magic, version, total_len = struct.unpack_from("<III", raw, 0)
        if magic != GLB_MAGIC or version != GLB_VERSION:
            raise ValueError(f"Not a glTF 2.0 binary (.glb): {path}")

        offset = 12
        gltf_json = None
        bin_bytes = b""
        while offset + 8 <= len(raw) and offset < total_len:
            chunk_len, chunk_type = struct.unpack_from("<II", raw, offset)
            offset += 8
            chunk_data = raw[offset : offset + chunk_len]
            offset += chunk_len
            if chunk_type == CHUNK_JSON:
                gltf_json = json.loads(chunk_data.decode("utf-8"))
            elif chunk_type == CHUNK_BIN:
                bin_bytes = chunk_data

        if gltf_json is None:
            raise ValueError(f"GLB missing JSON chunk: {path}")
        return cls(gltf_json, bin_bytes)

    def read_accessor(self, acc_idx: int) -> np.ndarray:
        acc = self.gltf["accessors"][acc_idx]
        if "sparse" in acc:
            raise NotImplementedError("Sparse accessors are not supported in glb_tool.py")
        comp_type = acc["componentType"]
        dtype, comp_size = COMP_TYPES[comp_type]
        ncomp = TYPE_NUM_COMPS[acc["type"]]
        count = int(acc["count"])

        bv_idx = acc.get("bufferView")
        if bv_idx is None:
            arr = np.zeros((count, ncomp), dtype=dtype)
            return arr.reshape((count,)) if ncomp == 1 else arr

        bv = self.gltf["bufferViews"][bv_idx]
        base_offset = int(bv.get("byteOffset", 0)) + int(acc.get("byteOffset", 0))
        elem_size = comp_size * ncomp
        stride = int(bv.get("byteStride", elem_size))

        if stride == elem_size:
            raw = self.bin_data[base_offset : base_offset + count * elem_size]
            arr = np.frombuffer(raw, dtype=dtype, count=count * ncomp).copy()
        else:
            out = bytearray(count * elem_size)
            for i in range(count):
                src_pos = base_offset + i * stride
                out[i * elem_size : (i + 1) * elem_size] = self.bin_data[src_pos : src_pos + elem_size]
            arr = np.frombuffer(out, dtype=dtype, count=count * ncomp).copy()

        if acc.get("normalized", False):
            arr = arr.astype(np.float32)
            if comp_type == 5121:
                arr /= 255.0
            elif comp_type == 5123:
                arr /= 65535.0
            elif comp_type == 5120:
                arr = np.maximum(arr / 127.0, -1.0)
            elif comp_type == 5122:
                arr = np.maximum(arr / 32767.0, -1.0)

        if acc["type"] == "MAT4":
            # glTF MAT4 is column-major; return shape (count, 4, 4) in standard row-major numpy layout
            return arr.reshape((count, 4, 4)).transpose((0, 2, 1))
        if ncomp == 1:
            return arr.reshape((count,))
        return arr.reshape((count, ncomp))

    def append_buffer_view(self, raw: bytes, target: Optional[int] = None, align: int = 4) -> int:
        while len(self.bin_data) % align != 0:
            self.bin_data.append(0)
        offset = len(self.bin_data)
        self.bin_data.extend(raw)
        bv: Dict[str, Any] = {"buffer": 0, "byteOffset": offset, "byteLength": len(raw)}
        if target is not None:
            bv["target"] = target
        bvs = self.gltf.setdefault("bufferViews", [])
        idx = len(bvs)
        bvs.append(bv)
        return idx

    def append_accessor(
        self,
        arr: np.ndarray,
        comp_type: int,
        acc_type: str,
        include_minmax: bool = False,
    ) -> int:
        dtype, _ = COMP_TYPES[comp_type]
        data = np.ascontiguousarray(arr, dtype=dtype)
        count = int(data.shape[0])
        bv_idx = self.append_buffer_view(data.tobytes(), align=4)
        acc: Dict[str, Any] = {
            "bufferView": bv_idx,
            "componentType": comp_type,
            "count": count,
            "type": acc_type,
        }
        if include_minmax and count > 0:
            if acc_type == "SCALAR":
                acc["min"] = [float(np.min(data))]
                acc["max"] = [float(np.max(data))]
            else:
                acc["min"] = [float(x) for x in np.min(data, axis=0)]
                acc["max"] = [float(x) for x in np.max(data, axis=0)]
        accs = self.gltf.setdefault("accessors", [])
        idx = len(accs)
        accs.append(acc)
        return idx

    def compact(self) -> None:
        """Garbage-collects unreferenced accessors and bufferViews and repacks BIN cleanly."""
        gltf = self.gltf
        used_accs: set[int] = set()
        used_bvs: set[int] = set()

        for mesh in gltf.get("meshes", []):
            for prim in mesh.get("primitives", []):
                if "indices" in prim:
                    used_accs.add(prim["indices"])
                for acc_i in prim.get("attributes", {}).values():
                    used_accs.add(acc_i)
                for target in prim.get("targets", []):
                    for acc_i in target.values():
                        used_accs.add(acc_i)

        for skin in gltf.get("skins", []):
            if "inverseBindMatrices" in skin:
                used_accs.add(skin["inverseBindMatrices"])

        for anim in gltf.get("animations", []):
            for smp in anim.get("samplers", []):
                used_accs.add(smp["input"])
                used_accs.add(smp["output"])

        for img in gltf.get("images", []):
            if "bufferView" in img:
                used_bvs.add(img["bufferView"])

        # Collect bufferViews used by kept accessors + extensions (e.g. EXT_meshopt_compression)
        old_accs = gltf.get("accessors", [])
        old_bvs = gltf.get("bufferViews", [])
        for acc_i in used_accs:
            acc = old_accs[acc_i]
            if "bufferView" in acc:
                used_bvs.add(acc["bufferView"])
            sparse = acc.get("sparse")
            if sparse:
                if "indices" in sparse and "bufferView" in sparse["indices"]:
                    used_bvs.add(sparse["indices"]["bufferView"])
                if "values" in sparse and "bufferView" in sparse["values"]:
                    used_bvs.add(sparse["values"]["bufferView"])

        # Keep any bufferView carrying extensions (such as EXT_meshopt_compression)
        for bv_i, bv in enumerate(old_bvs):
            if "extensions" in bv and bv_i in used_bvs:
                used_bvs.add(bv_i)

        # Remap accessors
        acc_remap: Dict[int, int] = {}
        new_accs: List[dict] = []
        for old_i in sorted(used_accs):
            acc_remap[old_i] = len(new_accs)
            new_accs.append(copy.deepcopy(old_accs[old_i]))

        # Remap bufferViews and repack binary buffer
        bv_remap: Dict[int, int] = {}
        new_bvs: List[dict] = []
        new_bin = bytearray()

        for old_i in sorted(used_bvs):
            bv = copy.deepcopy(old_bvs[old_i])
            if bv.get("buffer", 0) != 0:
                bv_remap[old_i] = len(new_bvs)
                new_bvs.append(bv)
                continue

            # Handle EXT_meshopt_compression: relocate compressed slice cleanly
            meshopt = bv.get("extensions", {}).get("EXT_meshopt_compression")
            if meshopt is not None:
                m_off = int(meshopt.get("byteOffset", 0))
                m_len = int(meshopt["byteLength"])
                while len(new_bin) % 4 != 0:
                    new_bin.append(0)
                meshopt["byteOffset"] = len(new_bin)
                new_bin.extend(self.bin_data[m_off : m_off + m_len])
                if "byteOffset" in bv and not bv.get("byteLength", 0):
                    bv["byteOffset"] = 0
                elif "byteOffset" in bv:
                    # Fallback buffer slice if present
                    b_off = int(bv["byteOffset"])
                    b_len = int(bv["byteLength"])
                    if b_off + b_len <= len(self.bin_data) and b_off != m_off:
                        while len(new_bin) % 4 != 0:
                            new_bin.append(0)
                        bv["byteOffset"] = len(new_bin)
                        new_bin.extend(self.bin_data[b_off : b_off + b_len])
                    else:
                        bv["byteOffset"] = meshopt["byteOffset"]
            else:
                b_off = int(bv.get("byteOffset", 0))
                b_len = int(bv["byteLength"])
                while len(new_bin) % 4 != 0:
                    new_bin.append(0)
                bv["byteOffset"] = len(new_bin)
                new_bin.extend(self.bin_data[b_off : b_off + b_len])

            bv_remap[old_i] = len(new_bvs)
            new_bvs.append(bv)

        # Rewrite indices everywhere
        for acc in new_accs:
            if "bufferView" in acc:
                acc["bufferView"] = bv_remap[acc["bufferView"]]
            sparse = acc.get("sparse")
            if sparse:
                if "indices" in sparse and "bufferView" in sparse["indices"]:
                    sparse["indices"]["bufferView"] = bv_remap[sparse["indices"]["bufferView"]]
                if "values" in sparse and "bufferView" in sparse["values"]:
                    sparse["values"]["bufferView"] = bv_remap[sparse["values"]["bufferView"]]

        for mesh in gltf.get("meshes", []):
            for prim in mesh.get("primitives", []):
                if "indices" in prim:
                    prim["indices"] = acc_remap[prim["indices"]]
                for k, v in list(prim.get("attributes", {}).items()):
                    prim["attributes"][k] = acc_remap[v]
                for target in prim.get("targets", []):
                    for k, v in list(target.items()):
                        target[k] = acc_remap[v]

        for skin in gltf.get("skins", []):
            if "inverseBindMatrices" in skin:
                skin["inverseBindMatrices"] = acc_remap[skin["inverseBindMatrices"]]

        for anim in gltf.get("animations", []):
            for smp in anim.get("samplers", []):
                smp["input"] = acc_remap[smp["input"]]
                smp["output"] = acc_remap[smp["output"]]

        for img in gltf.get("images", []):
            if "bufferView" in img:
                img["bufferView"] = bv_remap[img["bufferView"]]

        gltf["accessors"] = new_accs
        gltf["bufferViews"] = new_bvs
        while len(new_bin) % 4 != 0:
            new_bin.append(0)
        self.bin_data = new_bin
        if gltf.get("buffers"):
            gltf["buffers"][0]["byteLength"] = len(self.bin_data)
        else:
            gltf["buffers"] = [{"byteLength": len(self.bin_data)}]

    def save(self, path: Path) -> None:
        while len(self.bin_data) % 4 != 0:
            self.bin_data.append(0)
        if self.gltf.get("buffers"):
            self.gltf["buffers"][0]["byteLength"] = len(self.bin_data)
        else:
            self.gltf["buffers"] = [{"byteLength": len(self.bin_data)}]

        json_bytes = json.dumps(self.gltf, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        while len(json_bytes) % 4 != 0:
            json_bytes += b" "

        total_len = 12 + 8 + len(json_bytes) + 8 + len(self.bin_data)
        header = struct.pack("<III", GLB_MAGIC, GLB_VERSION, total_len)
        json_hdr = struct.pack("<II", len(json_bytes), CHUNK_JSON)
        bin_hdr = struct.pack("<II", len(self.bin_data), CHUNK_BIN)

        path.parent.mkdir(parents=True, exist_ok=True)
        with open(path, "wb") as f:
            f.write(header)
            f.write(json_hdr)
            f.write(json_bytes)
            f.write(bin_hdr)
            f.write(self.bin_data)


# ==============================================================================
# Skeleton / Node Hierarchy Helpers (Matching GameCreationKit Model3D.cpp)
# ==============================================================================

def build_parent_map(gltf: dict) -> Dict[int, int]:
    parents: Dict[int, int] = {}
    for idx, node in enumerate(gltf.get("nodes", [])):
        for ch in node.get("children", []):
            parents[ch] = idx
    return parents


def node_rest_trs(node: dict) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    if "matrix" in node:
        return decompose_mat4_colmajor(node["matrix"])
    t = np.asarray(node.get("translation", [0.0, 0.0, 0.0]), dtype=np.float64)
    r = quat_normalize(np.asarray(node.get("rotation", [0.0, 0.0, 0.0, 1.0]), dtype=np.float64))
    s = np.asarray(node.get("scale", [1.0, 1.0, 1.0]), dtype=np.float64)
    return t, r, s


def collect_skin_nodes(gltf: dict, skin_idx: int = 0) -> List[int]:
    """Collects all joint nodes + their ancestor chain, mirroring Model3D.cpp."""
    skins = gltf.get("skins", [])
    if skin_idx >= len(skins):
        return []
    skin = skins[skin_idx]
    parents = build_parent_map(gltf)
    collected: List[int] = []
    seen: set[int] = set()

    def add_with_ancestors(leaf: int) -> None:
        cur: Optional[int] = leaf
        while cur is not None and cur not in seen:
            seen.add(cur)
            collected.append(cur)
            cur = parents.get(cur)

    if "skeleton" in skin:
        add_with_ancestors(int(skin["skeleton"]))
    for j in skin.get("joints", []):
        add_with_ancestors(int(j))
    return collected


def compute_world_matrices(
    gltf: dict,
    local_overrides: Optional[Dict[int, Tuple[np.ndarray, np.ndarray, np.ndarray]]] = None,
) -> List[np.ndarray]:
    nodes = gltf.get("nodes", [])
    parents = build_parent_map(gltf)
    cache: Dict[int, np.ndarray] = {}

    def get_world(idx: int) -> np.ndarray:
        if idx in cache:
            return cache[idx]
        if local_overrides and idx in local_overrides:
            t, r, s = local_overrides[idx]
        else:
            t, r, s = node_rest_trs(nodes[idx])
        local = trs_to_mat4(t, r, s)
        p = parents.get(idx)
        world = local if p is None else (get_world(p) @ local)
        cache[idx] = world
        return world

    return [get_world(i) for i in range(len(nodes))]


def resolve_node_index(gltf: dict, joint_ref: Any, allowed_nodes: Optional[set[int]] = None) -> int:
    nodes = gltf.get("nodes", [])
    if isinstance(joint_ref, int):
        if 0 <= joint_ref < len(nodes):
            return joint_ref
        raise KeyError(f"Node index out of range: {joint_ref}")
    name = str(joint_ref)
    # Exact match among allowed skeleton nodes first
    for i, nd in enumerate(nodes):
        if nd.get("name") == name and (allowed_nodes is None or i in allowed_nodes):
            return i
    # Exact match across all nodes
    for i, nd in enumerate(nodes):
        if nd.get("name") == name:
            return i
    # Case-insensitive fallback
    lower = name.lower()
    for i, nd in enumerate(nodes):
        if str(nd.get("name", "")).lower() == lower and (allowed_nodes is None or i in allowed_nodes):
            return i
    for i, nd in enumerate(nodes):
        if str(nd.get("name", "")).lower() == lower:
            return i
    avail = [nd.get("name", f"node_{i}") for i, nd in enumerate(nodes) if allowed_nodes is None or i in allowed_nodes]
    raise KeyError(f"Joint '{name}' not found in GLB. Available skeleton joints: {avail}")


# ==============================================================================
# Easing & Curve Evaluation
# ==============================================================================

def cubic_bezier_y_for_x(x: float, x1: float, y1: float, x2: float, y2: float) -> float:
    x = max(0.0, min(1.0, x))
    # Newton-Raphson with bisection fallback to solve B_x(u) = x
    lo, hi = 0.0, 1.0
    u = x
    for _ in range(12):
        inv = 1.0 - u
        bx = 3.0 * inv * inv * u * x1 + 3.0 * inv * u * u * x2 + u * u * u
        err = bx - x
        if abs(err) < 1e-6:
            break
        if err < 0.0:
            lo = u
        else:
            hi = u
        dbx = 3.0 * inv * inv * x1 + 6.0 * inv * u * (x2 - x1) + 3.0 * u * u * (1.0 - x2)
        if abs(dbx) > 1e-6:
            cand = u - err / dbx
            u = cand if (lo < cand < hi) else 0.5 * (lo + hi)
        else:
            u = 0.5 * (lo + hi)
    inv = 1.0 - u
    return 3.0 * inv * inv * u * y1 + 3.0 * inv * u * u * y2 + u * u * u


def eval_easing(u: float, ease: Any) -> float:
    u = max(0.0, min(1.0, float(u)))
    if ease is None or ease == "linear":
        return u
    if isinstance(ease, (list, tuple)) and len(ease) == 4:
        return cubic_bezier_y_for_x(u, float(ease[0]), float(ease[1]), float(ease[2]), float(ease[3]))
    name = str(ease).lower()
    if name == "step":
        return 0.0 if u < 1.0 else 1.0
    if name in ("smoothstep", "ease_in_out"):
        return u * u * (3.0 - 2.0 * u)
    if name == "smootherstep":
        return u * u * u * (u * (u * 6.0 - 15.0) + 10.0)
    if name in ("ease_in", "ease_in_quad"):
        return u * u
    if name in ("ease_out", "ease_out_quad"):
        return 1.0 - (1.0 - u) * (1.0 - u)
    if name == "ease_in_cubic":
        return u * u * u
    if name == "ease_out_cubic":
        inv = 1.0 - u
        return 1.0 - inv * inv * inv
    if name == "ease_in_out_cubic":
        return 4.0 * u * u * u if u < 0.5 else 1.0 - ((-2.0 * u + 2.0) ** 3) * 0.5
    if name == "ease_out_back":
        c1 = 1.70158
        c3 = c1 + 1.0
        return 1.0 + c3 * ((u - 1.0) ** 3) + c1 * ((u - 1.0) ** 2)
    if name == "ease_in_back":
        c1 = 1.70158
        c3 = c1 + 1.0
        return c3 * u * u * u - c1 * u * u
    if name == "ease_in_sine":
        return 1.0 - math.cos((u * math.pi) * 0.5)
    if name == "ease_out_sine":
        return math.sin((u * math.pi) * 0.5)
    if name == "ease_in_out_sine":
        return -(math.cos(math.pi * u) - 1.0) * 0.5
    raise ValueError(f"Unknown easing mode: {ease}")


def catmull_rom_vec(p0: np.ndarray, p1: np.ndarray, p2: np.ndarray, p3: np.ndarray, u: float) -> np.ndarray:
    u2 = u * u
    u3 = u2 * u
    return 0.5 * (
        (2.0 * p1)
        + (-p0 + p2) * u
        + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * u2
        + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * u3
    )


def ensure_quat_continuity(quats: List[np.ndarray]) -> List[np.ndarray]:
    out: List[np.ndarray] = []
    prev: Optional[np.ndarray] = None
    for q in quats:
        qn = quat_normalize(q)
        if prev is not None and float(np.dot(prev, qn)) < 0.0:
            qn = -qn
        prev = qn
        out.append(qn)
    return out


# ==============================================================================
# Recipe Compilation -> glTF Animation Track Baking
# ==============================================================================

def parse_keyframe_trs(
    kf: dict,
    rest_t: np.ndarray,
    rest_r: np.ndarray,
    rest_s: np.ndarray,
    space: str,
    euler_order: str,
    rot_compose: str,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    # Position
    if "pos" in kf and kf["pos"] is not None:
        pv = np.asarray(kf["pos"], dtype=np.float64)
        t = (rest_t + pv) if space == "relative" else pv
    else:
        t = rest_t.copy()

    # Rotation
    if "quat" in kf and kf["quat"] is not None:
        qr = quat_normalize(np.asarray(kf["quat"], dtype=np.float64))
        has_rot = True
    elif "axis_angle" in kf and kf["axis_angle"] is not None:
        aa = kf["axis_angle"]
        qr = quat_from_axis_angle(aa[:3], float(aa[3]))
        has_rot = True
    elif "rot_deg" in kf and kf["rot_deg"] is not None:
        e = kf["rot_deg"]
        qr = quat_from_euler_deg(float(e[0]), float(e[1]), float(e[2]), order=euler_order)
        has_rot = True
    else:
        qr = quat_identity()
        has_rot = False

    if not has_rot:
        r = rest_r.copy()
    elif space == "relative":
        r = quat_mul(rest_r, qr) if rot_compose == "local" else quat_mul(qr, rest_r)
    else:
        r = qr

    # Scale (with convenient `hide: true` shorthand matching WastelandPistolViewmodel.glb)
    if kf.get("hide", False):
        s = np.array([1e-5, 1e-5, 1e-5], dtype=np.float64)
    elif "scale" in kf and kf["scale"] is not None:
        sv = kf["scale"]
        if isinstance(sv, (int, float)):
            sv_arr = np.array([float(sv), float(sv), float(sv)], dtype=np.float64)
        else:
            sv_arr = np.asarray(sv, dtype=np.float64)
        s = (rest_s * sv_arr) if space == "relative" else sv_arr
    else:
        s = rest_s.copy()

    return t, r, s


def sample_track(
    keyframes: List[dict],
    duration: float,
    fps: float,
    rest_t: np.ndarray,
    rest_r: np.ndarray,
    rest_s: np.ndarray,
    space: str,
    euler_order: str,
    rot_compose: str,
    default_ease: Any,
    loop: bool,
    deduplicate: bool,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    if not keyframes:
        times = np.array([0.0, duration], dtype=np.float32)
        pos = np.array([rest_t, rest_t], dtype=np.float32)
        rot = np.array([rest_r, rest_r], dtype=np.float32)
        scl = np.array([rest_s, rest_s], dtype=np.float32)
        return times, pos, rot, scl

    # Sort keyframes by time
    sorted_kfs = sorted(keyframes, key=lambda k: float(k["t"]))

    # Resolve normalized times (`t_norm`) if provided instead of `t`
    parsed: List[Tuple[float, np.ndarray, np.ndarray, np.ndarray, Any]] = []
    for kf in sorted_kfs:
        tk = float(kf["t"])
        tk = max(0.0, min(duration, tk))
        t_v, r_v, s_v = parse_keyframe_trs(kf, rest_t, rest_r, rest_s, space, euler_order, rot_compose)
        ease = kf.get("ease", default_ease)
        if parsed and abs(tk - parsed[-1][0]) < 1e-6:
            parsed[-1] = (tk, t_v, r_v, s_v, ease)
        else:
            parsed.append((tk, t_v, r_v, s_v, ease))

    # Ensure boundary keys at t=0 and t=duration
    if parsed[0][0] > 1e-5:
        t0, r0, s0 = parsed[0][1], parsed[0][2], parsed[0][3]
        parsed.insert(0, (0.0, t0.copy(), r0.copy(), s0.copy(), default_ease))
    else:
        parsed[0] = (0.0, parsed[0][1], parsed[0][2], parsed[0][3], parsed[0][4])

    if parsed[-1][0] < duration - 1e-5:
        if loop:
            te, re_, se = parsed[0][1], parsed[0][2], parsed[0][3]
        else:
            te, re_, se = parsed[-1][1], parsed[-1][2], parsed[-1][3]
        parsed.append((duration, te.copy(), re_.copy(), se.copy(), default_ease))
    else:
        if loop:
            # Close loop seamlessly at t=duration to match t=0
            parsed[-1] = (duration, parsed[0][1].copy(), parsed[0][2].copy(), parsed[0][3].copy(), parsed[-1][4])
        else:
            parsed[-1] = (duration, parsed[-1][1], parsed[-1][2], parsed[-1][3], parsed[-1][4])

    # Make raw keyframe quaternions continuous
    raw_quats = ensure_quat_continuity([p[2] for p in parsed])
    parsed = [(p[0], p[1], raw_quats[i], p[3], p[4]) for i, p in enumerate(parsed)]

    # Build sampling timestamps: uniform grid at `fps` + exact authored keyframe timestamps
    n_steps = max(2, int(round(duration * fps)))
    sample_set = {round(duration * i / n_steps, 6) for i in range(n_steps + 1)}
    for p in parsed:
        sample_set.add(round(p[0], 6))
        # Preserve sharp step transitions just before step end
        if str(p[4]).lower() == "step" and p[0] > 1e-4:
            sample_set.add(round(max(0.0, p[0] - 1e-4), 6))
    sample_times = sorted(t for t in sample_set if 0.0 <= t <= duration + 1e-6)
    sample_times[0] = 0.0
    sample_times[-1] = duration

    # Evaluate each sample timestamp
    n_kf = len(parsed)
    out_t: List[np.ndarray] = []
    out_r: List[np.ndarray] = []
    out_s: List[np.ndarray] = []

    seg = 0
    for st in sample_times:
        while seg + 1 < n_kf - 1 and st > parsed[seg + 1][0] + 1e-7:
            seg += 1
        t0, p0, q0, s0, ease0 = parsed[seg]
        t1, p1, q1, s1, _ease1 = parsed[seg + 1]
        span = t1 - t0
        u = 0.0 if span < 1e-8 else max(0.0, min(1.0, (st - t0) / span))

        if isinstance(ease0, str) and ease0.lower() == "catmull_rom" and n_kf >= 3:
            if loop:
                # Cyclic indexing (exclude duplicate end key at n_kf - 1)
                m = n_kf - 1
                idx_prev = (seg - 1) % m
                idx_next2 = (seg + 2) % m
            else:
                idx_prev = max(0, seg - 1)
                idx_next2 = min(n_kf - 1, seg + 2)
            pos = catmull_rom_vec(parsed[idx_prev][1], p0, p1, parsed[idx_next2][1], u)
            scl = catmull_rom_vec(parsed[idx_prev][3], s0, s1, parsed[idx_next2][3], u)
            # Smooth Squad-like approximation via cubic smoothstep + slerp
            rot = quat_slerp(q0, q1, u)
        else:
            w = eval_easing(u, ease0)
            pos = p0 + (p1 - p0) * w
            scl = s0 + (s1 - s0) * w
            # Clamp slerp weight only if overshoot occurs (e.g. ease_out_back -> extrapolate via axis-angle)
            if 0.0 <= w <= 1.0:
                rot = quat_slerp(q0, q1, w)
            else:
                q_delta = quat_mul(quat_conj(q0), q1)
                if q_delta[3] < 0.0:
                    q_delta = -q_delta
                ang = 2.0 * math.acos(max(-1.0, min(1.0, float(q_delta[3]))))
                axis = q_delta[:3]
                an = float(np.linalg.norm(axis))
                if an < 1e-8 or ang < 1e-8:
                    rot = q0.copy()
                else:
                    rot = quat_mul(q0, quat_from_axis_angle(axis / an, math.degrees(ang * w)))

        out_t.append(pos)
        out_r.append(rot)
        out_s.append(scl)

    out_r = ensure_quat_continuity(out_r)

    # Optional lossless collinear deduplication to keep GLBs lean without losing curve fidelity
    if deduplicate and len(sample_times) > 2:
        keep_idx = [0]
        last_kept = 0
        for i in range(1, len(sample_times) - 1):
            # Always keep authored keyframe times
            if any(abs(sample_times[i] - p[0]) < 1e-5 for p in parsed):
                keep_idx.append(i)
                last_kept = i
                continue
            # Check error relative to linear interpolation between last_kept and i+1
            t_a, t_b, t_c = sample_times[last_kept], sample_times[i], sample_times[i + 1]
            alpha = (t_b - t_a) / max(1e-8, t_c - t_a)
            p_lin = out_t[last_kept] + (out_t[i + 1] - out_t[last_kept]) * alpha
            s_lin = out_s[last_kept] + (out_s[i + 1] - out_s[last_kept]) * alpha
            r_lin = quat_normalize(out_r[last_kept] + (out_r[i + 1] - out_r[last_kept]) * alpha)
            pos_err = float(np.linalg.norm(out_t[i] - p_lin))
            scl_err = float(np.linalg.norm(out_s[i] - s_lin))
            rot_dot = abs(float(np.dot(out_r[i], r_lin)))
            if pos_err > 2e-4 or scl_err > 2e-4 or rot_dot < 0.99999:
                keep_idx.append(i)
                last_kept = i
        keep_idx.append(len(sample_times) - 1)
        sample_times = [sample_times[i] for i in keep_idx]
        out_t = [out_t[i] for i in keep_idx]
        out_r = [out_r[i] for i in keep_idx]
        out_s = [out_s[i] for i in keep_idx]

    return (
        np.asarray(sample_times, dtype=np.float32),
        np.asarray(out_t, dtype=np.float32),
        np.asarray(out_r, dtype=np.float32),
        np.asarray(out_s, dtype=np.float32),
    )


def build_gltf_animation(asset: GlbAsset, clip_spec: dict, default_fps: float) -> dict:
    gltf = asset.gltf
    name = str(clip_spec["name"])
    duration = float(clip_spec["duration"])
    if duration <= 0.0:
        raise ValueError(f"Clip '{name}' duration must be > 0 (got {duration})")

    fps = float(clip_spec.get("fps", default_fps))
    skin_idx = int(clip_spec.get("skin", 0))
    space = str(clip_spec.get("space", "relative")).lower()
    euler_order = str(clip_spec.get("euler_order", "XYZ")).upper()
    rot_compose = str(clip_spec.get("rot_compose", "local")).lower()
    default_ease = clip_spec.get("default_ease", "smoothstep")
    loop = bool(clip_spec.get("loop", False))
    deduplicate = bool(clip_spec.get("deduplicate", True))

    skin_nodes = set(collect_skin_nodes(gltf, skin_idx)) if gltf.get("skins") else None
    tracks_spec = clip_spec.get("tracks", {})
    if not tracks_spec:
        raise ValueError(f"Clip '{name}' has no tracks")

    samplers: List[dict] = []
    channels: List[dict] = []
    nodes = gltf.get("nodes", [])

    # Accept either dict {joint_name: [keyframes]} or list [{"joint": ..., "keyframes": [...]}]
    track_items: List[Tuple[Any, List[dict], dict]] = []
    if isinstance(tracks_spec, dict):
        for j_name, val in tracks_spec.items():
            if isinstance(val, list):
                track_items.append((j_name, val, {}))
            elif isinstance(val, dict):
                track_items.append((j_name, val.get("keyframes", []), val))
    elif isinstance(tracks_spec, list):
        for item in tracks_spec:
            track_items.append((item["joint"], item.get("keyframes", []), item))
    else:
        raise ValueError("`tracks` must be an object mapping joint names to keyframe lists, or a list of track objects")

    for j_ref, kfs, opts in track_items:
        node_idx = resolve_node_index(gltf, j_ref, allowed_nodes=skin_nodes)
        rest_t, rest_r, rest_s = node_rest_trs(nodes[node_idx])

        tr_space = str(opts.get("space", space)).lower()
        tr_euler = str(opts.get("euler_order", euler_order)).upper()
        tr_compose = str(opts.get("rot_compose", rot_compose)).lower()
        tr_ease = opts.get("default_ease", default_ease)

        times, pos, rot, scl = sample_track(
            keyframes=kfs,
            duration=duration,
            fps=fps,
            rest_t=rest_t,
            rest_r=rest_r,
            rest_s=rest_s,
            space=tr_space,
            euler_order=tr_euler,
            rot_compose=tr_compose,
            default_ease=tr_ease,
            loop=loop,
            deduplicate=deduplicate,
        )

        t_acc = asset.append_accessor(times, FLOAT_COMP, "SCALAR", include_minmax=True)
        p_acc = asset.append_accessor(pos, FLOAT_COMP, "VEC3")
        r_acc = asset.append_accessor(rot, FLOAT_COMP, "VEC4")
        s_acc = asset.append_accessor(scl, FLOAT_COMP, "VEC3")

        s_t = len(samplers)
        samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": p_acc})
        channels.append({"sampler": s_t, "target": {"node": node_idx, "path": "translation"}})

        s_r = len(samplers)
        samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": r_acc})
        channels.append({"sampler": s_r, "target": {"node": node_idx, "path": "rotation"}})

        s_s = len(samplers)
        samplers.append({"input": t_acc, "interpolation": "LINEAR", "output": s_acc})
        channels.append({"sampler": s_s, "target": {"node": node_idx, "path": "scale"}})

    anim_obj: Dict[str, Any] = {
        "name": name,
        "samplers": samplers,
        "channels": channels,
    }
    events = clip_spec.get("events")
    if events:
        anim_obj["extras"] = {"events": events}
    return anim_obj


# ==============================================================================
# Animation Evaluation (for Preview & Extraction)
# ==============================================================================

def sample_gltf_animation_at(
    asset: GlbAsset,
    anim_idx: int,
    t_sec: float,
) -> Dict[int, Tuple[np.ndarray, np.ndarray, np.ndarray]]:
    gltf = asset.gltf
    anim = gltf["animations"][anim_idx]
    nodes = gltf.get("nodes", [])
    overrides: Dict[int, List[Any]] = {}

    for ch in anim.get("channels", []):
        target = ch.get("target", {})
        if "node" not in target:
            continue
        node_idx = int(target["node"])
        path = target.get("path")
        if path not in ("translation", "rotation", "scale"):
            continue

        if node_idx not in overrides:
            rt, rr, rs = node_rest_trs(nodes[node_idx])
            overrides[node_idx] = [rt, rr, rs]

        smp = anim["samplers"][int(ch["sampler"])]
        times = asset.read_accessor(int(smp["input"])).astype(np.float64)
        vals = asset.read_accessor(int(smp["output"])).astype(np.float64)
        interp = smp.get("interpolation", "LINEAR")
        if len(times) == 0:
            continue

        def get_val(k: int) -> np.ndarray:
            return vals[k * 3 + 1] if interp == "CUBICSPLINE" else vals[k]

        if t_sec <= times[0]:
            v = get_val(0)
        elif t_sec >= times[-1]:
            v = get_val(len(times) - 1)
        else:
            hi = int(np.searchsorted(times, t_sec, side="right"))
            lo = max(0, hi - 1)
            hi = min(len(times) - 1, hi)
            dt = times[hi] - times[lo]
            u = 0.0 if dt < 1e-8 or interp == "STEP" else (t_sec - times[lo]) / dt
            v0, v1 = get_val(lo), get_val(hi)
            if path == "rotation":
                v = quat_slerp(v0, v1, u)
            else:
                v = v0 + (v1 - v0) * u

        slot = {"translation": 0, "rotation": 1, "scale": 2}[path]
        overrides[node_idx][slot] = quat_normalize(v) if path == "rotation" else v

    return {k: (v[0], v[1], v[2]) for k, v in overrides.items()}


def animation_duration(asset: GlbAsset, anim_idx: int) -> float:
    anim = asset.gltf["animations"][anim_idx]
    max_t = 0.0
    for smp in anim.get("samplers", []):
        times = asset.read_accessor(int(smp["input"]))
        if len(times) > 0:
            max_t = max(max_t, float(np.max(times)))
    return max(max_t, 1e-4)


# ==============================================================================
# Subcommand: inspect
# ==============================================================================

def cmd_inspect(args: argparse.Namespace) -> int:
    path = Path(args.glb)
    asset = GlbAsset.load(path)
    gltf = asset.gltf
    nodes = gltf.get("nodes", [])
    parents = build_parent_map(gltf)
    world_mats = compute_world_matrices(gltf)

    info: Dict[str, Any] = {
        "file": str(path),
        "size_bytes": path.stat().st_size,
        "coordinate_system": "Right-Handed (+X right, +Y up, -Z forward)",
        "skins": [],
        "meshes": [],
        "animations": [],
    }

    for s_idx, skin in enumerate(gltf.get("skins", [])):
        skin_joints = [int(j) for j in skin.get("joints", [])]
        skin_joint_pos = {n: j for j, n in enumerate(skin_joints)}
        all_nodes = collect_skin_nodes(gltf, s_idx)
        # Order top-down for readability
        depth_cache: Dict[int, int] = {}

        def get_depth(ni: int) -> int:
            if ni in depth_cache:
                return depth_cache[ni]
            p = parents.get(ni)
            d = 0 if (p is None or p not in all_nodes) else (get_depth(p) + 1)
            depth_cache[ni] = d
            return d

        # DFS order from roots
        children_of: Dict[int, List[int]] = {n: [] for n in all_nodes}
        roots: List[int] = []
        for n in all_nodes:
            p = parents.get(n)
            if p is not None and p in children_of:
                children_of[p].append(n)
            else:
                roots.append(n)

        ordered: List[int] = []

        def dfs(n: int) -> None:
            ordered.append(n)
            for ch in children_of[n]:
                dfs(ch)

        for r in roots:
            dfs(r)

        joints_out = []
        for ni in ordered:
            nd = nodes[ni]
            rt, rr, rs = node_rest_trs(nd)
            wpos = world_mats[ni][:3, 3]
            p = parents.get(ni)
            bone_len = float(np.linalg.norm(wpos - world_mats[p][:3, 3])) if p is not None else 0.0
            joints_out.append({
                "node_index": ni,
                "skin_joint_index": skin_joint_pos.get(ni, -1),
                "name": nd.get("name", f"node_{ni}"),
                "parent_node": p if p is not None else -1,
                "parent_name": nodes[p].get("name", f"node_{p}") if p is not None else None,
                "depth": get_depth(ni),
                "rest_pos": [round(float(x), 5) for x in rt],
                "rest_rot_deg_xyz": [round(float(x), 2) for x in quat_to_euler_xyz_deg(rr)],
                "rest_scale": [round(float(x), 5) for x in rs],
                "world_bind_pos": [round(float(x), 5) for x in wpos],
                "bone_length": round(bone_len, 5),
            })
        info["skins"].append({
            "index": s_idx,
            "name": skin.get("name", f"Skin_{s_idx}"),
            "joint_count": len(skin_joints),
            "joints": joints_out,
        })

    for m_idx, mesh in enumerate(gltf.get("meshes", [])):
        total_v = 0
        total_tris = 0
        bmin = None
        bmax = None
        for prim in mesh.get("primitives", []):
            attrs = prim.get("attributes", {})
            if "POSITION" in attrs:
                acc = gltf["accessors"][attrs["POSITION"]]
                total_v += int(acc["count"])
                if "min" in acc and "max" in acc:
                    mn = np.asarray(acc["min"], dtype=np.float64)
                    mx = np.asarray(acc["max"], dtype=np.float64)
                    bmin = mn if bmin is None else np.minimum(bmin, mn)
                    bmax = mx if bmax is None else np.maximum(bmax, mx)
            if "indices" in prim:
                total_tris += int(gltf["accessors"][prim["indices"]]["count"]) // 3
        info["meshes"].append({
            "index": m_idx,
            "name": mesh.get("name", f"Mesh_{m_idx}"),
            "primitives": len(mesh.get("primitives", [])),
            "vertices": total_v,
            "triangles": total_tris,
            "bounds_min": [round(float(x), 4) for x in bmin] if bmin is not None else None,
            "bounds_max": [round(float(x), 4) for x in bmax] if bmax is not None else None,
        })

    for a_idx, anim in enumerate(gltf.get("animations", [])):
        dur = animation_duration(asset, a_idx)
        animated_nodes = sorted({int(ch["target"]["node"]) for ch in anim.get("channels", []) if "node" in ch.get("target", {})})
        key_counts = [int(gltf["accessors"][int(s["input"])]["count"]) for s in anim.get("samplers", [])]
        info["animations"].append({
            "index": a_idx,
            "name": anim.get("name", f"Anim_{a_idx}"),
            "duration": round(dur, 4),
            "channels": len(anim.get("channels", [])),
            "max_keys": max(key_counts) if key_counts else 0,
            "animated_joints": [nodes[n].get("name", f"node_{n}") for n in animated_nodes],
            "events": anim.get("extras", {}).get("events", []),
        })

    if args.json:
        print(json.dumps(info, indent=2, ensure_ascii=False))
        return 0

    print(f"GLB: {info['file']} ({info['size_bytes']:,} bytes)")
    print(f"Coords: {info['coordinate_system']}")
    print("\n=== MESHES ===")
    for m in info["meshes"]:
        print(f"  [{m['index']}] {m['name']}: {m['vertices']} verts, {m['triangles']} tris, {m['primitives']} prims")
        if m["bounds_min"]:
            sz = [round(b - a, 4) for a, b in zip(m["bounds_min"], m["bounds_max"])]
            print(f"      bounds: min={m['bounds_min']} max={m['bounds_max']} size={sz}")

    print("\n=== SKELETONS ===")
    for sk in info["skins"]:
        print(f"  Skin [{sk['index']}] {sk['name']} ({sk['joint_count']} skin joints, {len(sk['joints'])} hierarchy nodes):")
        for j in sk["joints"]:
            indent = "  " * (j["depth"] + 2)
            print(
                f"{indent}- {j['name']} (node={j['node_index']}, skin={j['skin_joint_index']}) "
                f"rest_pos={j['rest_pos']} rest_rot={j['rest_rot_deg_xyz']} world={j['world_bind_pos']}"
            )

    print("\n=== ANIMATIONS ===")
    if not info["animations"]:
        print("  (none)")
    for a in info["animations"]:
        print(
            f"  [{a['index']}] {a['name']}: duration={a['duration']:.3f}s, "
            f"channels={a['channels']}, max_keys={a['max_keys']}, joints={a['animated_joints']}"
        )
        if a["events"]:
            print(f"      events={a['events']}")
    return 0


# ==============================================================================
# Subcommand: extract-clip
# ==============================================================================

def cmd_extract_clip(args: argparse.Namespace) -> int:
    asset = GlbAsset.load(Path(args.glb))
    anims = asset.gltf.get("animations", [])
    anim_idx = next((i for i, a in enumerate(anims) if a.get("name") == args.clip), None)
    if anim_idx is None:
        avail = [a.get("name", f"Anim_{i}") for i, a in enumerate(anims)]
        raise SystemExit(f"Clip '{args.clip}' not found. Available: {avail}")

    anim = anims[anim_idx]
    nodes = asset.gltf.get("nodes", [])
    dur = animation_duration(asset, anim_idx)

    # Gather unique timestamps per animated node
    node_times: Dict[int, set[float]] = {}
    for ch in anim.get("channels", []):
        tgt = ch.get("target", {})
        if "node" not in tgt:
            continue
        ni = int(tgt["node"])
        smp = anim["samplers"][int(ch["sampler"])]
        times = asset.read_accessor(int(smp["input"]))
        node_times.setdefault(ni, set()).update(round(float(x), 5) for x in times)

    tracks: Dict[str, List[dict]] = {}
    for ni, tset in node_times.items():
        jname = nodes[ni].get("name", f"node_{ni}")
        rt, rr, rs = node_rest_trs(nodes[ni])
        rr_inv = quat_conj(rr)
        kfs = []
        for t in sorted(tset):
            ov = sample_gltf_animation_at(asset, anim_idx, t).get(ni, (rt, rr, rs))
            p, q, s = ov
            dp = p - rt
            dq = quat_mul(rr_inv, q)
            euler = quat_to_euler_xyz_deg(dq)
            ds = np.where(np.abs(rs) > 1e-8, s / rs, s)
            kf: Dict[str, Any] = {"t": round(float(t), 4), "ease": "linear"}
            if float(np.linalg.norm(dp)) > 1e-5:
                kf["pos"] = [round(float(x), 5) for x in dp]
            if any(abs(x) > 1e-2 for x in euler):
                kf["rot_deg"] = [round(float(x), 2) for x in euler]
            if float(np.max(np.abs(ds - 1.0))) > 1e-4:
                if float(np.max(ds)) < 1e-3:
                    kf["hide"] = True
                else:
                    kf["scale"] = [round(float(x), 5) for x in ds]
            kfs.append(kf)
        tracks[jname] = kfs

    recipe = {
        "name": anim.get("name", args.clip),
        "duration": round(dur, 4),
        "fps": 60,
        "space": "relative",
        "euler_order": "XYZ",
        "default_ease": "linear",
        "loop": False,
        "tracks": tracks,
        "events": anim.get("extras", {}).get("events", []),
    }

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(recipe, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Extracted clip '{args.clip}' ({dur:.3f}s, {len(tracks)} tracks) -> {out_path}")
    return 0


# ==============================================================================
# Subcommand: bake
# ==============================================================================

def cmd_bake(args: argparse.Namespace) -> int:
    in_glb = Path(args.glb)
    out_glb = Path(args.out) if args.out else in_glb
    recipe_path = Path(args.recipe)
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))

    clips_spec = recipe["clips"] if "clips" in recipe else [recipe]
    asset = GlbAsset.load(in_glb)
    anims = asset.gltf.setdefault("animations", [])

    if args.mode == "overwrite-all":
        anims.clear()

    baked_summary = []
    for clip_spec in clips_spec:
        clip_name = str(clip_spec["name"])
        new_anim = build_gltf_animation(asset, clip_spec, default_fps=float(args.fps))

        existing_idx = next((i for i, a in enumerate(anims) if a.get("name") == clip_name), None)
        if args.mode == "replace" and existing_idx is not None:
            anims[existing_idx] = new_anim
            action = "replaced"
        else:
            anims.append(new_anim)
            action = "added"

        events = clip_spec.get("events", [])
        baked_summary.append((clip_name, float(clip_spec["duration"]), len(new_anim["channels"]) // 3, action, events))

    asset.compact()
    asset.save(out_glb)

    print(f"Baked {len(baked_summary)} clip(s) -> {out_glb} ({out_glb.stat().st_size:,} bytes):")
    for cname, dur, ntracks, action, events in baked_summary:
        print(f"  - [{action}] {cname}: duration={dur:.3f}s, tracks={ntracks}")
        if events:
            print(f"      events: {events}")
            print("      C++ hook snippet:")
            for ev in events:
                print(f'        clip->AddEvent({float(ev["t"]):.3f}f, "{ev["name"]}");')
    return 0


# ==============================================================================
# Subcommand: validate
# ==============================================================================

def cmd_validate(args: argparse.Namespace) -> int:
    path = Path(args.glb)
    errors: List[str] = []
    warnings: List[str] = []

    try:
        asset = GlbAsset.load(path)
    except Exception as exc:
        print(f"[ERROR] Failed to parse GLB: {exc}")
        return 1

    gltf = asset.gltf
    nodes = gltf.get("nodes", [])
    skins = gltf.get("skins", [])
    anims = gltf.get("animations", [])

    if not skins:
        warnings.append("No skins found; GameCreationKit Model3D::Load() only imports animations for skinned models.")

    skin_node_sets = [set(collect_skin_nodes(gltf, s)) for s in range(len(skins))]
    for s_idx, skin in enumerate(skins):
        joints = skin.get("joints", [])
        if not joints:
            errors.append(f"Skin {s_idx} has 0 joints.")
        if "inverseBindMatrices" in skin:
            ibm_acc = gltf["accessors"][skin["inverseBindMatrices"]]
            if int(ibm_acc["count"]) != len(joints):
                errors.append(f"Skin {s_idx} IBM count ({ibm_acc['count']}) != joint count ({len(joints)}).")

    seen_names: set[str] = set()
    for a_idx, anim in enumerate(anims):
        name = anim.get("name", f"Anim_{a_idx}")
        if name in seen_names:
            warnings.append(f"Duplicate animation clip name: '{name}'.")
        seen_names.add(name)

        channels = anim.get("channels", [])
        samplers = anim.get("samplers", [])
        if not channels:
            errors.append(f"Clip '{name}' has 0 channels.")
            continue

        matched_any_skin = False
        for c_idx, ch in enumerate(channels):
            tgt = ch.get("target", {})
            if "node" not in tgt:
                warnings.append(f"Clip '{name}' channel {c_idx} has no target node.")
                continue
            ni = int(tgt["node"])
            if ni < 0 or ni >= len(nodes):
                errors.append(f"Clip '{name}' channel {c_idx} targets out-of-range node {ni}.")
                continue
            if any(ni in sset for sset in skin_node_sets):
                matched_any_skin = True

            smp = samplers[int(ch["sampler"])]
            in_acc = gltf["accessors"][int(smp["input"])]
            if "min" not in in_acc or "max" not in in_acc:
                errors.append(f"Clip '{name}' sampler {ch['sampler']} time accessor missing required glTF min/max.")

            times = asset.read_accessor(int(smp["input"]))
            vals = asset.read_accessor(int(smp["output"]))
            if not np.all(np.isfinite(times)) or not np.all(np.isfinite(vals)):
                errors.append(f"Clip '{name}' channel {c_idx} contains NaN or Inf.")
                continue
            if len(times) == 0:
                errors.append(f"Clip '{name}' channel {c_idx} has empty time track.")
                continue
            if float(times[0]) < -1e-5:
                errors.append(f"Clip '{name}' channel {c_idx} has negative timestamp {times[0]}.")
            if len(times) > 1 and np.any(np.diff(times) < -1e-6):
                errors.append(f"Clip '{name}' channel {c_idx} timestamps are not monotonic.")

            if tgt.get("path") == "rotation":
                norms = np.linalg.norm(vals, axis=-1)
                if np.any(np.abs(norms - 1.0) > 1e-2):
                    errors.append(f"Clip '{name}' channel {c_idx} has non-unit quaternion(s).")
                if len(vals) > 1 and np.any(np.sum(vals[:-1] * vals[1:], axis=-1) < -0.05):
                    warnings.append(f"Clip '{name}' node '{nodes[ni].get('name', ni)}' has quaternion hemisphere flips.")

        if skins and not matched_any_skin:
            errors.append(f"Clip '{name}' does not target any node in any skin hierarchy (Model3D.cpp will skip it!).")

    print(f"Validation of {path}: {len(errors)} error(s), {len(warnings)} warning(s), {len(anims)} clip(s).")
    for w in warnings:
        print(f"  [WARN]  {w}")
    for e in errors:
        print(f"  [ERROR] {e}")
    return 1 if errors else 0


# ==============================================================================
# Subcommand: preview (3D Skinned Mesh + Skeleton Contact Sheet PNG)
# ==============================================================================

def extract_skinned_sample_cloud(asset: GlbAsset, max_verts: int = 1800) -> Tuple[np.ndarray, np.ndarray, np.ndarray, int]:
    """Extracts subsampled (positions, joints, weights, skin_idx) from the first skinned mesh."""
    gltf = asset.gltf
    skin_idx = 0
    mesh_idx = None
    for nd in gltf.get("nodes", []):
        if "mesh" in nd and "skin" in nd:
            mesh_idx = int(nd["mesh"])
            skin_idx = int(nd["skin"])
            break
    if mesh_idx is None:
        return np.zeros((0, 3)), np.zeros((0, 4), dtype=np.int32), np.zeros((0, 4)), 0

    all_pos, all_jnt, all_wgt = [], [], []
    for prim in gltf["meshes"][mesh_idx].get("primitives", []):
        attrs = prim.get("attributes", {})
        if not all(k in attrs for k in ("POSITION", "JOINTS_0", "WEIGHTS_0")):
            continue
        p = asset.read_accessor(attrs["POSITION"]).astype(np.float64)
        j = asset.read_accessor(attrs["JOINTS_0"]).astype(np.int32)
        w = asset.read_accessor(attrs["WEIGHTS_0"]).astype(np.float64)
        all_pos.append(p)
        all_jnt.append(j)
        all_wgt.append(w)

    if not all_pos:
        return np.zeros((0, 3)), np.zeros((0, 4), dtype=np.int32), np.zeros((0, 4)), skin_idx

    pos = np.concatenate(all_pos, axis=0)
    jnt = np.concatenate(all_jnt, axis=0)
    wgt = np.concatenate(all_wgt, axis=0)

    if len(pos) > max_verts:
        step = max(1, len(pos) // max_verts)
        pos, jnt, wgt = pos[::step], jnt[::step], wgt[::step]
    return pos, jnt, wgt, skin_idx


def eval_skinned_positions(
    pos: np.ndarray,
    jnt: np.ndarray,
    wgt: np.ndarray,
    skin_mats: np.ndarray,
) -> np.ndarray:
    if len(pos) == 0:
        return pos
    n = len(pos)
    p_h = np.concatenate([pos, np.ones((n, 1), dtype=np.float64)], axis=1)  # (N, 4)
    out = np.zeros((n, 3), dtype=np.float64)
    for k in range(4):
        wk = wgt[:, k]
        mask = wk > 1e-6
        if not np.any(mask):
            continue
        mats = skin_mats[jnt[mask, k]]  # (M, 4, 4)
        transformed = np.einsum("mij,mj->mi", mats[:, :3, :], p_h[mask])
        out[mask] += transformed * wk[mask, None]
    return out


def cmd_preview(args: argparse.Namespace) -> int:
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError as exc:
        raise SystemExit(f"matplotlib is required for `preview`: {exc}")

    asset = GlbAsset.load(Path(args.glb))
    gltf = asset.gltf
    anims = gltf.get("animations", [])
    anim_idx = next((i for i, a in enumerate(anims) if a.get("name") == args.clip), None)
    if anim_idx is None:
        avail = [a.get("name", f"Anim_{i}") for i, a in enumerate(anims)]
        raise SystemExit(f"Clip '{args.clip}' not found. Available: {avail}")

    dur = animation_duration(asset, anim_idx)
    n_frames = max(2, int(args.frames))
    times = [dur * i / (n_frames - 1) for i in range(n_frames)]

    pos0, jnt0, wgt0, skin_idx = extract_skinned_sample_cloud(asset, max_verts=int(args.samples))
    skins = gltf.get("skins", [])
    parents = build_parent_map(gltf)
    skin_joints = [int(j) for j in skins[skin_idx].get("joints", [])] if skins else []
    if skins and "inverseBindMatrices" in skins[skin_idx]:
        ibms = asset.read_accessor(int(skins[skin_idx]["inverseBindMatrices"])).astype(np.float64)
    else:
        ibms = np.tile(np.eye(4, dtype=np.float64), (max(1, len(skin_joints)), 1, 1))

    skin_nodes = collect_skin_nodes(gltf, skin_idx) if skins else []
    bone_edges = [(parents[n], n) for n in skin_nodes if parents.get(n) in skin_nodes]

    # Evaluate all frames first to compute unified bounding box across the whole clip
    frame_clouds = []
    frame_joints = []
    all_pts = []
    for t in times:
        ov = sample_gltf_animation_at(asset, anim_idx, t)
        wmats = compute_world_matrices(gltf, ov)
        jpos = {n: wmats[n][:3, 3] for n in skin_nodes}
        if skin_joints and len(pos0) > 0:
            skin_mats = np.array([wmats[skin_joints[j]] @ ibms[j] for j in range(len(skin_joints))], dtype=np.float64)
            cloud = eval_skinned_positions(pos0, jnt0, wgt0, skin_mats)
        else:
            cloud = np.zeros((0, 3))
        frame_clouds.append(cloud)
        frame_joints.append(jpos)
        if len(cloud) > 0:
            all_pts.append(cloud)
        if jpos:
            all_pts.append(np.array(list(jpos.values())))

    pts_cat = np.concatenate(all_pts, axis=0) if all_pts else np.array([[-1, -1, -1], [1, 1, 1]], dtype=np.float64)
    # Map GCK RH (+X right, +Y up, -Z forward) -> Matplotlib (x=X, y=-Z forward, z=Y up)
    def to_mpl(p: np.ndarray) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
        return p[..., 0], -p[..., 2], p[..., 1]

    mx, my, mz = to_mpl(pts_cat)
    cx, cy, cz = 0.5 * (mx.min() + mx.max()), 0.5 * (my.min() + my.max()), 0.5 * (mz.min() + mz.max())
    half_ext = max(mx.max() - mx.min(), my.max() - my.min(), mz.max() - mz.min(), 0.05) * 0.58

    # Camera presets in Matplotlib (elev, azim) where +Y_mpl is GCK -Z forward and +Z_mpl is GCK +Y up
    view_presets = {
        "three_quarter": (18.0, -55.0),
        "front": (8.0, 90.0),
        "back": (8.0, -90.0),
        "fps": (6.0, -90.0),
        "side": (8.0, 0.0),
        "side_left": (8.0, 180.0),
        "top": (85.0, -90.0),
    }
    elev, azim = view_presets.get(args.view, (18.0, -55.0))
    if args.elev is not None:
        elev = float(args.elev)
    if args.azim is not None:
        azim = float(args.azim)

    cols = min(4, n_frames)
    rows = math.ceil(n_frames / cols)
    fig = plt.figure(figsize=(cols * 3.8, rows * 3.6), dpi=130, facecolor="#14161a")
    fig.suptitle(
        f"{Path(args.glb).name}  |  Clip: {args.clip} ({dur:.3f}s)  |  View: {args.view}",
        color="#f0f4f8",
        fontsize=12,
        fontweight="bold",
        y=0.985,
    )

    events = anims[anim_idx].get("extras", {}).get("events", [])
    for idx, t in enumerate(times):
        ax = fig.add_subplot(rows, cols, idx + 1, projection="3d", facecolor="#1c2026")
        cloud = frame_clouds[idx]
        if len(cloud) > 0:
            x, y, z = to_mpl(cloud)
            ax.scatter(x, y, z, s=1.8, c=z, cmap="viridis", alpha=0.55, depthshade=False)

        jpos = frame_joints[idx]
        for p_n, c_n in bone_edges:
            a, b = jpos[p_n], jpos[c_n]
            ax.plot([a[0], b[0]], [-a[2], -b[2]], [a[1], b[1]], color="#ff9f43", linewidth=2.0)
        if jpos:
            jarr = np.array(list(jpos.values()))
            jx, jy, jz = to_mpl(jarr)
            ax.scatter(jx, jy, jz, s=18, color="#ff4757", edgecolors="#ffffff", linewidths=0.4)

        ax.set_xlim(cx - half_ext, cx + half_ext)
        ax.set_ylim(cy - half_ext, cy + half_ext)
        ax.set_zlim(cz - half_ext, cz + half_ext)
        ax.view_init(elev=elev, azim=azim)
        ax.set_xticks([])
        ax.set_yticks([])
        ax.set_zticks([])
        for axis in (ax.xaxis, ax.yaxis, ax.zaxis):
            axis.pane.fill = False
            axis.pane.set_edgecolor("#2c323c")

        pct = 100.0 * t / max(dur, 1e-6)
        ev_tags = [ev["name"] for ev in events if abs(float(ev["t"]) - t) <= (dur / max(2, n_frames)) * 0.6]
        title = f"t={t:.2f}s ({pct:.0f}%)" + (f" [{','.join(ev_tags)}]" if ev_tags else "")
        ax.set_title(title, color="#d8dee9", fontsize=9, pad=2)

    plt.tight_layout(rect=(0.0, 0.0, 1.0, 0.95))
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_path, facecolor=fig.get_facecolor())
    plt.close(fig)
    print(f"Rendered 3D preview ({n_frames} frames, view={args.view}) -> {out_path}")
    return 0


# ==============================================================================
# CLI Entry Point
# ==============================================================================

def main() -> int:
    parser = argparse.ArgumentParser(description="GameCreationKit glTF 2.0 (.glb) 3D animation tool.")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Inspect GLB skeleton, meshes, and animations.")
    p_ins.add_argument("glb", help="Path to .glb file.")
    p_ins.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_ins.set_defaults(func=cmd_inspect)

    p_ext = sub.add_parser("extract-clip", help="Export an existing GLB clip to an editable JSON recipe.")
    p_ext.add_argument("glb", help="Path to .glb file.")
    p_ext.add_argument("--clip", required=True, help="Animation clip name.")
    p_ext.add_argument("--out", required=True, help="Output JSON recipe path.")
    p_ext.set_defaults(func=cmd_extract_clip)

    p_bake = sub.add_parser("bake", help="Bake JSON animation recipe(s) into a GLB file.")
    p_bake.add_argument("glb", help="Input .glb file (rigged model).")
    p_bake.add_argument("--recipe", required=True, help="Path to JSON animation recipe.")
    p_bake.add_argument("--out", help="Output .glb path (defaults to in-place update of input .glb).")
    p_bake.add_argument("--mode", choices=["replace", "append", "overwrite-all"], default="replace",
                        help="replace: overwrite matching clip names (default); append: always add; overwrite-all: clear existing clips first.")
    p_bake.add_argument("--fps", type=float, default=60.0, help="Default bake sample rate (default: 60).")
    p_bake.set_defaults(func=cmd_bake)

    p_val = sub.add_parser("validate", help="Validate GLB animations for GameCreationKit cgltf/ozz compatibility.")
    p_val.add_argument("glb", help="Path to .glb file.")
    p_val.set_defaults(func=cmd_validate)

    p_prev = sub.add_parser("preview", help="Render 3D skinned-mesh + skeleton contact sheet PNG.")
    p_prev.add_argument("glb", help="Path to .glb file.")
    p_prev.add_argument("--clip", required=True, help="Animation clip name.")
    p_prev.add_argument("--out", required=True, help="Output PNG path.")
    p_prev.add_argument("--frames", type=int, default=8, help="Number of frames across clip (default: 8).")
    p_prev.add_argument("--view", choices=["three_quarter", "front", "back", "fps", "side", "side_left", "top"],
                        default="three_quarter", help="Camera preset (default: three_quarter).")
    p_prev.add_argument("--elev", type=float, help="Custom elevation angle in degrees.")
    p_prev.add_argument("--azim", type=float, help="Custom azimuth angle in degrees.")
    p_prev.add_argument("--samples", type=int, default=1800, help="Max subsampled mesh vertices (default: 1800).")
    p_prev.set_defaults(func=cmd_preview)

    args = parser.parse_args()
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
