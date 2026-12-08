const state = {
  nvrs: [],
  activeNvrId: "all",
  channels: [],
  filteredChannels: [],
  hideInactive: localStorage.getItem("hideInactiveCameras") === "1",
  selectedCamera: null, // { nvr_id, nvr_name, channel, name, ... }
  exportMode: "remux",
  jobs: [],
  liveTimer: null,
  snapPollTimer: null,
  jobsPollTimer: null,
  liveViewer: {
    open: false,
    camera: null,
    mode: "sub",
    maximized: false,
    streamId: null,
    seq: 0,
    readyPoll: null,
  },
};

const $ = (id) => document.getElementById(id);

async function api(url, options = {}) {
  const res = await fetch(url, {
    headers: { "Content-Type": "application/json", ...(options.headers || {}) },
    ...options,
  });
  const text = await res.text();
  let data = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    data = text;
  }
  if (!res.ok) {
    const msg = (data && data.detail) || (typeof data === "string" ? data : `HTTP ${res.status}`);
    throw new Error(msg);
  }
  return data;
}

function toast(message, type = "info") {
  const el = document.createElement("div");
  el.className = `toast ${type}`;
  el.textContent = message;
  $("toastContainer").appendChild(el);
  setTimeout(() => el.remove(), 4200);
}

function fmtBytes(bytes) {
  if (!bytes || bytes <= 0) return "0 B";
  const units = ["B", "KB", "MB", "GB"];
  let idx = 0;
  let val = bytes;
  while (val >= 1024 && idx < units.length - 1) {
    val /= 1024;
    idx++;
  }
  return `${val.toFixed(idx === 0 ? 0 : 1)} ${units[idx]}`;
}

function fmtDuration(sec) {
  if (!sec || sec <= 0) return "0s";
  const s = Math.round(sec);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const rem = s % 60;
  if (h > 0) return `${h}h ${m}m ${rem}s`;
  if (m > 0) return `${m}m ${rem}s`;
  return `${rem}s`;
}

function pad2(n) {
  return String(n).padStart(2, "0");
}

