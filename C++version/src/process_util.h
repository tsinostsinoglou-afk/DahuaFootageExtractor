#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dfe {

struct FfmpegInfo {
    bool available = false;
    std::string ffmpeg_path;
    std::string ffprobe_path;
    std::string version;
};

struct FfmpegInstallState {
    bool running = false;
    bool succeeded = false;
    float progress = 0.0f; // 0..100
    std::string message;
    std::string error;
};

// Ensures all child processes are auto-terminated if the main app exits
void init_process_job_object();
void assign_process_to_job(void* hProcess);

std::wstring build_windows_cmdline(const std::vector<std::string>& args);

// Runs a process hidden (CREATE_NO_WINDOW) and captures stdout + stderr.
// Returns exit code, or -1 if CreateProcess failed.
int run_process_capture(const std::vector<std::string>& args,
                        std::string& stdout_out,
                        std::string& stderr_out,
                        int timeout_ms = 30000);

FfmpegInfo detect_ffmpeg(const std::filesystem::path& exe_dir);

// Downloads official Windows FFmpeg essentials zip and extracts ffmpeg.exe + ffprobe.exe
// into <install_dir>\bin.
bool install_ffmpeg_binaries(const std::filesystem::path& target_bin_dir,
                             const std::function<void(float pct, const std::string& msg)>& progress_cb,
                             const std::atomic<bool>* cancel_flag,
                             std::string& err_out);

} // namespace dfe
