#pragma once

#include "config.h"
#include "http_client.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dfe {

struct RecordingSegment {
    std::string file_path;
    std::string start_time;
    std::string end_time;
    int64_t length_bytes = 0;
    std::string file_type = "dav";
};

struct ProbeResult {
    bool reachable = false;
    bool auth_ok = false;
    std::map<std::string, std::string> device_info;
    int channel_titles_count = 0;
    bool snapshot_ok = false;
    int snapshot_suggested_base = 1;
    bool media_find_ok = false;
    std::vector<std::string> notes;
    std::map<int, std::string> channel_titles;
};

using DahuaProgressCb = std::function<void(int64_t downloaded, int64_t total, double speed_bps, const std::string& msg)>;

class DahuaClient {
public:
    explicit DahuaClient(NVRConfig nvr, int timeout_sec = 12);

    std::map<std::string, std::string> get_system_info() const;
    std::map<int, std::string> get_channel_titles(std::string& err_out) const;
    bool fetch_snapshot_bytes(int channel_num, std::vector<uint8_t>& out_jpeg, std::string& err_out) const;
    ProbeResult probe() const;

    std::vector<RecordingSegment> find_recordings(int channel_num,
                                                  const std::string& start_str,
                                                  const std::string& end_str,
                                                  std::string& err_out,
                                                  int max_items = 100) const;

    int64_t download_http_loadfile(int channel_num,
                                   const std::string& start_str,
                                   const std::string& end_str,
                                   int subtype,
                                   const std::filesystem::path& output_path,
                                   const DahuaProgressCb& progress_cb,
                                   const std::atomic<bool>* cancel_flag,
                                   std::string& err_out) const;

    int64_t download_segment_file(const RecordingSegment& segment,
                                  const std::filesystem::path& output_path,
                                  const DahuaProgressCb& progress_cb,
                                  const std::atomic<bool>* cancel_flag,
                                  const std::string& segment_label,
                                  std::string& err_out) const;

    std::string build_rtsp_live_url(int channel_num, int subtype = 1) const;
    std::string build_rtsp_playback_url(int channel_num,
                                        const std::string& start_str,
                                        const std::string& end_str,
                                        int subtype = 0) const;

    static std::string format_device_info_summary(const std::map<std::string, std::string>& info);

private:
    int api_channel(int channel_num) const;

    NVRConfig nvr_;
    HttpClient http_;
};

} // namespace dfe
