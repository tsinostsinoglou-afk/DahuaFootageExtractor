#pragma once

#include "config.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dfe {

enum class LiveStreamMode {
    Sub = 0,      // RTSP subtype=1 (fast)
    Main = 1,     // RTSP subtype=0 (HD)
    Snapshot = 2, // HTTP snapshot.cgi loop
};

enum class LiveStatus {
    Idle = 0,
    Connecting,
    Streaming,
    Error,
};

struct LiveStats {
    LiveStatus status = LiveStatus::Idle;
    std::string source_label;
    std::string error_message;
    int width = 0;
    int height = 0;
    double fps = 0.0;
};

class LiveStreamPlayer {
public:
    LiveStreamPlayer() = default;
    ~LiveStreamPlayer();

    void start(const NVRConfig& nvr,
               int channel,
               LiveStreamMode mode,
               const std::string& ffmpeg_path,
               int timeout_sec = 12);

    void stop();

    LiveStats get_stats() const;

    // If a newer decoded RGBA frame is available than last_frame_id, moves/copies it into out_rgba
    // and updates last_frame_id, out_w, out_h. Returns true if updated.
    bool poll_frame(uint64_t& last_frame_id, int& out_w, int& out_h, std::vector<uint8_t>& out_rgba);

private:
    void worker_main(NVRConfig nvr, int channel, LiveStreamMode mode, std::string ffmpeg_path, int timeout_sec);
    bool run_rtsp_loop(const NVRConfig& nvr, int channel, int subtype, const std::string& ffmpeg_path, std::string& err_out);
    void run_snapshot_loop(const NVRConfig& nvr, int channel, int timeout_sec);
    bool push_jpeg_frame(const uint8_t* data, size_t size);
    void kill_current_process();

    std::atomic<bool> stop_flag_{false};
    std::thread worker_;

    mutable std::mutex proc_mutex_;
    void* current_proc_handle_ = nullptr;

    mutable std::mutex state_mutex_;
    LiveStats stats_;

    std::mutex frame_mutex_;
    uint64_t frame_id_ = 0;
    int frame_w_ = 0;
    int frame_h_ = 0;
    std::vector<uint8_t> frame_rgba_;
};

} // namespace dfe
