#include "http_client.h"
#include "config.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace dfe {

namespace {

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
    explicit operator bool() const { return h != nullptr; }
};

std::string format_win32_err(DWORD err) {
    if (err == ERROR_WINHTTP_TIMEOUT) return "Connection timed out";
    if (err == ERROR_WINHTTP_CANNOT_CONNECT) return "Cannot connect to host";
    if (err == ERROR_WINHTTP_NAME_NOT_RESOLVED) return "Host name could not be resolved";
    if (err == ERROR_WINHTTP_CONNECTION_ERROR) return "Connection reset or aborted";
    wchar_t* msg = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD n = FormatMessageW(flags, nullptr, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::string out;
    if (n > 0 && msg) {
        out = wide_to_utf8(std::wstring(msg, n));
        LocalFree(msg);
        while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) {
            out.pop_back();
        }
    } else {
        out = "WinHTTP error " + std::to_string(err);
    }
    return out;
}

std::string query_header_string(HINTERNET hRequest, DWORD info_level) {
    DWORD size = 0;
    WinHttpQueryHeaders(hRequest, info_level, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
    if (size == 0) return {};
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(hRequest, info_level, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return wide_to_utf8(buf);
}

DWORD pick_auth_scheme(DWORD supported) {
    if (supported & WINHTTP_AUTH_SCHEME_DIGEST) return WINHTTP_AUTH_SCHEME_DIGEST;
    if (supported & WINHTTP_AUTH_SCHEME_BASIC) return WINHTTP_AUTH_SCHEME_BASIC;
    if (supported & WINHTTP_AUTH_SCHEME_NTLM) return WINHTTP_AUTH_SCHEME_NTLM;
    if (supported & WINHTTP_AUTH_SCHEME_NEGOTIATE) return WINHTTP_AUTH_SCHEME_NEGOTIATE;
    return 0;
}

bool send_with_auth(HINTERNET hRequest,
                    const std::wstring& wuser,
                    const std::wstring& wpass,
                    DWORD& status_out,
                    std::string& err_out) {
    status_out = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            err_out = format_win32_err(GetLastError());
            return false;
        }
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            err_out = format_win32_err(GetLastError());
            return false;
        }

        DWORD status = 0;
        DWORD status_size = sizeof(status);
        WinHttpQueryHeaders(hRequest,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
        status_out = status;

        if (status != 401 || wuser.empty()) {
            return true;
        }

        // Drain 401 body before retrying on the same request handle
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            std::vector<char> sink(std::min<DWORD>(avail, 16384));
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, sink.data(), static_cast<DWORD>(sink.size()), &read) || read == 0) {
                break;
            }
        }

        DWORD supported = 0, first_scheme = 0, target = 0;
        if (!WinHttpQueryAuthSchemes(hRequest, &supported, &first_scheme, &target)) {
            return true; // Return 401 as-is
        }
        DWORD scheme = pick_auth_scheme(supported);
        if (scheme == 0) {
            return true;
        }
        if (!WinHttpSetCredentials(hRequest, target, scheme, wuser.c_str(), wpass.c_str(), nullptr)) {
            return true;
        }
    }
    return true;
}

bool looks_like_error_payload(const std::string& content_type, const uint8_t* data, size_t len) {
    std::string ct = content_type;
    std::transform(ct.begin(), ct.end(), ct.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ct.find("text/html") != std::string::npos || ct.find("text/plain") != std::string::npos) {
        return true;
    }
    size_t i = 0;
    while (i < len && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) ++i;
    std::string head(reinterpret_cast<const char*>(data + i), std::min<size_t>(len - i, 32));
    if (head.rfind("Error", 0) == 0 || head.rfind("<!DOCTYPE", 0) == 0 || head.rfind("<html", 0) == 0) {
        return true;
    }
    return false;
}

} // namespace

HttpClient::HttpClient(std::string host,
                       int port,
                       bool use_https,
                       std::string username,
                       std::string password,
                       int timeout_sec)
    : host_(std::move(host)),
      port_(port),
      use_https_(use_https),
      username_(std::move(username)),
      password_(std::move(password)),
      timeout_sec_(timeout_sec) {}

