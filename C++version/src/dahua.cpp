#include "dahua.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace dfe {

namespace {

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

bool is_valid_jpeg(const std::vector<uint8_t>& data) {
    return data.size() >= 256 && data[0] == 0xFF && data[1] == 0xD8;
}

// Convert "YYYY-MM-DD HH:MM:SS" -> "YYYY_MM_DD_HH_MM_SS"
std::string to_rtsp_time(const std::string& dt) {
    std::string out;
    out.reserve(dt.size());
    for (char c : dt) {
        if (c == '-' || c == ' ' || c == ':' || c == 'T') {
            out.push_back('_');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace

DahuaClient::DahuaClient(NVRConfig nvr, int timeout_sec)
    : nvr_(std::move(nvr)),
      http_(nvr_.host, nvr_.http_port, nvr_.use_https, nvr_.username, nvr_.password, timeout_sec) {}

int DahuaClient::api_channel(int channel_num) const {
    if (nvr_.channel_index_base == 0) {
        return std::max(0, channel_num - 1);
    }
    return channel_num;
}

std::map<std::string, std::string> DahuaClient::get_system_info() const {
    std::map<std::string, std::string> info;
    static const char* actions[] = {"getDeviceType", "getSystemInfo", "getSoftwareVersion"};
    for (const char* act : actions) {
        auto resp = http_.get(std::string("/cgi-bin/magicBox.cgi?action=") + act);
        if (resp.status_code == 200) {
            for (const auto& line : split_lines(resp.text())) {
                auto pos = line.find('=');
                if (pos != std::string::npos) {
                    info[trim(line.substr(0, pos))] = trim(line.substr(pos + 1));
                }
            }
        }
    }
    return info;
}

std::string DahuaClient::format_device_info_summary(const std::map<std::string, std::string>& info) {
    std::vector<std::string> parts;
    for (const char* k : {"type", "deviceType", "version"}) {
        auto it = info.find(k);
        if (it != info.end() && !it->second.empty()) {
            parts.push_back(it->second);
        }
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += " · ";
        out += parts[i];
    }
    return out;
}

std::map<int, std::string> DahuaClient::get_channel_titles(std::string& err_out) const {
    std::map<int, std::string> titles;
    auto resp = http_.get("/cgi-bin/configManager.cgi?action=getConfig&name=ChannelTitle");
    if (!resp.error.empty()) {
        err_out = resp.error;
        return titles;
    }
    if (resp.status_code == 401) {
        err_out = "Authentication failed (401). Check username and password.";
        return titles;
    }
    if (resp.status_code != 200) {
        err_out = "ChannelTitle request failed with HTTP " + std::to_string(resp.status_code);
        return titles;
    }

    const std::string prefix = "table.ChannelTitle[";
    const std::string suffix = "].Name=";
    for (const auto& raw_line : split_lines(resp.text())) {
        std::string line = trim(raw_line);
        if (line.rfind(prefix, 0) == 0) {
            auto end_idx = line.find(suffix, prefix.size());
            if (end_idx != std::string::npos) {
                try {
                    int idx = std::stoi(line.substr(prefix.size(), end_idx - prefix.size()));
                    std::string name = trim(line.substr(end_idx + suffix.size()));
                    titles[idx + 1] = name;
                } catch (...) {}
            }
        }
    }
    return titles;
}

bool DahuaClient::fetch_snapshot_bytes(int channel_num, std::vector<uint8_t>& out_jpeg, std::string& err_out) const {
    int api_ch = api_channel(channel_num);
    auto resp = http_.get("/cgi-bin/snapshot.cgi?channel=" + std::to_string(api_ch));
    if (!resp.error.empty()) {
        err_out = resp.error;
        return false;
    }
    if (resp.status_code == 401) {
        err_out = "Authentication failed (401).";
        return false;
    }
    if (resp.status_code != 200) {
        err_out = "Snapshot HTTP " + std::to_string(resp.status_code) + " on channel " + std::to_string(channel_num);
        return false;
    }
    if (!is_valid_jpeg(resp.body)) {
        err_out = "Channel " + std::to_string(channel_num) + " did not return a valid JPEG (" +
                  std::to_string(resp.body.size()) + " bytes)";
        return false;
    }
    out_jpeg = std::move(resp.body);
    return true;
}

ProbeResult DahuaClient::probe() const {
    ProbeResult res;
    res.snapshot_suggested_base = nvr_.channel_index_base;

    std::string err;
    auto titles = get_channel_titles(err);
    if (!err.empty()) {
        if (err.find("401") != std::string::npos || err.find("HTTP") != std::string::npos) {
            res.reachable = true;
        }
        res.notes.push_back(err);
        return res;
    }

    res.reachable = true;
    res.auth_ok = true;
    res.channel_titles_count = static_cast<int>(titles.size());
    res.channel_titles = std::move(titles);
    res.notes.push_back("Retrieved " + std::to_string(res.channel_titles_count) + " channel names via ChannelTitle API.");

    res.device_info = get_system_info();

    // Test snapshot on channel 1
    std::vector<uint8_t> jpg;
    std::string snap_err;
    if (fetch_snapshot_bytes(1, jpg, snap_err)) {
        res.snapshot_ok = true;
        res.notes.push_back("Snapshot OK using channel_index_base=" + std::to_string(nvr_.channel_index_base) + ".");
    } else {
        int alt_base = (nvr_.channel_index_base == 1) ? 0 : 1;
        auto alt_resp = http_.get("/cgi-bin/snapshot.cgi?channel=" + std::to_string(alt_base));
        if (alt_resp.status_code == 200 && is_valid_jpeg(alt_resp.body)) {
            res.snapshot_ok = true;
            res.snapshot_suggested_base = alt_base;
            res.notes.push_back("Snapshot succeeded with channel_index_base=" + std::to_string(alt_base) +
                                " (consider switching base to " + std::to_string(alt_base) + ").");
        } else {
            res.notes.push_back("Snapshot test on Channel 1 failed (channel may be offline/unplugged).");
        }
    }

    // Test mediaFileFind
    auto mf = http_.get("/cgi-bin/mediaFileFind.cgi?action=factory.create");
    if (mf.status_code == 200) {
        std::string txt = mf.text();
        auto pos = txt.find("result=");
        if (pos != std::string::npos) {
            std::string rest = txt.substr(pos + 7);
            auto nl = rest.find_first_of("\r\n");
            std::string obj_id = trim(nl == std::string::npos ? rest : rest.substr(0, nl));
            res.media_find_ok = true;
            res.notes.push_back("mediaFileFind.cgi is supported (recording search available).");
            http_.get("/cgi-bin/mediaFileFind.cgi?action=destroy&object=" + obj_id);
        } else {
            res.notes.push_back("mediaFileFind.cgi returned unexpected response.");
        }
    } else {
        res.notes.push_back("mediaFileFind.cgi not supported or returned HTTP " + std::to_string(mf.status_code) + ".");
    }

    return res;
}

std::vector<RecordingSegment> DahuaClient::find_recordings(int channel_num,
                                                           const std::string& start_str,
                                                           const std::string& end_str,
                                                           std::string& err_out,
                                                           int max_items) const {
    std::vector<RecordingSegment> segments;
    auto resp = http_.get("/cgi-bin/mediaFileFind.cgi?action=factory.create");
    if (!resp.error.empty()) {
        err_out = resp.error;
        return segments;
    }
    std::string txt = resp.text();
    auto pos = txt.find("result=");
    if (resp.status_code != 200 || pos == std::string::npos) {
        err_out = "mediaFileFind.cgi factory.create failed (HTTP " + std::to_string(resp.status_code) + ")";
        return segments;
    }
    std::string rest = txt.substr(pos + 7);
    auto nl = rest.find_first_of("\r\n");
    std::string obj_id = trim(nl == std::string::npos ? rest : rest.substr(0, nl));

    auto cleanup = [&]() {
        http_.get("/cgi-bin/mediaFileFind.cgi?action=close&object=" + obj_id);
        http_.get("/cgi-bin/mediaFileFind.cgi?action=destroy&object=" + obj_id);
    };

    int ch_zero = std::max(0, channel_num - 1);
    std::string start_q = url_encode(start_str);
    std::string end_q = url_encode(end_str);

    std::string find_url = "/cgi-bin/mediaFileFind.cgi?action=findFile&object=" + obj_id +
                           "&condition.Channel=" + std::to_string(ch_zero) +
                           "&condition.StartTime=" + start_q +
                           "&condition.EndTime=" + end_q +
                           "&condition.Types[0]=dav";
    auto r_find = http_.get(find_url);
    if (r_find.status_code != 200 || r_find.text().find("OK") == std::string::npos) {
        std::string find_no_type = "/cgi-bin/mediaFileFind.cgi?action=findFile&object=" + obj_id +
                                   "&condition.Channel=" + std::to_string(ch_zero) +
                                   "&condition.StartTime=" + start_q +
                                   "&condition.EndTime=" + end_q;
        r_find = http_.get(find_no_type);
        if (r_find.status_code != 200) {
            err_out = "mediaFileFind findFile failed (HTTP " + std::to_string(r_find.status_code) + ")";
            cleanup();
            return segments;
        }
    }

    int batch_size = std::min(max_items, 64);
    while (static_cast<int>(segments.size()) < max_items) {
        auto r_next = http_.get("/cgi-bin/mediaFileFind.cgi?action=findNextFile&object=" + obj_id +
                                "&count=" + std::to_string(batch_size));
        if (r_next.status_code != 200) break;

        int found_count = 0;
        std::map<int, std::map<std::string, std::string>> items;
        for (const auto& raw_line : split_lines(r_next.text())) {
            std::string line = trim(raw_line);
            if (line.rfind("found=", 0) == 0) {
                try { found_count = std::stoi(line.substr(6)); } catch (...) { found_count = 0; }
            } else if (line.rfind("items[", 0) == 0) {
                auto rb = line.find("].", 6);
                auto eq = line.find('=', rb == std::string::npos ? 0 : rb + 2);
                if (rb != std::string::npos && eq != std::string::npos) {
                    try {
                        int idx = std::stoi(line.substr(6, rb - 6));
                        std::string key = line.substr(rb + 2, eq - (rb + 2));
                        std::string val = line.substr(eq + 1);
                        items[idx][key] = val;
                    } catch (...) {}
                }
            }
        }
        if (found_count <= 0 || items.empty()) break;

        for (const auto& [idx, it] : items) {
            auto fp_it = it.find("FilePath");
            if (fp_it == it.end() || trim(fp_it->second).empty()) continue;
            std::string fpath = trim(fp_it->second);
            std::string ftype = it.count("Type") ? trim(it.at("Type")) : "dav";
            std::string lower_fp = fpath;
            std::transform(lower_fp.begin(), lower_fp.end(), lower_fp.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::string lower_ft = ftype;
            std::transform(lower_ft.begin(), lower_ft.end(), lower_ft.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if ((lower_fp.size() >= 4 && lower_fp.substr(lower_fp.size() - 4) == ".jpg") || lower_ft == "jpg") {
                continue;
            }
            RecordingSegment seg;
            seg.file_path = fpath;
            seg.start_time = it.count("StartTime") ? trim(it.at("StartTime")) : "";
            seg.end_time = it.count("EndTime") ? trim(it.at("EndTime")) : "";
            seg.file_type = ftype.empty() ? "dav" : ftype;
            if (it.count("Length")) {
                try { seg.length_bytes = std::stoll(it.at("Length")); } catch (...) { seg.length_bytes = 0; }
            }
            segments.push_back(std::move(seg));
        }

        if (found_count < batch_size) break;
    }

    cleanup();
    return segments;
}

int64_t DahuaClient::download_http_loadfile(int channel_num,
                                            const std::string& start_str,
                                            const std::string& end_str,
                                            int subtype,
                                            const std::filesystem::path& output_path,
                                            const DahuaProgressCb& progress_cb,
                                            const std::atomic<bool>* cancel_flag,
                                            std::string& err_out) const {
    int api_ch = api_channel(channel_num);
    std::string url = "/cgi-bin/loadfile.cgi?action=startLoad&channel=" + std::to_string(api_ch) +
                      "&startTime=" + url_encode(start_str) +
                      "&endTime=" + url_encode(end_str) +
                      "&subtype=" + std::to_string(subtype);

    auto cb = [&](int64_t dl, int64_t tot, double speed) {
        if (progress_cb) progress_cb(dl, tot, speed, "Downloading via HTTP loadfile.cgi");
    };

    int64_t downloaded = http_.download_to_file(url, output_path, 45, cb, cancel_flag, true, err_out);
    if (downloaded < 0) return -1;
    if (downloaded < 4096) {
        err_out = "loadfile.cgi returned too little data (" + std::to_string(downloaded) +
                  " bytes) — NVR may have no recordings for this window.";
        return -1;
    }
    return downloaded;
}

int64_t DahuaClient::download_segment_file(const RecordingSegment& segment,
                                           const std::filesystem::path& output_path,
                                           const DahuaProgressCb& progress_cb,
                                           const std::atomic<bool>* cancel_flag,
                                           const std::string& segment_label,
                                           std::string& err_out) const {
    std::string clean_path = (!segment.file_path.empty() && segment.file_path[0] == '/')
                                 ? segment.file_path
                                 : "/" + segment.file_path;
    std::string enc = url_encode(clean_path, "/");
    std::vector<std::string> candidates = {
        "/cgi-bin/RPC_Loadfile" + enc,
        "/cgi-bin/loadfile.cgi" + enc,
    };

    std::string last_err = "Unknown error";
    for (const auto& url : candidates) {
        auto cb = [&](int64_t dl, int64_t tot, double speed) {
            int64_t eff_tot = tot > 0 ? tot : segment.length_bytes;
            if (progress_cb) progress_cb(dl, eff_tot, speed, "Downloading " + segment_label);
        };
        std::string err;
        int64_t dl = http_.download_to_file(url, output_path, 45, cb, cancel_flag, true, err);
        if (dl >= 4096) {
            return dl;
        }
        if (cancel_flag && cancel_flag->load()) {
            err_out = "Cancelled by user.";
            return -1;
        }
        last_err = err.empty() ? ("Empty response (" + std::to_string(dl) + " bytes)") : err;
    }

    err_out = "Failed to download segment " + segment.file_path + ": " + last_err;
    return -1;
}

std::string DahuaClient::build_rtsp_live_url(int channel_num, int subtype) const {
    int api_ch = api_channel(channel_num);
    return "rtsp://" + url_encode(nvr_.username) + ":" + url_encode(nvr_.password) + "@" +
           nvr_.host + ":" + std::to_string(nvr_.rtsp_port) +
           "/cam/realmonitor?channel=" + std::to_string(api_ch) + "&subtype=" + std::to_string(subtype);
}

std::string DahuaClient::build_rtsp_playback_url(int channel_num,
                                                 const std::string& start_str,
                                                 const std::string& end_str,
                                                 int subtype) const {
    int api_ch = api_channel(channel_num);
    return "rtsp://" + url_encode(nvr_.username) + ":" + url_encode(nvr_.password) + "@" +
           nvr_.host + ":" + std::to_string(nvr_.rtsp_port) +
           "/cam/playback?channel=" + std::to_string(api_ch) +
           "&starttime=" + to_rtsp_time(start_str) +
           "&endtime=" + to_rtsp_time(end_str) +
           "&subtype=" + std::to_string(subtype);
}

} // namespace dfe
