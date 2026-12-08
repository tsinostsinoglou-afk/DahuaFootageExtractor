#include "ui.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;

namespace dfe {

namespace {

const ImVec4 COL_BG       = ImVec4(0.051f, 0.067f, 0.090f, 1.00f); // #0d1117
const ImVec4 COL_SURFACE  = ImVec4(0.082f, 0.106f, 0.137f, 1.00f); // #151b23
const ImVec4 COL_SURFACE2 = ImVec4(0.110f, 0.141f, 0.188f, 1.00f); // #1c2430
const ImVec4 COL_SURFACE3 = ImVec4(0.141f, 0.180f, 0.239f, 1.00f); // #242e3d
const ImVec4 COL_BORDER   = ImVec4(0.169f, 0.212f, 0.278f, 1.00f); // #2b3647
const ImVec4 COL_TEXT     = ImVec4(0.902f, 0.929f, 0.953f, 1.00f); // #e6edf3
const ImVec4 COL_MUTED    = ImVec4(0.545f, 0.600f, 0.678f, 1.00f); // #8b99ad
const ImVec4 COL_ACCENT   = ImVec4(0.231f, 0.510f, 0.965f, 1.00f); // #3b82f6
const ImVec4 COL_ACCENT_H = ImVec4(0.145f, 0.388f, 0.922f, 1.00f); // #2563eb
const ImVec4 COL_GREEN    = ImVec4(0.133f, 0.773f, 0.369f, 1.00f); // #22c55e
const ImVec4 COL_AMBER    = ImVec4(0.961f, 0.620f, 0.043f, 1.00f); // #f59e0b
const ImVec4 COL_RED      = ImVec4(0.937f, 0.267f, 0.267f, 1.00f); // #ef4444

void copy_str_to_buf(char* dst, size_t dst_sz, const std::string& src) {
    if (dst_sz == 0) return;
    std::snprintf(dst, dst_sz, "%s", src.c_str());
}

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string pad2(int v) {
    char b[16];
    std::snprintf(b, sizeof(b), "%02d", v);
    return b;
}

std::string format_mtime(const fs::path& p, int64_t& mtime_out) {
    mtime_out = 0;
    std::error_code ec;
    if (!fs::exists(p, ec)) return {};
    auto sz = fs::file_size(p, ec);
    if (ec || sz <= 256) return {};

    auto ftime = fs::last_write_time(p, ec);
    if (ec) return {};
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
    mtime_out = static_cast<int64_t>(tt);
    std::tm tm_local{};
    localtime_s(&tm_local, &tt);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_local);
    return buf;
}

} // namespace

AppUI::AppUI(ConfigStore& store, JobManager& jobs, WindowHost host)
    : store_(store), jobs_(jobs), host_(std::move(host)) {
    auto s = store_.get_settings();
    hide_inactive_ = s.hide_inactive;
    copy_str_to_buf(set_exports_dir_, sizeof(set_exports_dir_), s.exports_dir);
    set_max_jobs_ = s.max_concurrent_jobs;
    set_snap_workers_ = s.snapshot_workers;
    set_timeout_ = s.request_timeout;

    apply_time_preset(15);
    reload_channels();
}

AppUI::~AppUI() {
    shutdown();
}

void AppUI::shutdown() {
    ff_install_cancel_.store(true);
    live_player_.stop();
    live_texture_.release();
    thumb_cache_.clear();
}

void AppUI::init_graphics(ID3D11Device* device, ID3D11DeviceContext* ctx) {
    device_ = device;
    ctx_ = ctx;
    thumb_cache_.set_device(device, ctx);
}

void AppUI::apply_theme() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 8.0f;
    st.FrameRounding = 6.0f;
    st.PopupRounding = 8.0f;
    st.GrabRounding = 6.0f;
    st.ScrollbarRounding = 6.0f;
    st.TabRounding = 6.0f;
    st.WindowPadding = ImVec2(12, 12);
    st.FramePadding = ImVec2(9, 5);
    st.ItemSpacing = ImVec2(8, 7);
    st.ScrollbarSize = 11.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text]                 = COL_TEXT;
    c[ImGuiCol_TextDisabled]         = COL_MUTED;
    c[ImGuiCol_WindowBg]             = COL_BG;
    c[ImGuiCol_ChildBg]              = COL_SURFACE;
    c[ImGuiCol_PopupBg]              = COL_SURFACE;
    c[ImGuiCol_Border]               = COL_BORDER;
    c[ImGuiCol_FrameBg]              = COL_BG;
    c[ImGuiCol_FrameBgHovered]       = COL_SURFACE2;
    c[ImGuiCol_FrameBgActive]        = COL_SURFACE3;
    c[ImGuiCol_TitleBg]              = COL_SURFACE;
    c[ImGuiCol_TitleBgActive]        = COL_SURFACE2;
    c[ImGuiCol_MenuBarBg]            = COL_SURFACE;
    c[ImGuiCol_ScrollbarBg]          = COL_BG;
    c[ImGuiCol_ScrollbarGrab]        = COL_SURFACE3;
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.26f, 0.33f, 0.43f, 1.0f);
    c[ImGuiCol_ScrollbarGrabActive]  = COL_ACCENT;
    c[ImGuiCol_CheckMark]            = COL_ACCENT;
    c[ImGuiCol_SliderGrab]           = COL_ACCENT;
    c[ImGuiCol_SliderGrabActive]     = COL_ACCENT_H;
    c[ImGuiCol_Button]               = COL_SURFACE2;
    c[ImGuiCol_ButtonHovered]        = COL_SURFACE3;
    c[ImGuiCol_ButtonActive]         = COL_ACCENT;
    c[ImGuiCol_Header]               = COL_SURFACE2;
    c[ImGuiCol_HeaderHovered]        = COL_SURFACE3;
    c[ImGuiCol_HeaderActive]         = COL_ACCENT;
    c[ImGuiCol_Separator]            = COL_BORDER;
    c[ImGuiCol_Tab]                  = COL_SURFACE2;
    c[ImGuiCol_TabHovered]           = COL_SURFACE3;
    c[ImGuiCol_TabActive]            = COL_ACCENT;
    c[ImGuiCol_PlotHistogram]        = COL_ACCENT;
    c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.0f, 0.0f, 0.0f, 0.72f);
}

void AppUI::push_toast(const std::string& text, int type) {
    std::lock_guard<std::mutex> lk(toast_mutex_);
    toasts_.push_back({text, type, std::chrono::steady_clock::now()});
    if (toasts_.size() > 6) toasts_.erase(toasts_.begin());
}

void AppUI::apply_time_preset(int minutes_back) {
    auto now = std::chrono::system_clock::now();
    auto start = now - std::chrono::minutes(minutes_back);
    std::time_t t_end = std::chrono::system_clock::to_time_t(now);
    std::time_t t_start = std::chrono::system_clock::to_time_t(start);
    std::tm tm_end{}, tm_start{};
    localtime_s(&tm_end, &t_end);
    localtime_s(&tm_start, &t_start);

    std::strftime(start_date_, sizeof(start_date_), "%Y-%m-%d", &tm_start);
    std::strftime(start_time_, sizeof(start_time_), "%H:%M:%S", &tm_start);
    std::strftime(end_date_, sizeof(end_date_), "%Y-%m-%d", &tm_end);
    std::strftime(end_time_, sizeof(end_time_), "%H:%M:%S", &tm_end);
}

void AppUI::reload_channels() {
    nvrs_ = store_.list_nvrs();
    if (active_nvr_id_ != "all") {
        bool exists = std::any_of(nvrs_.begin(), nvrs_.end(),
                                  [&](const NVRConfig& n) { return n.id == active_nvr_id_; });
        if (!exists) {
            active_nvr_id_ = nvrs_.empty() ? "all" : nvrs_[0].id;
        }
    }

    channels_.clear();
    for (const auto& nvr : nvrs_) {
        if (active_nvr_id_ != "all" && nvr.id != active_nvr_id_) continue;
        for (int ch = 1; ch <= nvr.channel_count; ++ch) {
            ChannelItem item;
            item.nvr_id = nvr.id;
            item.nvr_name = nvr.name;
            item.channel = ch;
            auto it = nvr.channel_names.find(ch);
            std::string raw_name = (it != nvr.channel_names.end()) ? it->second : "";
            item.is_named = !raw_name.empty();
            item.name = item.is_named ? raw_name : ("Camera " + std::to_string(ch));
            item.snapshot_path = store_.get_snapshot_path(nvr.id, ch);
            item.snapshot_updated = format_mtime(item.snapshot_path, item.snapshot_mtime);
            item.has_snapshot = (item.snapshot_mtime > 0);
            channels_.push_back(std::move(item));
        }
    }

    if (selected_cam_.has_value()) {
        auto it = std::find_if(channels_.begin(), channels_.end(), [&](const ChannelItem& c) {
            return c.nvr_id == selected_cam_->nvr_id && c.channel == selected_cam_->channel;
        });
        if (it != channels_.end()) {
            selected_cam_ = *it;
        }
    }
    last_snap_gen_ = jobs_.snapshot_generation();
}

