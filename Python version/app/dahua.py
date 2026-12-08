from __future__ import annotations

import re
import threading
import time
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple
from urllib.parse import quote

import requests
import urllib3
from requests.auth import HTTPBasicAuth, HTTPDigestAuth

from .config import NVRConfig

urllib3.disable_warnings(urllib3.exceptions.InsecureRequestWarning)

ProgressCallback = Callable[[int, Optional[int], float, str], None]


class DahuaError(Exception):
    """Raised when a Dahua NVR API operation fails."""


@dataclass
class RecordingSegment:
    file_path: str
    start_time: str
    end_time: str
    length_bytes: int
    file_type: str = "dav"


class DahuaClient:
    """Lightweight HTTP CGI + RTSP URL builder for Dahua NVRs."""

    def __init__(self, nvr: NVRConfig, timeout: int = 12) -> None:
        self.nvr = nvr
        self.timeout = timeout
        self._scheme = "https" if nvr.use_https else "http"
        default_port = 443 if nvr.use_https else 80
        port_part = f":{nvr.http_port}" if nvr.http_port != default_port else ""
        self.base_url = f"{self._scheme}://{nvr.host}{port_part}"
        self._auth_mode: Optional[str] = None  # "digest" or "basic"

    def _get(
        self,
        path_and_query: str,
        *,
        stream: bool = False,
        timeout: Optional[Tuple[int, int] | int] = None,
    ) -> requests.Response:
        url = f"{self.base_url}{path_and_query}"
        req_timeout = timeout if timeout is not None else self.timeout
        auth_order = (
            [self._auth_mode]
            if self._auth_mode
            else ["digest", "basic"]
        )

        last_resp: Optional[requests.Response] = None
        for mode in auth_order:
            auth = (
                HTTPDigestAuth(self.nvr.username, self.nvr.password)
                if mode == "digest"
                else HTTPBasicAuth(self.nvr.username, self.nvr.password)
            )
            resp = requests.get(
                url,
                auth=auth,
                stream=stream,
                timeout=req_timeout,
                verify=False,
            )
            if resp.status_code != 401:
                self._auth_mode = mode
                return resp
            last_resp = resp
            resp.close()

        assert last_resp is not None
        return last_resp

    def _api_channel(self, channel_num: int) -> int:
        """Convert 1-based UI channel number to NVR API channel index."""
        if self.nvr.channel_index_base == 0:
            return max(0, channel_num - 1)
        return channel_num

    def get_system_info(self) -> Dict[str, str]:
        info: Dict[str, str] = {}
        for action in ("getDeviceType", "getSystemInfo", "getSoftwareVersion"):
            try:
                resp = self._get(f"/cgi-bin/magicBox.cgi?action={action}")
                if resp.status_code == 200:
                    for line in resp.text.splitlines():
                        if "=" in line:
                            k, v = line.split("=", 1)
                            info[k.strip()] = v.strip()
            except Exception:
                continue
        return info

    def get_channel_titles(self) -> Dict[str, str]:
        """Fetch configured camera names from Dahua NVR."""
        resp = self._get("/cgi-bin/configManager.cgi?action=getConfig&name=ChannelTitle")
        if resp.status_code == 401:
            raise DahuaError("Authentication failed (401). Check username and password.")
        if resp.status_code != 200:
            raise DahuaError(f"ChannelTitle request failed with HTTP {resp.status_code}")

        titles: Dict[str, str] = {}
        pattern = re.compile(r"table\.ChannelTitle\[(\d+)\]\.Name=(.*)")
        for line in resp.text.splitlines():
            m = pattern.match(line.strip())
            if m:
                idx = int(m.group(1))
                name = m.group(2).strip()
                # table.ChannelTitle is always 0-indexed for Channel 1..N
                titles[str(idx + 1)] = name
        return titles

    def fetch_snapshot_bytes(self, channel_num: int) -> bytes:
        api_ch = self._api_channel(channel_num)
        resp = self._get(f"/cgi-bin/snapshot.cgi?channel={api_ch}")
        if resp.status_code == 401:
            raise DahuaError("Authentication failed (401).")
        if resp.status_code != 200:
            raise DahuaError(f"Snapshot HTTP {resp.status_code} on channel {channel_num}")
        data = resp.content
        if len(data) < 256 or not data.startswith(b"\xff\xd8"):
            raise DahuaError(
                f"Channel {channel_num} did not return a valid JPEG image "
                f"(received {len(data)} bytes)"
            )
        return data

    def probe(self) -> Dict[str, object]:
        """Run non-destructive diagnostics against the NVR."""
        result: Dict[str, object] = {
            "reachable": False,
            "auth_ok": False,
            "device_info": {},
            "channel_titles_count": 0,
            "snapshot_ok": False,
            "snapshot_suggested_base": self.nvr.channel_index_base,
            "media_find_ok": False,
            "notes": [],
        }
        notes: List[str] = result["notes"]  # type: ignore[assignment]

        try:
            titles = self.get_channel_titles()
            result["reachable"] = True
            result["auth_ok"] = True
            result["channel_titles_count"] = len(titles)
            notes.append(f"Retrieved {len(titles)} channel names via ChannelTitle API.")
        except requests.exceptions.ConnectTimeout:
            notes.append(f"Connection timed out to {self.base_url}. Check IP/port/routing.")
            return result
        except requests.exceptions.ConnectionError as exc:
            notes.append(f"Connection failed to {self.base_url}: {exc}")
            return result
        except DahuaError as exc:
            result["reachable"] = True
            notes.append(str(exc))
            return result

        sys_info = self.get_system_info()
        result["device_info"] = sys_info

        # Test snapshot on channel 1 with current index base, and try alternate base if needed
        snap_ok = False
        try:
            self.fetch_snapshot_bytes(1)
            snap_ok = True
            notes.append(
                f"Snapshot OK using channel_index_base={self.nvr.channel_index_base}."
            )
        except Exception:
            alt_base = 0 if self.nvr.channel_index_base == 1 else 1
            try:
                resp = self._get(f"/cgi-bin/snapshot.cgi?channel={alt_base}")
                if resp.status_code == 200 and resp.content.startswith(b"\xff\xd8"):
                    snap_ok = True
                    result["snapshot_suggested_base"] = alt_base
                    notes.append(
                        f"Snapshot succeeded with channel_index_base={alt_base} "
                        f"(consider switching base to {alt_base})."
                    )
                else:
                    notes.append("Snapshot test on Channel 1 failed (channel may be offline/unplugged).")
            except Exception:
                notes.append("Snapshot test on Channel 1 failed.")
        result["snapshot_ok"] = snap_ok

        # Test mediaFileFind factory creation
        try:
            r = self._get("/cgi-bin/mediaFileFind.cgi?action=factory.create")
            if r.status_code == 200 and "result=" in r.text:
                obj_id = r.text.strip().split("result=", 1)[1].splitlines()[0].strip()
                result["media_find_ok"] = True
                notes.append("mediaFileFind.cgi is supported (recording search available).")
                try:
                    self._get(f"/cgi-bin/mediaFileFind.cgi?action=destroy&object={obj_id}")
                except Exception:
                    pass
            else:
                notes.append("mediaFileFind.cgi not supported or returned unexpected status.")
        except Exception:
            notes.append("mediaFileFind.cgi probe failed.")

        return result

    def find_recordings(
        self,
        channel_num: int,
        start_dt: datetime,
        end_dt: datetime,
        max_items: int = 100,
    ) -> List[RecordingSegment]:
        """Search recorded segments on the NVR via mediaFileFind.cgi."""
        resp = self._get("/cgi-bin/mediaFileFind.cgi?action=factory.create")
        if resp.status_code != 200 or "result=" not in resp.text:
            raise DahuaError(
                f"mediaFileFind.cgi factory.create failed (HTTP {resp.status_code})"
            )
        obj_id = resp.text.strip().split("result=", 1)[1].splitlines()[0].strip()

        segments: List[RecordingSegment] = []
        try:
            # mediaFileFind condition.Channel is 0-based on Dahua NVRs
            ch_zero = max(0, channel_num - 1)
            start_q = quote(start_dt.strftime("%Y-%m-%d %H:%M:%S"))
            end_q = quote(end_dt.strftime("%Y-%m-%d %H:%M:%S"))
            find_url = (
                f"/cgi-bin/mediaFileFind.cgi?action=findFile"
                f"&object={obj_id}"
                f"&condition.Channel={ch_zero}"
                f"&condition.StartTime={start_q}"
                f"&condition.EndTime={end_q}"
                f"&condition.Types[0]=dav"
            )
            r_find = self._get(find_url)
            if r_find.status_code != 200 or "OK" not in r_find.text:
                # Some firmware rejects Types[0]=dav; retry without Types filter
                find_url_no_type = (
                    f"/cgi-bin/mediaFileFind.cgi?action=findFile"
                    f"&object={obj_id}"
                    f"&condition.Channel={ch_zero}"
                    f"&condition.StartTime={start_q}"
                    f"&condition.EndTime={end_q}"
                )
                r_find = self._get(find_url_no_type)
                if r_find.status_code != 200:
                    raise DahuaError(f"mediaFileFind findFile failed (HTTP {r_find.status_code})")

            batch_size = min(max_items, 64)
            while len(segments) < max_items:
                r_next = self._get(
                    f"/cgi-bin/mediaFileFind.cgi?action=findNextFile"
                    f"&object={obj_id}&count={batch_size}"
                )
                if r_next.status_code != 200:
                    break
                found_count = 0
                items: Dict[int, Dict[str, str]] = {}
                for line in r_next.text.splitlines():
                    line = line.strip()
                    if line.startswith("found="):
                        try:
                            found_count = int(line.split("=", 1)[1])
                        except ValueError:
                            found_count = 0
                    else:
                        m = re.match(r"items\[(\d+)\]\.([^=]+)=(.*)", line)
                        if m:
                            idx = int(m.group(1))
                            items.setdefault(idx, {})[m.group(2)] = m.group(3)
                if found_count <= 0 or not items:
                    break
                for idx in sorted(items.keys()):
                    it = items[idx]
                    fpath = it.get("FilePath", "").strip()
                    if not fpath:
                        continue
                    # Skip jpg snapshot items if unfiltered
                    if fpath.lower().endswith(".jpg") or it.get("Type", "").lower() == "jpg":
                        continue
                    try:
                        length = int(it.get("Length", "0"))
                    except ValueError:
                        length = 0
                    segments.append(
                        RecordingSegment(
                            file_path=fpath,
                            start_time=it.get("StartTime", "").strip(),
                            end_time=it.get("EndTime", "").strip(),
                            length_bytes=length,
                            file_type=it.get("Type", "dav").strip() or "dav",
                        )
                    )
                if found_count < batch_size:
                    break
        finally:
            try:
                self._get(f"/cgi-bin/mediaFileFind.cgi?action=close&object={obj_id}")
            except Exception:
                pass
            try:
                self._get(f"/cgi-bin/mediaFileFind.cgi?action=destroy&object={obj_id}")
            except Exception:
                pass

        return segments

    def download_http_loadfile(
        self,
        channel_num: int,
        start_dt: datetime,
        end_dt: datetime,
        subtype: int,
        output_path: Path,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
    ) -> int:
        """Download exact time window via /cgi-bin/loadfile.cgi?action=startLoad."""
        api_ch = self._api_channel(channel_num)
        start_q = quote(start_dt.strftime("%Y-%m-%d %H:%M:%S"))
        end_q = quote(end_dt.strftime("%Y-%m-%d %H:%M:%S"))
        url = (
            f"/cgi-bin/loadfile.cgi?action=startLoad"
            f"&channel={api_ch}"
            f"&startTime={start_q}"
            f"&endTime={end_q}"
            f"&subtype={subtype}"
        )

        resp = self._get(url, stream=True, timeout=(self.timeout, 45))
        try:
            if resp.status_code != 200:
                raise DahuaError(f"loadfile.cgi returned HTTP {resp.status_code}")

            content_type = (resp.headers.get("Content-Type") or "").lower()
            content_length_hdr = resp.headers.get("Content-Length")
            total_bytes = int(content_length_hdr) if content_length_hdr and content_length_hdr.isdigit() else None

            downloaded = 0
            start_ts = time.monotonic()
            last_report = 0.0
            first_chunk_checked = False

            output_path.parent.mkdir(parents=True, exist_ok=True)
            with output_path.open("wb") as fh:
                for chunk in resp.iter_content(chunk_size=131072):
                    if cancel_event and cancel_event.is_set():
                        raise DahuaError("Cancelled by user.")
                    if not chunk:
                        continue
                    if not first_chunk_checked:
                        first_chunk_checked = True
                        head_sample = chunk[:256].lstrip()
                        if (
                            "text/html" in content_type
                            or "text/plain" in content_type
                            or head_sample.startswith(b"Error")
                            or head_sample.startswith(b"<!DOCTYPE")
                            or head_sample.startswith(b"<html")
                        ):
                            snippet = head_sample[:120].decode("utf-8", errors="replace")
                            raise DahuaError(f"loadfile.cgi returned error text: {snippet}")
                    fh.write(chunk)
                    downloaded += len(chunk)
                    now = time.monotonic()
                    if progress_cb and (now - last_report >= 0.35):
                        elapsed = max(0.05, now - start_ts)
                        speed = downloaded / elapsed
                        progress_cb(downloaded, total_bytes, speed, "Downloading via HTTP loadfile.cgi")
                        last_report = now

            if downloaded < 4096:
                raise DahuaError(
                    f"loadfile.cgi returned too little data ({downloaded} bytes) — "
                    "NVR may not have recordings for this window or does not support startLoad."
                )

            elapsed = max(0.05, time.monotonic() - start_ts)
            if progress_cb:
                progress_cb(downloaded, total_bytes or downloaded, downloaded / elapsed, "Download complete")
            return downloaded
        finally:
            resp.close()

    def download_segment_file(
        self,
        segment: RecordingSegment,
        output_path: Path,
        progress_cb: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
        segment_label: str = "segment",
    ) -> int:
        """Download a single recorded segment discovered by mediaFileFind.cgi."""
        clean_path = segment.file_path if segment.file_path.startswith("/") else f"/{segment.file_path}"
        encoded_path = quote(clean_path, safe="/")
        candidate_urls = [
            f"/cgi-bin/RPC_Loadfile{encoded_path}",
            f"/cgi-bin/loadfile.cgi{encoded_path}",
        ]

        last_err = "Unknown error"
        for url in candidate_urls:
            resp = self._get(url, stream=True, timeout=(self.timeout, 45))
            try:
                if resp.status_code != 200:
                    last_err = f"HTTP {resp.status_code} on {url}"
                    continue

                content_type = (resp.headers.get("Content-Type") or "").lower()
                total_bytes = segment.length_bytes or None
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit() and int(cl) > 0:
                    total_bytes = int(cl)

                downloaded = 0
                start_ts = time.monotonic()
                last_report = 0.0
                first_checked = False
                bad_text = False

                output_path.parent.mkdir(parents=True, exist_ok=True)
                with output_path.open("wb") as fh:
                    for chunk in resp.iter_content(chunk_size=131072):
                        if cancel_event and cancel_event.is_set():
                            raise DahuaError("Cancelled by user.")
                        if not chunk:
                            continue
                        if not first_checked:
                            first_checked = True
                            sample = chunk[:256].lstrip()
                            if (
                                "text/html" in content_type
                                or sample.startswith(b"Error")
                                or sample.startswith(b"<html")
                            ):
                                bad_text = True
                                last_err = sample[:120].decode("utf-8", errors="replace")
                                break
                        fh.write(chunk)
                        downloaded += len(chunk)
                        now = time.monotonic()
                        if progress_cb and (now - last_report >= 0.35):
                            elapsed = max(0.05, now - start_ts)
                            progress_cb(
                                downloaded,
                                total_bytes,
                                downloaded / elapsed,
                                f"Downloading {segment_label}",
                            )
                            last_report = now

                if not bad_text and downloaded >= 4096:
                    elapsed = max(0.05, time.monotonic() - start_ts)
                    if progress_cb:
                        progress_cb(
                            downloaded,
                            total_bytes or downloaded,
                            downloaded / elapsed,
                            f"Downloaded {segment_label}",
                        )
                    return downloaded
                if not bad_text:
                    last_err = f"Empty/tiny response ({downloaded} bytes) from {url}"
            finally:
                resp.close()

        raise DahuaError(f"Failed to download segment {segment.file_path}: {last_err}")

    def build_rtsp_live_url(
        self,
        channel_num: int,
        subtype: int = 1,
    ) -> str:
        """Build Dahua RTSP live view URL (subtype: 0=Main, 1=Sub)."""
        api_ch = self._api_channel(channel_num)
        user_q = quote(self.nvr.username, safe="")
        pass_q = quote(self.nvr.password, safe="")
        return (
            f"rtsp://{user_q}:{pass_q}@{self.nvr.host}:{self.nvr.rtsp_port}"
            f"/cam/realmonitor?channel={api_ch}&subtype={subtype}"
        )

    def build_rtsp_playback_url(
        self,
        channel_num: int,
        start_dt: datetime,
        end_dt: datetime,
        subtype: int = 0,
    ) -> str:
        """Build Dahua RTSP playback URL with properly escaped credentials."""
        api_ch = self._api_channel(channel_num)
        user_q = quote(self.nvr.username, safe="")
        pass_q = quote(self.nvr.password, safe="")
        start_s = start_dt.strftime("%Y_%m_%d_%H_%M_%S")
        end_s = end_dt.strftime("%Y_%m_%d_%H_%M_%S")
        return (
            f"rtsp://{user_q}:{pass_q}@{self.nvr.host}:{self.nvr.rtsp_port}"
            f"/cam/playback?channel={api_ch}&starttime={start_s}&endtime={end_s}&subtype={subtype}"
        )
