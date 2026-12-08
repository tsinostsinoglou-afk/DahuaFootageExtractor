#include "jobs.h"
#include "dahua.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace dfe {

namespace {

fs::path unique_output_path(const fs::path& dir, const std::string& stem) {
    std::error_code ec;
    fs::path cand = dir / utf8_to_wide(stem + ".mp4");
    int counter = 2;
    while (fs::exists(cand, ec)) {
        cand = dir / utf8_to_wide(stem + "_" + std::to_string(counter) + ".mp4");
        ++counter;
    }
    return cand;
}

std::string compact_ts_for_filename(const std::string& dt) {
    // "YYYY-MM-DD HH:MM:SS" -> "YYYYMMDD_HHMMSS"
    std::string out;
    for (char c : dt) {
        if (c >= '0' && c <= '9') out.push_back(c);
        else if (c == ' ' || c == 'T') out.push_back('_');
    }
    return out;
}

} // namespace

bool parse_datetime_str(const std::string& raw, std::tm& out_tm) {
    out_tm = {};
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    std::string cleaned = raw;
    std::replace(cleaned.begin(), cleaned.end(), 'T', ' ');
    int n = std::sscanf(cleaned.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s);
    if (n < 5) return false;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) {
        return false;
    }
    out_tm.tm_year = y - 1900;
    out_tm.tm_mon = mo - 1;
    out_tm.tm_mday = d;
    out_tm.tm_hour = h;
    out_tm.tm_min = mi;
    out_tm.tm_sec = s;
    out_tm.tm_isdst = -1;
    return true;
}

double diff_datetime_sec(const std::string& start_str, const std::string& end_str) {
    std::tm t1{}, t2{};
    if (!parse_datetime_str(start_str, t1) || !parse_datetime_str(end_str, t2)) {
        return -1.0;
    }
    std::time_t a = std::mktime(&t1);
    std::time_t b = std::mktime(&t2);
    if (a == -1 || b == -1) return -1.0;
    return std::difftime(b, a);
}

JobManager::JobManager(ConfigStore& store) : store_(store) {
    ffmpeg_info_ = detect_ffmpeg(store_.paths().exe_dir);
    load_jobs();

    int n_workers = std::clamp(store_.get_settings().max_concurrent_jobs, 1, 4);
    for (int i = 0; i < n_workers; ++i) {
        workers_.emplace_back(&JobManager::worker_loop, this);
    }
}

JobManager::~JobManager() {
    shutdown();
}

void JobManager::shutdown() {
    if (shutting_down_.exchange(true)) return;
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        for (auto& [id, flag] : cancel_flags_) {
            if (flag) flag->store(true);
        }
    }
    queue_cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

void JobManager::set_ffmpeg_info(const FfmpegInfo& info) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    ffmpeg_info_ = info;
}

FfmpegInfo JobManager::get_ffmpeg_info() const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    return ffmpeg_info_;
}

void JobManager::load_jobs() {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    std::error_code ec;
    if (!fs::exists(store_.paths().jobs_file, ec)) return;
    try {
        std::ifstream f(store_.paths().jobs_file);
        json arr;
        f >> arr;
        if (!arr.is_array()) return;
        for (const auto& item : arr) {
            ExtractionJob j;
            j.id = item.value("id", generate_hex_id(12));
            j.nvr_id = item.value("nvr_id", "");
            j.nvr_name = item.value("nvr_name", "");
            j.channel = item.value("channel", 1);
            j.camera_name = item.value("camera_name", "");
            j.start_time = item.value("start_time", "");
            j.end_time = item.value("end_time", "");
            j.duration_sec = item.value("duration_sec", 0.0);
            j.subtype = item.value("subtype", 0);
            j.requested_method = item.value("requested_method", "auto");
            j.used_method = item.value("used_method", "");
            j.status = item.value("status", "failed");
            if (j.status == "queued" || j.status == "downloading" || j.status == "converting") {
                j.status = "failed";
                j.error = "Interrupted when application closed.";
            }
            j.progress = item.value("progress", 0.0f);
            j.stage_message = item.value("stage_message", "");
            j.output_path = item.value("output_path", "");
            j.output_filename = item.value("output_filename", "");
            j.output_size_bytes = item.value("output_size_bytes", static_cast<int64_t>(0));
            j.output_duration_sec = item.value("output_duration_sec", 0.0);
            j.output_resolution = item.value("output_resolution", "");
            j.error = item.value("error", j.error);
            j.created_at = item.value("created_at", "");
            j.finished_at = item.value("finished_at", "");
            if (item.contains("options") && item["options"].is_object()) {
                const auto& o = item["options"];
                j.options.mode = o.value("mode", "remux");
                j.options.crf = o.value("crf", 24);
                j.options.target_mb = o.value("target_mb", 25.0);
                j.options.max_height = o.value("max_height", 0);
                j.options.max_fps = o.value("max_fps", 0);
                j.options.codec = o.value("codec", "h264");
                j.options.preset = o.value("preset", "veryfast");
                j.options.include_audio = o.value("include_audio", true);
            }
            jobs_.push_back(std::move(j));
        }
    } catch (...) {}
}

