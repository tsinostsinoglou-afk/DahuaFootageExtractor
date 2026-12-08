#include "process_util.h"
#include "config.h"
#include "http_client.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace dfe {

namespace {

HANDLE g_job_object = nullptr;
std::once_flag g_job_once;

void create_job_once() {
    g_job_object = CreateJobObjectW(nullptr, nullptr);
    if (g_job_object) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_job_object, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
}

std::wstring quote_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (auto it = arg.begin(); ; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

std::string find_exe_on_path(const std::wstring& exe_name) {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = SearchPathW(nullptr, exe_name.c_str(), nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr);
    if (n > 0 && n < std::size(buf)) {
        return wide_to_utf8(std::wstring(buf, n));
    }
    return {};
}

} // namespace

void init_process_job_object() {
    std::call_once(g_job_once, create_job_once);
}

void assign_process_to_job(void* hProcess) {
    init_process_job_object();
    if (g_job_object && hProcess) {
        AssignProcessToJobObject(g_job_object, reinterpret_cast<HANDLE>(hProcess));
    }
}

std::wstring build_windows_cmdline(const std::vector<std::string>& args) {
    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) cmd.push_back(L' ');
        cmd += quote_arg(utf8_to_wide(args[i]));
    }
    return cmd;
}

int run_process_capture(const std::vector<std::string>& args,
                        std::string& stdout_out,
                        std::string& stderr_out,
                        int timeout_ms) {
    stdout_out.clear();
    stderr_out.clear();
    if (args.empty()) return -1;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_read = nullptr, out_write = nullptr;
    HANDLE err_read = nullptr, err_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &sa, 0)) return -1;
    if (!CreatePipe(&err_read, &err_write, &sa, 0)) {
        CloseHandle(out_read);
        CloseHandle(out_write);
        return -1;
    }
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out_write;
    si.hStdError = err_write;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = build_windows_cmdline(args);
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');

    BOOL ok = CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(out_write);
    CloseHandle(err_write);

    if (!ok) {
        CloseHandle(out_read);
        CloseHandle(err_read);
        return -1;
    }

    assign_process_to_job(pi.hProcess);

    auto read_pipe = [](HANDLE h, std::string& dst) {
        char buf[8192];
        DWORD n = 0;
        while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) {
            dst.append(buf, n);
        }
    };

    std::thread t_out(read_pipe, out_read, std::ref(stdout_out));
    std::thread t_err(read_pipe, err_read, std::ref(stderr_out));

    DWORD wait_ms = timeout_ms > 0 ? static_cast<DWORD>(timeout_ms) : INFINITE;
    DWORD wr = WaitForSingleObject(pi.hProcess, wait_ms);
    if (wr == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
    }

    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    t_out.join();
    t_err.join();
    CloseHandle(out_read);
    CloseHandle(err_read);

    return (wr == WAIT_TIMEOUT) ? -2 : static_cast<int>(exit_code);
}

FfmpegInfo detect_ffmpeg(const fs::path& exe_dir) {
    FfmpegInfo info;
    std::vector<fs::path> search_dirs = {
        exe_dir / "bin",
        exe_dir / "ffmpeg",
        exe_dir,
    };

    PWSTR local_app = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app)) && local_app) {
        search_dirs.push_back(fs::path(local_app) / L"DahuaFootageExtractor" / L"bin");
        CoTaskMemFree(local_app);
    }

    std::error_code ec;
    for (const auto& dir : search_dirs) {
        fs::path ff = dir / L"ffmpeg.exe";
        fs::path fp = dir / L"ffprobe.exe";
        if (info.ffmpeg_path.empty() && fs::exists(ff, ec)) {
            info.ffmpeg_path = wide_to_utf8(ff.wstring());
        }
        if (info.ffprobe_path.empty() && fs::exists(fp, ec)) {
            info.ffprobe_path = wide_to_utf8(fp.wstring());
        }
    }

    if (info.ffmpeg_path.empty()) info.ffmpeg_path = find_exe_on_path(L"ffmpeg.exe");
    if (info.ffprobe_path.empty()) info.ffprobe_path = find_exe_on_path(L"ffprobe.exe");

    info.available = (!info.ffmpeg_path.empty() && !info.ffprobe_path.empty());
    if (info.available) {
        std::string out, err;
        if (run_process_capture({info.ffmpeg_path, "-version"}, out, err, 5000) == 0 && !out.empty()) {
            auto nl = out.find_first_of("\r\n");
            info.version = (nl == std::string::npos) ? out : out.substr(0, nl);
        }
    }
    return info;
}

