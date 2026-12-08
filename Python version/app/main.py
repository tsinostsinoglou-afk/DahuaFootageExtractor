from __future__ import annotations

from contextlib import asynccontextmanager
import os
import subprocess
from datetime import datetime
from pathlib import Path
from typing import Any, AsyncIterator, Dict, List, Optional

from fastapi import FastAPI, HTTPException, Query, Request
from fastapi.responses import FileResponse, Response, StreamingResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel

from .config import (
    BASE_DIR,
    AppSettings,
    ConfigStore,
    DownloadMethod,
    NVRConfig,
    get_exports_dir,
    get_snapshot_path,
)
from .dahua import DahuaClient, DahuaError
from .jobs import ExtractionRequest, JobManager, parse_dt
from .live import MJPEG_MEDIA_TYPE, LiveMode, LiveStreamManager
from .video import check_ffmpeg

store = ConfigStore()
job_manager = JobManager(store)
live_manager = LiveStreamManager()


@asynccontextmanager
async def _lifespan(_app: FastAPI) -> AsyncIterator[None]:
    yield
    live_manager.stop_all()


app = FastAPI(title="Dahua NVR Footage Extractor", version="1.0.0", lifespan=_lifespan)


@app.middleware("http")
async def _no_cache_static(request: Request, call_next: Any) -> Response:
    response = await call_next(request)
    if request.url.path == "/" or request.url.path.startswith("/static/"):
        response.headers["Cache-Control"] = "no-store, no-cache, must-revalidate, max-age=0"
        response.headers["Pragma"] = "no-cache"
    return response

STATIC_DIR = BASE_DIR / "static"


class NVRUpsertPayload(BaseModel):
    id: Optional[str] = None
    name: str
    host: str
    http_port: int = 80
    rtsp_port: int = 554
    use_https: bool = False
    username: str = "admin"
    password: str = ""
    channel_count: int = 32
    channel_index_base: int = 1
    download_method: DownloadMethod = "auto"


class RecordingsCheckPayload(BaseModel):
    start_time: str
    end_time: str


def _public_nvr(nvr: NVRConfig) -> Dict[str, Any]:
    data = nvr.model_dump()
    data["has_password"] = bool(nvr.password)
    data["password"] = ""  # Never leak plaintext password back to browser
    return data


@app.get("/api/health")
def api_health() -> Dict[str, Any]:
    return {
        "ok": True,
        "ffmpeg": check_ffmpeg(),
        "exports_dir": str(get_exports_dir(store)),
    }


@app.get("/api/settings")
def api_get_settings() -> AppSettings:
    return store.get_settings()


@app.put("/api/settings")
def api_update_settings(settings: AppSettings) -> AppSettings:
    try:
        return store.update_settings(settings)
    except Exception as exc:
        raise HTTPException(status_code=400, detail=str(exc))


@app.post("/api/open-exports-dir")
def api_open_exports_dir() -> Dict[str, Any]:
    exports_dir = get_exports_dir(store)
    _open_in_explorer(exports_dir, select_file=False)
    return {"ok": True, "path": str(exports_dir)}


# ── NVRs ──────────────────────────────────────────────────────────────────────


@app.get("/api/nvrs")
def api_list_nvrs() -> List[Dict[str, Any]]:
    return [_public_nvr(n) for n in store.list_nvrs()]


@app.post("/api/nvrs")
def api_create_nvr(payload: NVRUpsertPayload) -> Dict[str, Any]:
    nvr_data = payload.model_dump(exclude_none=True)
    nvr = NVRConfig(**nvr_data)
    saved = store.upsert_nvr(nvr)
    return _public_nvr(saved)


@app.put("/api/nvrs/{nvr_id}")
def api_update_nvr(nvr_id: str, payload: NVRUpsertPayload) -> Dict[str, Any]:
    if not store.get_nvr(nvr_id):
        raise HTTPException(status_code=404, detail="NVR not found")
    nvr_data = payload.model_dump()
    nvr_data["id"] = nvr_id
    nvr = NVRConfig(**nvr_data)
    saved = store.upsert_nvr(nvr)
    return _public_nvr(saved)


@app.delete("/api/nvrs/{nvr_id}")
def api_delete_nvr(nvr_id: str) -> Dict[str, Any]:
    if not store.delete_nvr(nvr_id):
        raise HTTPException(status_code=404, detail="NVR not found")
    return {"ok": True}


