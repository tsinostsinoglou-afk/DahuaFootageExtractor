# Dahua NVR Footage Extractor — Native C++20 Edition

A completely standalone, native Windows desktop application built in **C++20 + DirectX 11 + Dear ImGui + WinHTTP** — no Python, no web server, no browser tab, and statically linked (`/MT`) so it runs on any Windows 10/11 PC with zero runtime dependencies.

## Features
- **Multi-NVR Dahua Support**: Add/edit/probe multiple Dahua NVRs (Digest & Basic auth over HTTP/HTTPS via native WinHTTP).
- **Visual Camera Grid (GPU-Accelerated)**: Fast DirectX 11 thumbnails, search filter, **Hide Inactive** toggle button, Name Sync, and multi-threaded Snapshot Refresh.
- **Double-Click Live Feed Window**: Double-click any camera (or click **Live View**) to stream RTSP (Sub Fast / Main HD) via FFmpeg with automatic HTTP snapshot fallback, **Maximize/Restore** (`M` or double-click video), **Borderless Fullscreen** (`F`), and `←`/`→` camera switching.
- **MP4 Extraction Queue**: Fast Lossless Remux, Quality (CRF), and 2-Pass Target Size (MB) with `loadfile.cgi` → `mediaFileFind.cgi` → `RTSP Playback` auto-fallback.
- **Integrated FFmpeg & FFprobe Setup**:
  - Automatically bundled into `dist\DahuaFootageExtractor\bin\` when packaged.
  - `install.bat` installs both the app and `ffmpeg.exe`/`ffprobe.exe` (offline from `bin\` or auto-downloaded if omitted), creates Desktop & Start Menu shortcuts, and registers an uninstaller in Windows Apps & Features.
  - Built-in one-click **Install FFmpeg** button right inside the app if `ffmpeg.exe` is ever missing.

## Building from Source
Requires Visual Studio 2022 (C++ Desktop / Build Tools) and CMake:
```powershell
cd c++version
.\build.ps1
```
Output is placed in `dist\DahuaFootageExtractor\`.

## Deploying to Any Other Windows PC
Copy the `dist\DahuaFootageExtractor\` folder to any Windows 10/11 PC:
- **Portable mode:** Just double-click `DahuaFootageExtractor.exe` (no install needed).
- **Installed mode:** Double-click `install.bat` to install the app + FFmpeg/FFprobe into `%LocalAppData%\DahuaFootageExtractor` with Desktop & Start Menu shortcuts and a Windows uninstaller.
