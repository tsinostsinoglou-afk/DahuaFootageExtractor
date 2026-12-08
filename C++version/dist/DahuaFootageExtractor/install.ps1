$ErrorActionPreference = "Stop"

$SourceDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$InstallDir = Join-Path $env:LOCALAPPDATA "DahuaFootageExtractor"
$BinDir = Join-Path $InstallDir "bin"
$ExeSource = Join-Path $SourceDir "DahuaFootageExtractor.exe"

if (-not (Test-Path $ExeSource)) {
    # Support running directly from c++version\installer\ when dist exists
    $AltExe = Join-Path (Split-Path -Parent $SourceDir) "dist\DahuaFootageExtractor\DahuaFootageExtractor.exe"
    if (Test-Path $AltExe) {
        $SourceDir = Split-Path -Parent $AltExe
        $ExeSource = $AltExe
    } else {
        Write-Host "ERROR: DahuaFootageExtractor.exe not found next to install.bat." -ForegroundColor Red
        Write-Host "Run build.ps1 first to compile the Release package." -ForegroundColor Yellow
        exit 1
    }
}

Write-Host "====================================================" -ForegroundColor Cyan
Write-Host "  Dahua NVR Footage Extractor (C++) - Installer" -ForegroundColor Cyan
Write-Host "====================================================" -ForegroundColor Cyan
Write-Host "Install folder: $InstallDir"
Write-Host ""

# Stop running instance if open
$running = Get-Process -Name "DahuaFootageExtractor" -ErrorAction SilentlyContinue
if ($running) {
    Write-Host "Closing running instance of DahuaFootageExtractor..." -ForegroundColor Yellow
    $running | Stop-Process -Force
    Start-Sleep -Milliseconds 600
}

New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
New-Item -ItemType Directory -Path $BinDir -Force | Out-Null

Write-Host "[1/4] Copying DahuaFootageExtractor.exe..."
Copy-Item -Path $ExeSource -Destination (Join-Path $InstallDir "DahuaFootageExtractor.exe") -Force

$UninstallSrc = Join-Path $SourceDir "uninstall.bat"
if (Test-Path $UninstallSrc) {
    Copy-Item -Path $UninstallSrc -Destination (Join-Path $InstallDir "uninstall.bat") -Force
}

Write-Host "[2/4] Installing FFmpeg & FFprobe..."
$BundledFfmpeg = Join-Path $SourceDir "bin\ffmpeg.exe"
$BundledFfprobe = Join-Path $SourceDir "bin\ffprobe.exe"
$DestFfmpeg = Join-Path $BinDir "ffmpeg.exe"
$DestFfprobe = Join-Path $BinDir "ffprobe.exe"

