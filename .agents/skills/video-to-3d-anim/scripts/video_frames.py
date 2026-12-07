#!/usr/bin/env python3
"""
Video Frame Extraction & Timestamped Contact-Sheet Builder for GameCreationKit.

Supports:
  - Image sequence folders (.png/.jpg/.jpeg/.webp) via Pillow (zero extra deps)
  - Video files (.mp4/.mov/.webm/.mkv/.avi) via OpenCV (cv2), imageio, or ffmpeg CLI

Outputs timestamped keyframes and/or a labeled contact-sheet PNG so an agent or
animator can accurately read timings, arcs, poses, and event timestamps.
"""

from __future__ import annotations

import argparse
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import List, Optional, Tuple

from PIL import Image, ImageDraw, ImageFont

IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".bmp"}


def detect_video_backend() -> Optional[str]:
    try:
        import cv2  # noqa: F401
        return "cv2"
    except ImportError:
        pass
    if shutil.which("ffmpeg") and shutil.which("ffprobe"):
        return "ffmpeg"
    try:
        import imageio.v3 as iio  # noqa: F401
        return "imageio"
    except ImportError:
        pass
    return None


def probe_video_cv2(video_path: Path) -> dict:
    import cv2
    cap = cv2.VideoCapture(str(video_path))
    if not cap.isOpened():
        raise RuntimeError(f"OpenCV could not open video: {video_path}")
    fps = float(cap.get(cv2.CAP_PROP_FPS)) or 30.0
    frame_count = int(cap.get(cv2.CAP_PROP_FRAME_COUNT))
    width = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH))
    height = int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))
    cap.release()
    duration = frame_count / fps if frame_count > 0 else 0.0
    return {
        "backend": "cv2",
        "path": str(video_path),
        "fps": round(fps, 4),
        "frame_count": frame_count,
        "duration": round(duration, 4),
        "width": width,
        "height": height,
    }


def probe_video_ffmpeg(video_path: Path) -> dict:
    cmd = [
        "ffprobe", "-v", "error",
        "-select_streams", "v:0",
        "-show_entries", "stream=width,height,r_frame_rate,nb_frames,duration",
        "-show_entries", "format=duration",
        "-of", "json",
        str(video_path),
    ]
    out = subprocess.check_output(cmd, text=True)
    data = json.loads(out)
    stream = data["streams"][0]
    num, den = stream.get("r_frame_rate", "30/1").split("/")
    fps = float(num) / max(1.0, float(den))
    dur = float(stream.get("duration") or data.get("format", {}).get("duration") or 0.0)
    nb_frames = int(stream.get("nb_frames") or round(dur * fps))
    return {
        "backend": "ffmpeg",
        "path": str(video_path),
        "fps": round(fps, 4),
        "frame_count": nb_frames,
        "duration": round(dur, 4),
        "width": int(stream["width"]),
        "height": int(stream["height"]),
    }


def probe_video_imageio(video_path: Path) -> dict:
    import imageio.v3 as iio
    props = iio.improps(video_path, plugin="pyav")
    meta = iio.immeta(video_path, plugin="pyav")
    fps = float(meta.get("fps", 30.0))
    dur = float(meta.get("duration", 0.0))
    n_frames = int(props.shape[0]) if props.shape[0] > 0 else int(round(dur * fps))
    return {
        "backend": "imageio",
        "path": str(video_path),
        "fps": round(fps, 4),
        "frame_count": n_frames,
        "duration": round(dur if dur > 0 else n_frames / max(fps, 1.0), 4),
        "width": int(props.shape[2]),
        "height": int(props.shape[1]),
    }


def extract_from_image_dir(
    dir_path: Path,
    fps: float,
    start: float,
    end: Optional[float],
    num_frames: int,
) -> Tuple[dict, List[Tuple[float, Image.Image]]]:
    files = sorted(p for p in dir_path.iterdir() if p.is_file() and p.suffix.lower() in IMAGE_EXTS)
    if not files:
        raise RuntimeError(f"No image files found in directory: {dir_path}")

    total = len(files)
    duration = (total - 1) / max(fps, 1e-3) if total > 1 else 0.0
    t0 = max(0.0, start)
    t1 = duration if end is None else min(duration, end)
    i0 = max(0, min(total - 1, int(round(t0 * fps))))
    i1 = max(i0, min(total - 1, int(round(t1 * fps))))

    count = min(max(1, num_frames), i1 - i0 + 1)
    indices = [i0 + round((i1 - i0) * k / max(1, count - 1)) for k in range(count)]

    frames: List[Tuple[float, Image.Image]] = []
    first_w, first_h = 0, 0
    for idx in indices:
        img = Image.open(files[idx]).convert("RGB")
        if first_w == 0:
            first_w, first_h = img.size
        t_rel = (idx - i0) / max(fps, 1e-3)
        frames.append((t_rel, img))

    meta = {
        "backend": "image_dir",
        "path": str(dir_path),
        "fps": fps,
        "frame_count": total,
        "duration": round(t1 - t0, 4),
        "width": first_w,
        "height": first_h,
    }
    return meta, frames


