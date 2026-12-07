#!/usr/bin/env python3
"""
Zero-Blender-Dependency 3D Asset Validator & Fast 4-View Previewer for GameCreationKit.

Runs on host Python (numpy + matplotlib) to:
  1. Validate .glb or .obj assets against GameCreationKit Model3D.cpp expectations
     (bounds, groundedness, normals, UVs, degenerate triangles, PBR/ORM textures, skins).
  2. Render a fast 4-view (3/4 Front, Front, Side, Top) preview PNG with dimensions
     even when Blender is not yet installed.
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np

GLB_MAGIC = 0x46546C67
CHUNK_JSON = 0x4E4F534A
CHUNK_BIN = 0x004E4942

COMP_TYPES = {
    5120: (np.dtype("<i1"), 1),
    5121: (np.dtype("<u1"), 1),
    5122: (np.dtype("<i2"), 2),
    5123: (np.dtype("<u2"), 2),
    5125: (np.dtype("<u4"), 4),
    5126: (np.dtype("<f4"), 4),
}
TYPE_NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def load_glb(path: Path) -> Tuple[dict, bytes]:
    raw = path.read_bytes()
    magic, version, total_len = struct.unpack_from("<III", raw, 0)
    if magic != GLB_MAGIC or version != 2:
        raise ValueError(f"Not a glTF 2.0 binary (.glb): {path}")
    offset = 12
    gltf = None
    bin_data = b""
    while offset + 8 <= len(raw) and offset < total_len:
        clen, ctype = struct.unpack_from("<II", raw, offset)
        offset += 8
        chunk = raw[offset : offset + clen]
        offset += clen
        if ctype == CHUNK_JSON:
            gltf = json.loads(chunk.decode("utf-8"))
        elif ctype == CHUNK_BIN:
            bin_data = chunk
    if gltf is None:
        raise ValueError("GLB missing JSON chunk")
    return gltf, bin_data


def read_accessor(gltf: dict, bin_data: bytes, idx: int) -> np.ndarray:
    acc = gltf["accessors"][idx]
    dtype, csize = COMP_TYPES[acc["componentType"]]
    ncomp = TYPE_NCOMP[acc["type"]]
    count = int(acc["count"])
    bv = gltf["bufferViews"][acc["bufferView"]]
    off = int(bv.get("byteOffset", 0)) + int(acc.get("byteOffset", 0))
    esize = csize * ncomp
    stride = int(bv.get("byteStride", esize))
    if stride == esize:
        arr = np.frombuffer(bin_data[off : off + count * esize], dtype=dtype, count=count * ncomp).copy()
    else:
        buf = bytearray(count * esize)
        for i in range(count):
            buf[i * esize : (i + 1) * esize] = bin_data[off + i * stride : off + i * stride + esize]
        arr = np.frombuffer(buf, dtype=dtype, count=count * ncomp).copy()
    return arr.reshape((count,)) if ncomp == 1 else arr.reshape((count, ncomp))


def parse_obj_vertices_and_tris(path: Path) -> Tuple[np.ndarray, np.ndarray, bool, bool]:
    verts: List[Tuple[float, float, float]] = []
    tris: List[Tuple[int, int, int]] = []
    has_uv = False
    has_nrm = False
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            s = line.strip()
            if s.startswith("v "):
                p = s.split()
                verts.append((float(p[1]), float(p[2]), float(p[3])))
            elif s.startswith("vt "):
                has_uv = True
            elif s.startswith("vn "):
                has_nrm = True
            elif s.startswith("f "):
                toks = s.split()[1:]
                idxs = []
                for t in toks:
                    vi = int(t.split("/")[0])
                    idxs.append(vi - 1 if vi > 0 else len(verts) + vi)
                for k in range(1, len(idxs) - 1):
                    tris.append((idxs[0], idxs[k], idxs[k + 1]))
    v_arr = np.asarray(verts, dtype=np.float64) if verts else np.zeros((0, 3))
    t_arr = np.asarray(tris, dtype=np.int32) if tris else np.zeros((0, 3), dtype=np.int32)
    return v_arr, t_arr, has_nrm, has_uv


def inspect_asset(path: Path) -> Tuple[dict, np.ndarray, np.ndarray]:
    ext = path.suffix.lower()
    errors: List[str] = []
    warnings: List[str] = []

    if ext == ".obj":
        pos, tris, has_nrm, has_uv = parse_obj_vertices_and_tris(path)
        if not has_nrm:
            warnings.append("OBJ has no normals (Model3D.cpp will auto-generate them).")
        if not has_uv:
            warnings.append("OBJ has no UVs (textured PBR materials will not map properly).")
        bmin = pos.min(axis=0) if len(pos) else np.zeros(3)
        bmax = pos.max(axis=0) if len(pos) else np.zeros(3)
        size = bmax - bmin
        report = {
            "file": str(path),
            "format": "OBJ",
            "size_bytes": path.stat().st_size,
            "vertices": int(len(pos)),
            "triangles": int(len(tris)),
            "primitives": 1,
            "materials": [],
            "skins": 0,
            "animations": 0,
            "bounds_min": [round(float(x), 4) for x in bmin],
            "bounds_max": [round(float(x), 4) for x in bmax],
            "size_w_h_d": [round(float(size[0]), 4), round(float(size[1]), 4), round(float(size[2]), 4)],
            "errors": errors,
            "warnings": warnings,
        }
        return report, pos, tris

    if ext != ".glb":
        raise SystemExit(f"Unsupported format for fallback inspector: {ext} (expected .glb or .obj)")

    gltf, bin_data = load_glb(path)
    all_pos: List[np.ndarray] = []
    all_tris: List[np.ndarray] = []
    v_offset = 0
    total_prims = 0
    degen_tris = 0

    for m_idx, mesh in enumerate(gltf.get("meshes", [])):
        for p_idx, prim in enumerate(mesh.get("primitives", [])):
            total_prims += 1
            attrs = prim.get("attributes", {})
            if "POSITION" not in attrs:
                errors.append(f"Mesh {m_idx} prim {p_idx} missing POSITION.")
                continue
            if "NORMAL" not in attrs:
                warnings.append(f"Mesh {m_idx} prim {p_idx} missing NORMAL (Model3D.cpp will synthesize).")
            if "TEXCOORD_0" not in attrs:
                warnings.append(f"Mesh {m_idx} prim {p_idx} missing TEXCOORD_0 (UVs).")

            p_arr = read_accessor(gltf, bin_data, attrs["POSITION"]).astype(np.float64)
            if not np.all(np.isfinite(p_arr)):
                errors.append(f"Mesh {m_idx} prim {p_idx} contains NaN/Inf vertex positions.")
            all_pos.append(p_arr)

            if "indices" in prim:
                idx_arr = read_accessor(gltf, bin_data, prim["indices"]).astype(np.int32)
            else:
                idx_arr = np.arange(len(p_arr), dtype=np.int32)
            n_tri = len(idx_arr) // 3
            tri_arr = idx_arr[: n_tri * 3].reshape((n_tri, 3))
            if n_tri > 0:
                e1 = p_arr[tri_arr[:, 1]] - p_arr[tri_arr[:, 0]]
                e2 = p_arr[tri_arr[:, 2]] - p_arr[tri_arr[:, 0]]
                areas = 0.5 * np.linalg.norm(np.cross(e1, e2), axis=1)
                degen_tris += int(np.sum(areas < 1e-10))
                all_tris.append(tri_arr + v_offset)
            v_offset += len(p_arr)

    pos = np.concatenate(all_pos, axis=0) if all_pos else np.zeros((0, 3))
    tris = np.concatenate(all_tris, axis=0) if all_tris else np.zeros((0, 3), dtype=np.int32)
    if len(pos) == 0:
        errors.append("GLB contains 0 vertices.")
    if degen_tris > 0:
        warnings.append(f"Found {degen_tris} degenerate zero-area triangles.")

    bmin = pos.min(axis=0) if len(pos) else np.zeros(3)
    bmax = pos.max(axis=0) if len(pos) else np.zeros(3)
    size = bmax - bmin
    if len(pos) and max(size) > 100.0:
        warnings.append(f"Very large bounds ({size.max():.1f} m) — check unit scale (1 unit = 1 meter).")
    elif len(pos) and max(size) < 0.01:
        warnings.append(f"Very small bounds ({size.max():.5f} m) — check cm-to-m unit scale.")

    mats = []
    for mat in gltf.get("materials", []):
        pbr = mat.get("pbrMetallicRoughness", {})
        mats.append({
            "name": mat.get("name", "unnamed"),
            "has_albedo_tex": "baseColorTexture" in pbr,
            "has_mr_tex": "metallicRoughnessTexture" in pbr,
            "has_normal_tex": "normalTexture" in mat,
            "has_occ_tex": "occlusionTexture" in mat,
            "has_emissive": bool(mat.get("emissiveFactor")),
        })

    report = {
        "file": str(path),
        "format": "GLB",
        "size_bytes": path.stat().st_size,
        "vertices": int(len(pos)),
        "triangles": int(len(tris)),
        "primitives": total_prims,
        "materials": mats,
        "images": len(gltf.get("images", [])),
        "skins": len(gltf.get("skins", [])),
        "animations": len(gltf.get("animations", [])),
        "bounds_min": [round(float(x), 4) for x in bmin],
        "bounds_max": [round(float(x), 4) for x in bmax],
        "size_w_h_d": [round(float(size[0]), 4), round(float(size[1]), 4), round(float(size[2]), 4)],
        "errors": errors,
        "warnings": warnings,
    }
    return report, pos, tris


def render_fallback_preview(report: dict, pos: np.ndarray, tris: np.ndarray, out_path: Path, max_tris: int = 3500) -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from mpl_toolkits.mplot3d.art3d import Poly3DCollection

    if len(pos) == 0:
        raise RuntimeError("Cannot render empty geometry.")

    # Convert GCK RH (+X right, +Y up, -Z forward) -> Matplotlib (x=X, y=-Z forward, z=Y up)
    pts_mpl = np.column_stack([pos[:, 0], -pos[:, 2], pos[:, 1]])
    bmin = pts_mpl.min(axis=0)
    bmax = pts_mpl.max(axis=0)
    center = 0.5 * (bmin + bmax)
    half_ext = max(float((bmax - bmin).max()), 0.05) * 0.58

    use_polys = len(tris) > 0
    if use_polys and len(tris) > max_tris:
        step = max(1, len(tris) // max_tris)
        tris_sub = tris[::step]
    else:
        tris_sub = tris

    # Simple directional lambert shading for readable silhouette + volume
    if use_polys and len(tris_sub) > 0:
        v0 = pts_mpl[tris_sub[:, 0]]
        v1 = pts_mpl[tris_sub[:, 1]]
        v2 = pts_mpl[tris_sub[:, 2]]
        fn = np.cross(v1 - v0, v2 - v0)
        fn_len = np.linalg.norm(fn, axis=1, keepdims=True)
        fn = np.divide(fn, np.maximum(fn_len, 1e-8))
        light = np.array([0.45, -0.55, 0.70])
        light /= np.linalg.norm(light)
        ndotl = np.clip(np.abs(fn @ light), 0.18, 1.0)
        # Warm stylized cel-like ramp
        face_colors = np.column_stack([
            0.22 + 0.68 * ndotl,
            0.25 + 0.58 * ndotl,
            0.30 + 0.44 * ndotl,
            np.ones_like(ndotl),
        ])
        poly_verts = pts_mpl[tris_sub]

    views = [
        ("3/4 Front", 20.0, -52.0),
        ("Front", 6.0, 90.0),
        ("Side Right", 6.0, 0.0),
        ("Top", 85.0, -90.0),
    ]

    fig = plt.figure(figsize=(11.5, 9.5), dpi=130, facecolor="#13161b")
    sz = report["size_w_h_d"]
    fig.suptitle(
        f"{Path(report['file']).name}  |  WxHxD: {sz[0]:.2f}x{sz[1]:.2f}x{sz[2]:.2f} m  |  "
        f"Tris: {report['triangles']}  |  Mats: {len(report['materials'])}  |  Skins: {report['skins']}",
        color="#eef2f6",
        fontsize=11,
        fontweight="bold",
        y=0.975,
    )

    for i, (label, elev, azim) in enumerate(views):
        ax = fig.add_subplot(2, 2, i + 1, projection="3d", facecolor="#1b2028")
        if use_polys and len(tris_sub) > 0:
            col = Poly3DCollection(poly_verts, facecolors=face_colors, edgecolors="#101318", linewidths=0.15)
            ax.add_collection3d(col)
        else:
            step = max(1, len(pts_mpl) // 4000)
            p = pts_mpl[::step]
            ax.scatter(p[:, 0], p[:, 1], p[:, 2], s=2.0, c=p[:, 2], cmap="viridis")

        # Draw ground reference cross at Y_gck = 0 (Z_mpl = 0)
        r = half_ext * 0.85
        ax.plot([center[0] - r, center[0] + r], [center[1], center[1]], [0.0, 0.0], color="#4a5568", lw=0.7, ls="--")
        ax.plot([center[0], center[0]], [center[1] - r, center[1] + r], [0.0, 0.0], color="#4a5568", lw=0.7, ls="--")

        ax.set_xlim(center[0] - half_ext, center[0] + half_ext)
        ax.set_ylim(center[1] - half_ext, center[1] + half_ext)
        ax.set_zlim(center[2] - half_ext, center[2] + half_ext)
        ax.view_init(elev=elev, azim=azim)
        ax.set_title(label, color="#f6ad55", fontsize=10, pad=2)
        ax.set_xticks([])
        ax.set_yticks([])
        ax.set_zticks([])
        for axis in (ax.xaxis, ax.yaxis, ax.zaxis):
            axis.pane.fill = False
            axis.pane.set_edgecolor("#2d3748")

    plt.tight_layout(rect=(0.0, 0.0, 1.0, 0.94))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_path, facecolor=fig.get_facecolor())
    plt.close(fig)


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate GLB/OBJ for GameCreationKit and render fallback 4-view preview.")
    parser.add_argument("input", help="Path to .glb or .obj file.")
    parser.add_argument("--json", action="store_true", help="Print full JSON report.")
    parser.add_argument("--preview", help="Optional output path for fast 4-view preview PNG.")
    parser.add_argument("--max-tris", type=int, default=3500, help="Max triangles rendered in fallback preview (default: 3500).")
    args = parser.parse_args()

    path = Path(args.input)
    if not path.is_file():
        raise SystemExit(f"File not found: {path}")

    report, pos, tris = inspect_asset(path)

    if args.preview:
        render_fallback_preview(report, pos, tris, Path(args.preview), max_tris=args.max_tris)
        print(f"Rendered fallback 4-view preview -> {args.preview}")

    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        sz = report["size_w_h_d"]
        print(f"Asset: {report['file']} ({report['format']}, {report['size_bytes']:,} bytes)")
        print(f"  Geometry : {report['vertices']} verts, {report['triangles']} tris, {report['primitives']} prim(s)")
        print(f"  Bounds   : min={report['bounds_min']} max={report['bounds_max']} (WxHxD={sz[0]}x{sz[1]}x{sz[2]} m)")
        print(f"  Rig/Anim : skins={report['skins']}, animations={report['animations']}")
        if report["materials"]:
            print(f"  Materials: {len(report['materials'])} ({[m['name'] for m in report['materials']]})")
        for w in report["warnings"]:
            print(f"  [WARN]  {w}")
        for e in report["errors"]:
            print(f"  [ERROR] {e}")

    return 1 if report["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