if ((Test-Path $BundledFfmpeg) -and (Test-Path $BundledFfprobe)) {
    Write-Host "      Using bundled offline ffmpeg.exe and ffprobe.exe..." -ForegroundColor Green
    Copy-Item -Path $BundledFfmpeg -Destination $DestFfmpeg -Force
    Copy-Item -Path $BundledFfprobe -Destination $DestFfprobe -Force
} elseif ((Test-Path $DestFfmpeg) -and (Test-Path $DestFfprobe)) {
    Write-Host "      FFmpeg & FFprobe already installed in $BinDir." -ForegroundColor Green
} else {
    $SysFfmpeg = Get-Command ffmpeg.exe -ErrorAction SilentlyContinue
    $SysFfprobe = Get-Command ffprobe.exe -ErrorAction SilentlyContinue
    if ($SysFfmpeg -and $SysFfprobe) {
        Write-Host "      Copying ffmpeg.exe and ffprobe.exe from system PATH..." -ForegroundColor Green
        Copy-Item -Path $SysFfmpeg.Source -Destination $DestFfmpeg -Force
        Copy-Item -Path $SysFfprobe.Source -Destination $DestFfprobe -Force
    } else {
        Write-Host "      Downloading FFmpeg release essentials from gyan.dev..." -ForegroundColor Yellow
        $ZipPath = Join-Path $env:TEMP "dfe_ffmpeg_essentials.zip"
        $TmpExtract = Join-Path $env:TEMP "dfe_ffmpeg_extract"
        if (Test-Path $TmpExtract) { Remove-Item $TmpExtract -Recurse -Force }

        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip" -OutFile $ZipPath -UseBasicParsing

        Write-Host "      Extracting ffmpeg.exe and ffprobe.exe..."
        New-Item -ItemType Directory -Path $TmpExtract -Force | Out-Null
        Expand-Archive -LiteralPath $ZipPath -DestinationPath $TmpExtract -Force

        $FoundFf = Get-ChildItem -Path $TmpExtract -Filter "ffmpeg.exe" -Recurse | Select-Object -First 1
        $FoundFp = Get-ChildItem -Path $TmpExtract -Filter "ffprobe.exe" -Recurse | Select-Object -First 1
        if (-not $FoundFf -or -not $FoundFp) {
            throw "Downloaded FFmpeg archive did not contain ffmpeg.exe and ffprobe.exe."
        }
        Copy-Item -Path $FoundFf.FullName -Destination $DestFfmpeg -Force
        Copy-Item -Path $FoundFp.FullName -Destination $DestFfprobe -Force

        Remove-Item $ZipPath -Force -ErrorAction SilentlyContinue
        Remove-Item $TmpExtract -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "      FFmpeg & FFprobe installed successfully." -ForegroundColor Green
    }
}

Write-Host "[3/4] Creating Desktop & Start Menu shortcuts..."
$WshShell = New-Object -ComObject WScript.Shell
$ExeTarget = Join-Path $InstallDir "DahuaFootageExtractor.exe"

$DesktopLnk = Join-Path ([Environment]::GetFolderPath("Desktop")) "Dahua Footage Extractor.lnk"
$sc = $WshShell.CreateShortcut($DesktopLnk)
$sc.TargetPath = $ExeTarget
$sc.WorkingDirectory = $InstallDir
$sc.Description = "Dahua NVR Footage Extractor (Native C++)"
$sc.Save()

$StartPrograms = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
$StartLnk = Join-Path $StartPrograms "Dahua Footage Extractor.lnk"
$sc2 = $WshShell.CreateShortcut($StartLnk)
$sc2.TargetPath = $ExeTarget
$sc2.WorkingDirectory = $InstallDir
$sc2.Description = "Dahua NVR Footage Extractor (Native C++)"
$sc2.Save()

Write-Host "[4/4] Registering in Windows Apps & Features..."
$RegPath = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\DahuaFootageExtractor"
New-Item -Path $RegPath -Force | Out-Null
Set-ItemProperty -Path $RegPath -Name "DisplayName" -Value "Dahua NVR Footage Extractor"
Set-ItemProperty -Path $RegPath -Name "DisplayVersion" -Value "1.0.0"
Set-ItemProperty -Path $RegPath -Name "Publisher" -Value "Dahua Footage Extractor"
Set-ItemProperty -Path $RegPath -Name "InstallLocation" -Value $InstallDir
Set-ItemProperty -Path $RegPath -Name "DisplayIcon" -Value $ExeTarget
Set-ItemProperty -Path $RegPath -Name "UninstallString" -Value "`"$(Join-Path $InstallDir 'uninstall.bat')`""
Set-ItemProperty -Path $RegPath -Name "NoModify" -Value 1 -Type DWord
Set-ItemProperty -Path $RegPath -Name "NoRepair" -Value 1 -Type DWord

Write-Host ""
Write-Host "Installation complete!" -ForegroundColor Green
Write-Host "Installed to: $InstallDir"
Write-Host ""

$launch = Read-Host "Launch Dahua Footage Extractor now? (Y/n)"
if ($launch -eq "" -or $launch -match "^[Yy]") {
    Start-Process -FilePath $ExeTarget -WorkingDirectory $InstallDir
}
