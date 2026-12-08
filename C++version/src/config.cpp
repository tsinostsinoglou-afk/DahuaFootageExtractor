#include "config.h"

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace dfe {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string generate_hex_id(size_t hex_len) {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    static const char* digits = "0123456789abcdef";
    std::uniform_int_distribution<int> dist(0, 15);
    std::string out;
    out.reserve(hex_len);
    for (size_t i = 0; i < hex_len; ++i) {
        out.push_back(digits[dist(rng)]);
    }
    return out;
}

std::string format_bytes(int64_t bytes) {
    if (bytes <= 0) return "0 B";
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double val = static_cast<double>(bytes);
    int idx = 0;
    while (val >= 1024.0 && idx < 4) {
        val /= 1024.0;
        ++idx;
    }
    char buf[64];
    if (idx == 0) {
        std::snprintf(buf, sizeof(buf), "%.0f %s", val, units[idx]);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f %s", val, units[idx]);
    }
    return buf;
}

std::string format_duration(double sec) {
    if (sec <= 0.0) return "0s";
    int64_t s = static_cast<int64_t>(sec + 0.5);
    int64_t h = s / 3600;
    int64_t m = (s % 3600) / 60;
    int64_t rem = s % 60;
    char buf[64];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%lldh %lldm %llds", h, m, rem);
    } else if (m > 0) {
        std::snprintf(buf, sizeof(buf), "%lldm %llds", m, rem);
    } else {
        std::snprintf(buf, sizeof(buf), "%llds", rem);
    }
    return buf;
}

std::string sanitize_filename(const std::string& name) {
    std::string cleaned;
    cleaned.reserve(name.size());
    bool prev_underscore = false;
    for (unsigned char c : name) {
        bool bad = (c < 0x20) || c == '<' || c == '>' || c == ':' || c == '"' ||
                   c == '/' || c == '\\' || c == '|' || c == '?' || c == '*';
        if (bad || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prev_underscore && !cleaned.empty()) {
                cleaned.push_back('_');
                prev_underscore = true;
            }
        } else {
            cleaned.push_back(static_cast<char>(c));
            prev_underscore = (c == '_');
        }
    }
    while (!cleaned.empty() && (cleaned.back() == '_' || cleaned.back() == '.')) {
        cleaned.pop_back();
    }
    while (!cleaned.empty() && (cleaned.front() == '_' || cleaned.front() == '.')) {
        cleaned.erase(cleaned.begin());
    }
    return cleaned.empty() ? "clip" : cleaned;
}

std::string current_timestamp_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_local{};
    localtime_s(&tm_local, &t);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_local);
    return buf;
}

std::string url_encode(const std::string& s, const std::string& safe) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved || safe.find(static_cast<char>(c)) != std::string::npos) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

void open_in_explorer(const fs::path& target, bool select_file) {
    std::error_code ec;
    std::wstring wtarget = target.wstring();
    if (select_file && fs::exists(target, ec)) {
        std::wstring arg = L"/select,\"" + wtarget + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"\"" + wtarget + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    }
}

std::optional<std::string> browse_for_folder(void* owner_hwnd, const std::string& title) {
    IFileDialog* pfd = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd));
    if (FAILED(hr) || !pfd) return std::nullopt;

    DWORD opts = 0;
    pfd->GetOptions(&opts);
    pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    std::wstring wtitle = utf8_to_wide(title);
    pfd->SetTitle(wtitle.c_str());

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(reinterpret_cast<HWND>(owner_hwnd)))) {
        IShellItem* psi = nullptr;
        if (SUCCEEDED(pfd->GetResult(&psi)) && psi) {
            PWSTR pszPath = nullptr;
            if (SUCCEEDED(psi->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                result = wide_to_utf8(pszPath);
                CoTaskMemFree(pszPath);
            }
            psi->Release();
        }
    }
    pfd->Release();
    return result;
}