HttpResponse HttpClient::get(const std::string& path_and_query, int read_timeout_sec) const {
    HttpResponse res;
    WinHttpHandle hSession(WinHttpOpen(L"DahuaFootageExtractor/1.0",
                                       WINHTTP_ACCESS_TYPE_NO_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession) {
        res.error = format_win32_err(GetLastError());
        return res;
    }

    int r_to = (read_timeout_sec > 0 ? read_timeout_sec : timeout_sec_) * 1000;
    int c_to = timeout_sec_ * 1000;
    WinHttpSetTimeouts(hSession, c_to, c_to, c_to, r_to);

    std::wstring whost = utf8_to_wide(host_);
    WinHttpHandle hConnect(WinHttpConnect(hSession, whost.c_str(), static_cast<INTERNET_PORT>(port_), 0));
    if (!hConnect) {
        res.error = format_win32_err(GetLastError());
        return res;
    }

    std::wstring wpath = utf8_to_wide(path_and_query);
    DWORD flags = use_https_ ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(hConnect, L"GET", wpath.c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!hRequest) {
        res.error = format_win32_err(GetLastError());
        return res;
    }

    if (use_https_) {
        DWORD sec_flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                          SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE |
                          SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                          SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &sec_flags, sizeof(sec_flags));
    }

    DWORD status = 0;
    if (!send_with_auth(hRequest, utf8_to_wide(username_), utf8_to_wide(password_), status, res.error)) {
        return res;
    }

    res.status_code = static_cast<int>(status);
    res.content_type = query_header_string(hRequest, WINHTTP_QUERY_CONTENT_TYPE);
    std::string cl = query_header_string(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!cl.empty()) {
        try { res.content_length = std::stoll(cl); } catch (...) {}
    }

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        size_t old_sz = res.body.size();
        res.body.resize(old_sz + avail);
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, res.body.data() + old_sz, avail, &read)) {
            res.error = format_win32_err(GetLastError());
            break;
        }
        res.body.resize(old_sz + read);
        if (read == 0) break;
    }
    return res;
}

int64_t HttpClient::download_to_file(const std::string& path_and_query,
                                     const fs::path& output_path,
                                     int read_timeout_sec,
                                     const DownloadProgressCb& progress_cb,
                                     const std::atomic<bool>* cancel_flag,
                                     bool reject_html_or_error_text,
                                     std::string& err_out,
                                     int* status_code_out) const {
    if (status_code_out) *status_code_out = 0;

    WinHttpHandle hSession(WinHttpOpen(L"DahuaFootageExtractor/1.0",
                                       WINHTTP_ACCESS_TYPE_NO_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession) {
        err_out = format_win32_err(GetLastError());
        return -1;
    }

    int c_to = timeout_sec_ * 1000;
    int r_to = (read_timeout_sec > 0 ? read_timeout_sec : 45) * 1000;
    WinHttpSetTimeouts(hSession, c_to, c_to, c_to, r_to);

    WinHttpHandle hConnect(WinHttpConnect(hSession, utf8_to_wide(host_).c_str(), static_cast<INTERNET_PORT>(port_), 0));
    if (!hConnect) {
        err_out = format_win32_err(GetLastError());
        return -1;
    }

    DWORD flags = use_https_ ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(hConnect, L"GET", utf8_to_wide(path_and_query).c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!hRequest) {
        err_out = format_win32_err(GetLastError());
        return -1;
    }

    if (use_https_) {
        DWORD sec_flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                          SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE |
                          SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                          SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &sec_flags, sizeof(sec_flags));
    }

    DWORD status = 0;
    if (!send_with_auth(hRequest, utf8_to_wide(username_), utf8_to_wide(password_), status, err_out)) {
        return -1;
    }
    if (status_code_out) *status_code_out = static_cast<int>(status);

    if (status != 200) {
        err_out = "HTTP " + std::to_string(status);
        return -1;
    }

    std::string content_type = query_header_string(hRequest, WINHTTP_QUERY_CONTENT_TYPE);
    int64_t total_bytes = -1;
    std::string cl = query_header_string(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!cl.empty()) {
        try {
            int64_t parsed = std::stoll(cl);
            if (parsed > 0) total_bytes = parsed;
        } catch (...) {}
    }

    std::error_code ec;
    fs::create_directories(output_path.parent_path(), ec);
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        err_out = "Cannot create output file: " + wide_to_utf8(output_path.wstring());
        return -1;
    }

    std::vector<uint8_t> buf(131072);
    int64_t downloaded = 0;
    bool first_checked = false;
    auto start_tp = std::chrono::steady_clock::now();
    auto last_report = start_tp;

    while (true) {
        if (cancel_flag && cancel_flag->load()) {
            err_out = "Cancelled by user.";
            return -1;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            err_out = format_win32_err(GetLastError());
            return -1;
        }
        if (avail == 0) break;

        DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), to_read, &read)) {
            err_out = format_win32_err(GetLastError());
            return -1;
        }
        if (read == 0) break;

        if (!first_checked) {
            first_checked = true;
            if (reject_html_or_error_text && looks_like_error_payload(content_type, buf.data(), read)) {
                std::string snippet(reinterpret_cast<const char*>(buf.data()), std::min<DWORD>(read, 120));
                err_out = "NVR returned error text: " + snippet;
                return -1;
            }
        }

        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(read));
        downloaded += read;

        auto now = std::chrono::steady_clock::now();
        double since_report = std::chrono::duration<double>(now - last_report).count();
        if (progress_cb && since_report >= 0.30) {
            double elapsed = std::max(0.05, std::chrono::duration<double>(now - start_tp).count());
            progress_cb(downloaded, total_bytes, static_cast<double>(downloaded) / elapsed);
            last_report = now;
        }
    }

    out.flush();
    out.close();

    if (progress_cb) {
        double elapsed = std::max(0.05, std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count());
        progress_cb(downloaded, total_bytes > 0 ? total_bytes : downloaded, static_cast<double>(downloaded) / elapsed);
    }
    return downloaded;
}

