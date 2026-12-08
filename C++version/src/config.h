#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dfe {

struct NVRConfig {
    std::string id;
    std::string name;
    std::string host;
    int http_port = 80;
    int rtsp_port = 554;
    bool use_https = false;
    std::string username = "admin";
    std::string password;
    int channel_count = 32;
    int channel_index_base = 1; // 1 = standard Dahua, 0 = legacy
    std::string download_method = "auto"; // auto, http_loadfile, http_mediafind, rtsp
    std::map<int, std::string> channel_names; // 1-based channel -> name
    std::string last_device_info;
};

struct AppSettings {
    std::string exports_dir;
    int max_concurrent_jobs = 2;
    int snapshot_workers = 4;
    int request_timeout = 12;
    bool hide_inactive = false;
};

struct AppPaths {
    std::filesystem::path exe_dir;
    std::filesystem::path data_dir;
    std::filesystem::path snapshots_dir;
    std::filesystem::path temp_dir;
    std::filesystem::path default_exports_dir;
    std::filesystem::path config_file;
    std::filesystem::path jobs_file;
};

// Utility functions
std::wstring utf8_to_wide(const std::string& s);
std::string wide_to_utf8(const std::wstring& ws);
std::string generate_hex_id(size_t hex_len = 10);
std::string format_bytes(int64_t bytes);
std::string format_duration(double sec);
std::string sanitize_filename(const std::string& name);
std::string current_timestamp_str();
std::string url_encode(const std::string& s, const std::string& safe = "");
void open_in_explorer(const std::filesystem::path& target, bool select_file = false);
std::optional<std::string> browse_for_folder(void* owner_hwnd, const std::string& title);

class ConfigStore {
public:
    ConfigStore();

    const AppPaths& paths() const { return paths_; }

    AppSettings get_settings() const;
    AppSettings update_settings(const AppSettings& settings);
    void set_hide_inactive(bool hide);

    std::vector<NVRConfig> list_nvrs() const;
    std::optional<NVRConfig> get_nvr(const std::string& nvr_id) const;
    NVRConfig upsert_nvr(NVRConfig nvr);
    void update_nvr_channels(const std::string& nvr_id,
                             const std::map<int, std::string>& names,
                             const std::optional<std::string>& device_info = std::nullopt);
    bool delete_nvr(const std::string& nvr_id);

    std::filesystem::path get_exports_dir() const;
    std::filesystem::path get_snapshot_path(const std::string& nvr_id, int channel_num) const;

private:
    void init_paths();
    void load_unlocked();
    void save_unlocked() const;

    AppPaths paths_;
    mutable std::recursive_mutex mutex_;
    AppSettings settings_;
    std::vector<NVRConfig> nvrs_;
};

} // namespace dfe