void AppUI::select_camera(const ChannelItem& cam) {
    auto_live_3s_ = false;
    selected_cam_ = cam;
    {
        std::lock_guard<std::mutex> lk(rec_check_mutex_);
        rec_check_visible_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(preview_mutex_);
        preview_meta_text_ = cam.has_snapshot ? ("Cached: " + cam.snapshot_updated) : "No cached snapshot yet";
    }
}

void AppUI::fetch_single_live_snapshot(const ChannelItem& cam) {
    if (preview_snap_busy_.exchange(true)) return;
    auto nvr_opt = store_.get_nvr(cam.nvr_id);
    if (!nvr_opt) {
        preview_snap_busy_.store(false);
        return;
    }
    NVRConfig nvr = *nvr_opt;
    int ch = cam.channel;
    fs::path dest = store_.get_snapshot_path(nvr.id, ch);
    int timeout = store_.get_settings().request_timeout;

    {
        std::lock_guard<std::mutex> lk(preview_mutex_);
        preview_meta_text_ = "Fetching live frame...";
    }

    std::thread([this, nvr, ch, dest, timeout]() {
        DahuaClient client(nvr, std::min(timeout, 8));
        std::vector<uint8_t> jpg;
        std::string err;
        if (client.fetch_snapshot_bytes(ch, jpg, err)) {
            fs::path tmp = dest;
            tmp += L".tmp";
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                f.write(reinterpret_cast<const char*>(jpg.data()), static_cast<std::streamsize>(jpg.size()));
            }
            std::error_code ec;
            fs::rename(tmp, dest, ec);
            if (ec) {
                fs::copy_file(tmp, dest, fs::copy_options::overwrite_existing, ec);
                fs::remove(tmp, ec);
            }
            jobs_.bump_snapshot_generation();
            std::lock_guard<std::mutex> lk(preview_mutex_);
            preview_meta_text_ = "Live: " + current_timestamp_str().substr(11);
        } else {
            std::lock_guard<std::mutex> lk(preview_mutex_);
            preview_meta_text_ = "Live snapshot unavailable: " + err;
        }
        preview_snap_busy_.store(false);
    }).detach();
}

void AppUI::open_live_viewer(const ChannelItem& cam) {
    auto_live_3s_ = false;
    live_cam_ = cam;
    live_open_ = true;
    live_last_frame_id_ = 0;
    live_texture_.release();
    restart_live_stream();
}

void AppUI::close_live_viewer() {
    if (host_.is_fullscreen && host_.is_fullscreen() && host_.set_fullscreen) {
        host_.set_fullscreen(false);
    }
    live_open_ = false;
    live_player_.stop();
}

void AppUI::restart_live_stream() {
    if (!live_cam_.has_value()) return;
    auto nvr_opt = store_.get_nvr(live_cam_->nvr_id);
    if (!nvr_opt) return;
    live_last_frame_id_ = 0;
    LiveStreamMode mode = (live_mode_idx_ == 1)
                              ? LiveStreamMode::Main
                              : (live_mode_idx_ == 2 ? LiveStreamMode::Snapshot : LiveStreamMode::Sub);
    live_player_.start(*nvr_opt, live_cam_->channel, mode, jobs_.get_ffmpeg_info().ffmpeg_path,
                       store_.get_settings().request_timeout);
}

void AppUI::step_live_camera(int delta) {
    if (!live_open_ || !live_cam_.has_value()) return;
    const auto& list = !filtered_channels_.empty() ? filtered_channels_ : channels_;
    if (list.size() <= 1) return;
    int idx = -1;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].nvr_id == live_cam_->nvr_id && list[i].channel == live_cam_->channel) {
            idx = static_cast<int>(i);
            break;
        }
    }
    int n = static_cast<int>(list.size());
    int next_idx = (idx < 0) ? 0 : (idx + delta + n) % n;
    select_camera(list[next_idx]);
    open_live_viewer(list[next_idx]);
}

void AppUI::toggle_live_maximize() {
    if (host_.is_fullscreen && host_.is_fullscreen() && host_.set_fullscreen) {
        host_.set_fullscreen(false);
    }
    live_maximized_ = !live_maximized_;
}

void AppUI::toggle_live_fullscreen() {
    if (!host_.set_fullscreen || !host_.is_fullscreen) {
        toggle_live_maximize();
        return;
    }
    bool entering = !host_.is_fullscreen();
    host_.set_fullscreen(entering);
    if (entering) {
        live_maximized_ = true;
    }
}

void AppUI::start_sync_names(const std::vector<std::string>& nvr_ids) {
    if (nvr_ids.empty()) {
        push_toast("Add an NVR first.", 2);
        return;
    }
    if (sync_busy_.exchange(true)) return;
    push_toast("Syncing camera names from NVR...", 0);

    std::thread([this, nvr_ids]() {
        int total = 0;
        int timeout = store_.get_settings().request_timeout;
        for (const auto& id : nvr_ids) {
            auto nvr_opt = store_.get_nvr(id);
            if (!nvr_opt) continue;
            DahuaClient client(*nvr_opt, timeout);
            std::string err;
            auto titles = client.get_channel_titles(err);
            if (!err.empty()) {
                push_toast(nvr_opt->name + " sync failed: " + err, 2);
                continue;
            }
            auto sys_info = client.get_system_info();
            std::string summary = DahuaClient::format_device_info_summary(sys_info);
            store_.update_nvr_channels(id, titles, summary);
            total += static_cast<int>(titles.size());
        }
        jobs_.bump_snapshot_generation();
        push_toast("Synced " + std::to_string(total) + " camera names.", 1);
        sync_busy_.store(false);
    }).detach();
}

void AppUI::start_refresh_snapshots() {
    std::vector<NVRConfig> targets;
    for (const auto& n : nvrs_) {
        if (active_nvr_id_ == "all" || n.id == active_nvr_id_) targets.push_back(n);
    }
    if (targets.empty()) {
        push_toast("Add an NVR first.", 2);
        return;
    }
    for (const auto& n : targets) {
        jobs_.start_snapshot_refresh(n);
    }
    push_toast("Refreshing camera snapshots...", 0);
}

void AppUI::start_check_recordings() {
    if (!selected_cam_.has_value()) return;
    std::string start_s = std::string(start_date_) + " " + std::string(start_time_);
    std::string end_s = std::string(end_date_) + " " + std::string(end_time_);
    if (diff_datetime_sec(start_s, end_s) <= 0.0) {
        push_toast("Please enter a valid start and end time.", 2);
        return;
    }
    auto nvr_opt = store_.get_nvr(selected_cam_->nvr_id);
    if (!nvr_opt) return;

    {
        std::lock_guard<std::mutex> lk(rec_check_mutex_);
        rec_check_visible_ = true;
        rec_check_error_ = false;
        rec_check_text_ = "Querying NVR for recordings...";
    }

    NVRConfig nvr = *nvr_opt;
    int ch = selected_cam_->channel;
    int timeout = store_.get_settings().request_timeout;

    std::thread([this, nvr, ch, start_s, end_s, timeout]() {
        DahuaClient client(nvr, timeout);
        std::string err;
        auto segs = client.find_recordings(ch, start_s, end_s, err);
        std::lock_guard<std::mutex> lk(rec_check_mutex_);
        if (!err.empty()) {
            rec_check_error_ = true;
            rec_check_text_ = "Recording check unavailable (" + err + "). Direct loadfile/RTSP can still work.";
        } else if (segs.empty()) {
            rec_check_error_ = true;
            rec_check_text_ = "No recording segments reported by mediaFileFind for this window.";
        } else {
            int64_t tot = 0;
            for (const auto& s : segs) tot += s.length_bytes;
            rec_check_error_ = false;
            rec_check_text_ = "Found " + std::to_string(segs.size()) + " recording segment(s) (~" +
                              format_bytes(tot) + " raw on NVR).";
        }
    }).detach();
}

void AppUI::start_probe_nvr(const NVRConfig& nvr) {
    {
        std::lock_guard<std::mutex> lk(probe_mutex_);
        probe_visible_ = true;
        probe_running_ = true;
        probe_nvr_name_ = nvr.name + " (" + nvr.host + ")";
        probe_result_ = {};
    }
    int timeout = store_.get_settings().request_timeout;
    std::thread([this, nvr, timeout]() {
        DahuaClient client(nvr, timeout);
        ProbeResult res = client.probe();
        if (res.auth_ok) {
            std::string summary = DahuaClient::format_device_info_summary(res.device_info);
            store_.update_nvr_channels(nvr.id, res.channel_titles, summary);
            jobs_.bump_snapshot_generation();
        }
        std::lock_guard<std::mutex> lk(probe_mutex_);
        probe_result_ = std::move(res);
        probe_running_ = false;
    }).detach();
}

