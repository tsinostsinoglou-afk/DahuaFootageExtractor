#include "video.h"
#include "config.h"
#include "process_util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace dfe {

namespace {

bool run_ffmpeg_with_progress(const std::vector<std::string>& cmd,
                              double expected_duration,
                              const FfmpegProgressCb& progress_cb,
                              const std::atomic<bool>* cancel_flag,
                              const std::string& stage_label,
                              float pct_start,
                              float pct_end,
                              std::string& err_out) {
    if (cmd.empty()) {
        err_out = "Empty FFmpeg command.";
        return false;
    }

    std::vector<std::string> full_cmd;
    full_cmd.push_back(cmd[0]);
    full_cmd.insert(full_cmd.end(), {"-hide_banner", "-loglevel", "error", "-progress", "pipe:1", "-nostats"});
    full_cmd.insert(full_cmd.end(), cmd.begin() + 1, cmd.end());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_read = nullptr, out_write = nullptr;
    HANDLE err_read = nullptr, err_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &sa, 0)) {
        err_out = "Failed to create stdout pipe.";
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
    std::wstring cmdline = build_windows_cmdline(full_cmd);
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

    std::string stderr_all;
    std::thread err_thread([&]() {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(err_read, buf, sizeof(buf), &n, nullptr) && n > 0) {
            stderr_all.append(buf, n);
        }
    });

    // Cancellation watchdog thread so blocked ReadFile unblocks promptly on cancel
    std::atomic<bool> done{false};
    std::thread cancel_thread([&]() {
        while (!done.load()) {
            if (cancel_flag && cancel_flag->load()) {
                TerminateProcess(pi.hProcess, 1);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
        }
    });

    std::string line_buf;
    char buf[2048];
    DWORD n = 0;
    auto last_emit = std::chrono::steady_clock::now() - std::chrono::seconds(1);

    while (ReadFile(out_read, buf, sizeof(buf), &n, nullptr) && n > 0) {
        if (cancel_flag && cancel_flag->load()) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        line_buf.append(buf, n);
        size_t pos = 0;
        while ((pos = line_buf.find('\n')) != std::string::npos) {
            std::string line = line_buf.substr(0, pos);
            line_buf.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();

            if ((line.rfind("out_time_us=", 0) == 0 || line.rfind("out_time_ms=", 0) == 0) && expected_duration > 0.0) {
                auto eq = line.find('=');
                std::string raw = line.substr(eq + 1);
                try {
                    int64_t val = std::stoll(raw);
                    if (val >= 0) {
                        double cur_sec = static_cast<double>(val) / 1'000'000.0;
                        double ratio = std::clamp(cur_sec / expected_duration, 0.0, 1.0);
                        float pct = pct_start + static_cast<float>(ratio) * (pct_end - pct_start);
                        auto now = std::chrono::steady_clock::now();
                        if (progress_cb && std::chrono::duration<double>(now - last_emit).count() >= 0.30) {
                            char msg[256];
                            std::snprintf(msg, sizeof(msg), "%s (%ds / %ds)",
                                          stage_label.c_str(),
                                          static_cast<int>(cur_sec),
                                          static_cast<int>(expected_duration));
                            progress_cb(pct, msg);
                            last_emit = now;
                        }
                    }
                } catch (...) {}
            } else if (line == "progress=end") {
                if (progress_cb) progress_cb(pct_end, stage_label + " finished");
            }
        }
    }

    WaitForSingleObject(pi.hProcess, 5000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    done.store(true);

    cancel_thread.join();
    err_thread.join();
    CloseHandle(out_read);
    CloseHandle(err_read);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (cancel_flag && cancel_flag->load()) {
        err_out = "Cancelled by user.";
        return false;
    }
    if (exit_code != 0) {
        std::string tail = stderr_all.size() > 600 ? stderr_all.substr(stderr_all.size() - 600) : stderr_all;
        err_out = "FFmpeg failed (exit " + std::to_string(exit_code) + "): " + (tail.empty() ? "unknown error" : tail);
        return false;
    }
    return true;
}

std::string build_vf_filters(const ExportOptions& options) {
    std::vector<std::string> parts;
    if (options.max_height > 0) {
        parts.push_back("scale=-2:'min(" + std::to_string(options.max_height) + ",ih)'");
    }
    if (options.max_fps > 0) {
        parts.push_back("fps=fps=" + std::to_string(options.max_fps));
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += ",";
        out += parts[i];
    }
    return out;
}

std::string fmt_sec(double s) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", s);
    return buf;
}

} // namespace

