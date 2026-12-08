from __future__ import annotations

import asyncio
import atexit
import os
import queue
import shutil
import subprocess
import threading
import time
import uuid
from typing import AsyncIterator, Dict, Literal, Optional, Tuple

from fastapi import Request

from .config import NVRConfig
from .dahua import DahuaClient

LiveMode = Literal["sub", "main", "snapshot"]

MJPEG_BOUNDARY = "frame"
MJPEG_MEDIA_TYPE = f"multipart/x-mixed-replace; boundary={MJPEG_BOUNDARY}"


def _format_mjpeg_part(jpeg_bytes: bytes) -> bytes:
    header = (
        f"--{MJPEG_BOUNDARY}\r\n"
        f"Content-Type: image/jpeg\r\n"
        f"Content-Length: {len(jpeg_bytes)}\r\n\r\n"
    ).encode("ascii")
    return header + jpeg_bytes + b"\r\n"


class _StreamHandle:
    """Tracks a single live stream's stop event and optional FFmpeg subprocess."""

    def __init__(self, sid: str) -> None:
        self.sid = sid
        self.stop_event = threading.Event()
        self.proc: Optional[subprocess.Popen[bytes]] = None
        self._lock = threading.Lock()

    def attach_process(self, proc: subprocess.Popen[bytes]) -> None:
        with self._lock:
            self.proc = proc
            if self.stop_event.is_set():
                self._kill_proc_locked()

    def stop(self) -> None:
        self.stop_event.set()
        with self._lock:
            self._kill_proc_locked()

    def _kill_proc_locked(self) -> None:
        proc = self.proc
        if proc is None:
            return
        if proc.poll() is None:
            try:
                proc.terminate()
                try:
                    proc.wait(timeout=1.5)
                except subprocess.TimeoutExpired:
                    proc.kill()
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
        try:
            if proc.stdout:
                proc.stdout.close()
        except Exception:
            pass
        try:
            if proc.stderr:
                proc.stderr.close()
        except Exception:
            pass
        self.proc = None