void AppUI::start_ffmpeg_install() {
    {
        std::lock_guard<std::mutex> lk(ff_install_mutex_);
        if (ff_install_state_.running) {
            ffmpeg_modal_open_ = true;
            return;
        }
        ff_install_state_ = {};
        ff_install_state_.running = true;
        ff_install_state_.message = "Starting FFmpeg & FFprobe download...";
    }
    ff_install_cancel_.store(false);
    ffmpeg_modal_open_ = true;

    fs::path target_bin = store_.paths().exe_dir / L"bin";
    std::error_code ec;
    fs::create_directories(target_bin, ec);
    if (ec) {
        target_bin = store_.paths().data_dir.parent_path() / L"bin";
    }

    std::thread([this, target_bin]() {
        std::string err;
        auto cb = [&](float pct, const std::string& msg) {
            std::lock_guard<std::mutex> lk(ff_install_mutex_);
            ff_install_state_.progress = pct;
            ff_install_state_.message = msg;
        };
        bool ok = install_ffmpeg_binaries(target_bin, cb, &ff_install_cancel_, err);
        if (ok) {
            auto info = detect_ffmpeg(store_.paths().exe_dir);
            jobs_.set_ffmpeg_info(info);
            push_toast("FFmpeg & FFprobe installed and ready!", 1);
        } else {
            push_toast("FFmpeg install failed: " + err, 2);
        }
        std::lock_guard<std::mutex> lk(ff_install_mutex_);
        ff_install_state_.running = false;
        ff_install_state_.succeeded = ok;
        ff_install_state_.error = err;
    }).detach();
}

