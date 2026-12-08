@echo off
explorer C:\RecordDownload\2beuploaded
setlocal
cd /d "%~dp0"

REM Use bundled FFmpeg if present in .\bin or .\ffmpeg
if exist "%~dp0bin\ffmpeg.exe" set "PATH=%~dp0bin;%PATH%"
if exist "%~dp0ffmpeg\ffmpeg.exe" set "PATH=%~dp0ffmpeg;%PATH%"

if not exist ".venv\Scripts\python.exe" (
    echo Creating Python virtual environment...
    where python >nul 2>&1
    if not errorlevel 1 (
        python -m venv .venv
    ) else (
        where py >nul 2>&1
        if not errorlevel 1 (
            py -3 -m venv .venv
        ) else (
            echo ERROR: Python 3 is not installed or not in PATH.
            echo Install Python 3 from https://www.python.org/downloads/ and check "Add Python to PATH".
            pause
            exit /b 1
        )
    )
    if not exist ".venv\Scripts\python.exe" (
        echo ERROR: Failed to create virtual environment.
        pause
        exit /b 1
    )
    echo Installing Python dependencies...
    .venv\Scripts\pip.exe install -r requirements.txt
    if errorlevel 1 (
        echo ERROR: Failed to install dependencies. Check your internet connection.
        pause
        exit /b 1
    )
)

echo Starting Dahua Footage Extractor on http://127.0.0.1:8765 ...
.venv\Scripts\python.exe run.py
pause

