#include "live.h"
#include "dahua.h"
#include "process_util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <stb_image.h>

namespace dfe {

LiveStreamPlayer::~LiveStreamPlayer() {
    stop();
}

void LiveStreamPlayer::kill_current_process() {
    std::lock_guard<std::mutex> lk(proc_mutex_);
    if (current_proc_handle_) {
        TerminateProcess(reinterpret_cast<HANDLE>(current_proc_handle_), 1);
    }
}

void LiveStreamPlayer::stop() {
    stop_flag_.store(true);
    kill_current_process();
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard<std::mutex> lk(state_mutex_);
        stats_.status = LiveStatus::Idle;
        stats_.fps = 0.0;
    }
}

LiveStats LiveStreamPlayer::get_stats() const {
    std::lock_guard<std::mutex> lk(state_mutex_);
    return stats_;
}

bool LiveStreamPlayer::poll_frame(uint64_t& last_frame_id, int& out_w, int& out_h, std::vector<uint8_t>& out_rgba) {
    std::lock_guard<std::mutex> lk(frame_mutex_);
    if (frame_id_ == last_frame_id || frame_rgba_.empty()) {
        return false;
    }
    last_frame_id = frame_id_;
    out_w = frame_w_;
    out_h = frame_h_;
    out_rgba = frame_rgba_;
    return true;
}

bool LiveStreamPlayer::push_jpeg_frame(const uint8_t* data, size_t size) {
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return false;
    }
    size_t byte_count = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    {
        std::lock_guard<std::mutex> lk(frame_mutex_);
        frame_w_ = w;
        frame_h_ = h;
        frame_rgba_.assign(pixels, pixels + byte_count);
        frame_id_ += 1;
    }
    stbi_image_free(pixels);
    return true;
}

void LiveStreamPlayer::start(const NVRConfig& nvr,
                             int channel,
                             LiveStreamMode mode,
                             const std::string& ffmpeg_path,
                             int timeout_sec) {
    stop();
    stop_flag_.store(false);
    {
        std::lock_guard<std::mutex> lk(state_mutex_);
        stats_ = {};
        stats_.status = LiveStatus::Connecting;
        stats_.source_label = (mode == LiveStreamMode::Main)
                                  ? "Main Stream (HD)"
                                  : (mode == LiveStreamMode::Snapshot ? "Snapshot Loop" : "Sub Stream");
    }
    worker_ = std::thread(&LiveStreamPlayer::worker_main, this, nvr, channel, mode, ffmpeg_path, timeout_sec);
}

void LiveStreamPlayer::worker_main(NVRConfig nvr,
                                   int channel,
                                   LiveStreamMode mode,
                                   std::string ffmpeg_path,
                                   int timeout_sec) {
    if (mode == LiveStreamMode::Sub || mode == LiveStreamMode::Main) {
        int subtype = (mode == LiveStreamMode::Main) ? 0 : 1;
        std::string rtsp_err;
        bool had_frames = run_rtsp_loop(nvr, channel, subtype, ffmpeg_path, rtsp_err);
        if (stop_flag_.load()) return;

        if (!had_frames) {
            // Automatic fallback to HTTP snapshot loop
            {
                std::lock_guard<std::mutex> lk(state_mutex_);
                stats_.status = LiveStatus::Connecting;
                stats_.source_label = "Snapshot Loop (Fallback)";
            }
            run_snapshot_loop(nvr, channel, timeout_sec);
            return;
        }

        // Stream dropped after previously running
        if (!stop_flag_.load()) {
            std::lock_guard<std::mutex> lk(state_mutex_);
            stats_.status = LiveStatus::Error;
            stats_.error_message = rtsp_err.empty() ? "RTSP live stream ended unexpectedly." : rtsp_err;
        }
    } else {
        run_snapshot_loop(nvr, channel, timeout_sec);
    }
}

