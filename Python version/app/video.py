from __future__ import annotations

import json
import os
import shutil
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Dict, List, Literal, Optional

from pydantic import BaseModel

FFmpegProgressCallback = Callable[[float, str], None]  # (percent 0..100, status_text)


class VideoError(Exception):
    """Raised when FFmpeg / FFprobe fails."""


class ExportOptions(BaseModel):
    mode: Literal["remux", "quality", "target_size"] = "remux"
    crf: int = 24  # 18 (high) .. 36 (small)
    target_mb: float = 25.0
    max_height: Optional[int] = None  # None=original, 1080, 720, 480
    max_fps: Optional[int] = None  # None=original, 15, 10, 5
    codec: Literal["h264", "h265"] = "h264"
    preset: Literal["ultrafast", "veryfast", "fast", "medium"] = "veryfast"
    include_audio: bool = True


@dataclass
class VideoProbeInfo:
    duration_sec: float
    width: int
    height: int
    video_codec: str
    has_audio: bool
    audio_codec: str
    size_bytes: int


def check_ffmpeg() -> Dict[str, object]:
    ffmpeg_path = shutil.which("ffmpeg")
    ffprobe_path = shutil.which("ffprobe")
    version = ""
    if ffmpeg_path:
        try:
            proc = subprocess.run(
                [ffmpeg_path, "-version"],
                capture_output=True,
                text=True,
                timeout=5,
            )
            if proc.stdout:
                version = proc.stdout.splitlines()[0].strip()
        except Exception:
            pass
    return {
        "available": bool(ffmpeg_path and ffprobe_path),
        "ffmpeg": ffmpeg_path or "",
        "ffprobe": ffprobe_path or "",
        "version": version,
    }


def probe_video(path: Path) -> VideoProbeInfo:
    cmd = [
        "ffprobe",
        "-v",
        "quiet",
        "-print_format",
        "json",
        "-show_format",
        "-show_streams",
        str(path),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if proc.returncode != 0 or not proc.stdout.strip():
        raise VideoError(f"ffprobe failed to inspect {path.name}")

    data = json.loads(proc.stdout)
    fmt = data.get("format", {})
    streams = data.get("streams", [])

    duration = 0.0
    try:
        duration = float(fmt.get("duration") or 0.0)
    except (ValueError, TypeError):
        duration = 0.0

    width = 0
    height = 0
    vcodec = ""
    has_audio = False
    acodec = ""
    for st in streams:
        ctype = st.get("codec_type")
        if ctype == "video" and not vcodec:
            vcodec = st.get("codec_name", "")
            width = int(st.get("width") or 0)
            height = int(st.get("height") or 0)
            if duration <= 0 and st.get("duration"):
                try:
                    duration = float(st["duration"])
                except (ValueError, TypeError):
                    pass
        elif ctype == "audio" and not has_audio:
            has_audio = True
            acodec = st.get("codec_name", "")

    size_bytes = path.stat().st_size if path.exists() else 0
    return VideoProbeInfo(
        duration_sec=duration,
        width=width,
        height=height,
        video_codec=vcodec,
        has_audio=has_audio,
        audio_codec=acodec,
        size_bytes=size_bytes,
    )


def _run_ffmpeg_with_progress(
    cmd: List[str],
    expected_duration: float,
    progress_cb: Optional[FFmpegProgressCallback],
    cancel_event: Optional[threading.Event],
    stage_label: str,
    pct_start: float = 0.0,
    pct_end: float = 100.0,
) -> None:
    """Run an FFmpeg command while parsing -progress pipe:1 output."""
    full_cmd = [cmd[0], "-hide_banner", "-loglevel", "error", "-progress", "pipe:1", "-nostats"] + cmd[1:]

    creationflags = 0
    if os.name == "nt":
        creationflags = subprocess.CREATE_NO_WINDOW  # type: ignore[attr-defined]

    proc = subprocess.Popen(
        full_cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        creationflags=creationflags,
    )

    stderr_chunks: List[str] = []

    def _read_stderr() -> None:
        if proc.stderr:
            for line in proc.stderr:
                stderr_chunks.append(line)

    stderr_thread = threading.Thread(target=_read_stderr, daemon=True)
    stderr_thread.start()

    last_emit = 0.0
    try:
        assert proc.stdout is not None
        for line in proc.stdout:
            if cancel_event and cancel_event.is_set():
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                raise VideoError("Cancelled by user.")

            line = line.strip()
            if line.startswith("out_time_us=") or line.startswith("out_time_ms="):
                raw_val = line.split("=", 1)[1].strip()
                if raw_val.isdigit() and expected_duration > 0:
                    cur_sec = int(raw_val) / 1_000_000.0
                    ratio = max(0.0, min(1.0, cur_sec / expected_duration))
                    pct = pct_start + ratio * (pct_end - pct_start)
                    now = time.monotonic()
                    if progress_cb and (now - last_emit >= 0.3):
                        progress_cb(
                            pct,
                            f"{stage_label} ({int(cur_sec)}s / {int(expected_duration)}s)",
                        )
                        last_emit = now
            elif line == "progress=end":
                if progress_cb:
                    progress_cb(pct_end, f"{stage_label} finished")

        ret = proc.wait()
        stderr_thread.join(timeout=2)
        if cancel_event and cancel_event.is_set():
            raise VideoError("Cancelled by user.")
        if ret != 0:
            err_text = "".join(stderr_chunks).strip()[-600:]
            raise VideoError(f"FFmpeg failed (exit {ret}): {err_text or 'unknown error'}")
    finally:
        if proc.poll() is None:
            proc.kill()


def capture_rtsp_playback(
    rtsp_url: str,
    duration_sec: float,
    output_path: Path,
    progress_cb: Optional[FFmpegProgressCallback] = None,
    cancel_event: Optional[threading.Event] = None,
) -> Path:
    """Capture Dahua RTSP playback stream directly to a temporary MKV container."""
    output_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "ffmpeg",
        "-y",
        "-rtsp_transport",
        "tcp",
        "-rw_timeout",
        "15000000",
        "-i",
        rtsp_url,
        "-t",
        f"{max(1.0, duration_sec):.2f}",
        "-c",
        "copy",
        str(output_path),
    ]
    _run_ffmpeg_with_progress(
        cmd,
        expected_duration=max(1.0, duration_sec),
        progress_cb=progress_cb,
        cancel_event=cancel_event,
        stage_label="Streaming RTSP playback",
        pct_start=0.0,
        pct_end=100.0,
    )
    if not output_path.exists() or output_path.stat().st_size < 4096:
        raise VideoError("RTSP playback returned no video data.")
    return output_path


