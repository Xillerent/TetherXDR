#!/usr/bin/env python3
"""Offline dual-HEVC reconstruction and code-range diagnostics."""
from __future__ import annotations

import argparse
import json
import shutil
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image


def tool(name: str) -> str:
    found = shutil.which(name)
    if not found:
        raise RuntimeError(f"{name} not found on PATH")
    return found


def probe(path: Path) -> dict:
    command = [tool("ffprobe"), "-v", "error", "-select_streams", "v:0", "-count_frames",
               "-show_entries", "stream=codec_name,profile,width,height,pix_fmt,nb_read_frames",
               "-of", "json", str(path)]
    result = subprocess.run(command, check=True, capture_output=True, text=True)
    streams = json.loads(result.stdout)["streams"]
    if not streams:
        raise RuntimeError(f"No video stream in {path}")
    return streams[0]


def decode(path: Path, expected_height: int) -> tuple[dict, list[np.ndarray]]:
    info = probe(path)
    if info["codec_name"] != "hevc" or info["pix_fmt"] != "yuv420p10le":
        raise RuntimeError(f"Unexpected format for {path}: {info}")
    width, height = int(info["width"]), int(info["height"])
    if height != expected_height or width % 2 or height % 2:
        raise RuntimeError(f"Unexpected dimensions for {path}: {width}x{height}")
    raw = subprocess.run([tool("ffmpeg"), "-v", "error", "-i", str(path), "-map", "0:v:0",
                          "-fps_mode", "passthrough", "-pix_fmt", "yuv420p10le", "-f", "rawvideo", "-"],
                         check=True, capture_output=True).stdout
    frame_bytes = width * height * 3
    if len(raw) % frame_bytes:
        raise RuntimeError(f"Partial decoded frame data in {path}: {len(raw)} bytes")
    frames = []
    for index in range(len(raw) // frame_bytes):
        data = np.frombuffer(raw, dtype="<u2", count=frame_bytes // 2, offset=index * frame_bytes * 1)
        y_count = width * height
        uv_count = y_count // 4
        y = data[:y_count].reshape(height, width)
        u = data[y_count:y_count + uv_count].reshape(height // 2, width // 2)
        v = data[y_count + uv_count:].reshape(height // 2, width // 2)
        frames.append((y.copy(), u.copy(), v.copy()))
    if len(frames) != int(info["nb_read_frames"]):
        raise RuntimeError(f"ffprobe/ffmpeg frame count mismatch for {path}: {info['nb_read_frames']} vs {len(frames)}")
    return info, frames


def stats(values: np.ndarray) -> dict:
    flat = values.astype(np.int32, copy=False).ravel()
    return {
        "min": int(flat.min()), "p01": float(np.percentile(flat, 1)),
        "median": float(np.median(flat)), "p99": float(np.percentile(flat, 99)),
        "max": int(flat.max()), "unique": int(np.unique(flat).size),
    }


def reconstruct(base_frame, chroma_frame):
    y10, u10, v10 = base_frame
    stacked_y, _, _ = chroma_frame
    height = y10.shape[0]
    cb10 = stacked_y[:height]
    cr10 = stacked_y[height:height * 2]

    # 10-bit limited-range code values: Y 64..940; Cb/Cr 64..960, neutral 512.
    y = (y10.astype(np.float32) - 64.0) / 876.0
    cb = (cb10.astype(np.float32) - 512.0) / 896.0
    cr = (cr10.astype(np.float32) - 512.0) / 896.0
    rgb = np.stack((y + 1.5748 * cr,
                    y - 0.18732 * cb - 0.46812 * cr,
                    y + 1.8556 * cb), axis=-1)
    rgb = np.clip(rgb, 0.0, 1.0)

    u_up = np.repeat(np.repeat(u10, 2, axis=0), 2, axis=1).astype(np.float32)
    v_up = np.repeat(np.repeat(v10, 2, axis=0), 2, axis=1).astype(np.float32)
    cb_from_base = (u_up - 512.0) / 896.0
    cr_from_base = (v_up - 512.0) / 896.0
    paired_delta = {
        "cb_rmse_code": float(np.sqrt(np.mean((cb10.astype(np.float32) - u_up) ** 2))),
        "cr_rmse_code": float(np.sqrt(np.mean((cr10.astype(np.float32) - v_up) ** 2))),
        "cb_abs_p95_code": float(np.percentile(np.abs(cb10.astype(np.float32) - u_up), 95)),
        "cr_abs_p95_code": float(np.percentile(np.abs(cr10.astype(np.float32) - v_up), 95)),
    }
    base_rgb = np.stack((y + 1.5748 * cr_from_base,
                         y - 0.18732 * cb_from_base - 0.46812 * cr_from_base,
                         y + 1.8556 * cb_from_base), axis=-1)
    base_rgb = np.clip(base_rgb, 0.0, 1.0)
    return rgb, base_rgb, cb10, cr10, paired_delta


def analyze_pair(base_path: Path, chroma_path: Path, output_dir: Path, label: str) -> list[dict]:
    base_info = probe(base_path)
    width, height = int(base_info["width"]), int(base_info["height"])
    base_info, base_frames = decode(base_path, height)
    chroma_info, chroma_frames = decode(chroma_path, height * 2)
    if len(base_frames) != len(chroma_frames):
        raise RuntimeError(f"Unpaired frame counts: {base_path}={len(base_frames)}, {chroma_path}={len(chroma_frames)}")

    reports = []
    for index, (base_frame, chroma_frame) in enumerate(zip(base_frames, chroma_frames)):
        rgb, base_rgb, cb, cr, delta = reconstruct(base_frame, chroma_frame)
        y, u, v = base_frame
        report = {
            "pair": label, "frame": index,
            "base": {"codec": base_info["codec_name"], "profile": base_info["profile"],
                     "width": width, "height": height, "pix_fmt": base_info["pix_fmt"],
                     "frames": len(base_frames)},
            "chroma": {"codec": chroma_info["codec_name"], "profile": chroma_info["profile"],
                       "width": int(chroma_info["width"]), "height": int(chroma_info["height"]),
                       "pix_fmt": chroma_info["pix_fmt"], "frames": len(chroma_frames)},
            "base_y10": stats(y), "base_u10": stats(u), "base_v10": stats(v),
            "chroma_cb10": stats(cb), "chroma_cr10": stats(cr),
            "rgb_dual": {"min": rgb.min(axis=(0, 1)).round(4).tolist(),
                         "median": np.median(rgb, axis=(0, 1)).round(4).tolist(),
                         "max": rgb.max(axis=(0, 1)).round(4).tolist(),
                         "unique_rgb_sample": int(np.unique((rgb[::8, ::8] * 255).round().astype(np.uint8).reshape(-1, 3), axis=0).shape[0])},
            "rgb_base420": {"min": base_rgb.min(axis=(0, 1)).round(4).tolist(),
                            "median": np.median(base_rgb, axis=(0, 1)).round(4).tolist(),
                            "max": base_rgb.max(axis=(0, 1)).round(4).tolist()},
            "base420_vs_dual444_chroma": delta,
            "horizontal_adjacent_chroma_delta": {
                "cb_median_abs_code": float(np.median(np.abs(np.diff(cb.astype(np.int16), axis=1)))),
                "cr_median_abs_code": float(np.median(np.abs(np.diff(cr.astype(np.int16), axis=1)))),
            },
        }
        reports.append(report)
        if index == 0:
            png = np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
            Image.fromarray(png, mode="RGB").save(output_dir / f"{label}_dual_rgb_reference.png", optimize=True)
    return reports


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host-dir", type=Path, required=True)
    parser.add_argument("--vdd-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    pairs = [
        (args.host_dir / "host_stream_base.hevc", args.host_dir / "host_stream_chroma.hevc", "host_stream"),
        (args.vdd_dir / "vdd_capture_dual_base.hevc", args.vdd_dir / "vdd_capture_dual_chroma.hevc", "vdd_control"),
    ]
    reports = []
    for base, chroma, label in pairs:
        reports.extend(analyze_pair(base, chroma, args.output_dir, label))
    report_path = args.output_dir / "dual_stream_analysis.json"
    report_path.write_text(json.dumps(reports, indent=2), encoding="utf-8")
    print(json.dumps({"report": str(report_path), "decoded_pair_frames": len(reports),
                      "reconstructed": [str(args.output_dir / "host_stream_dual_rgb_reference.png"),
                                        str(args.output_dir / "vdd_control_dual_rgb_reference.png")]}, indent=2))


if __name__ == "__main__":
    main()
