from __future__ import annotations

import concurrent.futures
import json
import re
import shutil
import threading
import uuid
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Literal, Optional, Tuple

from pydantic import BaseModel, Field

from .config import (
    JOBS_FILE,
    TEMP_DIR,
    ConfigStore,
    NVRConfig,
    get_exports_dir,
    get_snapshot_path,
)
from .dahua import DahuaClient, DahuaError, RecordingSegment
from .video import ExportOptions, VideoError, capture_rtsp_playback, convert_to_mp4

JobStatus = Literal["queued", "downloading", "converting", "completed", "failed", "cancelled"]


class ExtractionRequest(BaseModel):
    nvr_id: str
    channel: int
    start_time: str  # "YYYY-MM-DD HH:MM:SS" or ISO "YYYY-MM-DDTHH:MM:SS"
    end_time: str
    subtype: int = 0  # 0=Main, 1=Sub
    download_method: Optional[Literal["auto", "http_loadfile", "http_mediafind", "rtsp"]] = None
    custom_filename: str = ""
    options: ExportOptions = Field(default_factory=ExportOptions)


class ExtractionJob(BaseModel):
    id: str = Field(default_factory=lambda: uuid.uuid4().hex[:12])
    nvr_id: str
    nvr_name: str
    channel: int
    camera_name: str
    start_time: str
    end_time: str
    duration_sec: float
    subtype: int = 0
    requested_method: str = "auto"
    used_method: str = ""
    options: ExportOptions
    status: JobStatus = "queued"
    progress: float = 0.0
    stage_message: str = "Queued"
    downloaded_bytes: int = 0
    download_speed_bps: float = 0.0
    output_path: str = ""
    output_filename: str = ""
    output_size_bytes: int = 0
    output_duration_sec: float = 0.0
    output_resolution: str = ""
    error: str = ""
    created_at: str = Field(default_factory=lambda: datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
    finished_at: str = ""


class SnapshotRefreshState(BaseModel):
    nvr_id: str
    running: bool = False
    total: int = 0
    done: int = 0
    succeeded: int = 0
    failed: int = 0
    last_finished_at: str = ""


def parse_dt(raw: str) -> datetime:
    cleaned = raw.strip().replace("T", " ")
    for fmt in ("%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M"):
        try:
            return datetime.strptime(cleaned, fmt)
        except ValueError:
            continue
    raise ValueError(f"Invalid datetime format: {raw!r}. Expected YYYY-MM-DD HH:MM:SS")


def sanitize_filename(name: str) -> str:
    cleaned = re.sub(r'[<>:"/\\|?*\x00-\x1f]+', "_", name.strip())
    cleaned = re.sub(r"\s+", "_", cleaned)
    cleaned = re.sub(r"_+", "_", cleaned).strip("._")
    return cleaned or "clip"


def unique_output_path(directory: Path, stem: str) -> Path:
    candidate = directory / f"{stem}.mp4"
    counter = 2
    while candidate.exists():
        candidate = directory / f"{stem}_{counter}.mp4"
        counter += 1
    return candidate


class JobManager:
    def __init__(self, store: ConfigStore) -> None:
        self.store = store
        self._lock = threading.RLock()
        self._jobs: Dict[str, ExtractionJob] = {}
        self._cancel_events: Dict[str, threading.Event] = {}
        self._snapshot_states: Dict[str, SnapshotRefreshState] = {}
        max_workers = max(1, store.get_settings().max_concurrent_jobs)
        self._executor = concurrent.futures.ThreadPoolExecutor(
            max_workers=max_workers, thread_name_prefix="extract-job"
        )
        self._load_jobs()

    def _load_jobs(self) -> None:
        if not JOBS_FILE.exists():
            return
        try:
            raw = json.loads(JOBS_FILE.read_text(encoding="utf-8"))
            for item in raw:
                job = ExtractionJob.model_validate(item)
                # Any job that was mid-flight before app restart becomes interrupted
                if job.status in ("queued", "downloading", "converting"):
                    job.status = "cancelled"
                    job.stage_message = "Interrupted by server restart"
                self._jobs[job.id] = job
        except Exception:
            pass

    def _save_jobs_unlocked(self) -> None:
        JOBS_FILE.parent.mkdir(parents=True, exist_ok=True)
        ordered = sorted(self._jobs.values(), key=lambda j: j.created_at, reverse=True)[:100]
        tmp = JOBS_FILE.with_suffix(".json.tmp")
        tmp.write_text(
            json.dumps([j.model_dump() for j in ordered], indent=2),
            encoding="utf-8",
        )
        tmp.replace(JOBS_FILE)

    def list_jobs(self) -> List[ExtractionJob]:
        with self._lock:
            return sorted(
                [j.model_copy(deep=True) for j in self._jobs.values()],
                key=lambda j: j.created_at,
                reverse=True,
            )

    def get_job(self, job_id: str) -> Optional[ExtractionJob]:
        with self._lock:
            j = self._jobs.get(job_id)
            return j.model_copy(deep=True) if j else None

    def submit_job(self, req: ExtractionRequest) -> ExtractionJob:
        nvr = self.store.get_nvr(req.nvr_id)
        if not nvr:
            raise ValueError(f"NVR not found: {req.nvr_id}")
        if req.channel < 1 or req.channel > max(128, nvr.channel_count):
            raise ValueError(f"Invalid channel number: {req.channel}")

        start_dt = parse_dt(req.start_time)
        end_dt = parse_dt(req.end_time)
        if end_dt <= start_dt:
            raise ValueError("End time must be after start time.")
        duration_sec = (end_dt - start_dt).total_seconds()
        if duration_sec > 24 * 3600:
            raise ValueError("Clip duration cannot exceed 24 hours per job.")

        cam_name = nvr.channel_names.get(str(req.channel), f"Camera {req.channel}")
        method = req.download_method or nvr.download_method or "auto"

        exports_dir = get_exports_dir(self.store)
        if req.custom_filename.strip():
            stem = sanitize_filename(req.custom_filename.strip().removesuffix(".mp4"))
        else:
            time_part = (
                f"{start_dt.strftime('%Y%m%d_%H%M%S')}_to_{end_dt.strftime('%H%M%S')}"
                if start_dt.date() == end_dt.date()
                else f"{start_dt.strftime('%Y%m%d_%H%M%S')}_to_{end_dt.strftime('%Y%m%d_%H%M%S')}"
            )
            stem = sanitize_filename(f"{nvr.name}_CH{req.channel:02d}_{cam_name}_{time_part}")

        out_path = unique_output_path(exports_dir, stem)

        job = ExtractionJob(
            nvr_id=nvr.id,
            nvr_name=nvr.name,
            channel=req.channel,
            camera_name=cam_name,
            start_time=start_dt.strftime("%Y-%m-%d %H:%M:%S"),
            end_time=end_dt.strftime("%Y-%m-%d %H:%M:%S"),
            duration_sec=duration_sec,
            subtype=req.subtype,
            requested_method=method,
            options=req.options,
            output_path=str(out_path),
            output_filename=out_path.name,
        )

        cancel_evt = threading.Event()
        with self._lock:
            self._jobs[job.id] = job
            self._cancel_events[job.id] = cancel_evt
            self._save_jobs_unlocked()

        self._executor.submit(self._run_job, job.id, nvr, start_dt, end_dt, cancel_evt)
        return job.model_copy(deep=True)

    def cancel_job(self, job_id: str) -> bool:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return False
            evt = self._cancel_events.get(job_id)
            if evt:
                evt.set()
            if job.status == "queued":
                job.status = "cancelled"
                job.stage_message = "Cancelled"
                job.finished_at = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
                self._save_jobs_unlocked()
            return True

    def delete_job(self, job_id: str, delete_file: bool = False) -> bool:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return False
            if job.status in ("queued", "downloading", "converting"):
                evt = self._cancel_events.get(job_id)
                if evt:
                    evt.set()
            if delete_file and job.output_path:
                Path(job.output_path).unlink(missing_ok=True)
            self._jobs.pop(job_id, None)
            self._cancel_events.pop(job_id, None)
            self._save_jobs_unlocked()
            return True

    def _update_job(self, job_id: str, persist: bool = False, **fields: object) -> None:
        with self._lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            for k, v in fields.items():
                setattr(job, k, v)
            if persist:
                self._save_jobs_unlocked()

    def _download_footage(
        self,
        job_id: str,
        nvr: NVRConfig,
        channel: int,
        start_dt: datetime,
        end_dt: datetime,
        subtype: int,
        method: str,
        work_dir: Path,
        cancel_event: threading.Event,
    ) -> Tuple[List[Path], str, float, Optional[float]]:
        """Download footage using selected or auto-fallback protocol.

        Returns: (input_files, used_method, trim_start_sec, trim_duration_sec)
        """
        timeout = self.store.get_settings().request_timeout
        client = DahuaClient(nvr, timeout=timeout)
        duration_sec = (end_dt - start_dt).total_seconds()

        if method == "auto":
            methods_to_try = ["http_loadfile", "http_mediafind", "rtsp"]
        else:
            methods_to_try = [method]

        errors: List[str] = []

        for m in methods_to_try:
            if cancel_event.is_set():
                raise DahuaError("Cancelled by user.")

            if m == "http_loadfile":
                self._update_job(
                    job_id,
                    status="downloading",
                    progress=5.0,
                    stage_message="Requesting footage via HTTP loadfile.cgi...",
                )
                raw_dav = work_dir / "raw_loadfile.dav"
                try:
                    def _on_http_prog(dl: int, total: Optional[int], speed: float, msg: str) -> None:
                        pct = 5.0
                        if total and total > 0:
                            pct = 5.0 + min(1.0, dl / total) * 45.0
                        else:
                            # Smooth asymptotic progress while size is unknown
                            mb = dl / (1024 * 1024)
                            pct = min(45.0, 8.0 + mb * 0.4)
                        self._update_job(
                            job_id,
                            progress=round(pct, 1),
                            downloaded_bytes=dl,
                            download_speed_bps=speed,
                            stage_message=f"{msg} ({mb_str(dl)}, {mb_str(speed)}/s)",
                        )

                    client.download_http_loadfile(
                        channel,
                        start_dt,
                        end_dt,
                        subtype,
                        raw_dav,
                        progress_cb=_on_http_prog,
                        cancel_event=cancel_event,
                    )
                    return [raw_dav], "http_loadfile", 0.0, duration_sec
                except Exception as exc:
                    raw_dav.unlink(missing_ok=True)
                    if cancel_event.is_set():
                        raise
                    errors.append(f"HTTP loadfile.cgi: {exc}")

            elif m == "http_mediafind":
                self._update_job(
                    job_id,
                    status="downloading",
                    progress=5.0,
                    stage_message="Searching recordings via mediaFileFind.cgi...",
                )
                try:
                    segments = client.find_recordings(channel, start_dt, end_dt)
                    if not segments:
                        raise DahuaError("No recorded segments found for this timeframe.")

                    downloaded_files: List[Path] = []
                    total_all_bytes = sum(s.length_bytes for s in segments) or None
                    cumulative_bytes = 0

                    for idx, seg in enumerate(segments, start=1):
                        seg_path = work_dir / f"seg_{idx:03d}.dav"
                        label = f"segment {idx}/{len(segments)}"

                        def _on_seg_prog(
                            dl: int,
                            _tot: Optional[int],
                            speed: float,
                            msg: str,
                            base_dl: int = cumulative_bytes,
                        ) -> None:
                            cur_total = base_dl + dl
                            if total_all_bytes:
                                pct = 8.0 + min(1.0, cur_total / total_all_bytes) * 42.0
                            else:
                                pct = 8.0 + (idx / max(1, len(segments))) * 40.0
                            self._update_job(
                                job_id,
                                progress=round(pct, 1),
                                downloaded_bytes=cur_total,
                                download_speed_bps=speed,
                                stage_message=f"{msg} ({mb_str(cur_total)}, {mb_str(speed)}/s)",
                            )

                        seg_bytes = client.download_segment_file(
                            seg,
                            seg_path,
                            progress_cb=_on_seg_prog,
                            cancel_event=cancel_event,
                            segment_label=label,
                        )
                        cumulative_bytes += seg_bytes
                        downloaded_files.append(seg_path)

                    trim_start = _compute_trim_start(segments[0], start_dt)
                    return downloaded_files, "http_mediafind", trim_start, duration_sec
                except Exception as exc:
                    for p in work_dir.glob("seg_*.dav"):
                        p.unlink(missing_ok=True)
                    if cancel_event.is_set():
                        raise
                    errors.append(f"HTTP mediaFileFind: {exc}")

            elif m == "rtsp":
                self._update_job(
                    job_id,
                    status="downloading",
                    progress=5.0,
                    stage_message="Connecting to RTSP playback stream...",
                )
                rtsp_url = client.build_rtsp_playback_url(channel, start_dt, end_dt, subtype)
                raw_mkv = work_dir / "raw_rtsp.mkv"
                try:
                    def _on_rtsp_prog(pct: float, msg: str) -> None:
                        dl_bytes = raw_mkv.stat().st_size if raw_mkv.exists() else 0
                        self._update_job(
                            job_id,
                            progress=round(5.0 + pct * 0.45, 1),
                            downloaded_bytes=dl_bytes,
                            stage_message=msg,
                        )

                    capture_rtsp_playback(
                        rtsp_url,
                        duration_sec=duration_sec,
                        output_path=raw_mkv,
                        progress_cb=_on_rtsp_prog,
                        cancel_event=cancel_event,
                    )
                    return [raw_mkv], "rtsp", 0.0, None
                except Exception as exc:
                    raw_mkv.unlink(missing_ok=True)
                    if cancel_event.is_set():
                        raise
                    errors.append(f"RTSP playback: {exc}")

        raise DahuaError("All download methods failed — " + " | ".join(errors))

    def _run_job(
        self,
        job_id: str,
        nvr: NVRConfig,
        start_dt: datetime,
        end_dt: datetime,
        cancel_event: threading.Event,
    ) -> None:
        job = self.get_job(job_id)
        if not job:
            return
        work_dir = TEMP_DIR / job_id
        work_dir.mkdir(parents=True, exist_ok=True)
        out_path = Path(job.output_path)

        try:
            if cancel_event.is_set():
                raise DahuaError("Cancelled by user.")

            input_files, used_method, trim_start, trim_dur = self._download_footage(
                job_id=job_id,
                nvr=nvr,
                channel=job.channel,
                start_dt=start_dt,
                end_dt=end_dt,
                subtype=job.subtype,
                method=job.requested_method,
                work_dir=work_dir,
                cancel_event=cancel_event,
            )

            self._update_job(
                job_id,
                used_method=used_method,
                status="converting",
                progress=52.0,
                stage_message="Converting footage to MP4...",
            )

            def _on_convert_prog(pct: float, msg: str) -> None:
                mapped = 52.0 + pct * 0.47
                self._update_job(
                    job_id,
                    progress=round(min(99.0, mapped), 1),
                    stage_message=msg,
                )

            probe = convert_to_mp4(
                input_paths=input_files,
                output_path=out_path,
                options=job.options,
                expected_duration=job.duration_sec,
                trim_start_sec=trim_start,
                trim_duration_sec=trim_dur,
                progress_cb=_on_convert_prog,
                cancel_event=cancel_event,
                work_dir=work_dir,
            )

            res_str = f"{probe.width}x{probe.height}" if probe.width and probe.height else ""
            self._update_job(
                job_id,
                persist=True,
                status="completed",
                progress=100.0,
                stage_message="Done",
                output_size_bytes=probe.size_bytes,
                output_duration_sec=round(probe.duration_sec, 2),
                output_resolution=res_str,
                finished_at=datetime.now().strftime("%Y-%m-%d %H:%M:%S"),
            )
        except Exception as exc:
            if out_path.exists() and out_path.stat().st_size < 4096:
                out_path.unlink(missing_ok=True)
            is_cancelled = cancel_event.is_set() or "Cancelled" in str(exc)
            self._update_job(
                job_id,
                persist=True,
                status="cancelled" if is_cancelled else "failed",
                stage_message="Cancelled" if is_cancelled else "Failed",
                error="" if is_cancelled else str(exc),
                finished_at=datetime.now().strftime("%Y-%m-%d %H:%M:%S"),
            )
        finally:
            shutil.rmtree(work_dir, ignore_errors=True)
            with self._lock:
                self._cancel_events.pop(job_id, None)

    # ── Batch Snapshot Refresher ──────────────────────────────────────────────

    def get_snapshot_state(self, nvr_id: str) -> SnapshotRefreshState:
        with self._lock:
            st = self._snapshot_states.get(nvr_id)
            return st.model_copy(deep=True) if st else SnapshotRefreshState(nvr_id=nvr_id)

    def start_snapshot_refresh(self, nvr: NVRConfig) -> SnapshotRefreshState:
        with self._lock:
            existing = self._snapshot_states.get(nvr.id)
            if existing and existing.running:
                return existing.model_copy(deep=True)
            st = SnapshotRefreshState(
                nvr_id=nvr.id,
                running=True,
                total=nvr.channel_count,
                done=0,
                succeeded=0,
                failed=0,
            )
            self._snapshot_states[nvr.id] = st

        t = threading.Thread(
            target=self._run_snapshot_refresh,
            args=(nvr,),
            daemon=True,
            name=f"snap-refresh-{nvr.id}",
        )
        t.start()
        return st.model_copy(deep=True)

    def _run_snapshot_refresh(self, nvr: NVRConfig) -> None:
        settings = self.store.get_settings()
        workers = max(1, min(8, settings.snapshot_workers))
        timeout = min(10, settings.request_timeout)

        def _fetch_one(ch: int) -> bool:
            client = DahuaClient(nvr, timeout=timeout)
            try:
                data = client.fetch_snapshot_bytes(ch)
                path = get_snapshot_path(nvr.id, ch)
                tmp = path.with_suffix(".jpg.tmp")
                tmp.write_bytes(data)
                tmp.replace(path)
                return True
            except Exception:
                return False

        channels = list(range(1, nvr.channel_count + 1))
        try:
            with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
                for ok in pool.map(_fetch_one, channels):
                    with self._lock:
                        st = self._snapshot_states[nvr.id]
                        st.done += 1
                        if ok:
                            st.succeeded += 1
                        else:
                            st.failed += 1
        finally:
            with self._lock:
                st = self._snapshot_states[nvr.id]
                st.running = False
                st.last_finished_at = datetime.now().strftime("%Y-%m-%d %H:%M:%S")


def _compute_trim_start(first_segment: RecordingSegment, requested_start: datetime) -> float:
    if not first_segment.start_time:
        return 0.0
    try:
        seg_start = parse_dt(first_segment.start_time)
        diff = (requested_start - seg_start).total_seconds()
        return max(0.0, diff)
    except Exception:
        return 0.0


def mb_str(num_bytes: float) -> str:
    if num_bytes < 1024 * 1024:
        return f"{num_bytes / 1024:.0f} KB"
    return f"{num_bytes / (1024 * 1024):.1f} MB"
