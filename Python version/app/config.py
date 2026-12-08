from __future__ import annotations

import json
import threading
import uuid
from pathlib import Path
from typing import Dict, List, Literal, Optional

from pydantic import BaseModel, Field

BASE_DIR = Path(__file__).resolve().parent.parent
DATA_DIR = BASE_DIR / "data"
SNAPSHOTS_DIR = DATA_DIR / "snapshots"
TEMP_DIR = BASE_DIR / "temp"
DEFAULT_EXPORTS_DIR = BASE_DIR / "exports"
CONFIG_FILE = DATA_DIR / "config.json"
JOBS_FILE = DATA_DIR / "jobs.json"


def ensure_dirs() -> None:
    DATA_DIR.mkdir(parents=True, exist_ok=True)
    SNAPSHOTS_DIR.mkdir(parents=True, exist_ok=True)
    TEMP_DIR.mkdir(parents=True, exist_ok=True)
    DEFAULT_EXPORTS_DIR.mkdir(parents=True, exist_ok=True)


DownloadMethod = Literal["auto", "http_loadfile", "http_mediafind", "rtsp"]


class NVRConfig(BaseModel):
    id: str = Field(default_factory=lambda: uuid.uuid4().hex[:10])
    name: str
    host: str
    http_port: int = 80
    rtsp_port: int = 554
    use_https: bool = False
    username: str = "admin"
    password: str = ""
    channel_count: int = 32
    channel_index_base: int = 1  # 1 for most Dahua NVRs (ch 1..N), 0 for legacy
    download_method: DownloadMethod = "auto"
    channel_names: Dict[str, str] = Field(default_factory=dict)  # "1" -> "Front Gate"
    last_device_info: str = ""


class AppSettings(BaseModel):
    exports_dir: str = str(DEFAULT_EXPORTS_DIR)
    max_concurrent_jobs: int = 2
    snapshot_workers: int = 4
    request_timeout: int = 12


class AppConfig(BaseModel):
    settings: AppSettings = Field(default_factory=AppSettings)
    nvrs: List[NVRConfig] = Field(default_factory=list)


class ConfigStore:
    def __init__(self, path: Path = CONFIG_FILE) -> None:
        self.path = path
        self._lock = threading.RLock()
        ensure_dirs()
        self._config = self._load()

    def _load(self) -> AppConfig:
        if not self.path.exists():
            cfg = AppConfig()
            self._save_unlocked(cfg)
            return cfg
        try:
            raw = json.loads(self.path.read_text(encoding="utf-8"))
            return AppConfig.model_validate(raw)
        except Exception:
            return AppConfig()

    def _save_unlocked(self, cfg: AppConfig) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.path.with_suffix(".json.tmp")
        tmp.write_text(cfg.model_dump_json(indent=2), encoding="utf-8")
        tmp.replace(self.path)

    def get(self) -> AppConfig:
        with self._lock:
            return self._config.model_copy(deep=True)

    def get_settings(self) -> AppSettings:
        with self._lock:
            return self._config.settings.model_copy(deep=True)

    def update_settings(self, settings: AppSettings) -> AppSettings:
        with self._lock:
            self._config.settings = settings
            Path(settings.exports_dir).mkdir(parents=True, exist_ok=True)
            self._save_unlocked(self._config)
            return self._config.settings.model_copy(deep=True)

    def list_nvrs(self) -> List[NVRConfig]:
        with self._lock:
            return [n.model_copy(deep=True) for n in self._config.nvrs]

    def get_nvr(self, nvr_id: str) -> Optional[NVRConfig]:
        with self._lock:
            for n in self._config.nvrs:
                if n.id == nvr_id:
                    return n.model_copy(deep=True)
            return None

    def upsert_nvr(self, nvr: NVRConfig) -> NVRConfig:
        with self._lock:
            for idx, existing in enumerate(self._config.nvrs):
                if existing.id == nvr.id:
                    # Preserve password if omitted on edit
                    if not nvr.password:
                        nvr.password = existing.password
                    if not nvr.channel_names and existing.channel_names:
                        nvr.channel_names = existing.channel_names
                    if not nvr.last_device_info and existing.last_device_info:
                        nvr.last_device_info = existing.last_device_info
                    self._config.nvrs[idx] = nvr
                    self._save_unlocked(self._config)
                    return nvr.model_copy(deep=True)
            self._config.nvrs.append(nvr)
            self._save_unlocked(self._config)
            return nvr.model_copy(deep=True)

    def update_nvr_channels(
        self, nvr_id: str, channel_names: Dict[str, str], device_info: Optional[str] = None
    ) -> Optional[NVRConfig]:
        with self._lock:
            for n in self._config.nvrs:
                if n.id == nvr_id:
                    n.channel_names = channel_names
                    if device_info is not None:
                        n.last_device_info = device_info
                    self._save_unlocked(self._config)
                    return n.model_copy(deep=True)
            return None

    def delete_nvr(self, nvr_id: str) -> bool:
        with self._lock:
            before = len(self._config.nvrs)
            self._config.nvrs = [n for n in self._config.nvrs if n.id != nvr_id]
            if len(self._config.nvrs) < before:
                self._save_unlocked(self._config)
                return True
            return False


def get_exports_dir(store: ConfigStore) -> Path:
    path = Path(store.get_settings().exports_dir or str(DEFAULT_EXPORTS_DIR))
    path.mkdir(parents=True, exist_ok=True)
    return path


def get_snapshot_path(nvr_id: str, channel_num: int) -> Path:
    nvr_dir = SNAPSHOTS_DIR / nvr_id
    nvr_dir.mkdir(parents=True, exist_ok=True)
    return nvr_dir / f"ch_{channel_num:03d}.jpg"