def extract_from_video(
    video_path: Path,
    start: float,
    end: Optional[float],
    num_frames: int,
) -> Tuple[dict, List[Tuple[float, Image.Image]]]:
    backend = detect_video_backend()
    if backend is None:
        raise RuntimeError(
            "No local video decoder found (checked: cv2, ffmpeg, imageio).\n"
            "Options:\n"
            "  1) Inspect the video directly using Antigravity's native `read_file` tool (supports video).\n"
            "  2) Install OpenCV:  python -m pip install opencv-python\n"
            "  3) Or install ffmpeg: winget install Gyan.FFmpeg"
        )

    if backend == "cv2":
        import cv2
        meta = probe_video_cv2(video_path)
        t0 = max(0.0, start)
        t1 = meta["duration"] if end is None else min(meta["duration"], end)
        span = max(0.0, t1 - t0)
        timestamps = [t0 + span * k / max(1, num_frames - 1) for k in range(num_frames)] if num_frames > 1 else [t0]

        cap = cv2.VideoCapture(str(video_path))
        frames: List[Tuple[float, Image.Image]] = []
        for ts in timestamps:
            cap.set(cv2.CAP_PROP_POS_MSEC, ts * 1000.0)
            ok, bgr = cap.read()
            if not ok or bgr is None:
                continue
            rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
            frames.append((ts - t0, Image.fromarray(rgb)))
        cap.release()
        meta["segment_start"] = round(t0, 4)
        meta["segment_end"] = round(t1, 4)
        meta["segment_duration"] = round(span, 4)
        return meta, frames

    if backend == "ffmpeg":
        meta = probe_video_ffmpeg(video_path)
        t0 = max(0.0, start)
        t1 = meta["duration"] if end is None else min(meta["duration"], end)
        span = max(1e-3, t1 - t0)
        timestamps = [t0 + span * k / max(1, num_frames - 1) for k in range(num_frames)] if num_frames > 1 else [t0]
        frames = []
        with tempfile.TemporaryDirectory() as tmp:
            for k, ts in enumerate(timestamps):
                out_png = Path(tmp) / f"f_{k:04d}.png"
                subprocess.run(
                    ["ffmpeg", "-y", "-v", "error", "-ss", f"{ts:.4f}", "-i", str(video_path),
                     "-frames:v", "1", str(out_png)],
                    check=True,
                )
                if out_png.exists():
                    frames.append((ts - t0, Image.open(out_png).convert("RGB")))
        meta["segment_start"] = round(t0, 4)
        meta["segment_end"] = round(t1, 4)
        meta["segment_duration"] = round(span, 4)
        return meta, frames

    # imageio fallback
    import imageio.v3 as iio
    meta = probe_video_imageio(video_path)
    t0 = max(0.0, start)
    t1 = meta["duration"] if end is None else min(meta["duration"], end)
    span = max(0.0, t1 - t0)
    fps = meta["fps"]
    timestamps = [t0 + span * k / max(1, num_frames - 1) for k in range(num_frames)] if num_frames > 1 else [t0]
    frames = []
    for ts in timestamps:
        idx = max(0, int(round(ts * fps)))
        try:
            arr = iio.imread(video_path, index=idx, plugin="pyav")
            frames.append((ts - t0, Image.fromarray(arr).convert("RGB")))
        except Exception:
            continue
    meta["segment_start"] = round(t0, 4)
    meta["segment_end"] = round(t1, 4)
    meta["segment_duration"] = round(span, 4)
    return meta, frames


