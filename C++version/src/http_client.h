#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dfe {

struct HttpResponse {
    int status_code = 0;
    std::string content_type;
    int64_t content_length = -1;
    std::vector<uint8_t> body;
    std::string error;

    std::string text() const {
        return std::string(reinterpret_cast<const char*>(body.data()), body.size());
    }
};

using DownloadProgressCb = std::function<void(int64_t downloaded, int64_t total, double speed_bps)>;

class HttpClient {
public:
    HttpClient(std::string host,
               int port,
               bool use_https,
               std::string username,
               std::string password,
               int timeout_sec = 12);

    HttpResponse get(const std::string& path_and_query, int read_timeout_sec = -1) const;

    // Downloads response body directly to output_path.
    // Returns downloaded byte count, or -1 on error (fills err_out).
    int64_t download_to_file(const std::string& path_and_query,
                             const std::filesystem::path& output_path,
                             int read_timeout_sec,
                             const DownloadProgressCb& progress_cb,
                             const std::atomic<bool>* cancel_flag,
                             bool reject_html_or_error_text,
                             std::string& err_out,
                             int* status_code_out = nullptr) const;

    // General-purpose HTTPS file downloader (for FFmpeg auto-installer, follows redirects)
    static bool download_url_to_file(const std::string& full_url,
                                     const std::filesystem::path& output_path,
                                     const DownloadProgressCb& progress_cb,
                                     const std::atomic<bool>* cancel_flag,
                                     std::string& err_out);

private:
    std::string host_;
    int port_;
    bool use_https_;
    std::string username_;
    std::string password_;
    int timeout_sec_;
};

} // namespace dfe