bool LiveStreamPlayer::run_rtsp_loop(const NVRConfig& nvr,
                                     int channel,
                                     int subtype,
                                     const std::string& ffmpeg_path,
                                     std::string& err_out) {
    if (ffmpeg_path.empty()) {
        err_out = "FFmpeg is not installed.";
        return false;
    }

    DahuaClient client(nvr);
    std::string rtsp_url = client.build_rtsp_live_url(channel, subtype);
    std::string vf = (subtype == 0) ? "fps=15,scale='min(1920,iw)':-2" : "fps=20";
    std::string qscale = (subtype == 0) ? "4" : "5";

    std::vector<std::string> cmd = {
        ffmpeg_path,
        "-hide_banner",
        "-loglevel", "error",
        "-rtsp_transport", "tcp",
        "-timeout", "10000000",
        "-fflags", "nobuffer",
        "-flags", "low_delay",
        "-analyzeduration", "2500000",
        "-probesize", "3000000",
        "-i", rtsp_url,
        "-an",
        "-vf", vf,
        "-pix_fmt", "yuvj420p",
        "-strict", "-1",
        "-c:v", "mjpeg",
        "-q:v", qscale,
        "-f", "image2pipe",
        "pipe:1",
    };

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_read = nullptr, out_write = nullptr;
    HANDLE err_read = nullptr, err_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &sa, 0)) {
        err_out = "Failed to create pipe.";
        return false;
    }
    if (!CreatePipe(&err_read, &err_write, &sa, 0)) {
        CloseHandle(out_read);
        CloseHandle(out_write);
        err_out = "Failed to create stderr pipe.";
        return false;
    }
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out_write;
    si.hStdError = err_write;

    PROCESS_INFORMATION pi{};
    std::wstring cmdline = build_windows_cmdline(cmd);
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    BOOL ok = CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(out_write);
    CloseHandle(err_write);

    if (!ok) {
        CloseHandle(out_read);
        CloseHandle(err_read);
        err_out = "Failed to launch ffmpeg.exe.";
        return false;
    }

    assign_process_to_job(pi.hProcess);
    {
        std::lock_guard<std::mutex> lk(proc_mutex_);
        current_proc_handle_ = pi.hProcess;
        if (stop_flag_.load()) {
            TerminateProcess(pi.hProcess, 1);
        }
    }

    std::string stderr_text;
    std::thread err_thread([&]() {
        char ebuf[2048];
        DWORD n = 0;
        while (ReadFile(err_read, ebuf, sizeof(ebuf), &n, nullptr) && n > 0) {
            if (stderr_text.size() < 4096) stderr_text.append(ebuf, n);
        }
    });

    std::vector<uint8_t> buf;
    buf.reserve(512 * 1024);
    uint8_t chunk[32768];
    DWORD n = 0;
    bool got_any_frame = false;
    int fps_frames = 0;
    auto fps_start = std::chrono::steady_clock::now();

    while (!stop_flag_.load() && ReadFile(out_read, chunk, sizeof(chunk), &n, nullptr) && n > 0) {
        buf.insert(buf.end(), chunk, chunk + n);

        // Extract complete JPEG frames (\xff\xd8 ... \xff\xd9)
        while (!stop_flag_.load()) {
            size_t soi = std::string::npos;
            for (size_t i = 0; i + 1 < buf.size(); ++i) {
                if (buf[i] == 0xFF && buf[i + 1] == 0xD8) {
                    soi = i;
                    break;
                }
            }
            if (soi == std::string::npos) {
                if (buf.size() > 1) buf.erase(buf.begin(), buf.end() - 1);
                break;
            }
            if (soi > 0) buf.erase(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(soi));

            size_t eoi = std::string::npos;
            for (size_t i = 2; i + 1 < buf.size(); ++i) {
                if (buf[i] == 0xFF && buf[i + 1] == 0xD9) {
                    eoi = i + 2;
                    break;
                }
            }
            if (eoi == std::string::npos) {
                if (buf.size() > 8 * 1024 * 1024) buf.clear();
                break;
            }

            if (eoi > 256 && push_jpeg_frame(buf.data(), eoi)) {
                got_any_frame = true;
                fps_frames += 1;
                auto now = std::chrono::steady_clock::now();
                double dt = std::chrono::duration<double>(now - fps_start).count();
                std::lock_guard<std::mutex> lk(state_mutex_);
                stats_.status = LiveStatus::Streaming;
                stats_.width = frame_w_;
                stats_.height = frame_h_;
                if (dt >= 1.0) {
                    stats_.fps = static_cast<double>(fps_frames) / dt;
                    fps_frames = 0;
                    fps_start = now;
                }
            }
            buf.erase(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(eoi));
        }
    }

    {
        std::lock_guard<std::mutex> lk(proc_mutex_);
        current_proc_handle_ = nullptr;
    }
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 2000);
    err_thread.join();
    CloseHandle(out_read);
    CloseHandle(err_read);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (!stderr_text.empty()) {
        if (!nvr.password.empty()) {
            size_t pos = 0;
            while ((pos = stderr_text.find(nvr.password, pos)) != std::string::npos) {
                stderr_text.replace(pos, nvr.password.size(), "***");
                pos += 3;
            }
        }
        err_out = stderr_text.size() > 280 ? stderr_text.substr(stderr_text.size() - 280) : stderr_text;
    }
    return got_any_frame;
}

void LiveStreamPlayer::run_snapshot_loop(const NVRConfig& nvr, int channel, int timeout_sec) {
    DahuaClient client(nvr, std::min(timeout_sec, 8));
    int consecutive_errors = 0;
    std::string last_err;
    int fps_frames = 0;
    auto fps_start = std::chrono::steady_clock::now();

    while (!stop_flag_.load()) {
        auto t0 = std::chrono::steady_clock::now();
        std::vector<uint8_t> jpg;
        std::string err;
        if (client.fetch_snapshot_bytes(channel, jpg, err) && push_jpeg_frame(jpg.data(), jpg.size())) {
            consecutive_errors = 0;
            fps_frames += 1;
            auto now = std::chrono::steady_clock::now();
            double dt = std::chrono::duration<double>(now - fps_start).count();
            std::lock_guard<std::mutex> lk(state_mutex_);
            stats_.status = LiveStatus::Streaming;
            stats_.width = frame_w_;
            stats_.height = frame_h_;
            if (dt >= 1.5) {
                stats_.fps = static_cast<double>(fps_frames) / dt;
                fps_frames = 0;
                fps_start = now;
            }
        } else {
            last_err = err;
            consecutive_errors += 1;
            if (consecutive_errors >= 3) {
                std::lock_guard<std::mutex> lk(state_mutex_);
                stats_.status = LiveStatus::Error;
                stats_.error_message = last_err.empty() ? "Camera offline or snapshot unavailable." : last_err;
                return;
            }
        }

        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        int64_t wait_ms = std::max<int64_t>(50, 350 - elapsed_ms);
        for (int64_t s = 0; s < wait_ms && !stop_flag_.load(); s += 50) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}

} // namespace dfe