void AppUI::render() {
    if (last_snap_gen_ != jobs_.snapshot_generation()) {
        reload_channels();
    }

    // Auto-refresh preview every 3s if toggled
    if (auto_live_3s_ && selected_cam_.has_value() && !live_open_) {
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now - last_auto_live_tp_).count() >= 3.0) {
            last_auto_live_tp_ = now;
            fetch_single_live_snapshot(*selected_cam_);
        }
    }

    // Poll decoded live video frame onto GPU texture
    if (live_open_) {
        int fw = 0, fh = 0;
        if (live_player_.poll_frame(live_last_frame_id_, fw, fh, live_frame_buf_)) {
            live_texture_.upload_rgba(device_, ctx_, live_frame_buf_.data(), fw, fh);
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                  ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                  ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##MainRoot", nullptr, root_flags);
    ImGui::PopStyleVar(3);

    float total_w = vp->WorkSize.x;
    float total_h = vp->WorkSize.y;
    const float topbar_h = 52.0f;

    render_topbar(total_w);

    float body_h = std::max(200.0f, total_h - topbar_h);
    float jobs_h = std::clamp(body_h * 0.25f, 150.0f, 240.0f);
    float workspace_h = std::max(200.0f, body_h - jobs_h - 14.0f);

    ImGui::SetCursorPos(ImVec2(14.0f, topbar_h + 8.0f));
    float avail_w = total_w - 28.0f;
    float right_w = std::min(430.0f, avail_w * 0.36f);
    float left_w = std::max(260.0f, avail_w - right_w - 12.0f);

    render_camera_panel(left_w, workspace_h);
    ImGui::SameLine(0.0f, 12.0f);
    render_extractor_panel(right_w, workspace_h);

    ImGui::SetCursorPos(ImVec2(14.0f, topbar_h + 8.0f + workspace_h + 10.0f));
    render_jobs_panel(avail_w, jobs_h - 12.0f);

    ImGui::End();

    if (live_open_) render_live_window();
    if (settings_open_) render_settings_modal();
    if (ffmpeg_modal_open_) render_ffmpeg_install_modal();
    render_toasts();
}

void AppUI::render_topbar(float width) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, COL_SURFACE);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 10));
    ImGui::BeginChild("##Topbar", ImVec2(width, 52.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollbar);

    // Brand dot + title
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddCircleFilled(ImVec2(p.x + 6, p.y + 13), 5.0f, ImGui::GetColorU32(COL_ACCENT));
    ImGui::Dummy(ImVec2(16, 0));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Dahua Footage Extractor (C++)");

    // NVR tabs
    ImGui::SameLine(0.0f, 18.0f);
    if (nvrs_.size() > 1) {
        int total_ch = 0;
        for (const auto& n : nvrs_) total_ch += n.channel_count;
        bool is_all = (active_nvr_id_ == "all");
        if (is_all) ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        std::string lbl = "All NVRs (" + std::to_string(total_ch) + " ch)##tab_all";
        if (ImGui::Button(lbl.c_str())) {
            active_nvr_id_ = "all";
            reload_channels();
        }
        if (is_all) ImGui::PopStyleColor();
        ImGui::SameLine();
    }
    for (const auto& nvr : nvrs_) {
        bool active = (active_nvr_id_ == nvr.id);
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        std::string lbl = nvr.name + " (" + std::to_string(nvr.channel_count) + " ch)##tab_" + nvr.id;
        if (ImGui::Button(lbl.c_str())) {
            active_nvr_id_ = nvr.id;
            reload_channels();
        }
        if (active) ImGui::PopStyleColor();
        ImGui::SameLine();
    }

    // Right side controls
    auto ff = jobs_.get_ffmpeg_info();
    std::string ff_lbl = ff.available ? "FFmpeg Ready" : "Install FFmpeg";
    float right_group_w = ImGui::CalcTextSize(ff_lbl.c_str()).x + 26.0f + 115.0f + 135.0f + 30.0f;
    float target_x = std::max(ImGui::GetCursorPosX() + 12.0f, width - right_group_w - 16.0f);
    ImGui::SetCursorPosX(target_x);

    if (ff.available) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.133f, 0.773f, 0.369f, 0.16f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.133f, 0.773f, 0.369f, 0.25f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.525f, 0.937f, 0.675f, 1.0f));
        if (ImGui::Button("FFmpeg Ready##ffbtn")) {
            ffmpeg_modal_open_ = true;
        }
        if (ImGui::IsItemHovered() && !ff.version.empty()) {
            ImGui::SetTooltip("%s\n%s", ff.version.c_str(), ff.ffmpeg_path.c_str());
        }
        ImGui::PopStyleColor(3);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.937f, 0.267f, 0.267f, 0.25f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.937f, 0.267f, 0.267f, 0.40f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.988f, 0.647f, 0.647f, 1.0f));
        if (ImGui::Button("Install FFmpeg##ffbtn")) {
            start_ffmpeg_install();
        }
        ImGui::PopStyleColor(3);
    }

    ImGui::SameLine();
    if (ImGui::Button("Open Exports", ImVec2(110, 0))) {
        open_in_explorer(store_.get_exports_dir(), false);
    }

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COL_ACCENT_H);
    if (ImGui::Button("NVRs & Settings", ImVec2(130, 0))) {
        settings_open_ = true;
        auto s = store_.get_settings();
        copy_str_to_buf(set_exports_dir_, sizeof(set_exports_dir_), s.exports_dir);
        set_max_jobs_ = s.max_concurrent_jobs;
        set_snap_workers_ = s.snapshot_workers;
        set_timeout_ = s.request_timeout;
    }
    ImGui::PopStyleColor(2);

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void AppUI::render_camera_panel(float width, float height) {
    ImGui::BeginChild("##CameraPanel", ImVec2(width, height), ImGuiChildFlags_Border);

    // Toolbar
    int inactive_count = 0;
    for (const auto& c : channels_) {
        if (!c.has_snapshot) ++inactive_count;
    }

    std::string hide_lbl = hide_inactive_
                               ? ("Show Inactive (" + std::to_string(inactive_count) + " hidden)")
                               : (inactive_count > 0 ? ("Hide Inactive (" + std::to_string(inactive_count) + ")")
                                                     : "Hide Inactive");

    float btns_w = ImGui::CalcTextSize(hide_lbl.c_str()).x + 26.0f + 98.0f + 140.0f + 24.0f;
    float search_w = std::max(140.0f, ImGui::GetContentRegionAvail().x - btns_w);

    ImGui::SetNextItemWidth(search_w);
    ImGui::InputTextWithHint("##camSearch", "Search camera name or channel #...", search_buf_, sizeof(search_buf_));

    ImGui::SameLine();
    if (hide_inactive_) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.231f, 0.510f, 0.965f, 0.25f));
        ImGui::PushStyleColor(ImGuiCol_Border, COL_ACCENT);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.576f, 0.773f, 0.992f, 1.0f));
    }
    if (ImGui::Button((hide_lbl + "##btnHideInactive").c_str())) {
        hide_inactive_ = !hide_inactive_;
        store_.set_hide_inactive(hide_inactive_);
    }
    if (hide_inactive_) ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Hide offline or unused camera channels without cached snapshots");
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(sync_busy_.load());
    if (ImGui::Button("Sync Names", ImVec2(94, 0))) {
        std::vector<std::string> ids;
        for (const auto& n : nvrs_) {
            if (active_nvr_id_ == "all" || n.id == active_nvr_id_) ids.push_back(n.id);
        }
        start_sync_names(ids);
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Refresh Snapshots", ImVec2(136, 0))) {
        start_refresh_snapshots();
    }

    // Snapshot refresh progress bar
    bool any_snap_running = false;
    int s_total = 0, s_done = 0, s_ok = 0, s_fail = 0;
    for (const auto& n : nvrs_) {
        if (active_nvr_id_ != "all" && n.id != active_nvr_id_) continue;
        auto st = jobs_.get_snapshot_state(n.id);
        if (st.running) any_snap_running = true;
        s_total += st.total;
        s_done += st.done;
        s_ok += st.succeeded;
        s_fail += st.failed;
    }
    if (any_snap_running && s_total > 0) {
        ImGui::Spacing();
        char ptxt[128];
        std::snprintf(ptxt, sizeof(ptxt), "Capturing snapshots: %d / %d (%d ok, %d offline)", s_done, s_total, s_ok, s_fail);
        ImGui::ProgressBar(static_cast<float>(s_done) / static_cast<float>(s_total), ImVec2(-1, 18), ptxt);
    }

    ImGui::Separator();

    // Empty states
    if (nvrs_.empty()) {
        ImGui::Dummy(ImVec2(0, 60));
        ImGui::SetCursorPosX(std::max(20.0f, (ImGui::GetContentRegionAvail().x - 360.0f) * 0.5f));
        ImGui::BeginGroup();
        ImGui::TextUnformatted("No Dahua NVRs Configured Yet");
        ImGui::TextColored(COL_MUTED, "Add your NVRs in Settings to browse cameras and extract MP4 footage.");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        if (ImGui::Button("+ Add 32-Channel NVR")) {
            edit_nvr_id_.clear();
            copy_str_to_buf(nvr_name_, sizeof(nvr_name_), "NVR-32");
            copy_str_to_buf(nvr_host_, sizeof(nvr_host_), "192.168.1.");
            nvr_channels_ = 32;
            settings_open_ = true;
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("+ Add 64-Channel NVR")) {
            edit_nvr_id_.clear();
            copy_str_to_buf(nvr_name_, sizeof(nvr_name_), "NVR-64");
            copy_str_to_buf(nvr_host_, sizeof(nvr_host_), "192.168.1.");
            nvr_channels_ = 64;
            settings_open_ = true;
        }
        ImGui::EndGroup();
        ImGui::EndChild();
        return;
    }

    // Filter channels
    std::string q = to_lower_copy(search_buf_);
    filtered_channels_.clear();
    for (const auto& cam : channels_) {
        if (hide_inactive_ && !cam.has_snapshot) continue;
        if (!q.empty()) {
            std::string hay = to_lower_copy(cam.name + " " + cam.nvr_name + " ch " + std::to_string(cam.channel) + " ch" + pad2(cam.channel));
            if (hay.find(q) == std::string::npos) continue;
        }
        filtered_channels_.push_back(cam);
    }

    if (filtered_channels_.empty()) {
        ImGui::Dummy(ImVec2(0, 50));
        if (hide_inactive_ && q.empty() && !channels_.empty()) {
            ImGui::TextColored(COL_MUTED, "All %zu channels are currently inactive (no snapshot cached yet).", channels_.size());
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
            if (ImGui::Button("Refresh Snapshots##empty")) start_refresh_snapshots();
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::Button("Show Inactive Cameras##empty")) {
                hide_inactive_ = false;
                store_.set_hide_inactive(false);
            }
        } else {
            ImGui::TextColored(COL_MUTED, "No cameras match your filter.");
        }
        ImGui::EndChild();
        return;
    }

    // Scrollable responsive camera grid
    ImGui::BeginChild("##CamGridScroll", ImVec2(0, 0), ImGuiChildFlags_None);
    float grid_w = ImGui::GetContentRegionAvail().x;
    float gap = 10.0f;
    int cols = std::max(1, static_cast<int>((grid_w + gap) / (195.0f + gap)));
    float card_w = (grid_w - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    float thumb_h = card_w * 9.0f / 16.0f;
    float card_h = thumb_h + 48.0f;
    bool show_nvr_badge = (active_nvr_id_ == "all" && nvrs_.size() > 1);

    ImDrawList* dl = ImGui::GetWindowDrawList();

    for (size_t i = 0; i < filtered_channels_.size(); ++i) {
        const auto& cam = filtered_channels_[i];
        int col = static_cast<int>(i % cols);
        if (col > 0) ImGui::SameLine(0.0f, gap);

        ImGui::PushID(static_cast<int>(i));
        ImVec2 pos = ImGui::GetCursorScreenPos();
        ImVec2 end_pos(pos.x + card_w, pos.y + card_h);

        bool is_sel = selected_cam_.has_value() &&
                      selected_cam_->nvr_id == cam.nvr_id &&
                      selected_cam_->channel == cam.channel;

        ImGui::InvisibleButton("##camcard", ImVec2(card_w, card_h));
        bool hovered = ImGui::IsItemHovered();
        bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        bool dbl_clicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

        if (dbl_clicked) {
            select_camera(cam);
            open_live_viewer(cam);
        } else if (clicked) {
            select_camera(cam);
        }

        // Card background & border
        dl->AddRectFilled(pos, end_pos, ImGui::GetColorU32(COL_SURFACE2), 8.0f);
        ImVec2 thumb_end(pos.x + card_w, pos.y + thumb_h);
        dl->AddRectFilled(pos, thumb_end, IM_COL32(10, 14, 20, 255), 8.0f, ImDrawFlags_RoundCornersTop);

        // Thumbnail texture (lazy GPU upload only when visible)
        if (cam.has_snapshot && ImGui::IsRectVisible(pos, end_pos)) {
            std::string key = cam.nvr_id + "_" + std::to_string(cam.channel);
            GpuTexture* tex = thumb_cache_.get_or_load(key, cam.snapshot_path, cam.snapshot_mtime);
            if (tex && tex->valid()) {
                dl->AddImageRounded(tex->imgui_id(), pos, thumb_end, ImVec2(0, 0), ImVec2(1, 1),
                                    IM_COL32_WHITE, 8.0f, ImDrawFlags_RoundCornersTop);
            }
        } else if (!cam.has_snapshot) {
            const char* empty_txt = "No snapshot";
            ImVec2 tsz = ImGui::CalcTextSize(empty_txt);
            dl->AddText(ImVec2(pos.x + (card_w - tsz.x) * 0.5f, pos.y + (thumb_h - tsz.y) * 0.5f),
                        IM_COL32(95, 110, 130, 255), empty_txt);
        }

        // CH badge
        std::string ch_badge = "CH " + pad2(cam.channel);
        ImVec2 csz = ImGui::CalcTextSize(ch_badge.c_str());
        dl->AddRectFilled(ImVec2(pos.x + 6, pos.y + 6), ImVec2(pos.x + 14 + csz.x, pos.y + 10 + csz.y),
                          IM_COL32(13, 17, 23, 215), 4.0f);
        dl->AddText(ImVec2(pos.x + 10, pos.y + 8), IM_COL32_WHITE, ch_badge.c_str());

        // NVR badge
        if (show_nvr_badge) {
            ImVec2 nsz = ImGui::CalcTextSize(cam.nvr_name.c_str());
            float bw = std::min(nsz.x + 10.0f, card_w * 0.48f);
            dl->AddRectFilled(ImVec2(pos.x + card_w - bw - 6, pos.y + 6),
                              ImVec2(pos.x + card_w - 6, pos.y + 10 + nsz.y),
                              IM_COL32(59, 130, 246, 220), 4.0f);
            dl->PushClipRect(ImVec2(pos.x + card_w - bw - 4, pos.y + 6),
                             ImVec2(pos.x + card_w - 8, pos.y + 12 + nsz.y), true);
            dl->AddText(ImVec2(pos.x + card_w - bw - 1, pos.y + 8), IM_COL32_WHITE, cam.nvr_name.c_str());
            dl->PopClipRect();
        }

        // Card footer text
        dl->PushClipRect(ImVec2(pos.x + 8, pos.y + thumb_h + 4), ImVec2(pos.x + card_w - 8, end_pos.y - 4), true);
        dl->AddText(ImVec2(pos.x + 8, pos.y + thumb_h + 6), ImGui::GetColorU32(COL_TEXT), cam.name.c_str());
        std::string sub = cam.has_snapshot ? ("Snap: " + cam.snapshot_updated) : "Double-click for live";
        dl->AddText(ImVec2(pos.x + 8, pos.y + thumb_h + 25), ImGui::GetColorU32(COL_MUTED), sub.c_str());
        dl->PopClipRect();

        // Selection / hover border
        ImU32 border_col = is_sel ? ImGui::GetColorU32(COL_ACCENT)
                                  : (hovered ? IM_COL32(95, 118, 150, 255) : ImGui::GetColorU32(COL_BORDER));
        dl->AddRect(pos, end_pos, border_col, 8.0f, 0, is_sel ? 2.2f : 1.0f);

        if (hovered) {
            ImGui::SetTooltip("%s (CH %s)\nClick to select · Double-click for Live Feed",
                              cam.name.c_str(), pad2(cam.channel).c_str());
        }

        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::EndChild();
}

void AppUI::render_extractor_panel(float width, float height) {
    ImGui::BeginChild("##ExtractorPanel", ImVec2(width, height), ImGuiChildFlags_Border);

    if (!selected_cam_.has_value()) {
        ImGui::Dummy(ImVec2(0, height * 0.30f));
        ImGui::TextUnformatted("Select a Camera");
        ImGui::TextWrapped("Click any camera card on the left to preview & extract MP4 footage, or double-click a camera to open its Live Feed.");
        ImGui::EndChild();
        return;
    }

    const auto& cam = *selected_cam_;
    float inner_w = ImGui::GetContentRegionAvail().x;

    // Preview card
    float prev_h = std::min(210.0f, inner_w * 9.0f / 16.0f);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + inner_w, p0.y + prev_h);
    ImGui::InvisibleButton("##previewMedia", ImVec2(inner_w, prev_h));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        open_live_viewer(cam);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Double-click to open Live Feed");
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(10, 14, 20, 255), 8.0f);
    if (cam.has_snapshot) {
        std::string key = cam.nvr_id + "_" + std::to_string(cam.channel);
        GpuTexture* tex = thumb_cache_.get_or_load(key, cam.snapshot_path, cam.snapshot_mtime);
        if (tex && tex->valid()) {
            dl->AddImageRounded(tex->imgui_id(), p0, p1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 8.0f);
        }
    } else {
        const char* msg = "No snapshot cached — click Refresh or Live View";
        ImVec2 msz = ImGui::CalcTextSize(msg);
        dl->AddText(ImVec2(p0.x + (inner_w - msz.x) * 0.5f, p0.y + (prev_h - msz.y) * 0.5f),
                    ImGui::GetColorU32(COL_MUTED), msg);
    }
    dl->AddRect(p0, p1, ImGui::GetColorU32(COL_BORDER), 8.0f);

    // Camera title & actions row
    ImGui::Text("%s (CH %s · %s)", cam.name.c_str(), pad2(cam.channel).c_str(), cam.nvr_name.c_str());
    {
        std::lock_guard<std::mutex> lk(preview_mutex_);
        ImGui::TextColored(COL_MUTED, "%s", preview_meta_text_.c_str());
    }
    if (ImGui::Checkbox("Live 3s", &auto_live_3s_)) {
        if (auto_live_3s_) {
            last_auto_live_tp_ = std::chrono::steady_clock::now();
            fetch_single_live_snapshot(cam);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        fetch_single_live_snapshot(cam);
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COL_ACCENT_H);
    if (ImGui::Button("Live View")) {
        open_live_viewer(cam);
    }
    ImGui::PopStyleColor(2);

    ImGui::Separator();

    // Time Window
    ImGui::TextColored(COL_MUTED, "TIME WINDOW");
    ImGui::SameLine();
    if (ImGui::SmallButton("Last 15m")) apply_time_preset(15);
    ImGui::SameLine();
    if (ImGui::SmallButton("Last 30m")) apply_time_preset(30);
    ImGui::SameLine();
    if (ImGui::SmallButton("Last 1h")) apply_time_preset(60);

    float half_w = (inner_w - 8.0f) * 0.5f;
    ImGui::SetNextItemWidth(half_w);
    ImGui::InputText("##sd", start_date_, sizeof(start_date_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(half_w);
    ImGui::InputText("##st", start_time_, sizeof(start_time_));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Start Date (YYYY-MM-DD) and Time (HH:MM:SS)");

    ImGui::SetNextItemWidth(half_w);
    ImGui::InputText("##ed", end_date_, sizeof(end_date_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(half_w);
    ImGui::InputText("##et", end_time_, sizeof(end_time_));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("End Date (YYYY-MM-DD) and Time (HH:MM:SS)");

    std::string start_full = std::string(start_date_) + " " + std::string(start_time_);
    std::string end_full = std::string(end_date_) + " " + std::string(end_time_);
    double dur_sec = diff_datetime_sec(start_full, end_full);

    if (dur_sec > 0.0) {
        ImGui::TextColored(ImVec4(0.576f, 0.773f, 0.992f, 1.0f), "Duration: %s", format_duration(dur_sec).c_str());
    } else {
        ImGui::TextColored(COL_RED, "Duration: invalid range");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Check NVR Recordings")) {
        start_check_recordings();
    }

    {
        std::lock_guard<std::mutex> lk(rec_check_mutex_);
        if (rec_check_visible_) {
            ImGui::TextColored(rec_check_error_ ? COL_RED : ImVec4(0.75f, 0.86f, 1.0f, 1.0f),
                               "%s", rec_check_text_.c_str());
        }
    }

    ImGui::Separator();

    // Output MP4 Mode
    ImGui::TextColored(COL_MUTED, "OUTPUT MP4 MODE");
    float tab_w = (inner_w - 12.0f) / 3.0f;
    const char* mode_labels[3] = {"Fast Lossless", "Quality (CRF)", "Target Size"};
    for (int i = 0; i < 3; ++i) {
        if (i > 0) ImGui::SameLine(0.0f, 6.0f);
        bool active = (export_mode_idx_ == i);
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        if (ImGui::Button(mode_labels[i], ImVec2(tab_w, 0))) {
            export_mode_idx_ = i;
        }
        if (active) ImGui::PopStyleColor();
    }

    if (export_mode_idx_ == 1) {
        const char* crf_desc = (crf_val_ <= 20) ? "High quality" : (crf_val_ <= 25 ? "Balanced" : (crf_val_ <= 29 ? "Compact" : "Small file"));
        ImGui::Text("CRF %d (%s)", crf_val_, crf_desc);
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderInt("##crf", &crf_val_, 18, 34);
    } else if (export_mode_idx_ == 2) {
        ImGui::SetNextItemWidth(100);
        ImGui::InputFloat("Max MB", &target_mb_, 0, 0, "%.0f");
        target_mb_ = std::clamp(target_mb_, 1.0f, 4000.0f);
        ImGui::SameLine();
        if (ImGui::SmallButton("10")) target_mb_ = 10.0f;
        ImGui::SameLine();
        if (ImGui::SmallButton("25")) target_mb_ = 25.0f;
        ImGui::SameLine();
        if (ImGui::SmallButton("50")) target_mb_ = 50.0f;
        ImGui::SameLine();
        if (ImGui::SmallButton("100")) target_mb_ = 100.0f;

        if (dur_sec > 0.0) {
            double total_bits = target_mb_ * 8.0 * 1024.0 * 1024.0 * 0.94;
            double audio_bps = (audio_idx_ == 0) ? 64000.0 : 0.0;
            int kbps = std::max(80, static_cast<int>((total_bits / dur_sec - audio_bps) / 1000.0));
            if (kbps < 350) {
                ImGui::TextColored(COL_AMBER, "~%d kbps (low — try 720p/480p or 10 fps)", kbps);
            } else {
                ImGui::TextColored(COL_MUTED, "Estimated video bitrate: ~%d kbps (2-pass)", kbps);
            }
        }
    }

    if (export_mode_idx_ != 0) {
        float w3 = (inner_w - 12.0f) / 3.0f;
        const char* heights[] = {"Orig Res", "Max 1080p", "Max 720p", "Max 480p"};
        const char* fps_opts[] = {"Orig FPS", "15 fps", "10 fps", "5 fps"};
        const char* codecs[] = {"H.264", "H.265"};
        ImGui::SetNextItemWidth(w3);
        ImGui::Combo("##res", &max_height_idx_, heights, 4);
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(w3);
        ImGui::Combo("##fps", &max_fps_idx_, fps_opts, 4);
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(w3);
        ImGui::Combo("##codec", &codec_idx_, codecs, 2);
    }

    if (ImGui::CollapsingHeader("Stream, Audio & Advanced Options")) {
        const char* streams[] = {"Main Stream (HD)", "Sub Stream (Low-res)"};
        const char* methods[] = {"Use NVR Default", "Auto (HTTP -> RTSP)", "HTTP loadfile.cgi", "HTTP mediaFileFind", "RTSP Playback"};
        const char* presets[] = {"Very Fast", "Fast", "Medium", "Ultra Fast"};
        const char* audios[]  = {"Keep Audio (AAC)", "Strip Audio"};

        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("NVR Stream", &subtype_idx_, streams, 2);
        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("Protocol", &dl_method_idx_, methods, 5);
        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("Speed", &preset_idx_, presets, 4);
        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("Audio", &audio_idx_, audios, 2);
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("Filename", "Auto-generated if empty", custom_filename_, sizeof(custom_filename_));
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COL_ACCENT_H);
    if (ImGui::Button("Extract & Convert to MP4", ImVec2(-1, 36.0f))) {
        static const char* mode_strs[] = {"remux", "quality", "target_size"};
        static const int h_vals[] = {0, 1080, 720, 480};
        static const int f_vals[] = {0, 15, 10, 5};
        static const char* method_vals[] = {"", "auto", "http_loadfile", "http_mediafind", "rtsp"};
        static const char* preset_vals[] = {"veryfast", "fast", "medium", "ultrafast"};

        ExtractionRequest req;
        req.nvr_id = cam.nvr_id;
        req.channel = cam.channel;
        req.start_time = start_full;
        req.end_time = end_full;
        req.subtype = subtype_idx_;
        req.download_method = method_vals[dl_method_idx_];
        req.custom_filename = custom_filename_;
        req.options.mode = mode_strs[export_mode_idx_];
        req.options.crf = crf_val_;
        req.options.target_mb = target_mb_;
        req.options.max_height = h_vals[max_height_idx_];
        req.options.max_fps = f_vals[max_fps_idx_];
        req.options.codec = (codec_idx_ == 1) ? "h265" : "h264";
        req.options.preset = preset_vals[preset_idx_];
        req.options.include_audio = (audio_idx_ == 0);

        ExtractionJob created;
        std::string err;
        if (jobs_.submit_job(req, created, err)) {
            custom_filename_[0] = '\0';
            push_toast("Queued: " + created.camera_name + " (CH " + pad2(created.channel) + ")", 1);
        } else {
            push_toast(err, 2);
        }
    }
    ImGui::PopStyleColor(2);

    ImGui::EndChild();
}

void AppUI::render_jobs_panel(float width, float height) {
    ImGui::BeginChild("##JobsPanel", ImVec2(width, height), ImGuiChildFlags_Border);

    auto jobs_list = jobs_.list_jobs();
    ImGui::Text("Export Queue & History (%zu)", jobs_list.size());
    ImGui::SameLine();
    std::string exp_hint = "Output: " + wide_to_utf8(store_.get_exports_dir().wstring());
    ImGui::TextColored(COL_MUTED, "  %s", exp_hint.c_str());
    ImGui::Separator();

    if (jobs_list.empty()) {
        ImGui::TextColored(COL_MUTED, "No exports yet. Select a camera and time window above to extract your first MP4 clip.");
        ImGui::EndChild();
        return;
    }

    ImGui::BeginChild("##JobsScroll", ImVec2(0, 0), ImGuiChildFlags_None);
    for (const auto& job : jobs_list) {
        ImGui::PushID(job.id.c_str());
        ImGui::PushStyleColor(ImGuiCol_ChildBg, COL_SURFACE2);
        bool is_active = (job.status == "queued" || job.status == "downloading" || job.status == "converting");
        float row_h = is_active ? 76.0f : (!job.error.empty() ? 72.0f : 52.0f);
        ImGui::BeginChild("##jobrow", ImVec2(0, row_h), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollbar);

        ImVec4 st_col = COL_MUTED;
        if (job.status == "downloading") st_col = COL_ACCENT;
        else if (job.status == "converting") st_col = COL_AMBER;
        else if (job.status == "completed") st_col = COL_GREEN;
        else if (job.status == "failed") st_col = COL_RED;

        ImGui::TextColored(st_col, "[%s]", job.status.c_str());
        ImGui::SameLine();
        ImGui::Text("%s · CH %s %s", job.nvr_name.c_str(), pad2(job.channel).c_str(), job.camera_name.c_str());
        ImGui::SameLine();
        ImGui::TextColored(COL_MUTED, "%s", job.output_filename.c_str());

        // Right-aligned action buttons
        float avail_w = ImGui::GetWindowContentRegionMax().x;
        if (is_active) {
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10.0f, avail_w - 75.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.937f, 0.267f, 0.267f, 0.22f));
            if (ImGui::SmallButton("Cancel")) {
                jobs_.cancel_job(job.id);
                push_toast("Cancelling job...", 0);
            }
            ImGui::PopStyleColor();
        } else if (job.status == "completed") {
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10.0f, avail_w - 185.0f));
            if (ImGui::SmallButton("Show in Folder")) {
                open_in_explorer(fs::path(utf8_to_wide(job.output_path)), true);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove")) {
                jobs_.delete_job(job.id, false);
            }
        } else {
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10.0f, avail_w - 75.0f));
            if (ImGui::SmallButton("Remove")) {
                jobs_.delete_job(job.id, false);
            }
        }

        std::string meta = job.start_time + " -> " + job.end_time + " (" + format_duration(job.duration_sec) + ") · " + job.options.mode;
        if (!job.used_method.empty()) meta += " · via " + job.used_method;
        if (job.status == "completed") {
            meta += " · Final: " + format_bytes(job.output_size_bytes);
            if (!job.output_resolution.empty()) meta += " (" + job.output_resolution + ")";
        }
        ImGui::TextColored(COL_MUTED, "%s", meta.c_str());

        if (is_active) {
            ImGui::ProgressBar(std::clamp(job.progress / 100.0f, 0.0f, 1.0f), ImVec2(-1, 16), job.stage_message.c_str());
        } else if (!job.error.empty()) {
            ImGui::TextColored(COL_RED, "%s", job.error.c_str());
        }

        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