def build_contact_sheet(
    frames: List[Tuple[float, Image.Image]],
    duration: float,
    tile_width: int = 360,
    cols: int = 4,
) -> Image.Image:
    if not frames:
        raise RuntimeError("No frames extracted to build contact sheet.")

    w0, h0 = frames[0][1].size
    tile_h = max(64, int(round(h0 * (tile_width / max(1, w0)))))
    header_h = 26
    pad = 8
    cols = min(cols, len(frames))
    rows = math.ceil(len(frames) / cols)

    sheet_w = pad + cols * (tile_width + pad)
    sheet_h = pad + rows * (tile_h + header_h + pad)
    sheet = Image.new("RGB", (sheet_w, sheet_h), (20, 22, 26))
    draw = ImageDraw.Draw(sheet)
    font = ImageFont.load_default()

    for idx, (t_rel, img) in enumerate(frames):
        r = idx // cols
        c = idx % cols
        x = pad + c * (tile_width + pad)
        y = pad + r * (tile_h + header_h + pad)
        resized = img.resize((tile_width, tile_h), Image.Resampling.LANCZOS)
        sheet.paste(resized, (x, y + header_h))
        pct = 100.0 * t_rel / max(duration, 1e-6)
        label = f"#{idx:02d}  t={t_rel:.3f}s  ({pct:.0f}%)"
        draw.rectangle([x, y, x + tile_width, y + header_h], fill=(32, 36, 44))
        draw.text((x + 6, y + 7), label, fill=(235, 240, 248), font=font)

    return sheet


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract timestamped frames and contact sheets from video or image sequences.")
    parser.add_argument("input", help="Path to video file or folder of image frames.")
    parser.add_argument("--probe", action="store_true", help="Print video metadata JSON and exit.")
    parser.add_argument("--start", type=float, default=0.0, help="Segment start time in seconds (default: 0).")
    parser.add_argument("--end", type=float, help="Segment end time in seconds (default: video end).")
    parser.add_argument("--frames", type=int, default=12, help="Number of frames to extract across segment (default: 12).")
    parser.add_argument("--dir-fps", type=float, default=30.0, help="Assumed FPS when input is an image directory (default: 30).")
    parser.add_argument("--out-dir", help="Optional directory to save individual PNG frames.")
    parser.add_argument("--sheet", help="Optional output path for labeled contact sheet PNG.")
    parser.add_argument("--cols", type=int, default=4, help="Contact sheet columns (default: 4).")
    parser.add_argument("--tile-width", type=int, default=360, help="Contact sheet tile width in px (default: 360).")
    args = parser.parse_args()

    in_path = Path(args.input)
    if not in_path.exists():
        raise SystemExit(f"Input path does not exist: {in_path}")

    if args.probe:
        if in_path.is_dir():
            files = sorted(p for p in in_path.iterdir() if p.is_file() and p.suffix.lower() in IMAGE_EXTS)
            img = Image.open(files[0]) if files else None
            print(json.dumps({
                "backend": "image_dir",
                "path": str(in_path),
                "fps": args.dir_fps,
                "frame_count": len(files),
                "duration": round((len(files) - 1) / max(args.dir_fps, 1e-3), 4) if len(files) > 1 else 0.0,
                "width": img.size[0] if img else 0,
                "height": img.size[1] if img else 0,
            }, indent=2))
            return 0
        backend = detect_video_backend()
        if backend is None:
            print(json.dumps({"backend": None, "error": "No local video decoder (cv2/ffmpeg/imageio). Use native read_file on video or install opencv-python."}, indent=2))
            return 2
        probe_fn = {"cv2": probe_video_cv2, "ffmpeg": probe_video_ffmpeg, "imageio": probe_video_imageio}[backend]
        print(json.dumps(probe_fn(in_path), indent=2))
        return 0

    try:
        if in_path.is_dir():
            meta, frames = extract_from_image_dir(in_path, args.dir_fps, args.start, args.end, args.frames)
        else:
            meta, frames = extract_from_video(in_path, args.start, args.end, args.frames)
    except RuntimeError as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 2

    seg_dur = float(meta.get("segment_duration", meta.get("duration", 0.0)))
    if seg_dur <= 0.0 and len(frames) > 1:
        seg_dur = frames[-1][0]

    if args.out_dir:
        out_dir = Path(args.out_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        for idx, (t_rel, img) in enumerate(frames):
            img.save(out_dir / f"frame_{idx:03d}_{t_rel:.3f}s.png")
        print(f"Saved {len(frames)} frames -> {out_dir}")

    if args.sheet:
        sheet = build_contact_sheet(frames, duration=seg_dur, tile_width=args.tile_width, cols=args.cols)
        sheet_path = Path(args.sheet)
        sheet_path.parent.mkdir(parents=True, exist_ok=True)
        sheet.save(sheet_path)
        print(f"Saved contact sheet ({len(frames)} tiles) -> {sheet_path}")

    print(json.dumps(meta, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