void JobManager::save_jobs_unlocked() const {
    json arr = json::array();
    size_t count = std::min<size_t>(jobs_.size(), 100);
    for (size_t i = 0; i < count; ++i) {
        const auto& j = jobs_[i];
        arr.push_back({
            {"id", j.id},
            {"nvr_id", j.nvr_id},
            {"nvr_name", j.nvr_name},
            {"channel", j.channel},
            {"camera_name", j.camera_name},
            {"start_time", j.start_time},
            {"end_time", j.end_time},
            {"duration_sec", j.duration_sec},
            {"subtype", j.subtype},
            {"requested_method", j.requested_method},
            {"used_method", j.used_method},
            {"status", j.status},
            {"progress", j.progress},
            {"stage_message", j.stage_message},
            {"output_path", j.output_path},
            {"output_filename", j.output_filename},
            {"output_size_bytes", j.output_size_bytes},
            {"output_duration_sec", j.output_duration_sec},
            {"output_resolution", j.output_resolution},
            {"error", j.error},
            {"created_at", j.created_at},
            {"finished_at", j.finished_at},
            {"options", {
                {"mode", j.options.mode},
                {"crf", j.options.crf},
                {"target_mb", j.options.target_mb},
                {"max_height", j.options.max_height},
                {"max_fps", j.options.max_fps},
                {"codec", j.options.codec},
                {"preset", j.options.preset},
                {"include_audio", j.options.include_audio},
            }},
        });
    }

    std::error_code ec;
    fs::path tmp = store_.paths().jobs_file;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << arr.dump(2);
    }
    fs::rename(tmp, store_.paths().jobs_file, ec);
    if (ec) {
        fs::copy_file(tmp, store_.paths().jobs_file, fs::copy_options::overwrite_existing, ec);
        fs::remove(tmp, ec);
    }
}

std::vector<ExtractionJob> JobManager::list_jobs() const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    return jobs_;
}