class LiveStreamManager:
    """Manages active MJPEG live stream workers and ensures clean FFmpeg teardown."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._handles: Dict[str, _StreamHandle] = {}
        atexit.register(self.stop_all)

    def create_handle(self, sid: Optional[str] = None) -> _StreamHandle:
        stream_id = (sid or "").strip() or uuid.uuid4().hex[:12]
        with self._lock:
            old = self._handles.pop(stream_id, None)
            handle = _StreamHandle(stream_id)
            self._handles[stream_id] = handle
        if old:
            old.stop()
        return handle

    def stop_stream(self, sid: str) -> bool:
        with self._lock:
            handle = self._handles.pop(sid, None)
        if handle:
            handle.stop()
            return True
        return False

    def release_handle(self, handle: _StreamHandle) -> None:
        handle.stop()
        with self._lock:
            current = self._handles.get(handle.sid)
            if current is handle:
                self._handles.pop(handle.sid, None)

    def stop_all(self) -> None:
        with self._lock:
            handles = list(self._handles.values())
            self._handles.clear()
        for h in handles:
            h.stop()

    def _start_rtsp_worker(
        self,
        nvr: NVRConfig,
        channel: int,
        subtype: int,
        handle: _StreamHandle,
    ) -> Tuple[queue.Queue[Optional[bytes]], list[str]]:
        frame_queue: queue.Queue[Optional[bytes]] = queue.Queue(maxsize=2)
        error_holder: list[str] = []

        ffmpeg_path = shutil.which("ffmpeg")
        if not ffmpeg_path:
            error_holder.append("FFmpeg is not installed or not in PATH.")
            frame_queue.put(None)
            return frame_queue, error_holder

        client = DahuaClient(nvr)
        rtsp_url = client.build_rtsp_live_url(channel, subtype=subtype)

        if subtype == 0:
            vf = "fps=15,scale='min(1920,iw)':-2"
            qscale = "4"
        else:
            vf = "fps=15"
            qscale = "5"

        cmd = [
            ffmpeg_path,
            "-hide_banner",
            "-loglevel",
            "error",
            "-rtsp_transport",
            "tcp",
            "-timeout",
            "10000000",
            "-fflags",
            "nobuffer",
            "-flags",
            "low_delay",
            "-analyzeduration",
            "2500000",
            "-probesize",
            "3000000",
            "-i",
            rtsp_url,
            "-an",
            "-vf",
            vf,
            "-pix_fmt",
            "yuvj420p",
            "-strict",
            "-1",
            "-c:v",
            "mjpeg",
            "-q:v",
            qscale,
            "-f",
            "image2pipe",
            "pipe:1",
        ]

        creationflags = 0
        if os.name == "nt":
            creationflags = subprocess.CREATE_NO_WINDOW  # type: ignore[attr-defined]

        def _push_latest(frame: bytes) -> None:
            while True:
                try:
                    frame_queue.put_nowait(frame)
                    return
                except queue.Full:
                    try:
                        frame_queue.get_nowait()
                    except queue.Empty:
                        pass

        def _worker() -> None:
            stderr_chunks: list[str] = []
            proc: Optional[subprocess.Popen[bytes]] = None
            try:
                proc = subprocess.Popen(
                    cmd,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    bufsize=0,
                    creationflags=creationflags,
                )
                handle.attach_process(proc)

                def _drain_stderr() -> None:
                    if not proc or not proc.stderr:
                        return
                    try:
                        raw = proc.stderr.read()
                        if raw:
                            stderr_chunks.append(raw.decode("utf-8", errors="replace"))
                    except Exception:
                        pass

                err_thread = threading.Thread(target=_drain_stderr, daemon=True)
                err_thread.start()

                buf = bytearray()
                stdout = proc.stdout
                assert stdout is not None

                while not handle.stop_event.is_set():
                    chunk = stdout.read(32768)
                    if not chunk:
                        break
                    buf.extend(chunk)

                    # Extract complete JPEG frames (\xff\xd8 ... \xff\xd9)
                    while True:
                        soi = buf.find(b"\xff\xd8")
                        if soi == -1:
                            # Keep last byte in case 0xff splits across read boundary
                            if len(buf) > 1:
                                del buf[:-1]
                            break
                        if soi > 0:
                            del buf[:soi]
                        eoi = buf.find(b"\xff\xd9", 2)
                        if eoi == -1:
                            # Guard against runaway buffer on corrupt stream
                            if len(buf) > 8 * 1024 * 1024:
                                buf.clear()
                            break
                        frame = bytes(buf[: eoi + 2])
                        del buf[: eoi + 2]
                        if len(frame) > 256:
                            _push_latest(frame)

                err_thread.join(timeout=1.0)
                if not handle.stop_event.is_set():
                    err_text = "".join(stderr_chunks).strip()
                    if err_text:
                        safe_err = err_text.replace(nvr.password, "***") if nvr.password else err_text
                        print(f"[live] RTSP ch{channel} ({nvr.name}) error: {safe_err[-300:]}")
                        error_holder.append(safe_err[-300:])
                    elif proc.returncode not in (0, None):
                        msg = f"FFmpeg exited with code {proc.returncode}"
                        print(f"[live] RTSP ch{channel} ({nvr.name}): {msg}")
                        error_holder.append(msg)
            except Exception as exc:
                if not handle.stop_event.is_set():
                    error_holder.append(str(exc))
            finally:
                if proc is not None and proc.poll() is None:
                    try:
                        proc.kill()
                    except Exception:
                        pass
                # Signal EOF
                while True:
                    try:
                        frame_queue.put_nowait(None)
                        break
                    except queue.Full:
                        try:
                            frame_queue.get_nowait()
                        except queue.Empty:
                            pass

        threading.Thread(target=_worker, name=f"live-rtsp-{handle.sid}", daemon=True).start()
        return frame_queue, error_holder

    def _start_snapshot_worker(
        self,
        nvr: NVRConfig,
        channel: int,
        timeout: int,
        handle: _StreamHandle,
    ) -> Tuple[queue.Queue[Optional[bytes]], list[str]]:
        frame_queue: queue.Queue[Optional[bytes]] = queue.Queue(maxsize=2)
        error_holder: list[str] = []

        def _push_latest(frame: bytes) -> None:
            while True:
                try:
                    frame_queue.put_nowait(frame)
                    return
                except queue.Full:
                    try:
                        frame_queue.get_nowait()
                    except queue.Empty:
                        pass

        def _worker() -> None:
            client = DahuaClient(nvr, timeout=min(timeout, 8))
            consecutive_errors = 0
            try:
                while not handle.stop_event.is_set():
                    t0 = time.monotonic()
                    try:
                        jpg = client.fetch_snapshot_bytes(channel)
                        consecutive_errors = 0
                        _push_latest(jpg)
                    except Exception as exc:
                        consecutive_errors += 1
                        if consecutive_errors >= 3:
                            error_holder.append(str(exc))
                            break
                    elapsed = time.monotonic() - t0
                    sleep_for = max(0.05, 0.35 - elapsed)
                    if handle.stop_event.wait(sleep_for):
                        break
            finally:
                while True:
                    try:
                        frame_queue.put_nowait(None)
                        break
                    except queue.Full:
                        try:
                            frame_queue.get_nowait()
                        except queue.Empty:
                            pass

        threading.Thread(target=_worker, name=f"live-snap-{handle.sid}", daemon=True).start()
        return frame_queue, error_holder

    async def open_stream(
        self,
        request: Request,
        nvr: NVRConfig,
        channel: int,
        mode: LiveMode = "sub",
        fallback: bool = True,
        request_timeout: int = 12,
        sid: Optional[str] = None,
    ) -> Tuple[AsyncIterator[bytes], str]:
        """Start live stream, await the first frame, and return (async_mjpeg_generator, active_source)."""
        handle = self.create_handle(sid)

        async def _wait_first_frame(
            q: queue.Queue[Optional[bytes]],
            deadline_sec: float,
        ) -> Optional[bytes]:
            deadline = time.monotonic() + deadline_sec
            while time.monotonic() < deadline:
                if handle.stop_event.is_set() or await request.is_disconnected():
                    return None
                try:
                    item = q.get_nowait()
                    return item
                except queue.Empty:
                    await asyncio.sleep(0.08)
            return None

        active_source = mode
        frame_queue: queue.Queue[Optional[bytes]]
        error_holder: list[str]
        first_frame: Optional[bytes] = None

        if mode in ("sub", "main"):
            subtype = 0 if mode == "main" else 1
            frame_queue, error_holder = self._start_rtsp_worker(nvr, channel, subtype, handle)
            first_frame = await _wait_first_frame(frame_queue, deadline_sec=8.0)

            if (
                first_frame is None
                and not handle.stop_event.is_set()
                and not await request.is_disconnected()
                and fallback
            ):
                # RTSP unavailable — stop RTSP worker and fall back to HTTP snapshot loop
                handle.stop()
                handle = self.create_handle(sid)
                active_source = "snapshot"
                frame_queue, error_holder = self._start_snapshot_worker(
                    nvr, channel, request_timeout, handle
                )
                first_frame = await _wait_first_frame(frame_queue, deadline_sec=6.0)
        else:
            active_source = "snapshot"
            frame_queue, error_holder = self._start_snapshot_worker(
                nvr, channel, request_timeout, handle
            )
            first_frame = await _wait_first_frame(frame_queue, deadline_sec=6.0)

        if first_frame is None:
            self.release_handle(handle)
            detail = error_holder[-1] if error_holder else "Timed out waiting for live video from NVR."
            raise RuntimeError(detail)

        async def _generator() -> AsyncIterator[bytes]:
            try:
                yield _format_mjpeg_part(first_frame)
                while not handle.stop_event.is_set():
                    if await request.is_disconnected():
                        break
                    try:
                        frame = await asyncio.to_thread(frame_queue.get, True, 0.5)
                    except queue.Empty:
                        continue
                    if frame is None:
                        break
                    yield _format_mjpeg_part(frame)
            except (asyncio.CancelledError, GeneratorExit):
                pass
            finally:
                self.release_handle(handle)

        return _generator(), active_source