void AppUI::render_live_window() {
    if (!live_cam_.has_value()) {
        live_open_ = false;
        return;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    bool is_fs = host_.is_fullscreen && host_.is_fullscreen();
    bool full_area = live_maximized_ || is_fs;

    // Keyboard shortcuts while live feed is open
    if (!ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            if (is_fs && host_.set_fullscreen) {
                host_.set_fullscreen(false);
            } else {
                close_live_viewer();
                return;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_M)) {
            toggle_live_maximize();
        } else if (ImGui::IsKeyPressed(ImGuiKey_F)) {
            toggle_live_fullscreen();
        } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            step_live_camera(-1);
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            step_live_camera(1);
        }
    }

    // Dim backdrop when floating
    if (!full_area) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(
            vp->WorkPos, ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
            IM_COL32(0, 0, 0, 175));
    }

    if (full_area) {
        ImGui::SetNextWindowPos(vp->WorkPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(vp->WorkSize, ImGuiCond_Always);
    } else {
        ImVec2 win_sz(std::min(1080.0f, vp->WorkSize.x * 0.88f),
                      std::min(720.0f, vp->WorkSize.y * 0.86f));
        ImVec2 win_pos(vp->WorkPos.x + (vp->WorkSize.x - win_sz.x) * 0.5f,
                       vp->WorkPos.y + (vp->WorkSize.y - win_sz.y) * 0.5f);
        ImGui::SetNextWindowPos(win_pos, ImGuiCond_Appearing);
        ImGui::SetNextWindowSize(win_sz, ImGuiCond_Appearing);
    }

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (full_area) flags |= ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, full_area ? 0.0f : 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, COL_SURFACE);

    ImGui::Begin("##LiveFeedWindow", nullptr, flags);

    LiveStats stats = live_player_.get_stats();
    const auto& cam = *live_cam_;

    // Header Bar
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));
    ImGui::BeginChild("##LiveHeader", ImVec2(0, 44.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollbar);

    ImVec4 pill_col = COL_AMBER;
    const char* pill_txt = "CONNECTING";
    if (stats.status == LiveStatus::Streaming) { pill_col = COL_GREEN; pill_txt = "LIVE"; }
    else if (stats.status == LiveStatus::Error) { pill_col = COL_RED; pill_txt = "OFFLINE"; }

    ImGui::TextColored(pill_col, "● %s", pill_txt);
    ImGui::SameLine();
    ImGui::Text("CH %s · %s — %s", pad2(cam.channel).c_str(), cam.nvr_name.c_str(), cam.name.c_str());

    // Header right controls
    float controls_w = 485.0f;
    float hdr_w = ImGui::GetWindowContentRegionMax().x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, hdr_w - controls_w));

    if (ImGui::Button("<##prevcam", ImVec2(26, 0))) step_live_camera(-1);
    ImGui::SameLine(0.0f, 3.0f);
    if (ImGui::Button(">##nextcam", ImVec2(26, 0))) step_live_camera(1);
    ImGui::SameLine();

    const char* modes[] = {"Sub Stream (Fast)", "Main Stream (HD)", "Snapshot Loop"};
    ImGui::SetNextItemWidth(142.0f);
    if (ImGui::Combo("##livemode", &live_mode_idx_, modes, 3)) {
        restart_live_stream();
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) restart_live_stream();
    ImGui::SameLine();
    if (ImGui::Button(live_maximized_ ? "Restore" : "Maximize", ImVec2(76, 0))) {
        toggle_live_maximize();
    }
    ImGui::SameLine();
    if (ImGui::Button(is_fs ? "Exit FS" : "Fullscreen", ImVec2(78, 0))) {
        toggle_live_fullscreen();
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.937f, 0.267f, 0.267f, 0.25f));
    if (ImGui::Button("X##closelive", ImVec2(28, 0))) {
        close_live_viewer();
    }
    ImGui::PopStyleColor();

    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Video Stage
    float footer_h = 30.0f;
    float stage_h = std::max(100.0f, ImGui::GetContentRegionAvail().y - footer_h);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.02f, 0.027f, 0.043f, 1.0f));
    ImGui::BeginChild("##LiveStage", ImVec2(0, stage_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    ImVec2 stage_p0 = ImGui::GetWindowPos();
    ImVec2 stage_sz = ImGui::GetWindowSize();

    if (live_texture_.valid() && stats.status == LiveStatus::Streaming) {
        float img_aspect = static_cast<float>(live_texture_.width()) / static_cast<float>(std::max(1, live_texture_.height()));
        float stage_aspect = stage_sz.x / std::max(1.0f, stage_sz.y);
        float draw_w = stage_sz.x;
        float draw_h = stage_sz.y;
        if (stage_aspect > img_aspect) {
            draw_w = stage_sz.y * img_aspect;
        } else {
            draw_h = stage_sz.x / img_aspect;
        }
        ImVec2 offset((stage_sz.x - draw_w) * 0.5f, (stage_sz.y - draw_h) * 0.5f);
        ImGui::SetCursorPos(offset);
        ImGui::Image(live_texture_.imgui_id(), ImVec2(draw_w, draw_h));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            toggle_live_maximize();
        }
    } else if (stats.status == LiveStatus::Error) {
        ImGui::SetCursorPos(ImVec2(24.0f, stage_sz.y * 0.36f));
        ImGui::TextColored(COL_RED, "Live Feed Unavailable");
        ImGui::SetCursorPosX(24.0f);
        ImGui::TextWrapped("%s", stats.error_message.c_str());
        ImGui::Spacing();
        ImGui::SetCursorPosX(24.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        if (ImGui::Button("Retry Stream")) restart_live_stream();
        ImGui::PopStyleColor();
        if (live_mode_idx_ != 2) {
            ImGui::SameLine();
            if (ImGui::Button("Try Snapshot Loop")) {
                live_mode_idx_ = 2;
                restart_live_stream();
            }
        }
    } else {
        std::string msg = "Connecting to " + cam.name + " (" + stats.source_label + ")...";
        ImVec2 msz = ImGui::CalcTextSize(msg.c_str());
        ImGui::SetCursorPos(ImVec2((stage_sz.x - msz.x) * 0.5f, (stage_sz.y - msz.y) * 0.5f));
        ImGui::TextColored(COL_MUTED, "%s", msg.c_str());
    }
    (void)stage_p0;

    ImGui::EndChild();
    ImGui::PopStyleColor();

    // Footer bar
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 6));
    ImGui::BeginChild("##LiveFooter", ImVec2(0, footer_h), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollbar);
    ImGui::TextColored(COL_MUTED, "Double-click video or M: Maximize · F: Fullscreen · Left/Right: Switch Camera · Esc: Close");
    if (stats.width > 0 && stats.height > 0) {
        char info_buf[128];
        if (stats.fps > 0.1) {
            std::snprintf(info_buf, sizeof(info_buf), "%s · %dx%d · %.1f fps",
                          stats.source_label.c_str(), stats.width, stats.height, stats.fps);
        } else {
            std::snprintf(info_buf, sizeof(info_buf), "%s · %dx%d",
                          stats.source_label.c_str(), stats.width, stats.height);
        }
        float tw = ImGui::CalcTextSize(info_buf).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 16.0f, ImGui::GetWindowContentRegionMax().x - tw));
        ImGui::TextColored(COL_MUTED, "%s", info_buf);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void AppUI::render_settings_modal() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 sz(std::min(980.0f, vp->WorkSize.x * 0.90f), std::min(700.0f, vp->WorkSize.y * 0.88f));
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - sz.x) * 0.5f,
                                   vp->WorkPos.y + (vp->WorkSize.y - sz.y) * 0.5f),
                            ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(sz, ImGuiCond_Appearing);

    if (!ImGui::Begin("NVR Servers & App Settings", &settings_open_, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    float half = (ImGui::GetContentRegionAvail().x - 16.0f) * 0.5f;

    // Left Column: Configured NVRs + Global Settings + FFmpeg
    ImGui::BeginChild("##SettingsLeft", ImVec2(half, 0), ImGuiChildFlags_None);

    ImGui::TextColored(COL_MUTED, "CONFIGURED DAHUA NVRS");
    ImGui::SameLine();
    if (ImGui::SmallButton("+ 32-CH")) {
        edit_nvr_id_.clear();
        copy_str_to_buf(nvr_name_, sizeof(nvr_name_), "NVR-32");
        copy_str_to_buf(nvr_host_, sizeof(nvr_host_), "192.168.1.");
        nvr_channels_ = 32;
        nvr_pass_[0] = '\0';
        nvr_has_saved_pass_ = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+ 64-CH")) {
        edit_nvr_id_.clear();
        copy_str_to_buf(nvr_name_, sizeof(nvr_name_), "NVR-64");
        copy_str_to_buf(nvr_host_, sizeof(nvr_host_), "192.168.1.");
        nvr_channels_ = 64;
        nvr_pass_[0] = '\0';
        nvr_has_saved_pass_ = false;
    }
    ImGui::Spacing();

    if (nvrs_.empty()) {
        ImGui::TextColored(COL_MUTED, "No NVRs added yet. Use the form on the right.");
    } else {
        for (const auto& nvr : nvrs_) {
            ImGui::PushID(nvr.id.c_str());
            ImGui::PushStyleColor(ImGuiCol_ChildBg, COL_SURFACE2);
            ImGui::BeginChild("##nvritem", ImVec2(0, 78.0f), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollbar);
            ImGui::Text("%s   (%s:%d · %d ch)", nvr.name.c_str(), nvr.host.c_str(), nvr.http_port, nvr.channel_count);
            ImGui::TextColored(COL_MUTED, "Method: %s · Base: %d-based · %zu named",
                               nvr.download_method.c_str(), nvr.channel_index_base, nvr.channel_names.size());
            if (ImGui::SmallButton("Test & Probe")) start_probe_nvr(nvr);
            ImGui::SameLine();
            if (ImGui::SmallButton("Sync Names")) start_sync_names({nvr.id});
            ImGui::SameLine();
            if (ImGui::SmallButton("Edit")) {
                edit_nvr_id_ = nvr.id;
                copy_str_to_buf(nvr_name_, sizeof(nvr_name_), nvr.name);
                copy_str_to_buf(nvr_host_, sizeof(nvr_host_), nvr.host);
                nvr_channels_ = nvr.channel_count;
                nvr_http_port_ = nvr.http_port;
                nvr_rtsp_port_ = nvr.rtsp_port;
                nvr_https_idx_ = nvr.use_https ? 1 : 0;
                copy_str_to_buf(nvr_user_, sizeof(nvr_user_), nvr.username);
                nvr_pass_[0] = '\0';
                nvr_has_saved_pass_ = !nvr.password.empty();
                nvr_index_base_idx_ = (nvr.channel_index_base == 0) ? 1 : 0;
                if (nvr.download_method == "http_loadfile") nvr_method_idx_ = 1;
                else if (nvr.download_method == "http_mediafind") nvr_method_idx_ = 2;
                else if (nvr.download_method == "rtsp") nvr_method_idx_ = 3;
                else nvr_method_idx_ = 0;
            }
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.937f, 0.267f, 0.267f, 0.22f));
            if (ImGui::SmallButton("Delete")) {
                store_.delete_nvr(nvr.id);
                reload_channels();
                push_toast("Deleted " + nvr.name, 0);
            }
            ImGui::PopStyleColor();
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    }

    ImGui::Separator();
    ImGui::TextColored(COL_MUTED, "GLOBAL SETTINGS");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 86.0f);
    ImGui::InputText("##expdir", set_exports_dir_, sizeof(set_exports_dir_));
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(78, 0))) {
        auto picked = browse_for_folder(host_.hwnd, "Select Exports Folder");
        if (picked.has_value()) {
            copy_str_to_buf(set_exports_dir_, sizeof(set_exports_dir_), *picked);
        }
    }
    ImGui::InputInt("Max Concurrent Exports", &set_max_jobs_);
    set_max_jobs_ = std::clamp(set_max_jobs_, 1, 4);
    ImGui::InputInt("Snapshot Workers", &set_snap_workers_);
    set_snap_workers_ = std::clamp(set_snap_workers_, 1, 8);
    ImGui::InputInt("Request Timeout (s)", &set_timeout_);
    set_timeout_ = std::clamp(set_timeout_, 3, 60);

    if (ImGui::Button("Save Global Settings")) {
        AppSettings s = store_.get_settings();
        s.exports_dir = set_exports_dir_;
        s.max_concurrent_jobs = set_max_jobs_;
        s.snapshot_workers = set_snap_workers_;
        s.request_timeout = set_timeout_;
        store_.update_settings(s);
        push_toast("Settings saved.", 1);
    }

    ImGui::Separator();
    ImGui::TextColored(COL_MUTED, "FFMPEG & FFPROBE");
    auto ff = jobs_.get_ffmpeg_info();
    if (ff.available) {
        ImGui::TextColored(COL_GREEN, "Installed & Ready");
        ImGui::TextWrapped("%s", ff.ffmpeg_path.c_str());
    } else {
        ImGui::TextColored(COL_RED, "Not found in app bin/ folder or PATH");
    }
    if (ImGui::Button(ff.available ? "Reinstall / Update FFmpeg" : "Download & Install FFmpeg + FFprobe")) {
        start_ffmpeg_install();
    }

    ImGui::EndChild();

    // Right Column: Add / Edit NVR Form + Probe Output
    ImGui::SameLine(0.0f, 16.0f);
    ImGui::BeginChild("##SettingsRight", ImVec2(half, 0), ImGuiChildFlags_Border);

    ImGui::Text("%s", edit_nvr_id_.empty() ? "Add NVR Server" : "Edit NVR Server");
    ImGui::Separator();

    ImGui::InputTextWithHint("NVR Name", "e.g. NVR-32 Main", nvr_name_, sizeof(nvr_name_));
    ImGui::InputTextWithHint("IP / Host", "192.168.1.100", nvr_host_, sizeof(nvr_host_));
    ImGui::InputInt("Channels", &nvr_channels_);
    nvr_channels_ = std::clamp(nvr_channels_, 1, 128);
    ImGui::InputInt("HTTP Port", &nvr_http_port_);
    ImGui::InputInt("RTSP Port", &nvr_rtsp_port_);
    const char* protos[] = {"HTTP", "HTTPS"};
    ImGui::Combo("Protocol", &nvr_https_idx_, protos, 2);
    ImGui::InputText("Username", nvr_user_, sizeof(nvr_user_));
    ImGui::InputTextWithHint("Password",
                             nvr_has_saved_pass_ ? "Leave blank to keep saved password" : "Enter password",
                             nvr_pass_, sizeof(nvr_pass_), ImGuiInputTextFlags_Password);
    const char* dl_methods[] = {"Auto (HTTP -> RTSP)", "HTTP loadfile.cgi", "HTTP mediaFileFind", "RTSP Playback"};
    ImGui::Combo("Download Method", &nvr_method_idx_, dl_methods, 4);
    const char* idx_bases[] = {"1-based (Standard)", "0-based (Legacy)"};
    ImGui::Combo("Channel Index Base", &nvr_index_base_idx_, idx_bases, 2);

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
    if (ImGui::Button("Save NVR", ImVec2(140, 0))) {
        if (std::strlen(nvr_name_) == 0 || std::strlen(nvr_host_) == 0) {
            push_toast("NVR Name and IP/Host are required.", 2);
        } else {
            static const char* mvals[] = {"auto", "http_loadfile", "http_mediafind", "rtsp"};
            NVRConfig cfg;
            cfg.id = edit_nvr_id_;
            cfg.name = nvr_name_;
            cfg.host = nvr_host_;
            cfg.channel_count = nvr_channels_;
            cfg.http_port = nvr_http_port_;
            cfg.rtsp_port = nvr_rtsp_port_;
            cfg.use_https = (nvr_https_idx_ == 1);
            cfg.username = nvr_user_;
            cfg.password = nvr_pass_;
            cfg.download_method = mvals[nvr_method_idx_];
            cfg.channel_index_base = (nvr_index_base_idx_ == 1) ? 0 : 1;

            auto saved = store_.upsert_nvr(cfg);
            if (edit_nvr_id_.empty()) active_nvr_id_ = saved.id;
            edit_nvr_id_.clear();
            nvr_name_[0] = '\0';
            nvr_host_[0] = '\0';
            nvr_pass_[0] = '\0';
            nvr_has_saved_pass_ = false;
            reload_channels();
            push_toast("Saved " + saved.name, 1);
        }
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        edit_nvr_id_.clear();
        nvr_name_[0] = '\0';
        nvr_host_[0] = '\0';
        nvr_channels_ = 32;
        nvr_http_port_ = 80;
        nvr_rtsp_port_ = 554;
        nvr_https_idx_ = 0;
        copy_str_to_buf(nvr_user_, sizeof(nvr_user_), "admin");
        nvr_pass_[0] = '\0';
        nvr_has_saved_pass_ = false;
        nvr_method_idx_ = 0;
        nvr_index_base_idx_ = 0;
    }

    // Probe output box
    {
        std::lock_guard<std::mutex> lk(probe_mutex_);
        if (probe_visible_) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Text("Probe: %s", probe_nvr_name_.c_str());
            if (probe_running_) {
                ImGui::TextColored(COL_AMBER, "Connecting & testing NVR APIs...");
            } else {
                if (probe_result_.auth_ok) {
                    ImGui::TextColored(COL_GREEN, "Connected & Authenticated");
                } else if (probe_result_.reachable) {
                    ImGui::TextColored(COL_AMBER, "Reachable — Auth Issue");
                } else {
                    ImGui::TextColored(COL_RED, "Unreachable");
                }
                for (const auto& note : probe_result_.notes) {
                    ImGui::BulletText("%s", note.c_str());
                }
            }
        }
    }

    ImGui::EndChild();
    ImGui::End();
}