bool JobManager::submit_job(const ExtractionRequest& req, ExtractionJob& out_job, std::string& err_out) {
    auto nvr_opt = store_.get_nvr(req.nvr_id);
    if (!nvr_opt) {
        err_out = "NVR not found.";
        return false;
    }
    const NVRConfig& nvr = *nvr_opt;

    double dur = diff_datetime_sec(req.start_time, req.end_time);
    if (dur <= 0.0) {
        err_out = "End time must be after start time (use YYYY-MM-DD HH:MM:SS).";
        return false;
    }
    if (dur > 24.0 * 3600.0) {
        err_out = "Maximum single extraction window is 24 hours.";
        return false;
    }

    auto ff = get_ffmpeg_info();
    if (!ff.available) {
        err_out = "FFmpeg is not installed. Click 'Install FFmpeg' in the top bar first.";
        return false;
    }

    std::string cam_name = "Camera " + std::to_string(req.channel);
    auto it = nvr.channel_names.find(req.channel);
    if (it != nvr.channel_names.end() && !it->second.empty()) {
        cam_name = it->second;
    }

    std::string stem;
    if (!req.custom_filename.empty()) {
        std::string cf = req.custom_filename;
        if (cf.size() > 4) {
            std::string tail = cf.substr(cf.size() - 4);
            std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (tail == ".mp4") cf.resize(cf.size() - 4);
        }
        stem = sanitize_filename(cf);
    } else {
        char ch_buf[16];
        std::snprintf(ch_buf, sizeof(ch_buf), "CH%02d", req.channel);
        stem = sanitize_filename(nvr.name + "_" + ch_buf + "_" + cam_name + "_" +
                                 compact_ts_for_filename(req.start_time) + "_to_" +
                                 compact_ts_for_filename(req.end_time));
    }

    fs::path out_path = unique_output_path(store_.get_exports_dir(), stem);

    ExtractionJob job;
    job.id = generate_hex_id(12);
    job.nvr_id = nvr.id;
    job.nvr_name = nvr.name;
    job.channel = req.channel;
    job.camera_name = cam_name;
    job.start_time = req.start_time;
    job.end_time = req.end_time;
    job.duration_sec = dur;
    job.subtype = req.subtype;
    job.requested_method = req.download_method.empty() ? nvr.download_method : req.download_method;
    job.options = req.options;
    job.status = "queued";
    job.progress = 0.0f;
    job.stage_message = "Queued";
    job.output_path = wide_to_utf8(out_path.wstring());
    job.output_filename = wide_to_utf8(out_path.filename().wstring());
    job.created_at = current_timestamp_str();

    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        jobs_.insert(jobs_.begin(), job);
        cancel_flags_[job.id] = std::make_shared<std::atomic<bool>>(false);
        save_jobs_unlocked();
    }
    {
        std::lock_guard<std::mutex> qlk(queue_mutex_);
        pending_queue_.push(job.id);
    }
    queue_cv_.notify_one();

    out_job = job;
    return true;
}

bool JobManager::cancel_job(const std::string& job_id) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    auto it = cancel_flags_.find(job_id);
    if (it != cancel_flags_.end() && it->second) {
        it->second->store(true);
    }
    for (auto& j : jobs_) {
        if (j.id == job_id) {
            if (j.status == "queued") {
                j.status = "cancelled";
                j.stage_message = "Cancelled";
                j.finished_at = current_timestamp_str();
                save_jobs_unlocked();
            }
            return true;
        }
    }
    return false;
}

bool JobManager::delete_job(const std::string& job_id, bool delete_file) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    auto it = cancel_flags_.find(job_id);
    if (it != cancel_flags_.end() && it->second) {
        it->second->store(true);
    }
    for (auto jit = jobs_.begin(); jit != jobs_.end(); ++jit) {
        if (jit->id == job_id) {
            if (delete_file && !jit->output_path.empty()) {
                std::error_code ec;
                fs::remove(fs::path(utf8_to_wide(jit->output_path)), ec);
            }
            jobs_.erase(jit);
            cancel_flags_.erase(job_id);
            save_jobs_unlocked();
            return true;
        }
    }
    return false;
}

void JobManager::update_job(const std::string& job_id,
                            const std::function<void(ExtractionJob&)>& mutator,
                            bool persist) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    for (auto& j : jobs_) {
        if (j.id == job_id) {
            mutator(j);
            if (persist) save_jobs_unlocked();
            return;
        }
    }
}

void JobManager::worker_loop() {
    while (true) {
        std::string job_id;
        {
            std::unique_lock<std::mutex> lk(queue_mutex_);
            queue_cv_.wait(lk, [&]() { return shutting_down_.load() || !pending_queue_.empty(); });
            if (shutting_down_.load()) return;
            job_id = std::move(pending_queue_.front());
            pending_queue_.pop();
        }

        std::shared_ptr<std::atomic<bool>> cancel_flag;
        {
            std::lock_guard<std::recursive_mutex> lk(mutex_);
            auto it = cancel_flags_.find(job_id);
            cancel_flag = (it != cancel_flags_.end()) ? it->second : std::make_shared<std::atomic<bool>>(false);
        }
        run_job(job_id, cancel_flag);
    }
}

