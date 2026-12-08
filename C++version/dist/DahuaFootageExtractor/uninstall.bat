@echo off
setlocal
echo ====================================================
echo   Dahua NVR Footage Extractor - Uninstaller
echo ====================================================
echo.

taskkill /F /IM DahuaFootageExtractor.exe >nul 2>&1

set "INSTALL_DIR=%LOCALAPPDATA%\DahuaFootageExtractor"
set "DESKTOP_LNK=%USERPROFILE%\Desktop\Dahua Footage Extractor.lnk"
set "START_LNK=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Dahua Footage Extractor.lnk"

if exist "%DESKTOP_LNK%" del /f /q "%DESKTOP_LNK%"
if exist "%START_LNK%" del /f /q "%START_LNK%"

reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\DahuaFootageExtractor" /f >nul 2>&1

if exist "%INSTALL_DIR%\DahuaFootageExtractor.exe" del /f /q "%INSTALL_DIR%\DahuaFootageExtractor.exe"
if exist "%INSTALL_DIR%\bin" rmdir /s /q "%INSTALL_DIR%\bin"
if exist "%INSTALL_DIR%\temp" rmdir /s /q "%INSTALL_DIR%\temp"

set /p REMOVE_DATA="Also delete saved NVR settings and exports folder? (y/N): "
if /I "%REMOVE_DATA%"=="Y" (
    if exist "%INSTALL_DIR%\data" rmdir /s /q "%INSTALL_DIR%\data"
    if exist "%INSTALL_DIR%\exports" rmdir /s /q "%INSTALL_DIR%\exports"
)

echo.
echo Uninstall complete.
pause