bool install_ffmpeg_binaries(const fs::path& target_bin_dir,
                             const std::function<void(float pct, const std::string& msg)>& progress_cb,
                             const std::atomic<bool>* cancel_flag,
                             std::string& err_out) {
    std::error_code ec;
    fs::create_directories(target_bin_dir, ec);
    if (ec) {
        err_out = "Cannot create bin directory: " + ec.message();
        return false;
    }

    fs::path temp_zip = target_bin_dir / L"ffmpeg_download.zip";
    fs::path extract_dir = target_bin_dir / L"_ffmpeg_extract_tmp";
    fs::remove(temp_zip, ec);
    fs::remove_all(extract_dir, ec);

    const std::string download_url = "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip";
    if (progress_cb) progress_cb(2.0f, "Downloading FFmpeg essentials from gyan.dev...");

    auto dl_cb = [&](int64_t dl, int64_t total, double speed) {
        float pct = 5.0f;
        if (total > 0) {
            pct = 5.0f + std::min(1.0f, static_cast<float>(dl) / static_cast<float>(total)) * 70.0f;
        } else {
            pct = std::min(70.0f, 5.0f + static_cast<float>(dl) / (1024.0f * 1024.0f) * 0.7f);
        }
        if (progress_cb) {
            std::string msg = "Downloading FFmpeg (" + format_bytes(dl);
            if (total > 0) msg += " / " + format_bytes(total);
            msg += ", " + format_bytes(static_cast<int64_t>(speed)) + "/s)...";
            progress_cb(pct, msg);
        }
    };

    if (!HttpClient::download_url_to_file(download_url, temp_zip, dl_cb, cancel_flag, err_out)) {
        fs::remove(temp_zip, ec);
        return false;
    }

    if (cancel_flag && cancel_flag->load()) {
        fs::remove(temp_zip, ec);
        err_out = "Cancelled.";
        return false;
    }

    if (progress_cb) progress_cb(78.0f, "Extracting ffmpeg.exe and ffprobe.exe...");

    // Use built-in Windows tar.exe (ships on Windows 10 1803+ & Windows 11, supports .zip natively & fast)
    // Fallback to PowerShell Expand-Archive if tar is unavailable.
    fs::create_directories(extract_dir, ec);
    std::string out, err;
    int rc = run_process_capture(
        {"tar.exe", "-xf", wide_to_utf8(temp_zip.wstring()), "-C", wide_to_utf8(extract_dir.wstring())},
        out, err, 180000);

    if (rc != 0) {
        std::string ps_cmd = "Expand-Archive -LiteralPath '" + wide_to_utf8(temp_zip.wstring()) +
                             "' -DestinationPath '" + wide_to_utf8(extract_dir.wstring()) + "' -Force";
        rc = run_process_capture(
            {"powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", ps_cmd},
            out, err, 180000);
    }

    if (rc != 0) {
        fs::remove(temp_zip, ec);
        fs::remove_all(extract_dir, ec);
        err_out = "Failed to extract FFmpeg archive: " + (err.empty() ? out : err);
        return false;
    }

    if (progress_cb) progress_cb(92.0f, "Copying ffmpeg.exe and ffprobe.exe into bin folder...");

    fs::path found_ffmpeg, found_ffprobe;
    for (auto& entry : fs::recursive_directory_iterator(extract_dir, ec)) {
        if (!entry.is_regular_file()) continue;
        std::wstring fname = entry.path().filename().wstring();
        std::transform(fname.begin(), fname.end(), fname.begin(), ::towlower);
        if (fname == L"ffmpeg.exe") found_ffmpeg = entry.path();
        if (fname == L"ffprobe.exe") found_ffprobe = entry.path();
    }

    if (found_ffmpeg.empty() || found_ffprobe.empty()) {
        fs::remove(temp_zip, ec);
        fs::remove_all(extract_dir, ec);
        err_out = "Downloaded archive did not contain ffmpeg.exe and ffprobe.exe.";
        return false;
    }

    fs::copy_file(found_ffmpeg, target_bin_dir / L"ffmpeg.exe", fs::copy_options::overwrite_existing, ec);
    if (!ec) {
        fs::copy_file(found_ffprobe, target_bin_dir / L"ffprobe.exe", fs::copy_options::overwrite_existing, ec);
    }

    fs::remove(temp_zip, ec);
    fs::remove_all(extract_dir, ec);

    if (!fs::exists(target_bin_dir / L"ffmpeg.exe", ec) || !fs::exists(target_bin_dir / L"ffprobe.exe", ec)) {
        err_out = "Failed to copy ffmpeg.exe / ffprobe.exe into " + wide_to_utf8(target_bin_dir.wstring());
        return false;
    }

    if (progress_cb) progress_cb(100.0f, "FFmpeg & FFprobe installed successfully!");
    return true;
}

} // namespace dfe