bool HttpClient::download_url_to_file(const std::string& full_url,
                                      const fs::path& output_path,
                                      const DownloadProgressCb& progress_cb,
                                      const std::atomic<bool>* cancel_flag,
                                      std::string& err_out) {
    std::wstring wurl = utf8_to_wide(full_url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host_buf[256]{};
    wchar_t path_buf[2048]{};
    uc.lpszHostName = host_buf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(host_buf));
    uc.lpszUrlPath = path_buf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(path_buf));

    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        err_out = "Invalid URL: " + full_url;
        return false;
    }

    WinHttpHandle hSession(WinHttpOpen(L"DahuaFootageExtractor/1.0",
                                       WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                       WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
    if (!hSession) {
        err_out = format_win32_err(GetLastError());
        return false;
    }
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 60000);

    WinHttpHandle hConnect(WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0));
    if (!hConnect) {
        err_out = format_win32_err(GetLastError());
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(hConnect, L"GET", uc.lpszUrlPath,
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!hRequest) {
        err_out = format_win32_err(GetLastError());
        return false;
    }

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        err_out = format_win32_err(GetLastError());
        return false;
    }

    DWORD status = 0;
    DWORD status_sz = sizeof(status);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
        err_out = "Download failed with HTTP " + std::to_string(status);
        return false;
    }

    int64_t total_bytes = -1;
    std::string cl = query_header_string(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!cl.empty()) {
        try { total_bytes = std::stoll(cl); } catch (...) {}
    }

    std::error_code ec;
    fs::create_directories(output_path.parent_path(), ec);
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        err_out = "Could not open file for writing.";
        return false;
    }

    std::vector<uint8_t> buf(131072);
    int64_t downloaded = 0;
    auto start_tp = std::chrono::steady_clock::now();
    auto last_report = start_tp;

    while (true) {
        if (cancel_flag && cancel_flag->load()) {
            err_out = "Cancelled.";
            return false;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            err_out = format_win32_err(GetLastError());
            return false;
        }
        if (avail == 0) break;
        DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), to_read, &read)) {
            err_out = format_win32_err(GetLastError());
            return false;
        }
        if (read == 0) break;
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(read));
        downloaded += read;

        auto now = std::chrono::steady_clock::now();
        if (progress_cb && std::chrono::duration<double>(now - last_report).count() >= 0.25) {
            double elapsed = std::max(0.05, std::chrono::duration<double>(now - start_tp).count());
            progress_cb(downloaded, total_bytes, static_cast<double>(downloaded) / elapsed);
            last_report = now;
        }
    }
    out.flush();
    return downloaded > 0;
}

} // namespace dfe
