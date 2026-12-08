#pragma once

#include "config.h"
#include "dahua.h"
#include "jobs.h"
#include "live.h"
#include "process_util.h"
#include "texture.h"

#include <d3d11.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dfe {

struct WindowHost {
    void* hwnd = nullptr;
    std::function<void(bool)> set_fullscreen;
    std::function<bool()> is_fullscreen;
};

struct ChannelItem {
    std::string nvr_id;
    std::string nvr_name;
    int channel = 1;
    std::string name;
    bool is_named = false;
    bool has_snapshot = false;
    std::filesystem::path snapshot_path;
    int64_t snapshot_mtime = 0;
    std::string snapshot_updated;
};

struct ToastMessage {
    std::string text;
    int type = 0; // 0=info, 1=ok, 2=err
    std::chrono::steady_clock::time_point created;
};

class AppUI {
public:
    AppUI(ConfigStore& store, JobManager& jobs, WindowHost host);
    ~AppUI();

    void init_graphics(ID3D11Device* device, ID3D11DeviceContext* ctx);
    void apply_theme();
    void render();
    void shutdown();

private:
    void push_toast(const std::string& text, int type = 0);
    void reload_channels();
    void apply_time_preset(int minutes_back);
    void select_camera(const ChannelItem& cam);
    void fetch_single_live_snapshot(const ChannelItem& cam);

    // Live viewer
    void open_live_viewer(const ChannelItem& cam);
    void close_live_viewer();
    void restart_live_stream();
    void step_live_camera(int delta);
    void toggle_live_maximize();
    void toggle_live_fullscreen();

    // Async actions
    void start_sync_names(const std::vector<std::string>& nvr_ids);
    void start_refresh_snapshots();
    void start_check_recordings();
    void start_probe_nvr(const NVRConfig& nvr);
    void start_ffmpeg_install();

    // Render sections
    void render_topbar(float width);
    void render_camera_panel(float width, float height);
    void render_extractor_panel(float width, float height);
    void render_jobs_panel(float width, float height);
    void render_live_window();
    void render_settings_modal();
    void render_ffmpeg_install_modal();
    void render_toasts();

    ConfigStore& store_;
    JobManager& jobs_;
    WindowHost host_;

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ThumbnailCache thumb_cache_;

    // Navigation & camera grid state
    std::vector<NVRConfig> nvrs_;
    std::string active_nvr_id_ = "all";
    std::vector<ChannelItem> channels_;
    std::vector<ChannelItem> filtered_channels_;
    uint64_t last_snap_gen_ = 0;
    char search_buf_[128]{};
    bool hide_inactive_ = false;
    std::optional<ChannelItem> selected_cam_;

    // Single live snapshot refresh (preview card)
    bool auto_live_3s_ = false;
    std::chrono::steady_clock::time_point last_auto_live_tp_{};
    std::atomic<bool> preview_snap_busy_{false};
    std::mutex preview_mutex_;
    std::string preview_meta_text_;

    // Extraction form state
    char start_date_[16]{};
    char start_time_[16]{};
    char end_date_[16]{};
    char end_time_[16]{};
    int export_mode_idx_ = 0; // 0=remux, 1=quality, 2=target_size
    int crf_val_ = 24;
    float target_mb_ = 25.0f;
    int max_height_idx_ = 0;  // 0=Orig, 1=1080, 2=720, 3=480
    int max_fps_idx_ = 0;     // 0=Orig, 1=15, 2=10, 3=5
    int codec_idx_ = 0;       // 0=h264, 1=h265
    int subtype_idx_ = 0;     // 0=Main, 1=Sub
    int dl_method_idx_ = 0;   // 0=Default, 1=auto, 2=http_loadfile, 3=http_mediafind, 4=rtsp
    int preset_idx_ = 0;      // 0=veryfast, 1=fast, 2=medium, 3=ultrafast
    int audio_idx_ = 0;       // 0=keep, 1=strip
    char custom_filename_[128]{};

    // Check recordings async result
    std::mutex rec_check_mutex_;
    bool rec_check_visible_ = false;
    bool rec_check_error_ = false;
    std::string rec_check_text_;

    // Live feed modal state
    bool live_open_ = false;
    bool live_maximized_ = false;
    std::optional<ChannelItem> live_cam_;
    int live_mode_idx_ = 0; // 0=Sub, 1=Main, 2=Snapshot
    LiveStreamPlayer live_player_;
    GpuTexture live_texture_;
    uint64_t live_last_frame_id_ = 0;
    std::vector<uint8_t> live_frame_buf_;

    // Settings / NVR modal state
    bool settings_open_ = false;
    std::string edit_nvr_id_;
    char nvr_name_[128]{};
    char nvr_host_[128]{};
    int nvr_channels_ = 32;
    int nvr_http_port_ = 80;
    int nvr_rtsp_port_ = 554;
    int nvr_https_idx_ = 0;
    char nvr_user_[64] = "admin";
    char nvr_pass_[128]{};
    bool nvr_has_saved_pass_ = false;
    int nvr_method_idx_ = 0;
    int nvr_index_base_idx_ = 0; // 0 -> 1-based, 1 -> 0-based

    // Global settings form
    char set_exports_dir_[512]{};
    int set_max_jobs_ = 2;
    int set_snap_workers_ = 4;
    int set_timeout_ = 12;

    // Probe output
    std::mutex probe_mutex_;
    bool probe_visible_ = false;
    bool probe_running_ = false;
    std::string probe_nvr_name_;
    ProbeResult probe_result_;

    // FFmpeg installer state
    bool ffmpeg_modal_open_ = false;
    std::mutex ff_install_mutex_;
    FfmpegInstallState ff_install_state_;
    std::atomic<bool> ff_install_cancel_{false};

    // Background name sync flag
    std::atomic<bool> sync_busy_{false};

    // Toasts
    std::mutex toast_mutex_;
    std::vector<ToastMessage> toasts_;
};

} // namespace dfe