function toDateInput(d) {
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}`;
}

function toTimeInput(d) {
  return `${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`;
}

function applyTimePreset(minutesBack) {
  const end = new Date();
  const start = new Date(end.getTime() - minutesBack * 60 * 1000);
  $("startDate").value = toDateInput(start);
  $("startTime").value = toTimeInput(start);
  $("endDate").value = toDateInput(end);
  $("endTime").value = toTimeInput(end);
  updateDurationAndEstimate();
}

function getSelectedDateRange() {
  const sd = $("startDate").value;
  const st = $("startTime").value;
  const ed = $("endDate").value;
  const et = $("endTime").value;
  if (!sd || !st || !ed || !et) return null;
  const sNorm = st.length === 5 ? `${st}:00` : st;
  const eNorm = et.length === 5 ? `${et}:00` : et;
  const startDt = new Date(`${sd}T${sNorm}`);
  const endDt = new Date(`${ed}T${eNorm}`);
  return {
    startStr: `${sd} ${sNorm}`,
    endStr: `${ed} ${eNorm}`,
    durationSec: (endDt.getTime() - startDt.getTime()) / 1000,
  };
}

function updateDurationAndEstimate() {
  const range = getSelectedDateRange();
  const durEl = $("durationDisplay");
  const estEl = $("bitrateEstimate");
  if (!range || Number.isNaN(range.durationSec) || range.durationSec <= 0) {
    durEl.textContent = "Duration: invalid range";
    estEl.textContent = "Estimated video bitrate: --";
    estEl.className = "hint-text";
    return;
  }
  durEl.textContent = `Duration: ${fmtDuration(range.durationSec)}`;

  const targetMb = parseFloat($("targetMb").value) || 25;
  const includeAudio = $("includeAudio").value === "true";
  const totalBits = targetMb * 8 * 1024 * 1024 * 0.94;
  const audioBps = includeAudio ? 64000 : 0;
  const videoKbps = Math.max(80, Math.round((totalBits / range.durationSec - audioBps) / 1000));
  let note = `Estimated video bitrate: ~${videoKbps} kbps (2-pass encode)`;
  let warn = false;
  if (videoKbps < 350) {
    note += " — Very low bitrate; consider 720p/480p or 10 fps for clearer video.";
    warn = true;
  }
  estEl.textContent = note;
  estEl.className = warn ? "hint-text warn" : "hint-text";
}

// ── Health & Settings ────────────────────────────────────────────────────────

async function loadHealth() {
  try {
    const h = await api("/api/health");
    const badge = $("ffmpegBadge");
    if (h.ffmpeg && h.ffmpeg.available) {
      badge.textContent = "FFmpeg Ready";
      badge.className = "status-pill ok";
    } else {
      badge.textContent = "FFmpeg Missing!";
      badge.className = "status-pill err";
    }
    $("exportsPathHint").textContent = `Output folder: ${h.exports_dir}`;
  } catch (err) {
    toast(`Backend health error: ${err.message}`, "err");
  }
}

async function loadSettingsForm() {
  try {
    const s = await api("/api/settings");
    $("setExportsDir").value = s.exports_dir;
    $("setConcurrentJobs").value = s.max_concurrent_jobs;
    $("setSnapWorkers").value = s.snapshot_workers;
  } catch (err) {
    toast(err.message, "err");
  }
}

// ── NVRs & Cameras ───────────────────────────────────────────────────────────

async function loadNvrs() {
  state.nvrs = await api("/api/nvrs");
  if (
    state.activeNvrId !== "all" &&
    !state.nvrs.some((n) => n.id === state.activeNvrId)
  ) {
    state.activeNvrId = state.nvrs.length ? state.nvrs[0].id : "all";
  }
  renderNvrTabs();
  renderNvrModalList();
  await loadChannels();
}

function renderNvrTabs() {
  const container = $("nvrTabs");
  container.innerHTML = "";

  if (state.nvrs.length > 1) {
    const allBtn = document.createElement("button");
    allBtn.className = `nvr-tab ${state.activeNvrId === "all" ? "active" : ""}`;
    const totalCh = state.nvrs.reduce((acc, n) => acc + n.channel_count, 0);
    allBtn.textContent = `All NVRs (${totalCh} ch)`;
    allBtn.onclick = () => selectNvrTab("all");
    container.appendChild(allBtn);
  }

  for (const nvr of state.nvrs) {
    const btn = document.createElement("button");
    btn.className = `nvr-tab ${state.activeNvrId === nvr.id ? "active" : ""}`;
    btn.textContent = `${nvr.name} (${nvr.channel_count} ch)`;
    btn.onclick = () => selectNvrTab(nvr.id);
    container.appendChild(btn);
  }
}

async function selectNvrTab(nvrId) {
  state.activeNvrId = nvrId;
  renderNvrTabs();
  await loadChannels();
  pollSnapshotStatus();
}

async function loadChannels() {
  if (!state.nvrs.length) {
    state.channels = [];
    renderCameraGrid();
    return;
  }
  const targets =
    state.activeNvrId === "all"
      ? state.nvrs
      : state.nvrs.filter((n) => n.id === state.activeNvrId);

  const lists = await Promise.all(
    targets.map((n) => api(`/api/nvrs/${n.id}/channels`).catch(() => []))
  );
  state.channels = lists.flat();

  // Keep selectedCamera metadata fresh if still present
  if (state.selectedCamera) {
    const updated = state.channels.find(
      (c) =>
        c.nvr_id === state.selectedCamera.nvr_id &&
        c.channel === state.selectedCamera.channel
    );
    if (updated) {
      state.selectedCamera = updated;
      renderSelectedPreview(false);
    }
  }
  renderCameraGrid();
}

function renderCameraGrid() {
  const grid = $("cameraGrid");
  grid.innerHTML = "";

  if (!state.nvrs.length) {
    const empty = document.createElement("div");
    empty.className = "grid-empty";
    empty.innerHTML = `
      <h3>No Dahua NVRs Configured Yet</h3>
      <p>Add your 32-channel and 64-channel NVRs (192.168.8.x) to browse cameras and extract MP4 footage directly.</p>
      <div class="grid-empty-actions">
        <button class="btn btn-primary" id="emptyAdd32">+ Add 32-Channel NVR</button>
        <button class="btn btn-secondary" id="emptyAdd64">+ Add 64-Channel NVR</button>
      </div>
    `;
    grid.appendChild(empty);
    $("emptyAdd32").onclick = () => openModalWithTemplate(32);
    $("emptyAdd64").onclick = () => openModalWithTemplate(64);
    return;
  }

  const query = $("camSearch").value.trim().toLowerCase();
  const hideInactive = state.hideInactive;
  const showNvrBadge = state.activeNvrId === "all" && state.nvrs.length > 1;

  const inactiveCount = state.channels.filter((cam) => !cam.has_snapshot).length;
  updateHideInactiveButton(inactiveCount);

  const filtered = state.channels.filter((cam) => {
    if (hideInactive && !cam.has_snapshot) return false;
    if (!query) return true;
    const chStr = `ch ${cam.channel} ch${pad2(cam.channel)} ${cam.channel}`;
    return (
      cam.name.toLowerCase().includes(query) ||
      cam.nvr_name.toLowerCase().includes(query) ||
      chStr.includes(query)
    );
  });
  state.filteredChannels = filtered;

  if (!filtered.length) {
    if (hideInactive && !query && state.channels.length > 0) {
      grid.innerHTML = `
        <div class="grid-empty">
          <p>All ${state.channels.length} channels are currently inactive (no snapshot cached yet).</p>
          <div class="grid-empty-actions">
            <button type="button" class="btn btn-primary btn-sm" id="emptyRefreshSnaps">Refresh Snapshots</button>
            <button type="button" class="btn btn-secondary btn-sm" id="emptyShowAllCams">Show Inactive Cameras</button>
          </div>
        </div>
      `;
      $("emptyRefreshSnaps").onclick = refreshAllSnapshots;
      $("emptyShowAllCams").onclick = () => toggleHideInactive(false);
    } else {
      grid.innerHTML = `<div class="grid-empty"><p>No cameras match your filter.</p></div>`;
    }
    return;
  }

  for (const cam of filtered) {
    const isSel =
      state.selectedCamera &&
      state.selectedCamera.nvr_id === cam.nvr_id &&
      state.selectedCamera.channel === cam.channel;

    const card = document.createElement("div");
    card.className = `cam-card ${isSel ? "selected" : ""}`;
    card.dataset.nvrId = cam.nvr_id;
    card.dataset.channel = String(cam.channel);
    card.title = "Click to select · Double-click for Live Feed";
    card.onclick = () => selectCamera(cam);

    const thumbHtml = cam.has_snapshot
      ? `<img src="${cam.snapshot_url}" loading="lazy" alt="${escapeHtml(cam.name)}" />`
      : `<div class="cam-thumb-empty">No snapshot cached</div>`;

    card.innerHTML = `
      <div class="cam-thumb">
        ${thumbHtml}
        <span class="cam-badge">CH ${pad2(cam.channel)}</span>
        ${showNvrBadge ? `<span class="nvr-mini-badge">${escapeHtml(cam.nvr_name)}</span>` : ""}
      </div>
      <div class="cam-card-body">
        <div class="cam-card-name" title="${escapeHtml(cam.name)}">${escapeHtml(cam.name)}</div>
        <div class="cam-card-sub">${cam.snapshot_updated ? `Snap: ${cam.snapshot_updated}` : "Double-click for live"}</div>
      </div>
    `;
    grid.appendChild(card);
  }
}

function updateHideInactiveButton(inactiveCount) {
  const btn = $("btnToggleInactive");
  if (!btn) return;
  btn.classList.toggle("active", state.hideInactive);
  btn.setAttribute("aria-pressed", String(state.hideInactive));
  if (state.hideInactive) {
    btn.textContent =
      inactiveCount > 0 ? `Show Inactive (${inactiveCount} hidden)` : "Show Inactive";
  } else {
    btn.textContent =
      inactiveCount > 0 ? `Hide Inactive (${inactiveCount})` : "Hide Inactive";
  }
}

function toggleHideInactive(forceState) {
  state.hideInactive =
    typeof forceState === "boolean" ? forceState : !state.hideInactive;
  localStorage.setItem("hideInactiveCameras", state.hideInactive ? "1" : "0");
  renderCameraGrid();
}

function updateSelectedCardHighlight() {
  const sel = state.selectedCamera;
  document.querySelectorAll("#cameraGrid .cam-card").forEach((card) => {
    const match =
      sel &&
      card.dataset.nvrId === sel.nvr_id &&
      Number(card.dataset.channel) === sel.channel;
    card.classList.toggle("selected", Boolean(match));
  });
}

function selectCamera(cam) {
  stopAutoLive();
  state.selectedCamera = cam;
  $("noCamSelected").classList.add("hidden");
  $("extractorFormWrap").classList.remove("hidden");
  $("recordingsCheckResult").classList.add("hidden");
  renderSelectedPreview(false);
  updateSelectedCardHighlight();
}

function renderSelectedPreview(forceLive) {
  const cam = state.selectedCamera;
  if (!cam) return;
  $("previewBadge").textContent = `CH ${pad2(cam.channel)}`;
  $("previewNvrBadge").textContent = cam.nvr_name;
  $("previewName").textContent = cam.name;

  const img = $("previewImg");
  const placeholder = $("previewPlaceholder");

  if (forceLive) {
    $("previewMeta").textContent = "Fetching live frame...";
    const liveUrl = `/api/nvrs/${cam.nvr_id}/channels/${cam.channel}/snapshot?live=1&t=${Date.now()}`;
    img.onload = () => {
      img.classList.remove("hidden");
      placeholder.classList.add("hidden");
      $("previewMeta").textContent = `Live: ${new Date().toLocaleTimeString()}`;
      cam.has_snapshot = true;
      cam.snapshot_url = `/api/nvrs/${cam.nvr_id}/channels/${cam.channel}/snapshot?v=${Date.now()}`;
      cam.snapshot_updated = "Just now";
      renderCameraGrid();
    };
    img.onerror = () => {
      $("previewMeta").textContent = "Live snapshot unavailable (camera offline or auth error)";
    };
    img.src = liveUrl;
  } else if (cam.has_snapshot) {
    img.src = cam.snapshot_url;
    img.classList.remove("hidden");
    placeholder.classList.add("hidden");
    $("previewMeta").textContent = cam.snapshot_updated
      ? `Cached: ${cam.snapshot_updated}`
      : "Cached snapshot";
  } else {
    img.classList.add("hidden");
    placeholder.classList.remove("hidden");
    $("previewMeta").textContent = "No cached snapshot yet";
  }
}

function stopAutoLive() {
  if (state.liveTimer) {
    clearInterval(state.liveTimer);
    state.liveTimer = null;
  }
  $("autoLiveToggle").checked = false;
}

// ── Live Feed Viewer Modal ───────────────────────────────────────────────────

function setLiveStatus(kind, label) {
  const pill = $("liveStatusPill");
  pill.className = `live-pill ${kind}`;
  $("liveStatusText").textContent = label;
}

function updateLiveWindowChrome() {
  const isMax = state.liveViewer.maximized;
  const isFs = document.fullscreenElement === $("liveWindow");
  $("liveModal").classList.toggle("maximized", isMax);
  $("liveMaxIcon").innerHTML = isMax ? "&#10064;" : "&#9744;";
  $("liveMaxLabel").textContent = isMax ? "Restore" : "Maximize";
  $("liveFsLabel").textContent = isFs ? "Exit Fullscreen" : "Fullscreen";
}

function stopActiveLiveStream() {
  if (state.liveViewer.readyPoll) {
    clearInterval(state.liveViewer.readyPoll);
    state.liveViewer.readyPoll = null;
  }
  const img = $("liveStreamImg");
  if (img) {
    img.onload = null;
    img.onerror = null;
    img.classList.add("is-loading");
    img.removeAttribute("src");
  }
  const sid = state.liveViewer.streamId;
  state.liveViewer.streamId = null;
  if (sid) {
    const url = `/api/live/stop/${encodeURIComponent(sid)}`;
    if (navigator.sendBeacon) {
      navigator.sendBeacon(url);
    } else {
      fetch(url, { method: "POST", keepalive: true }).catch(() => {});
    }
  }
}

function startLiveStream() {
  const cam = state.liveViewer.camera;
  if (!cam || !state.liveViewer.open) return;

  stopActiveLiveStream();
  state.liveViewer.seq += 1;
  const mySeq = state.liveViewer.seq;
  const mode = state.liveViewer.mode || "sub";
  const sid = `lv_${Date.now()}_${Math.random().toString(36).slice(2, 8)}`;
  state.liveViewer.streamId = sid;

  const img = $("liveStreamImg");
  const loading = $("liveLoading");
  const errBox = $("liveError");

  img.classList.add("is-loading");
  errBox.classList.add("hidden");
  loading.classList.remove("hidden");

  const modeLabel =
    mode === "main"
      ? "Main Stream (HD)"
      : mode === "snapshot"
      ? "Snapshot Loop"
      : "Sub Stream";
  $("liveLoadingText").textContent = `Connecting to ${cam.name} — ${modeLabel}...`;
  $("liveMetaInfo").textContent = modeLabel;
  setLiveStatus("connecting", "CONNECTING");

  const markStreaming = () => {
    if (mySeq !== state.liveViewer.seq || !state.liveViewer.open) return;
    if (state.liveViewer.readyPoll) {
      clearInterval(state.liveViewer.readyPoll);
      state.liveViewer.readyPoll = null;
    }
    loading.classList.add("hidden");
    errBox.classList.add("hidden");
    img.classList.remove("is-loading");
    setLiveStatus("streaming", "LIVE");
    const dims =
      img.naturalWidth && img.naturalHeight
        ? `${img.naturalWidth} × ${img.naturalHeight}`
        : "";
    $("liveMetaInfo").textContent = dims ? `${modeLabel} · ${dims}` : modeLabel;
  };

  const fallbackFlag = mode === "snapshot" ? 0 : 1;
  const streamUrl =
    `/api/nvrs/${encodeURIComponent(cam.nvr_id)}/channels/${cam.channel}/live` +
    `?mode=${encodeURIComponent(mode)}&fallback=${fallbackFlag}&sid=${encodeURIComponent(sid)}&t=${Date.now()}`;

  img.onload = markStreaming;

  img.onerror = () => {
    if (mySeq !== state.liveViewer.seq || !state.liveViewer.open) return;
    if (state.liveViewer.readyPoll) {
      clearInterval(state.liveViewer.readyPoll);
      state.liveViewer.readyPoll = null;
    }
    loading.classList.add("hidden");
    img.classList.add("is-loading");
    errBox.classList.remove("hidden");
    setLiveStatus("error", "OFFLINE");
    $("liveErrorDetail").textContent =
      `Could not load live feed for CH ${pad2(cam.channel)} (${cam.name}). ` +
      `Make sure the camera is online and FFmpeg / RTSP is reachable, or try Snapshot Loop.`;
    $("btnLiveFallbackSnap").classList.toggle("hidden", mode === "snapshot");
  };

  // Backup check in case browser decodes first MJPEG frame before firing onload
  state.liveViewer.readyPoll = setInterval(() => {
    if (mySeq !== state.liveViewer.seq || !state.liveViewer.open) {
      clearInterval(state.liveViewer.readyPoll);
      state.liveViewer.readyPoll = null;
      return;
    }
    if (img.naturalWidth > 0) {
      markStreaming();
    }
  }, 200);

  img.src = streamUrl;
}

function openLiveModal(cam) {
  if (!cam) return;
  stopAutoLive();
  state.liveViewer.open = true;
  state.liveViewer.camera = cam;

  $("liveCamBadge").textContent = `CH ${pad2(cam.channel)}`;
  $("liveNvrBadge").textContent = cam.nvr_name;
  $("liveTitle").textContent = cam.name;
  $("liveStreamMode").value = state.liveViewer.mode;

  const navList = state.filteredChannels.length ? state.filteredChannels : state.channels;
  const canStep = navList.length > 1;
  $("btnLivePrev").disabled = !canStep;
  $("btnLiveNext").disabled = !canStep;

  $("liveModal").classList.remove("hidden");
  updateLiveWindowChrome();
  startLiveStream();
}

function closeLiveModal() {
  if (document.fullscreenElement === $("liveWindow")) {
    document.exitFullscreen().catch(() => {});
  }
  state.liveViewer.open = false;
  state.liveViewer.seq += 1;
  stopActiveLiveStream();
  $("liveModal").classList.add("hidden");
}

function toggleLiveMaximize(forceState) {
  if (document.fullscreenElement === $("liveWindow")) {
    document.exitFullscreen().catch(() => {});
  }
  state.liveViewer.maximized =
    typeof forceState === "boolean" ? forceState : !state.liveViewer.maximized;
  updateLiveWindowChrome();
}

function toggleLiveFullscreen() {
  const win = $("liveWindow");
  if (document.fullscreenElement === win) {
    document.exitFullscreen().catch(() => {});
  } else if (win.requestFullscreen) {
    win.requestFullscreen().catch((err) => {
      toast(`Fullscreen unavailable: ${err.message}`, "err");
    });
  } else {
    toggleLiveMaximize();
  }
}

function stepLiveCamera(delta) {
  if (!state.liveViewer.open || !state.liveViewer.camera) return;
  const list = state.filteredChannels.length ? state.filteredChannels : state.channels;
  if (list.length <= 1) return;
  const cur = state.liveViewer.camera;
  const idx = list.findIndex((c) => c.nvr_id === cur.nvr_id && c.channel === cur.channel);
  const nextIdx = idx === -1 ? 0 : (idx + delta + list.length) % list.length;
  const nextCam = list[nextIdx];
  selectCamera(nextCam);
  openLiveModal(nextCam);
}

// ── Snapshot Batch Refresh & Name Sync ───────────────────────────────────────

function getTargetNvrIdsForToolbar() {
  if (state.activeNvrId !== "all") return [state.activeNvrId];
  return state.nvrs.map((n) => n.id);
}

async function syncChannelNames(nvrIds) {
  if (!nvrIds.length) {
    toast("Add an NVR first.", "err");
    return;
  }
  toast("Syncing camera names from NVR...", "info");
  let total = 0;
  for (const id of nvrIds) {
    try {
      const res = await api(`/api/nvrs/${id}/channels/sync`, { method: "POST" });
      total += res.count || 0;
    } catch (err) {
      toast(`Sync failed: ${err.message}`, "err");
    }
  }
  await loadNvrs();
  toast(`Synced ${total} camera names.`, "ok");
}

async function refreshAllSnapshots() {
  const nvrIds = getTargetNvrIdsForToolbar();
  if (!nvrIds.length) {
    toast("Add an NVR first.", "err");
    return;
  }
  for (const id of nvrIds) {
    try {
      await api(`/api/nvrs/${id}/snapshots/refresh`, { method: "POST" });
    } catch (err) {
      toast(`Snapshot refresh failed: ${err.message}`, "err");
    }
  }
  pollSnapshotStatus();
}

async function pollSnapshotStatus() {
  if (state.snapPollTimer) {
    clearTimeout(state.snapPollTimer);
    state.snapPollTimer = null;
  }
  const nvrIds = getTargetNvrIdsForToolbar();
  if (!nvrIds.length) {
    $("snapProgressBar").classList.add("hidden");
    return;
  }

  let runningAny = false;
  let total = 0;
  let done = 0;
  let ok = 0;
  let failed = 0;

  for (const id of nvrIds) {
    try {
      const st = await api(`/api/nvrs/${id}/snapshots/status`);
      if (st.running) runningAny = true;
      total += st.total || 0;
      done += st.done || 0;
      ok += st.succeeded || 0;
      failed += st.failed || 0;
    } catch {
      // ignore
    }
  }

  if (runningAny) {
    $("snapProgressBar").classList.remove("hidden");
    const pct = total > 0 ? Math.round((done / total) * 100) : 0;
    $("snapProgressText").textContent = `Capturing camera snapshots (${ok} ok, ${failed} offline/failed)...`;
    $("snapProgressCounts").textContent = `${done} / ${total}`;
    $("snapProgressFill").style.width = `${pct}%`;
    await loadChannels();
    state.snapPollTimer = setTimeout(pollSnapshotStatus, 1500);
  } else {
    if (!$("snapProgressBar").classList.contains("hidden")) {
      $("snapProgressBar").classList.add("hidden");
      await loadChannels();
      toast(`Snapshot refresh complete (${ok} captured, ${failed} unavailable).`, "ok");
    }
  }
}

// ── Extraction & Jobs ────────────────────────────────────────────────────────

function setExportMode(mode) {
  state.exportMode = mode;
  document.querySelectorAll(".mode-tab").forEach((btn) => {
    btn.classList.toggle("active", btn.dataset.mode === mode);
  });
  $("qualityControls").classList.toggle("hidden", mode !== "quality");
  $("targetSizeControls").classList.toggle("hidden", mode !== "target_size");
  $("encodeExtras").classList.toggle("hidden", mode === "remux");
  updateDurationAndEstimate();
}

function updateCrfLabel() {
  const val = parseInt($("crfSlider").value, 10);
  $("crfValue").textContent = String(val);
  let label = "Balanced";
  if (val <= 20) label = "High quality (larger file)";
  else if (val <= 25) label = "Balanced";
  else if (val <= 29) label = "Compact";
  else label = "Small file (lower detail)";
  $("crfLabel").textContent = label;
}

async function checkRecordings() {
  if (!state.selectedCamera) return;
  const range = getSelectedDateRange();
  if (!range || range.durationSec <= 0) {
    toast("Please choose a valid start and end time.", "err");
    return;
  }
  const box = $("recordingsCheckResult");
  box.className = "info-banner";
  box.textContent = "Querying NVR for recordings...";
  box.classList.remove("hidden");
  try {
    const res = await api(
      `/api/nvrs/${state.selectedCamera.nvr_id}/channels/${state.selectedCamera.channel}/recordings`,
      {
        method: "POST",
        body: JSON.stringify({ start_time: range.startStr, end_time: range.endStr }),
      }
    );
    if (res.count === 0) {
      box.className = "info-banner err";
      box.textContent = "No recording segments reported by mediaFileFind for this window.";
    } else {
      box.className = "info-banner";
      box.textContent = `Found ${res.count} recording segment(s) (~${fmtBytes(res.total_bytes)} raw on NVR).`;
    }
  } catch (err) {
    box.className = "info-banner err";
    box.textContent = `Recording check unavailable (${err.message}). Direct loadfile/RTSP extraction can still work.`;
  }
}

async function submitExtraction(e) {
  e.preventDefault();
  if (!state.selectedCamera) {
    toast("Select a camera first.", "err");
    return;
  }
  const range = getSelectedDateRange();
  if (!range || range.durationSec <= 0) {
    toast("End time must be after start time.", "err");
    return;
  }

  const maxH = $("maxHeight").value ? parseInt($("maxHeight").value, 10) : null;
  const maxF = $("maxFps").value ? parseInt($("maxFps").value, 10) : null;
  const payload = {
    nvr_id: state.selectedCamera.nvr_id,
    channel: state.selectedCamera.channel,
    start_time: range.startStr,
    end_time: range.endStr,
    subtype: parseInt($("streamSubtype").value, 10),
    download_method: $("downloadMethod").value || null,
    custom_filename: $("customFilename").value.trim(),
    options: {
      mode: state.exportMode,
      crf: parseInt($("crfSlider").value, 10),
      target_mb: parseFloat($("targetMb").value) || 25,
      max_height: maxH,
      max_fps: maxF,
      codec: $("videoCodec").value,
      preset: $("encodePreset").value,
      include_audio: $("includeAudio").value === "true",
    },
  };

  $("btnExtract").disabled = true;
  try {
    const job = await api("/api/jobs", {
      method: "POST",
      body: JSON.stringify(payload),
    });
    toast(`Queued extraction: ${job.camera_name} (CH ${pad2(job.channel)})`, "ok");
    $("customFilename").value = "";
    await loadJobs();
  } catch (err) {
    toast(err.message, "err");
  } finally {
    $("btnExtract").disabled = false;
  }
}

async function loadJobs() {
  if (state.jobsPollTimer) {
    clearTimeout(state.jobsPollTimer);
    state.jobsPollTimer = null;
  }
  try {
    state.jobs = await api("/api/jobs");
    renderJobs();
    const hasActive = state.jobs.some((j) =>
      ["queued", "downloading", "converting"].includes(j.status)
    );
    state.jobsPollTimer = setTimeout(loadJobs, hasActive ? 1200 : 5000);
  } catch {
    state.jobsPollTimer = setTimeout(loadJobs, 5000);
  }
}

function renderJobs() {
  $("jobsCountBadge").textContent = String(state.jobs.length);
  const list = $("jobsList");
  list.innerHTML = "";

  if (!state.jobs.length) {
    list.innerHTML = `<div class="muted" style="padding: 8px 2px;">No exports yet. Select a camera and time window above to extract your first MP4 clip.</div>`;
    return;
  }

  for (const job of state.jobs) {
    const row = document.createElement("div");
    row.className = "job-row";

    const isActive = ["queued", "downloading", "converting"].includes(job.status);
    const modeSummary =
      job.options.mode === "remux"
        ? "Lossless Remux"
        : job.options.mode === "quality"
        ? `CRF ${job.options.crf} (${job.options.codec.toUpperCase()})`
        : `Target ${job.options.target_mb} MB (${job.options.codec.toUpperCase()})`;

    let resultMeta = `${job.start_time} → ${job.end_time} (${fmtDuration(job.duration_sec)}) · ${modeSummary}`;
    if (job.used_method) resultMeta += ` · via ${job.used_method}`;
    if (job.status === "completed") {
      resultMeta += ` · Final: ${fmtBytes(job.output_size_bytes)}`;
      if (job.output_resolution) resultMeta += ` (${job.output_resolution})`;
    }

    const progressHtml = isActive
      ? `
        <div class="job-progress-wrap">
          <div class="job-progress-label">
            <span>${escapeHtml(job.stage_message)}</span>
            <span>${Math.round(job.progress)}%</span>
          </div>
          <div class="progress-track">
            <div class="progress-fill" style="width: ${Math.max(3, Math.min(100, job.progress))}%"></div>
          </div>
        </div>
      `
      : "";

    const errorHtml = job.error
      ? `<div class="job-error">${escapeHtml(job.error)}</div>`
      : "";

    let actionsHtml = "";
    if (isActive) {
      actionsHtml = `<button class="btn btn-danger btn-sm" data-cancel="${job.id}">Cancel</button>`;
    } else if (job.status === "completed") {
      actionsHtml = `
        <a class="btn btn-primary btn-sm" href="/api/jobs/${job.id}/download" download>Download MP4</a>
        <button class="btn btn-secondary btn-sm" data-open="${job.id}">Show in Folder</button>
        <button class="btn btn-danger btn-sm" data-delete="${job.id}" title="Remove from history">Remove</button>
      `;
    } else {
      actionsHtml = `<button class="btn btn-secondary btn-sm" data-delete="${job.id}">Remove</button>`;
    }

    row.innerHTML = `
      <div>
        <div class="job-top">
          <span class="badge badge-${job.status}">${job.status}</span>
          <span class="job-name">${escapeHtml(job.nvr_name)} · CH ${pad2(job.channel)} ${escapeHtml(job.camera_name)}</span>
          <span class="muted">${escapeHtml(job.output_filename)}</span>
        </div>
        <div class="job-meta">${escapeHtml(resultMeta)}</div>
        ${progressHtml}
        ${errorHtml}
      </div>
      <div class="job-actions">${actionsHtml}</div>
    `;

    row.querySelectorAll("[data-cancel]").forEach((btn) => {
      btn.onclick = async () => {
        await api(`/api/jobs/${btn.dataset.cancel}/cancel`, { method: "POST" });
        toast("Cancelling job...", "info");
        loadJobs();
      };
    });
    row.querySelectorAll("[data-open]").forEach((btn) => {
      btn.onclick = async () => {
        await api(`/api/jobs/${btn.dataset.open}/open-folder`, { method: "POST" });
      };
    });
    row.querySelectorAll("[data-delete]").forEach((btn) => {
      btn.onclick = async () => {
        await api(`/api/jobs/${btn.dataset.delete}`, { method: "DELETE" });
        loadJobs();
      };
    });

    list.appendChild(row);
  }
}

// ── Modal: NVR CRUD & Probe ──────────────────────────────────────────────────

function openModal() {
  $("settingsModal").classList.remove("hidden");
  loadSettingsForm();
  renderNvrModalList();
}

function closeModal() {
  $("settingsModal").classList.add("hidden");
  $("probeOutput").classList.add("hidden");
}

function resetNvrForm() {
  $("nvrFormTitle").textContent = "Add NVR Server";
  $("nvrId").value = "";
  $("nvrName").value = "";
  $("nvrHost").value = "";
  $("nvrChannels").value = "32";
  $("nvrHttpPort").value = "80";
  $("nvrRtspPort").value = "554";
  $("nvrHttps").value = "false";
  $("nvrUser").value = "admin";
  $("nvrPass").value = "";
  $("nvrPass").placeholder = "Enter password";
  $("nvrMethod").value = "auto";
  $("nvrIndexBase").value = "1";
  $("probeOutput").classList.add("hidden");
}

function openModalWithTemplate(chCount) {
  openModal();
  resetNvrForm();
  $("nvrName").value = `NVR-${chCount}`;
  $("nvrHost").value = "192.168.8.";
  $("nvrChannels").value = String(chCount);
  $("nvrHost").focus();
}

function editNvr(nvr) {
  $("nvrFormTitle").textContent = `Edit ${nvr.name}`;
  $("nvrId").value = nvr.id;
  $("nvrName").value = nvr.name;
  $("nvrHost").value = nvr.host;
  $("nvrChannels").value = String(nvr.channel_count);
  $("nvrHttpPort").value = String(nvr.http_port);
  $("nvrRtspPort").value = String(nvr.rtsp_port);
  $("nvrHttps").value = String(Boolean(nvr.use_https));
  $("nvrUser").value = nvr.username;
  $("nvrPass").value = "";
  $("nvrPass").placeholder = nvr.has_password ? "Leave blank to keep saved password" : "Enter password";
  $("nvrMethod").value = nvr.download_method || "auto";
  $("nvrIndexBase").value = String(nvr.channel_index_base ?? 1);
  $("probeOutput").classList.add("hidden");
}

function renderNvrModalList() {
  const list = $("nvrList");
  list.innerHTML = "";
  if (!state.nvrs.length) {
    list.innerHTML = `<div class="muted">No NVRs added yet. Use the form on the right to add your 32-ch and 64-ch NVRs.</div>`;
    return;
  }

  for (const nvr of state.nvrs) {
    const item = document.createElement("div");
    item.className = "nvr-item";
    const namedCount = Object.values(nvr.channel_names || {}).filter((v) => v && v.trim()).length;
    item.innerHTML = `
      <div class="nvr-item-top">
        <strong>${escapeHtml(nvr.name)}</strong>
        <span class="muted">${escapeHtml(nvr.host)}:${nvr.http_port} · ${nvr.channel_count} ch</span>
      </div>
      <div class="muted" style="margin-top: 3px;">
        Method: ${escapeHtml(nvr.download_method)} · Base: ${nvr.channel_index_base}-based · ${namedCount} named
        ${nvr.last_device_info ? ` · ${escapeHtml(nvr.last_device_info)}` : ""}
      </div>
      <div class="nvr-item-actions">
        <button class="btn btn-ghost btn-sm" data-probe="${nvr.id}">Test &amp; Probe</button>
        <button class="btn btn-secondary btn-sm" data-sync="${nvr.id}">Sync Names</button>
        <button class="btn btn-secondary btn-sm" data-edit="${nvr.id}">Edit</button>
        <button class="btn btn-danger btn-sm" data-del="${nvr.id}">Delete</button>
      </div>
    `;
    item.querySelector("[data-edit]").onclick = () => editNvr(nvr);
    item.querySelector("[data-sync]").onclick = () => syncChannelNames([nvr.id]);
    item.querySelector("[data-del]").onclick = async () => {
      if (!confirm(`Delete NVR "${nvr.name}"?`)) return;
      await api(`/api/nvrs/${nvr.id}`, { method: "DELETE" });
      toast(`Deleted ${nvr.name}`, "info");
      await loadNvrs();
    };
    item.querySelector("[data-probe]").onclick = () => probeNvr(nvr);
    list.appendChild(item);
  }
}

async function probeNvr(nvr) {
  const box = $("probeOutput");
  box.classList.remove("hidden");
  box.innerHTML = `<strong>Probing ${escapeHtml(nvr.name)} (${escapeHtml(nvr.host)})...</strong>`;
  try {
    const res = await api(`/api/nvrs/${nvr.id}/probe`, { method: "POST" });
    const status = res.auth_ok
      ? `<span style="color:#86efac;">Connected &amp; Authenticated</span>`
      : res.reachable
      ? `<span style="color:#fcd34d;">Reachable, Auth Issue</span>`
      : `<span style="color:#fca5a5;">Unreachable</span>`;
    const notesHtml = (res.notes || []).map((n) => `<li>${escapeHtml(n)}</li>`).join("");
    const devPairs = Object.entries(res.device_info || {})
      .slice(0, 6)
      .map(([k, v]) => `${escapeHtml(k)}: ${escapeHtml(v)}`)
      .join(" · ");
    box.innerHTML = `
      <div><strong>${escapeHtml(nvr.name)}</strong> — ${status}</div>
      ${devPairs ? `<div class="muted" style="margin-top:4px;">${devPairs}</div>` : ""}
      <ul>${notesHtml}</ul>
    `;
    if (res.auth_ok) {
      await loadNvrs();
    }
  } catch (err) {
    box.innerHTML = `<span style="color:#fca5a5;">Probe error: ${escapeHtml(err.message)}</span>`;
  }
}

async function saveNvrForm(e) {
  e.preventDefault();
  const id = $("nvrId").value.trim();
  const payload = {
    name: $("nvrName").value.trim(),
    host: $("nvrHost").value.trim(),
    channel_count: parseInt($("nvrChannels").value, 10) || 32,
    http_port: parseInt($("nvrHttpPort").value, 10) || 80,
    rtsp_port: parseInt($("nvrRtspPort").value, 10) || 554,
    use_https: $("nvrHttps").value === "true",
    username: $("nvrUser").value.trim(),
    password: $("nvrPass").value,
    download_method: $("nvrMethod").value,
    channel_index_base: parseInt($("nvrIndexBase").value, 10),
  };

  try {
    let saved;
    if (id) {
      saved = await api(`/api/nvrs/${id}`, { method: "PUT", body: JSON.stringify(payload) });
      toast(`Updated ${saved.name}`, "ok");
    } else {
      saved = await api("/api/nvrs", { method: "POST", body: JSON.stringify(payload) });
      toast(`Added ${saved.name}`, "ok");
      state.activeNvrId = saved.id;
    }
    resetNvrForm();
    await loadNvrs();
  } catch (err) {
    toast(err.message, "err");
  }
}

async function saveGlobalSettings(e) {
  e.preventDefault();
  try {
    const saved = await api("/api/settings", {
      method: "PUT",
      body: JSON.stringify({
        exports_dir: $("setExportsDir").value.trim(),
        max_concurrent_jobs: parseInt($("setConcurrentJobs").value, 10) || 2,
        snapshot_workers: parseInt($("setSnapWorkers").value, 10) || 4,
        request_timeout: 12,
      }),
    });
    $("exportsPathHint").textContent = `Output folder: ${saved.exports_dir}`;
    toast("Settings saved.", "ok");
  } catch (err) {
    toast(err.message, "err");
  }
}

function escapeHtml(str) {
  return String(str ?? "")
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

// ── Wire Events & Boot ───────────────────────────────────────────────────────

function bindEvents() {
  $("btnManageNvrs").onclick = openModal;
  $("btnCloseModal").onclick = closeModal;
  $("settingsModal").onclick = (e) => {
    if (e.target === $("settingsModal")) closeModal();
  };
  $("btnOpenExports").onclick = () => api("/api/open-exports-dir", { method: "POST" });

  $("btnQuick32").onclick = () => openModalWithTemplate(32);
  $("btnQuick64").onclick = () => openModalWithTemplate(64);
  $("btnResetNvrForm").onclick = resetNvrForm;
  $("nvrForm").onsubmit = saveNvrForm;
  $("globalSettingsForm").onsubmit = saveGlobalSettings;

  $("camSearch").oninput = renderCameraGrid;
  $("btnToggleInactive").onclick = () => toggleHideInactive();
  $("btnSyncNames").onclick = () => syncChannelNames(getTargetNvrIdsForToolbar());
  $("btnRefreshSnaps").onclick = refreshAllSnapshots;
  $("cameraGrid").addEventListener("dblclick", (e) => {
    const card = e.target.closest(".cam-card");
    if (!card) return;
    const nvrId = card.dataset.nvrId;
    const ch = Number(card.dataset.channel);
    const cam = state.channels.find((c) => c.nvr_id === nvrId && c.channel === ch);
    if (cam) {
      e.preventDefault();
      selectCamera(cam);
      openLiveModal(cam);
    }
  });

  $("btnLiveRefresh").onclick = () => renderSelectedPreview(true);
  $("btnOpenLive").onclick = () => {
    if (state.selectedCamera) openLiveModal(state.selectedCamera);
  };
  $("previewMedia").ondblclick = (e) => {
    e.preventDefault();
    if (state.selectedCamera) openLiveModal(state.selectedCamera);
  };
  $("autoLiveToggle").onchange = () => {
    if ($("autoLiveToggle").checked && state.selectedCamera) {
      renderSelectedPreview(true);
      state.liveTimer = setInterval(() => renderSelectedPreview(true), 3000);
    } else {
      stopAutoLive();
    }
  };

  // Live Feed Modal controls
  $("btnCloseLiveModal").onclick = closeLiveModal;
  $("liveModal").onclick = (e) => {
    if (e.target === $("liveModal")) closeLiveModal();
  };
  $("btnLiveMaximize").onclick = () => toggleLiveMaximize();
  $("btnLiveFullscreen").onclick = toggleLiveFullscreen;
  $("btnLiveReload").onclick = startLiveStream;
  $("btnLiveRetry").onclick = startLiveStream;
  $("btnLiveFallbackSnap").onclick = () => {
    state.liveViewer.mode = "snapshot";
    $("liveStreamMode").value = "snapshot";
    startLiveStream();
  };
  $("liveStreamMode").onchange = () => {
    state.liveViewer.mode = $("liveStreamMode").value;
    startLiveStream();
  };
  $("btnLivePrev").onclick = () => stepLiveCamera(-1);
  $("btnLiveNext").onclick = () => stepLiveCamera(1);
  $("liveStage").ondblclick = (e) => {
    if (e.target.closest("button")) return;
    toggleLiveMaximize();
  };
  $("liveHeader").ondblclick = (e) => {
    if (e.target.closest("button, select, input")) return;
    toggleLiveMaximize();
  };
  document.addEventListener("fullscreenchange", updateLiveWindowChrome);
  document.addEventListener("keydown", (e) => {
    if (!state.liveViewer.open) return;
    const tag = (e.target && e.target.tagName) || "";
    if (e.key === "Escape") {
      if (document.fullscreenElement !== $("liveWindow")) {
        e.preventDefault();
        closeLiveModal();
      }
      return;
    }
    if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT") return;
    if (e.key === "m" || e.key === "M") {
      e.preventDefault();
      toggleLiveMaximize();
    } else if (e.key === "f" || e.key === "F") {
      e.preventDefault();
      toggleLiveFullscreen();
    } else if (e.key === "ArrowLeft") {
      e.preventDefault();
      stepLiveCamera(-1);
    } else if (e.key === "ArrowRight") {
      e.preventDefault();
      stepLiveCamera(1);
    }
  });
  window.addEventListener("beforeunload", stopActiveLiveStream);

  document.querySelectorAll("[data-preset]").forEach((btn) => {
    btn.onclick = () => {
      const m = parseInt(btn.dataset.preset, 10);
      applyTimePreset(m);
    };
  });

  ["startDate", "startTime", "endDate", "endTime", "targetMb", "includeAudio"].forEach((id) => {
    $(id).addEventListener("input", updateDurationAndEstimate);
    $(id).addEventListener("change", updateDurationAndEstimate);
  });

  document.querySelectorAll(".mode-tab").forEach((btn) => {
    btn.onclick = () => setExportMode(btn.dataset.mode);
  });

  $("crfSlider").oninput = updateCrfLabel;
  document.querySelectorAll(".size-chip").forEach((btn) => {
    btn.onclick = () => {
      $("targetMb").value = btn.dataset.mb;
      updateDurationAndEstimate();
    };
  });

  $("btnCheckRecordings").onclick = checkRecordings;
  $("extractForm").onsubmit = submitExtraction;
}

async function init() {
  bindEvents();
  applyTimePreset(15);
  updateCrfLabel();
  setExportMode("remux");
  await loadHealth();
  await loadNvrs();
  await loadJobs();
  pollSnapshotStatus();
}

init();
