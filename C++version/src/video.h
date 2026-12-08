#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dfe {

struct ExportOptions {
    std::string mode = "remux";    // remux, quality, target_size
    int crf = 24;                  // 18..34
    double target_mb = 25.0;
    int max_height = 0;            // 0 = original, 1080, 720, 480
    int max_fps = 0;               // 0 = original, 15, 10, 5
    std::string codec = "h264";    // h264, h265
    std::string preset = "veryfast"; // ultrafast, veryfast, fast, medium
    bool include_audio = true;
};

struct VideoProbeInfo {
    double duration_sec = 0.0;
    int width = 0;
    int height = 0;
    std::string video_codec;
    bool has_audio = false;
    std::string audio_codec;
    int64_t size_bytes = 0;
};

using FfmpegProgressCb = std::function<void(float pct, const std::string& stage_msg)>;

bool probe_video(const std::string& ffprobe_path,
                 const std::filesystem::path& path,
                 VideoProbeInfo& out_info,
                 std::string& err_out);

bool capture_rtsp_playback(const std::string& ffmpeg_path,
                           const std::string& rtsp_url,
                           double duration_sec,
                           const std::filesystem::path& output_path,
                           const FfmpegProgressCb& progress_cb,
                           const std::atomic<bool>* cancel_flag,
                           std::string& err_out);

bool convert_to_mp4(const std::string& ffmpeg_path,
                    const std::string& ffprobe_path,
                    const std::vector<std::filesystem::path>& input_paths,
                    const std::filesystem::path& output_path,
                    const ExportOptions& options,
                    double expected_duration,
                    double trim_start_sec,
                    double trim_duration_sec,
                    const std::filesystem::path& work_dir,
                    const FfmpegProgressCb& progress_cb,
                    const std::atomic<bool>* cancel_flag,
                    VideoProbeInfo& out_probe,
                    std::string& err_out);

} // namespace dfe
