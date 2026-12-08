#pragma once

#include "config.h"
#include "process_util.h"
#include "video.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace dfe {

struct ExtractionRequest {
    std::string nvr_id;
    int channel = 1;
    std::string start_time; // "YYYY-MM-DD HH:MM:SS"
    std::string end_time;
    int subtype = 0; // 0=Main, 1=Sub
    std::string download_method; // "" -> use NVR default
    std::string custom_filename;
    ExportOptions options;
};

struct ExtractionJob {
    std::string id;
    std::string nvr_id;
    std::string nvr_name;
    int channel = 1;
    std::string camera_name;
    std::string start_time;
    std::string end_time;
    double duration_sec = 0.0;
    int subtype = 0;
    std::string requested_method = "auto";
    std::string used_method;
    ExportOptions options;
    std::string status = "queued"; // queued, downloading, converting, completed, failed, cancelled
    float progress = 0.0f;
    std::string stage_message = "Queued";
    int64_t downloaded_bytes = 0;
    double download_speed_bps = 0.0;
    std::string output_path;
    std::string output_filename;
    int64_t output_size_bytes = 0;
    double output_duration_sec = 0.0;
    std::string output_resolution;
    std::string error;
    std::string created_at;
    std::string finished_at;
};

struct SnapshotRefreshState {
    std::string nvr_id;
    bool running = false;
    int total = 0;
    int done = 0;
    int succeeded = 0;
    int failed = 0;
};

bool parse_datetime_str(const std::string& raw, std::tm& out_tm);
double diff_datetime_sec(const std::string& start_str, const std::string& end_str);

class JobManager {
public:
    explicit JobManager(ConfigStore& store);
    ~JobManager();

    void set_ffmpeg_info(const FfmpegInfo& info);
    FfmpegInfo get_ffmpeg_info() const;

    std::vector<ExtractionJob> list_jobs() const;
    bool submit_job(const ExtractionRequest& req, ExtractionJob& out_job, std::string& err_out);
    bool cancel_job(const std::string& job_id);
    bool delete_job(const std::string& job_id, bool delete_file = false);

    SnapshotRefreshState start_snapshot_refresh(const NVRConfig& nvr);
    SnapshotRefreshState get_snapshot_state(const std::string& nvr_id) const;
    uint64_t snapshot_generation() const { return snap_generation_.load(); }
    void bump_snapshot_generation() { snap_generation_.fetch_add(1); }

    void shutdown();

private:
    void load_jobs();
    void save_jobs_unlocked() const;
    void worker_loop();
    void run_job(const std::string& job_id, const std::shared_ptr<std::atomic<bool>>& cancel_flag);
    void update_job(const std::string& job_id, const std::function<void(ExtractionJob&)>& mutator, bool persist = false);

    ConfigStore& store_;
    mutable std::recursive_mutex mutex_;
    FfmpegInfo ffmpeg_info_;
    std::vector<ExtractionJob> jobs_;
    std::map<std::string, std::shared_ptr<std::atomic<bool>>> cancel_flags_;
    std::map<std::string, SnapshotRefreshState> snap_states_;
    std::atomic<uint64_t> snap_generation_{1};

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::queue<std::string> pending_queue_;
    std::atomic<bool> shutting_down_{false};
    std::vector<std::thread> workers_;
};

} // namespace dfe