bool probe_video(const std::string& ffprobe_path,
                 const fs::path& path,
                 VideoProbeInfo& out_info,
                 std::string& err_out) {
    out_info = {};
    if (ffprobe_path.empty()) {
        err_out = "ffprobe.exe not found.";
        return false;
    }

    std::string out, err;
    int rc = run_process_capture({
        ffprobe_path, "-v", "quiet", "-print_format", "json",
        "-show_format", "-show_streams", wide_to_utf8(path.wstring())
    }, out, err, 30000);

    if (rc != 0 || out.empty()) {
        err_out = "ffprobe failed to inspect " + wide_to_utf8(path.filename().wstring());
        return false;
    }

    try {
        json data = json::parse(out);
        if (data.contains("format") && data["format"].is_object()) {
            const auto& fmt = data["format"];
            if (fmt.contains("duration") && fmt["duration"].is_string()) {
                try { out_info.duration_sec = std::stod(fmt["duration"].get<std::string>()); } catch (...) {}
            }
        }
        if (data.contains("streams") && data["streams"].is_array()) {
            for (const auto& st : data["streams"]) {
                std::string ctype = st.value("codec_type", "");
                if (ctype == "video" && out_info.video_codec.empty()) {
                    out_info.video_codec = st.value("codec_name", "");
                    out_info.width = st.value("width", 0);
                    out_info.height = st.value("height", 0);
                    if (out_info.duration_sec <= 0.0 && st.contains("duration") && st["duration"].is_string()) {
                        try { out_info.duration_sec = std::stod(st["duration"].get<std::string>()); } catch (...) {}
                    }
                } else if (ctype == "audio" && !out_info.has_audio) {
                    out_info.has_audio = true;
                    out_info.audio_codec = st.value("codec_name", "");
                }
            }
        }
        std::error_code ec;
        if (fs::exists(path, ec)) {
            out_info.size_bytes = static_cast<int64_t>(fs::file_size(path, ec));
        }
        return true;
    } catch (const std::exception& ex) {
        err_out = std::string("ffprobe JSON parse error: ") + ex.what();
        return false;
    }
}

bool capture_rtsp_playback(const std::string& ffmpeg_path,
                           const std::string& rtsp_url,
                           double duration_sec,
                           const fs::path& output_path,
                           const FfmpegProgressCb& progress_cb,
                           const std::atomic<bool>* cancel_flag,
                           std::string& err_out) {
    if (ffmpeg_path.empty()) {
        err_out = "FFmpeg is not installed.";
        return false;
    }
    std::error_code ec;
    fs::create_directories(output_path.parent_path(), ec);

    double dur = std::max(1.0, duration_sec);
    std::vector<std::string> cmd = {
        ffmpeg_path, "-y",
        "-rtsp_transport", "tcp",
        "-timeout", "15000000",
        "-i", rtsp_url,
        "-t", fmt_sec(dur),
        "-c", "copy",
        wide_to_utf8(output_path.wstring()),
    };

    if (!run_ffmpeg_with_progress(cmd, dur, progress_cb, cancel_flag, "Streaming RTSP playback", 0.0f, 100.0f, err_out)) {
        return false;
    }

    if (!fs::exists(output_path, ec) || fs::file_size(output_path, ec) < 4096) {
        err_out = "RTSP playback returned no video data.";
        return false;
    }
    return true;
}