@app.post("/api/nvrs/{nvr_id}/probe")
def api_probe_nvr(nvr_id: str) -> Dict[str, Any]:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    client = DahuaClient(nvr, timeout=store.get_settings().request_timeout)
    probe = client.probe()
    if probe.get("auth_ok"):
        try:
            titles = client.get_channel_titles()
            dev_info = probe.get("device_info") or {}
            info_str = " · ".join(
                v for k, v in dev_info.items() if k in ("type", "deviceType", "version") and v
            )
            store.update_nvr_channels(nvr_id, titles, device_info=info_str)
        except Exception:
            pass
    return probe


@app.post("/api/nvrs/{nvr_id}/channels/sync")
def api_sync_channels(nvr_id: str) -> Dict[str, Any]:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    client = DahuaClient(nvr, timeout=store.get_settings().request_timeout)
    try:
        titles = client.get_channel_titles()
        sys_info = client.get_system_info()
        info_str = " · ".join(
            v for k, v in sys_info.items() if k in ("type", "deviceType", "version") and v
        )
        store.update_nvr_channels(nvr_id, titles, device_info=info_str)
        return {"ok": True, "count": len(titles), "channel_names": titles, "device_info": info_str}
    except DahuaError as exc:
        raise HTTPException(status_code=502, detail=str(exc))
    except Exception as exc:
        raise HTTPException(status_code=502, detail=f"Could not connect to NVR: {exc}")


@app.get("/api/nvrs/{nvr_id}/channels")
def api_list_channels(nvr_id: str) -> List[Dict[str, Any]]:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    items: List[Dict[str, Any]] = []
    for ch in range(1, nvr.channel_count + 1):
        snap_path = get_snapshot_path(nvr.id, ch)
        has_snap = snap_path.exists() and snap_path.stat().st_size > 256
        snap_mtime = int(snap_path.stat().st_mtime) if has_snap else 0
        raw_name = nvr.channel_names.get(str(ch), "").strip()
        items.append(
            {
                "nvr_id": nvr.id,
                "nvr_name": nvr.name,
                "channel": ch,
                "name": raw_name or f"Camera {ch}",
                "is_named": bool(raw_name),
                "has_snapshot": has_snap,
                "snapshot_url": f"/api/nvrs/{nvr.id}/channels/{ch}/snapshot?v={snap_mtime}",
                "snapshot_updated": (
                    datetime.fromtimestamp(snap_mtime).strftime("%Y-%m-%d %H:%M")
                    if has_snap
                    else ""
                ),
            }
        )
    return items


@app.post("/api/nvrs/{nvr_id}/snapshots/refresh")
def api_refresh_snapshots(nvr_id: str) -> Dict[str, Any]:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    state = job_manager.start_snapshot_refresh(nvr)
    return state.model_dump()


@app.get("/api/nvrs/{nvr_id}/snapshots/status")
def api_snapshot_status(nvr_id: str) -> Dict[str, Any]:
    return job_manager.get_snapshot_state(nvr_id).model_dump()


@app.get("/api/nvrs/{nvr_id}/channels/{channel}/snapshot")
def api_channel_snapshot(
    nvr_id: str,
    channel: int,
    live: int = Query(default=0),
) -> Response:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")

    snap_path = get_snapshot_path(nvr.id, channel)
    if live:
        client = DahuaClient(nvr, timeout=store.get_settings().request_timeout)
        try:
            data = client.fetch_snapshot_bytes(channel)
            tmp = snap_path.with_suffix(".jpg.tmp")
            tmp.write_bytes(data)
            tmp.replace(snap_path)
            return Response(
                content=data,
                media_type="image/jpeg",
                headers={"Cache-Control": "no-store"},
            )
        except Exception as exc:
            raise HTTPException(status_code=502, detail=str(exc))

    if snap_path.exists() and snap_path.stat().st_size > 256:
        return FileResponse(
            snap_path,
            media_type="image/jpeg",
            headers={"Cache-Control": "no-cache"},
        )
    raise HTTPException(status_code=404, detail="No cached snapshot yet")


@app.get("/api/nvrs/{nvr_id}/channels/{channel}/live")
async def api_channel_live_stream(
    request: Request,
    nvr_id: str,
    channel: int,
    mode: LiveMode = Query(default="sub"),
    fallback: int = Query(default=1),
    sid: Optional[str] = Query(default=None),
) -> StreamingResponse:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    try:
        generator, active_source = await live_manager.open_stream(
            request=request,
            nvr=nvr,
            channel=channel,
            mode=mode,
            fallback=bool(fallback),
            request_timeout=store.get_settings().request_timeout,
            sid=sid,
        )
    except Exception as exc:
        raise HTTPException(status_code=502, detail=str(exc))

    return StreamingResponse(
        generator,
        media_type=MJPEG_MEDIA_TYPE,
        headers={
            "Cache-Control": "no-store, no-cache, must-revalidate, max-age=0",
            "Pragma": "no-cache",
            "X-Accel-Buffering": "no",
            "X-Live-Source": active_source,
        },
    )