def _build_vf_filters(options: ExportOptions) -> Optional[str]:
    filters: List[str] = []
    if options.max_height and options.max_height > 0:
        # Only downscale if source is taller than max_height; keep width divisible by 2
        filters.append(f"scale=-2:'min({options.max_height},ih)'")
    if options.max_fps and options.max_fps > 0:
        filters.append(f"fps=fps={options.max_fps}")
    return ",".join(filters) if filters else None


def convert_to_mp4(
    input_paths: List[Path],
    output_path: Path,
    options: ExportOptions,
    *,
    expected_duration: float,
    trim_start_sec: float = 0.0,
    trim_duration_sec: Optional[float] = None,
    progress_cb: Optional[FFmpegProgressCallback] = None,
    cancel_event: Optional[threading.Event] = None,
    work_dir: Optional[Path] = None,
) -> VideoProbeInfo:
    """Convert raw Dahua .dav / .mkv footage into a clean, playable .mp4."""
    if not input_paths:
        raise VideoError("No input files provided for conversion.")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    scratch = work_dir or output_path.parent

    # Build input args (single file or concat demuxer for multi-segment mediaFileFind)
    concat_file: Optional[Path] = None
    input_args: List[str] = ["-fflags", "+genpts"]
    if len(input_paths) == 1:
        input_args += ["-i", str(input_paths[0])]
    else:
        concat_file = scratch / f"concat_{output_path.stem}.txt"
        lines = []
        for p in input_paths:
            escaped = str(p).replace("\\", "/").replace("'", "'\\''")
            lines.append(f"file '{escaped}'")
        concat_file.write_text("\n".join(lines), encoding="utf-8")
        input_args += ["-f", "concat", "-safe", "0", "-i", str(concat_file)]

    trim_args: List[str] = []
    if trim_start_sec > 0.5:
        trim_args += ["-ss", f"{trim_start_sec:.2f}"]
    if trim_duration_sec and trim_duration_sec > 0:
        trim_args += ["-t", f"{trim_duration_sec:.2f}"]

    # Inspect source video for accurate duration and audio presence
    probe: Optional[VideoProbeInfo] = None
    try:
        probe = probe_video(input_paths[0])
    except Exception:
        probe = None

    real_duration = expected_duration
    if trim_duration_sec and trim_duration_sec > 0:
        real_duration = trim_duration_sec
    elif len(input_paths) == 1 and probe and probe.duration_sec > 1.0:
        real_duration = probe.duration_sec

    has_audio = probe.has_audio if probe else False
    use_audio = bool(options.include_audio and has_audio)
    audio_args = ["-c:a", "aac", "-b:a", "64k", "-ac", "1"] if use_audio else ["-an"]

    vcodec_lib = "libx265" if options.codec == "h265" else "libx264"
    extra_codec_args = ["-tag:v", "hvc1"] if options.codec == "h265" else ["-pix_fmt", "yuv420p"]
    vf = _build_vf_filters(options)
    vf_args = ["-vf", vf] if vf else []

    passlog_prefix = scratch / f"passlog_{output_path.stem}"

    try:
        if options.mode == "remux":
            cmd = (
                ["ffmpeg", "-y"]
                + input_args
                + trim_args
                + ["-map", "0:v:0"]
                + (["-map", "0:a:0?"] if use_audio else [])
                + ["-c:v", "copy"]
                + audio_args
                + ["-movflags", "+faststart", str(output_path)]
            )
            try:
                _run_ffmpeg_with_progress(
                    cmd,
                    expected_duration=max(1.0, real_duration),
                    progress_cb=progress_cb,
                    cancel_event=cancel_event,
                    stage_label="Remuxing to MP4 (lossless)",
                )
            except VideoError:
                if cancel_event and cancel_event.is_set():
                    raise
                # Some raw .dav streams fail strict MP4 stream copy; fallback to fast H.264 re-encode
                if progress_cb:
                    progress_cb(5.0, "Direct remux unsupported for stream; encoding cleanly to MP4")
                fallback_cmd = (
                    ["ffmpeg", "-y"]
                    + input_args
                    + trim_args
                    + ["-map", "0:v:0"]
                    + (["-map", "0:a:0?"] if use_audio else [])
                    + ["-c:v", "libx264", "-crf", "22", "-preset", "veryfast", "-pix_fmt", "yuv420p"]
                    + audio_args
                    + ["-movflags", "+faststart", str(output_path)]
                )
                _run_ffmpeg_with_progress(
                    fallback_cmd,
                    expected_duration=max(1.0, real_duration),
                    progress_cb=progress_cb,
                    cancel_event=cancel_event,
                    stage_label="Encoding compatible MP4",
                )

        elif options.mode == "quality":
            crf_val = max(16, min(40, int(options.crf)))
            cmd = (
                ["ffmpeg", "-y"]
                + input_args
                + trim_args
                + ["-map", "0:v:0"]
                + (["-map", "0:a:0?"] if use_audio else [])
                + ["-c:v", vcodec_lib, "-crf", str(crf_val), "-preset", options.preset]
                + extra_codec_args
                + vf_args
                + audio_args
                + ["-movflags", "+faststart", str(output_path)]
            )
            _run_ffmpeg_with_progress(
                cmd,
                expected_duration=max(1.0, real_duration),
                progress_cb=progress_cb,
                cancel_event=cancel_event,
                stage_label=f"Encoding MP4 (CRF {crf_val})",
            )

        elif options.mode == "target_size":
            dur = max(1.0, real_duration)
            target_mb = max(0.5, float(options.target_mb))
            # Leave 6% headroom for MP4 container muxing overhead so result fits <= target_mb
            total_bits = target_mb * 8.0 * 1024.0 * 1024.0 * 0.94
            audio_bps = 64_000 if use_audio else 0
            video_bps = max(80_000, int((total_bits / dur) - audio_bps))
            maxrate_bps = int(video_bps * 1.4)
            bufsize_bps = int(video_bps * 2.0)
            null_sink = "NUL" if os.name == "nt" else "/dev/null"

            if options.codec == "h265":
                pass1_extra = ["-x265-params", f"pass=1:stats={passlog_prefix}.log"]
                pass2_extra = ["-x265-params", f"pass=2:stats={passlog_prefix}.log"]
            else:
                pass1_extra = ["-pass", "1", "-passlogfile", str(passlog_prefix)]
                pass2_extra = ["-pass", "2", "-passlogfile", str(passlog_prefix)]

            cmd_pass1 = (
                ["ffmpeg", "-y"]
                + input_args
                + trim_args
                + ["-map", "0:v:0"]
                + [
                    "-c:v",
                    vcodec_lib,
                    "-b:v",
                    str(video_bps),
                    "-maxrate",
                    str(maxrate_bps),
                    "-bufsize",
                    str(bufsize_bps),
                    "-preset",
                    options.preset,
                ]
                + extra_codec_args
                + vf_args
                + pass1_extra
                + ["-an", "-f", "mp4", null_sink]
            )
            _run_ffmpeg_with_progress(
                cmd_pass1,
                expected_duration=dur,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
                stage_label=f"Target {target_mb:.1f} MB — Pass 1/2 ({video_bps // 1000} kbps)",
                pct_start=0.0,
                pct_end=45.0,
            )

            cmd_pass2 = (
                ["ffmpeg", "-y"]
                + input_args
                + trim_args
                + ["-map", "0:v:0"]
                + (["-map", "0:a:0?"] if use_audio else [])
                + [
                    "-c:v",
                    vcodec_lib,
                    "-b:v",
                    str(video_bps),
                    "-maxrate",
                    str(maxrate_bps),
                    "-bufsize",
                    str(bufsize_bps),
                    "-preset",
                    options.preset,
                ]
                + extra_codec_args
                + vf_args
                + pass2_extra
                + audio_args
                + ["-movflags", "+faststart", str(output_path)]
            )
            _run_ffmpeg_with_progress(
                cmd_pass2,
                expected_duration=dur,
                progress_cb=progress_cb,
                cancel_event=cancel_event,
                stage_label=f"Target {target_mb:.1f} MB — Pass 2/2 ({video_bps // 1000} kbps)",
                pct_start=45.0,
                pct_end=100.0,
            )
        else:
            raise VideoError(f"Unsupported export mode: {options.mode}")

        return probe_video(output_path)
    finally:
        if concat_file and concat_file.exists():
            concat_file.unlink(missing_ok=True)
        for p in scratch.glob(f"passlog_{output_path.stem}*"):
            p.unlink(missing_ok=True)