static bool is_dir_writable(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return false;
    fs::path probe = dir / ".write_test.tmp";
    std::ofstream f(probe, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return false;
    f << "ok";
    f.close();
    fs::remove(probe, ec);
    return true;
}

void ConfigStore::init_paths() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    fs::path exe_path(std::wstring(buf, len));
    paths_.exe_dir = exe_path.parent_path();

    // Portable mode if exe_dir is writable; fallback to %LocalAppData%\DahuaFootageExtractor
    fs::path root = paths_.exe_dir;
    if (!is_dir_writable(root / "data")) {
        PWSTR local_app = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app)) && local_app) {
            root = fs::path(local_app) / L"DahuaFootageExtractor";
            CoTaskMemFree(local_app);
        }
    }

    paths_.data_dir = root / "data";
    paths_.snapshots_dir = paths_.data_dir / "snapshots";
    paths_.temp_dir = root / "temp";
    paths_.default_exports_dir = root / "exports";
    paths_.config_file = paths_.data_dir / "config.json";
    paths_.jobs_file = paths_.data_dir / "jobs.json";

    std::error_code ec;
    fs::create_directories(paths_.data_dir, ec);
    fs::create_directories(paths_.snapshots_dir, ec);
    fs::create_directories(paths_.temp_dir, ec);
    fs::create_directories(paths_.default_exports_dir, ec);
}

ConfigStore::ConfigStore() {
    init_paths();
    settings_.exports_dir = wide_to_utf8(paths_.default_exports_dir.wstring());
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    load_unlocked();
}

void ConfigStore::load_unlocked() {
    std::error_code ec;
    if (!fs::exists(paths_.config_file, ec)) {
        save_unlocked();
        return;
    }
    try {
        std::ifstream f(paths_.config_file);
        json j;
        f >> j;

        if (j.contains("settings") && j["settings"].is_object()) {
            const auto& s = j["settings"];
            settings_.exports_dir = s.value("exports_dir", wide_to_utf8(paths_.default_exports_dir.wstring()));
            settings_.max_concurrent_jobs = std::clamp(s.value("max_concurrent_jobs", 2), 1, 4);
            settings_.snapshot_workers = std::clamp(s.value("snapshot_workers", 4), 1, 8);
            settings_.request_timeout = std::clamp(s.value("request_timeout", 12), 3, 60);
            settings_.hide_inactive = s.value("hide_inactive", false);
        }

        nvrs_.clear();
        if (j.contains("nvrs") && j["nvrs"].is_array()) {
            for (const auto& item : j["nvrs"]) {
                NVRConfig n;
                n.id = item.value("id", generate_hex_id(10));
                n.name = item.value("name", "NVR");
                n.host = item.value("host", "");
                n.http_port = item.value("http_port", 80);
                n.rtsp_port = item.value("rtsp_port", 554);
                n.use_https = item.value("use_https", false);
                n.username = item.value("username", "admin");
                n.password = item.value("password", "");
                n.channel_count = std::clamp(item.value("channel_count", 32), 1, 128);
                n.channel_index_base = item.value("channel_index_base", 1);
                n.download_method = item.value("download_method", "auto");
                n.last_device_info = item.value("last_device_info", "");
                if (item.contains("channel_names") && item["channel_names"].is_object()) {
                    for (auto& [k, v] : item["channel_names"].items()) {
                        try {
                            int ch = std::stoi(k);
                            if (v.is_string()) {
                                n.channel_names[ch] = v.get<std::string>();
                            }
                        } catch (...) {
                        }
                    }
                }
                nvrs_.push_back(std::move(n));
            }
        }
    } catch (...) {
        // Keep defaults on corrupt file
    }
}

void ConfigStore::save_unlocked() const {
    json j;
    j["settings"] = {
        {"exports_dir", settings_.exports_dir},
        {"max_concurrent_jobs", settings_.max_concurrent_jobs},
        {"snapshot_workers", settings_.snapshot_workers},
        {"request_timeout", settings_.request_timeout},
        {"hide_inactive", settings_.hide_inactive},
    };
    json arr = json::array();
    for (const auto& n : nvrs_) {
        json cnames = json::object();
        for (const auto& [ch, cname] : n.channel_names) {
            cnames[std::to_string(ch)] = cname;
        }
        arr.push_back({
            {"id", n.id},
            {"name", n.name},
            {"host", n.host},
            {"http_port", n.http_port},
            {"rtsp_port", n.rtsp_port},
            {"use_https", n.use_https},
            {"username", n.username},
            {"password", n.password},
            {"channel_count", n.channel_count},
            {"channel_index_base", n.channel_index_base},
            {"download_method", n.download_method},
            {"channel_names", cnames},
            {"last_device_info", n.last_device_info},
        });
    }
    j["nvrs"] = arr;

    std::error_code ec;
    fs::create_directories(paths_.data_dir, ec);
    fs::path tmp = paths_.config_file;
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << j.dump(2);
    }
    fs::rename(tmp, paths_.config_file, ec);
    if (ec) {
        fs::copy_file(tmp, paths_.config_file, fs::copy_options::overwrite_existing, ec);
        fs::remove(tmp, ec);
    }
}