@app.post("/api/live/stop/{sid}")
def api_stop_live_stream(sid: str) -> Dict[str, Any]:
    stopped = live_manager.stop_stream(sid)
    return {"ok": True, "stopped": stopped}


@app.post("/api/nvrs/{nvr_id}/channels/{channel}/recordings")
def api_check_recordings(
    nvr_id: str,
    channel: int,
    payload: RecordingsCheckPayload,
) -> Dict[str, Any]:
    nvr = store.get_nvr(nvr_id)
    if not nvr:
        raise HTTPException(status_code=404, detail="NVR not found")
    try:
        start_dt = parse_dt(payload.start_time)
        end_dt = parse_dt(payload.end_time)
    except ValueError as exc:
        raise HTTPException(status_code=400, detail=str(exc))

    client = DahuaClient(nvr, timeout=store.get_settings().request_timeout)
    try:
        segments = client.find_recordings(channel, start_dt, end_dt)
        return {
            "count": len(segments),
            "total_bytes": sum(s.length_bytes for s in segments),
            "segments": [
                {
                    "start_time": s.start_time,
                    "end_time": s.end_time,
                    "length_bytes": s.length_bytes,
                    "file_type": s.file_type,
                }
                for s in segments
            ],
        }
    except Exception as exc:
        raise HTTPException(status_code=502, detail=str(exc))


# ── Extraction Jobs ───────────────────────────────────────────────────────────


@app.get("/api/jobs")
def api_list_jobs() -> List[Dict[str, Any]]:
    return [j.model_dump() for j in job_manager.list_jobs()]


@app.post("/api/jobs")
def api_create_job(req: ExtractionRequest) -> Dict[str, Any]:
    try:
        job = job_manager.submit_job(req)
        return job.model_dump()
    except ValueError as exc:
        raise HTTPException(status_code=400, detail=str(exc))


@app.post("/api/jobs/{job_id}/cancel")
def api_cancel_job(job_id: str) -> Dict[str, Any]:
    if not job_manager.cancel_job(job_id):
        raise HTTPException(status_code=404, detail="Job not found")
    return {"ok": True}


@app.delete("/api/jobs/{job_id}")
def api_delete_job(job_id: str, delete_file: bool = Query(default=False)) -> Dict[str, Any]:
    if not job_manager.delete_job(job_id, delete_file=delete_file):
        raise HTTPException(status_code=404, detail="Job not found")
    return {"ok": True}


@app.get("/api/jobs/{job_id}/download")
def api_download_job(job_id: str) -> FileResponse:
    job = job_manager.get_job(job_id)
    if not job or job.status != "completed":
        raise HTTPException(status_code=404, detail="Completed export not found")
    path = Path(job.output_path)
    if not path.exists():
        raise HTTPException(status_code=404, detail="Output file no longer exists on disk")
    return FileResponse(path, media_type="video/mp4", filename=path.name)


@app.post("/api/jobs/{job_id}/open-folder")
def api_open_job_folder(job_id: str) -> Dict[str, Any]:
    job = job_manager.get_job(job_id)
    if not job:
        raise HTTPException(status_code=404, detail="Job not found")
    path = Path(job.output_path)
    if path.exists():
        _open_in_explorer(path, select_file=True)
        return {"ok": True}
    _open_in_explorer(path.parent, select_file=False)
    return {"ok": True}


def _open_in_explorer(target: Path, select_file: bool = False) -> None:
    if os.name != "nt":
        return
    try:
        if select_file and target.exists():
            subprocess.Popen(["explorer", "/select,", str(target)])
        else:
            subprocess.Popen(["explorer", str(target)])
    except Exception:
        pass


# Serve frontend
if STATIC_DIR.exists():
    app.mount("/static", StaticFiles(directory=str(STATIC_DIR)), name="static")


@app.get("/")
def serve_index() -> FileResponse:
    return FileResponse(
        STATIC_DIR / "index.html",
        headers={"Cache-Control": "no-store, no-cache, must-revalidate, max-age=0"},
    )