bool convert_to_mp4(const std::string& ffmpeg_path,
                    const std::string& ffprobe_path,
                    const std::vector<fs::path>& input_paths,
                    const fs::path& output_path,
                    const ExportOptions& options,
                    double expected_duration,
                    double trim_start_sec,
                    double trim_duration_sec,
                    const fs::path& work_dir,
                    const FfmpegProgressCb& progress_cb,
                    const std::atomic<bool>* cancel_flag,
                    VideoProbeInfo& out_probe,
                    std::string& err_out) {
    if (ffmpeg_path.empty()) {
        err_out = "FFmpeg is not installed.";
        return false;
    }
    if (input_paths.empty()) {
        err_out = "No input files provided for conversion.";
        return false;
    }

    std::error_code ec;
    fs::create_directories(output_path.parent_path(), ec);
    fs::path scratch = work_dir.empty() ? output_path.parent_path() : work_dir;

    fs::path concat_file;
    std::vector<std::string> input_args = {"-fflags", "+genpts"};
    if (input_paths.size() == 1) {
        input_args.push_back("-i");
        input_args.push_back(wide_to_utf8(input_paths[0].wstring()));
    } else {
        concat_file = scratch / (L"concat_" + output_path.stem().wstring() + L".txt");
        std::ofstream cf(concat_file, std::ios::binary | std::ios::trunc);
        for (const auto& p : input_paths) {
            std::string s = wide_to_utf8(p.wstring());
            std::replace(s.begin(), s.end(), '\\', '/');
            std::string escaped;
            for (char c : s) {
                if (c == '\'') escaped += "'\\''";
                else escaped.push_back(c);
            }
            cf << "file '" << escaped << "'\n";
        }
        cf.close();
        input_args.insert(input_args.end(), {"-f", "concat", "-safe", "0", "-i", wide_to_utf8(concat_file.wstring())});
    }

    std::vector<std::string> trim_args;
    if (trim_start_sec > 0.5) {
        trim_args.insert(trim_args.end(), {"-ss", fmt_sec(trim_start_sec)});
    }
    if (trim_duration_sec > 0.0) {
        trim_args.insert(trim_args.end(), {"-t", fmt_sec(trim_duration_sec)});
    }

    VideoProbeInfo src_probe{};
    std::string probe_err;
    bool probed = probe_video(ffprobe_path, input_paths[0], src_probe, probe_err);

    double real_duration = expected_duration;
    if (trim_duration_sec > 0.0) {
        real_duration = trim_duration_sec;
    } else if (input_paths.size() == 1 && probed && src_probe.duration_sec > 1.0) {
        real_duration = src_probe.duration_sec;
    }
    real_duration = std::max(1.0, real_duration);

    bool use_audio = options.include_audio && probed && src_probe.has_audio;
    std::vector<std::string> audio_args = use_audio
                                              ? std::vector<std::string>{"-c:a", "aac", "-b:a", "64k", "-ac", "1"}
                                              : std::vector<std::string>{"-an"};

    std::string vcodec_lib = (options.codec == "h265") ? "libx265" : "libx264";
    std::vector<std::string> extra_codec_args = (options.codec == "h265")
                                                    ? std::vector<std::string>{"-tag:v", "hvc1"}
                                                    : std::vector<std::string>{"-pix_fmt", "yuv420p"};
    std::string vf = build_vf_filters(options);
    std::vector<std::string> vf_args;
    if (!vf.empty()) vf_args = {"-vf", vf};

    fs::path passlog_prefix = scratch / (L"passlog_" + output_path.stem().wstring());
    std::string out_utf8 = wide_to_utf8(output_path.wstring());

    auto cleanup_temp = [&]() {
        if (!concat_file.empty()) fs::remove(concat_file, ec);
        std::wstring stem_prefix = L"passlog_" + output_path.stem().wstring();
        for (auto& entry : fs::directory_iterator(scratch, ec)) {
            if (entry.path().filename().wstring().rfind(stem_prefix, 0) == 0) {
                fs::remove(entry.path(), ec);
            }
        }
    };

    bool ok = false;
    if (options.mode == "remux") {
        std::vector<std::string> cmd = {ffmpeg_path, "-y"};
        cmd.insert(cmd.end(), input_args.begin(), input_args.end());
        cmd.insert(cmd.end(), trim_args.begin(), trim_args.end());
        cmd.insert(cmd.end(), {"-map", "0:v:0"});
        if (use_audio) cmd.insert(cmd.end(), {"-map", "0:a:0?"});
        cmd.insert(cmd.end(), {"-c:v", "copy"});
        cmd.insert(cmd.end(), audio_args.begin(), audio_args.end());
        cmd.insert(cmd.end(), {"-movflags", "+faststart", out_utf8});

        ok = run_ffmpeg_with_progress(cmd, real_duration, progress_cb, cancel_flag,
                                      "Remuxing to MP4 (lossless)", 0.0f, 100.0f, err_out);
        if (!ok && !(cancel_flag && cancel_flag->load())) {
            if (progress_cb) progress_cb(5.0f, "Direct remux unsupported; encoding compatible MP4...");
            std::vector<std::string> fb = {ffmpeg_path, "-y"};
            fb.insert(fb.end(), input_args.begin(), input_args.end());
            fb.insert(fb.end(), trim_args.begin(), trim_args.end());
            fb.insert(fb.end(), {"-map", "0:v:0"});
            if (use_audio) fb.insert(fb.end(), {"-map", "0:a:0?"});
            fb.insert(fb.end(), {"-c:v", "libx264", "-crf", "22", "-preset", "veryfast", "-pix_fmt", "yuv420p"});
            fb.insert(fb.end(), audio_args.begin(), audio_args.end());
            fb.insert(fb.end(), {"-movflags", "+faststart", out_utf8});
            ok = run_ffmpeg_with_progress(fb, real_duration, progress_cb, cancel_flag,
                                          "Encoding compatible MP4", 5.0f, 100.0f, err_out);
        }
    } else if (options.mode == "quality") {
        int crf_val = std::clamp(options.crf, 16, 40);
        std::vector<std::string> cmd = {ffmpeg_path, "-y"};
        cmd.insert(cmd.end(), input_args.begin(), input_args.end());
        cmd.insert(cmd.end(), trim_args.begin(), trim_args.end());
        cmd.insert(cmd.end(), {"-map", "0:v:0"});
        if (use_audio) cmd.insert(cmd.end(), {"-map", "0:a:0?"});
        cmd.insert(cmd.end(), {"-c:v", vcodec_lib, "-crf", std::to_string(crf_val), "-preset", options.preset});
        cmd.insert(cmd.end(), extra_codec_args.begin(), extra_codec_args.end());
        cmd.insert(cmd.end(), vf_args.begin(), vf_args.end());
        cmd.insert(cmd.end(), audio_args.begin(), audio_args.end());
        cmd.insert(cmd.end(), {"-movflags", "+faststart", out_utf8});

        ok = run_ffmpeg_with_progress(cmd, real_duration, progress_cb, cancel_flag,
                                      "Encoding MP4 (CRF " + std::to_string(crf_val) + ")", 0.0f, 100.0f, err_out);
    } else if (options.mode == "target_size") {
        double target_mb = std::max(0.5, options.target_mb);
        double total_bits = target_mb * 8.0 * 1024.0 * 1024.0 * 0.94;
        int64_t audio_bps = use_audio ? 64000 : 0;
        int64_t video_bps = std::max<int64_t>(80000, static_cast<int64_t>((total_bits / real_duration) - audio_bps));
        int64_t maxrate_bps = static_cast<int64_t>(video_bps * 1.4);
        int64_t bufsize_bps = video_bps * 2;
        std::string pass_str = wide_to_utf8(passlog_prefix.wstring());

        std::vector<std::string> p1_extra, p2_extra;
        if (options.codec == "h265") {
            p1_extra = {"-x265-params", "pass=1:stats=" + pass_str + ".log"};
            p2_extra = {"-x265-params", "pass=2:stats=" + pass_str + ".log"};
        } else {
            p1_extra = {"-pass", "1", "-passlogfile", pass_str};
            p2_extra = {"-pass", "2", "-passlogfile", pass_str};
        }

        char lbl1[128], lbl2[128];
        std::snprintf(lbl1, sizeof(lbl1), "Target %.1f MB — Pass 1/2 (%lld kbps)", target_mb, video_bps / 1000);
        std::snprintf(lbl2, sizeof(lbl2), "Target %.1f MB — Pass 2/2 (%lld kbps)", target_mb, video_bps / 1000);

        std::vector<std::string> cmd1 = {ffmpeg_path, "-y"};
        cmd1.insert(cmd1.end(), input_args.begin(), input_args.end());
        cmd1.insert(cmd1.end(), trim_args.begin(), trim_args.end());
        cmd1.insert(cmd1.end(), {"-map", "0:v:0", "-c:v", vcodec_lib,
                                 "-b:v", std::to_string(video_bps),
                                 "-maxrate", std::to_string(maxrate_bps),
                                 "-bufsize", std::to_string(bufsize_bps),
                                 "-preset", options.preset});
        cmd1.insert(cmd1.end(), extra_codec_args.begin(), extra_codec_args.end());
        cmd1.insert(cmd1.end(), vf_args.begin(), vf_args.end());
        cmd1.insert(cmd1.end(), p1_extra.begin(), p1_extra.end());
        cmd1.insert(cmd1.end(), {"-an", "-f", "mp4", "NUL"});

        ok = run_ffmpeg_with_progress(cmd1, real_duration, progress_cb, cancel_flag, lbl1, 0.0f, 45.0f, err_out);
        if (ok) {
            std::vector<std::string> cmd2 = {ffmpeg_path, "-y"};
            cmd2.insert(cmd2.end(), input_args.begin(), input_args.end());
            cmd2.insert(cmd2.end(), trim_args.begin(), trim_args.end());
            cmd2.insert(cmd2.end(), {"-map", "0:v:0"});
            if (use_audio) cmd2.insert(cmd2.end(), {"-map", "0:a:0?"});
            cmd2.insert(cmd2.end(), {"-c:v", vcodec_lib,
                                     "-b:v", std::to_string(video_bps),
                                     "-maxrate", std::to_string(maxrate_bps),
                                     "-bufsize", std::to_string(bufsize_bps),
                                     "-preset", options.preset});
            cmd2.insert(cmd2.end(), extra_codec_args.begin(), extra_codec_args.end());
            cmd2.insert(cmd2.end(), vf_args.begin(), vf_args.end());
            cmd2.insert(cmd2.end(), p2_extra.begin(), p2_extra.end());
            cmd2.insert(cmd2.end(), audio_args.begin(), audio_args.end());
            cmd2.insert(cmd2.end(), {"-movflags", "+faststart", out_utf8});
            ok = run_ffmpeg_with_progress(cmd2, real_duration, progress_cb, cancel_flag, lbl2, 45.0f, 100.0f, err_out);
        }
    } else {
        err_out = "Unsupported export mode: " + options.mode;
    }

    cleanup_temp();
    if (!ok) return false;

    std::string out_probe_err;
    if (!probe_video(ffprobe_path, output_path, out_probe, out_probe_err)) {
        out_probe.size_bytes = fs::exists(output_path, ec) ? static_cast<int64_t>(fs::file_size(output_path, ec)) : 0;
        out_probe.duration_sec = real_duration;
    }
    return true;
}

} // namespace dfe