void JobManager::run_job(const std::string& job_id, const std::shared_ptr<std::atomic<bool>>& cancel_flag) {
    ExtractionJob job;
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        auto it = std::find_if(jobs_.begin(), jobs_.end(), [&](const ExtractionJob& x) { return x.id == job_id; });
        if (it == jobs_.end() || it->status == "cancelled") return;
        job = *it;
    }

    auto nvr_opt = store_.get_nvr(job.nvr_id);
    if (!nvr_opt) {
        update_job(job_id, [](ExtractionJob& j) {
            j.status = "failed";
            j.error = "NVR no longer exists.";
            j.finished_at = current_timestamp_str();
        }, true);
        return;
    }

    fs::path work_dir = store_.paths().temp_dir / utf8_to_wide(job_id);
    std::error_code ec;
    fs::create_directories(work_dir, ec);
    fs::path out_path = fs::path(utf8_to_wide(job.output_path));
    FfmpegInfo ff = get_ffmpeg_info();
    DahuaClient client(*nvr_opt, store_.get_settings().request_timeout);

    std::vector<std::string> methods;
    if (job.requested_method == "auto") {
        methods = {"http_loadfile", "http_mediafind", "rtsp"};
    } else {
        methods = {job.requested_method};
    }

    std::vector<fs::path> input_files;
    std::string used_method;
    double trim_start = 0.0;
    double trim_dur = 0.0;
    std::vector<std::string> errors;

    for (const auto& m : methods) {
        if (cancel_flag->load()) break;

        if (m == "http_loadfile") {
            update_job(job_id, [](ExtractionJob& j) {
                j.status = "downloading";
                j.progress = 5.0f;
                j.stage_message = "Requesting footage via HTTP loadfile.cgi...";
            });
            fs::path raw_dav = work_dir / L"raw_loadfile.dav";
            std::string err;
            auto cb = [&](int64_t dl, int64_t tot, double speed, const std::string& msg) {
                float pct = (tot > 0)
                                ? 5.0f + std::min(1.0f, static_cast<float>(dl) / static_cast<float>(tot)) * 45.0f
                                : std::min(45.0f, 8.0f + static_cast<float>(dl) / (1024.0f * 1024.0f) * 0.4f);
                update_job(job_id, [&](ExtractionJob& j) {
                    j.progress = pct;
                    j.downloaded_bytes = dl;
                    j.download_speed_bps = speed;
                    j.stage_message = msg + " (" + format_bytes(dl) + ", " + format_bytes(static_cast<int64_t>(speed)) + "/s)";
                });
            };
            int64_t dl = client.download_http_loadfile(job.channel, job.start_time, job.end_time,
                                                       job.subtype, raw_dav, cb, cancel_flag.get(), err);
            if (dl >= 4096) {
                input_files = {raw_dav};
                used_method = "http_loadfile";
                trim_start = 0.0;
                trim_dur = job.duration_sec;
                break;
            }
            fs::remove(raw_dav, ec);
            if (!cancel_flag->load()) errors.push_back("HTTP loadfile.cgi: " + err);

        } else if (m == "http_mediafind") {
            update_job(job_id, [](ExtractionJob& j) {
                j.status = "downloading";
                j.progress = 5.0f;
                j.stage_message = "Searching recordings via mediaFileFind.cgi...";
            });
            std::string err;
            auto segments = client.find_recordings(job.channel, job.start_time, job.end_time, err);
            if (segments.empty()) {
                errors.push_back("HTTP mediaFileFind: " + (err.empty() ? "No recorded segments found." : err));
                continue;
            }

            int64_t total_all = 0;
            for (const auto& s : segments) total_all += s.length_bytes;
            int64_t cum_bytes = 0;
            bool all_ok = true;
            std::vector<fs::path> seg_paths;

            for (size_t i = 0; i < segments.size(); ++i) {
                if (cancel_flag->load()) { all_ok = false; break; }
                wchar_t sname[32];
                std::swprintf(sname, std::size(sname), L"seg_%03zu.dav", i + 1);
                fs::path sp = work_dir / sname;
                std::string label = "segment " + std::to_string(i + 1) + "/" + std::to_string(segments.size());
                int64_t base_dl = cum_bytes;
                auto cb = [&](int64_t dl, int64_t, double speed, const std::string& msg) {
                    int64_t cur_tot = base_dl + dl;
                    float pct = (total_all > 0)
                                    ? 8.0f + std::min(1.0f, static_cast<float>(cur_tot) / static_cast<float>(total_all)) * 42.0f
                                    : 8.0f + (static_cast<float>(i + 1) / static_cast<float>(segments.size())) * 40.0f;
                    update_job(job_id, [&](ExtractionJob& j) {
                        j.progress = pct;
                        j.downloaded_bytes = cur_tot;
                        j.download_speed_bps = speed;
                        j.stage_message = msg + " (" + format_bytes(cur_tot) + ", " + format_bytes(static_cast<int64_t>(speed)) + "/s)";
                    });
                };
                std::string seg_err;
                int64_t seg_dl = client.download_segment_file(segments[i], sp, cb, cancel_flag.get(), label, seg_err);
                if (seg_dl < 4096) {
                    all_ok = false;
                    if (!cancel_flag->load()) errors.push_back("HTTP mediaFileFind: " + seg_err);
                    break;
                }
                cum_bytes += seg_dl;
                seg_paths.push_back(sp);
            }

            if (all_ok && !seg_paths.empty()) {
                input_files = std::move(seg_paths);
                used_method = "http_mediafind";
                double offset = diff_datetime_sec(segments[0].start_time, job.start_time);
                trim_start = (offset > 0.5) ? offset : 0.0;
                trim_dur = job.duration_sec;
                break;
            }
            for (const auto& p : seg_paths) fs::remove(p, ec);

        } else if (m == "rtsp") {
            update_job(job_id, [](ExtractionJob& j) {
                j.status = "downloading";
                j.progress = 5.0f;
                j.stage_message = "Connecting to RTSP playback stream...";
            });
            std::string rtsp_url = client.build_rtsp_playback_url(job.channel, job.start_time, job.end_time, job.subtype);
            fs::path raw_mkv = work_dir / L"raw_rtsp.mkv";
            std::string err;
            auto cb = [&](float pct, const std::string& msg) {
                std::error_code fec;
                int64_t fsz = fs::exists(raw_mkv, fec) ? static_cast<int64_t>(fs::file_size(raw_mkv, fec)) : 0;
                update_job(job_id, [&](ExtractionJob& j) {
                    j.progress = 5.0f + pct * 0.45f;
                    j.downloaded_bytes = fsz;
                    j.stage_message = msg;
                });
            };
            if (capture_rtsp_playback(ff.ffmpeg_path, rtsp_url, job.duration_sec, raw_mkv, cb, cancel_flag.get(), err)) {
                input_files = {raw_mkv};
                used_method = "rtsp";
                trim_start = 0.0;
                trim_dur = 0.0;
                break;
            }
            fs::remove(raw_mkv, ec);
            if (!cancel_flag->load()) errors.push_back("RTSP playback: " + err);
        }
    }

    if (cancel_flag->load()) {
        fs::remove_all(work_dir, ec);
        update_job(job_id, [](ExtractionJob& j) {
            j.status = "cancelled";
            j.stage_message = "Cancelled by user";
            j.finished_at = current_timestamp_str();
        }, true);
        return;
    }

    if (input_files.empty()) {
        fs::remove_all(work_dir, ec);
        std::string combined = "All download methods failed";
        for (size_t i = 0; i < errors.size(); ++i) {
            combined += (i == 0 ? " — " : " | ") + errors[i];
        }
        update_job(job_id, [&](ExtractionJob& j) {
            j.status = "failed";
            j.error = combined;
            j.stage_message = "Failed";
            j.finished_at = current_timestamp_str();
        }, true);
        return;
    }

    update_job(job_id, [&](ExtractionJob& j) {
        j.used_method = used_method;
        j.status = "converting";
        j.progress = 52.0f;
        j.stage_message = "Converting footage to MP4...";
    });

    VideoProbeInfo out_probe{};
    std::string conv_err;
    auto conv_cb = [&](float pct, const std::string& msg) {
        update_job(job_id, [&](ExtractionJob& j) {
            j.progress = std::min(99.0f, 52.0f + pct * 0.47f);
            j.stage_message = msg;
        });
    };

    bool conv_ok = convert_to_mp4(ff.ffmpeg_path, ff.ffprobe_path, input_files, out_path,
                                  job.options, job.duration_sec, trim_start, trim_dur,
                                  work_dir, conv_cb, cancel_flag.get(), out_probe, conv_err);

    fs::remove_all(work_dir, ec);

    if (cancel_flag->load()) {
        fs::remove(out_path, ec);
        update_job(job_id, [](ExtractionJob& j) {
            j.status = "cancelled";
            j.stage_message = "Cancelled by user";
            j.finished_at = current_timestamp_str();
        }, true);
    } else if (!conv_ok) {
        fs::remove(out_path, ec);
        update_job(job_id, [&](ExtractionJob& j) {
            j.status = "failed";
            j.error = conv_err;
            j.stage_message = "Conversion failed";
            j.finished_at = current_timestamp_str();
        }, true);
    } else {
        std::string res_str;
        if (out_probe.width > 0 && out_probe.height > 0) {
            res_str = std::to_string(out_probe.width) + "x" + std::to_string(out_probe.height);
        }
        update_job(job_id, [&](ExtractionJob& j) {
            j.status = "completed";
            j.progress = 100.0f;
            j.stage_message = "Completed";
            j.output_size_bytes = out_probe.size_bytes;
            j.output_duration_sec = out_probe.duration_sec;
            j.output_resolution = res_str;
            j.finished_at = current_timestamp_str();
        }, true);
    }
}