void AppUI::render_ffmpeg_install_modal() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 sz(540.0f, 240.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - sz.x) * 0.5f,
                                   vp->WorkPos.y + (vp->WorkSize.y - sz.y) * 0.5f),
                            ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(sz, ImGuiCond_Appearing);

    if (!ImGui::Begin("FFmpeg & FFprobe Setup", &ffmpeg_modal_open_, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    FfmpegInstallState st;
    {
        std::lock_guard<std::mutex> lk(ff_install_mutex_);
        st = ff_install_state_;
    }

    auto info = jobs_.get_ffmpeg_info();
    if (st.running) {
        ImGui::TextWrapped("%s", st.message.c_str());
        ImGui::Spacing();
        ImGui::ProgressBar(std::clamp(st.progress / 100.0f, 0.0f, 1.0f), ImVec2(-1, 22));
        ImGui::Spacing();
        if (ImGui::Button("Cancel")) {
            ff_install_cancel_.store(true);
        }
    } else {
        if (info.available) {
            ImGui::TextColored(COL_GREEN, "FFmpeg & FFprobe are installed and ready.");
            ImGui::TextWrapped("FFmpeg:  %s", info.ffmpeg_path.c_str());
            ImGui::TextWrapped("FFprobe: %s", info.ffprobe_path.c_str());
            if (!info.version.empty()) {
                ImGui::TextColored(COL_MUTED, "%s", info.version.c_str());
            }
        } else {
            ImGui::TextColored(COL_AMBER, "FFmpeg & FFprobe were not found.");
            ImGui::TextWrapped("Click below to automatically download and install the official Windows FFmpeg essentials package directly into this app's bin\\ folder.");
        }
        if (!st.error.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(COL_RED, "Last error: %s", st.error.c_str());
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, COL_ACCENT);
        if (ImGui::Button(info.available ? "Reinstall FFmpeg into bin\\" : "Download & Install FFmpeg")) {
            start_ffmpeg_install();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Re-scan")) {
            jobs_.set_ffmpeg_info(detect_ffmpeg(store_.paths().exe_dir));
        }
        ImGui::SameLine();
        if (ImGui::Button("Close")) {
            ffmpeg_modal_open_ = false;
        }
    }

    ImGui::End();
}

void AppUI::render_toasts() {
    std::vector<ToastMessage> active;
    {
        std::lock_guard<std::mutex> lk(toast_mutex_);
        auto now = std::chrono::steady_clock::now();
        toasts_.erase(std::remove_if(toasts_.begin(), toasts_.end(), [&](const ToastMessage& t) {
            return std::chrono::duration<double>(now - t.created).count() > 4.2;
        }), toasts_.end());
        active = toasts_;
    }
    if (active.empty()) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float y = vp->WorkPos.y + vp->WorkSize.y - 18.0f;
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    for (auto it = active.rbegin(); it != active.rend(); ++it) {
        ImVec2 tsz = ImGui::CalcTextSize(it->text.c_str(), nullptr, false, 340.0f);
        float bw = std::max(200.0f, tsz.x + 28.0f);
        float bh = tsz.y + 18.0f;
        ImVec2 p0(vp->WorkPos.x + vp->WorkSize.x - bw - 18.0f, y - bh);
        ImVec2 p1(vp->WorkPos.x + vp->WorkSize.x - 18.0f, y);
        dl->AddRectFilled(p0, p1, ImGui::GetColorU32(COL_SURFACE2), 8.0f);
        dl->AddRect(p0, p1, ImGui::GetColorU32(COL_BORDER), 8.0f);
        ImVec4 accent = (it->type == 1) ? COL_GREEN : (it->type == 2 ? COL_RED : COL_ACCENT);
        dl->AddRectFilled(p0, ImVec2(p0.x + 4.0f, p1.y), ImGui::GetColorU32(accent), 4.0f);
        dl->AddText(nullptr, 0.0f, ImVec2(p0.x + 14.0f, p0.y + 9.0f), ImGui::GetColorU32(COL_TEXT),
                    it->text.c_str(), nullptr, 340.0f);
        y -= (bh + 8.0f);
    }
}

} // namespace dfe