AppSettings ConfigStore::get_settings() const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    return settings_;
}

AppSettings ConfigStore::update_settings(const AppSettings& settings) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    settings_ = settings;
    settings_.max_concurrent_jobs = std::clamp(settings_.max_concurrent_jobs, 1, 4);
    settings_.snapshot_workers = std::clamp(settings_.snapshot_workers, 1, 8);
    settings_.request_timeout = std::clamp(settings_.request_timeout, 3, 60);
    if (settings_.exports_dir.empty()) {
        settings_.exports_dir = wide_to_utf8(paths_.default_exports_dir.wstring());
    }
    std::error_code ec;
    fs::create_directories(fs::path(utf8_to_wide(settings_.exports_dir)), ec);
    save_unlocked();
    return settings_;
}

void ConfigStore::set_hide_inactive(bool hide) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    if (settings_.hide_inactive != hide) {
        settings_.hide_inactive = hide;
        save_unlocked();
    }
}

std::vector<NVRConfig> ConfigStore::list_nvrs() const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    return nvrs_;
}

std::optional<NVRConfig> ConfigStore::get_nvr(const std::string& nvr_id) const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    for (const auto& n : nvrs_) {
        if (n.id == nvr_id) return n;
    }
    return std::nullopt;
}

NVRConfig ConfigStore::upsert_nvr(NVRConfig nvr) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    if (nvr.id.empty()) {
        nvr.id = generate_hex_id(10);
    }
    for (auto& existing : nvrs_) {
        if (existing.id == nvr.id) {
            if (nvr.password.empty()) nvr.password = existing.password;
            if (nvr.channel_names.empty() && !existing.channel_names.empty()) {
                nvr.channel_names = existing.channel_names;
            }
            if (nvr.last_device_info.empty() && !existing.last_device_info.empty()) {
                nvr.last_device_info = existing.last_device_info;
            }
            existing = nvr;
            save_unlocked();
            return existing;
        }
    }
    nvrs_.push_back(nvr);
    save_unlocked();
    return nvr;
}

void ConfigStore::update_nvr_channels(const std::string& nvr_id,
                                      const std::map<int, std::string>& names,
                                      const std::optional<std::string>& device_info) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    for (auto& n : nvrs_) {
        if (n.id == nvr_id) {
            n.channel_names = names;
            if (device_info.has_value()) {
                n.last_device_info = *device_info;
            }
            save_unlocked();
            return;
        }
    }
}

bool ConfigStore::delete_nvr(const std::string& nvr_id) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    auto it = std::remove_if(nvrs_.begin(), nvrs_.end(),
                             [&](const NVRConfig& n) { return n.id == nvr_id; });
    if (it != nvrs_.end()) {
        nvrs_.erase(it, nvrs_.end());
        save_unlocked();
        return true;
    }
    return false;
}

fs::path ConfigStore::get_exports_dir() const {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    fs::path p = settings_.exports_dir.empty()
                     ? paths_.default_exports_dir
                     : fs::path(utf8_to_wide(settings_.exports_dir));
    std::error_code ec;
    fs::create_directories(p, ec);
    return p;
}

fs::path ConfigStore::get_snapshot_path(const std::string& nvr_id, int channel_num) const {
    fs::path dir = paths_.snapshots_dir / utf8_to_wide(nvr_id);
    std::error_code ec;
    fs::create_directories(dir, ec);
    wchar_t fname[32];
    std::swprintf(fname, std::size(fname), L"ch_%03d.jpg", channel_num);
    return dir / fname;
}

} // namespace dfe