SnapshotRefreshState JobManager::start_snapshot_refresh(const NVRConfig& nvr) {
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        auto& st = snap_states_[nvr.id];
        if (st.running) return st;
        st.nvr_id = nvr.id;
        st.running = true;
        st.total = nvr.channel_count;
        st.done = 0;
        st.succeeded = 0;
        st.failed = 0;
    }

    int worker_count = std::clamp(store_.get_settings().snapshot_workers, 1, 8);
    int timeout_sec = store_.get_settings().request_timeout;

    std::thread([this, nvr, worker_count, timeout_sec]() {
        std::atomic<int> next_ch{1};
        std::vector<std::thread> pool;
        int n_threads = std::min(worker_count, std::max(1, nvr.channel_count));
        for (int i = 0; i < n_threads; ++i) {
            pool.emplace_back([&]() {
                DahuaClient client(nvr, std::min(timeout_sec, 8));
                while (!shutting_down_.load()) {
                    int ch = next_ch.fetch_add(1);
                    if (ch > nvr.channel_count) break;
                    std::vector<uint8_t> jpg;
                    std::string err;
                    bool ok = client.fetch_snapshot_bytes(ch, jpg, err);
                    if (ok) {
                        fs::path dest = store_.get_snapshot_path(nvr.id, ch);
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
                        snap_generation_.fetch_add(1);
                    }
                    std::lock_guard<std::recursive_mutex> lk(mutex_);
                    auto& st = snap_states_[nvr.id];
                    st.done += 1;
                    if (ok) st.succeeded += 1;
                    else st.failed += 1;
                }
            });
        }
        for (auto& t : pool) t.join();

        std::lock_guard<std::recursive_mutex> lk(mutex_);
        snap_states_[nvr.id].running = false;
        snap_generation_.fetch_add(1);
    }).detach();

    return get_snapshot_state(nvr.id);
}

SnapshotRefreshState JobManager::get_snapshot_state(const std::string& nvr_id) const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    auto it = snap_states_.find(nvr_id);
    if (it != snap_states_.end()) return it->second;
    SnapshotRefreshState empty;
    empty.nvr_id = nvr_id;
    return empty;
}

} // namespace dfe
