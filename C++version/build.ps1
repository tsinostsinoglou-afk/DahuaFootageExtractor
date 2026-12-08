param(
    [switch]$SkipFfmpegBundle
)

$ErrorActionPreference = "Stop"
$RootDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $RootDir "build"
$DistDir = Join-Path $RootDir "dist\DahuaFootageExtractor"
$DistBinDir = Join-Path $DistDir "bin"

Write-Host "=== Configuring CMake (Visual Studio 2022 x64) ===" -ForegroundColor Cyan
cmake -S $RootDir -B $BuildDir -G "Visual Studio 17 2022" -A x64
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }

Write-Host "=== Building Release Binary ===" -ForegroundColor Cyan
cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed." }

$ExePath = Join-Path $BuildDir "Release\DahuaFootageExtractor.exe"
if (-not (Test-Path $ExePath)) { throw "Built executable not found at $ExePath" }

Write-Host "=== Staging Portable + Installer Package in dist\DahuaFootageExtractor ===" -ForegroundColor Cyan
New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
New-Item -ItemType Directory -Path $DistBinDir -Force | Out-Null

Copy-Item -Path $ExePath -Destination (Join-Path $DistDir "DahuaFootageExtractor.exe") -Force
Copy-Item -Path (Join-Path $RootDir "installer\install.bat") -Destination (Join-Path $DistDir "install.bat") -Force
Copy-Item -Path (Join-Path $RootDir "installer\install.ps1") -Destination (Join-Path $DistDir "install.ps1") -Force
Copy-Item -Path (Join-Path $RootDir "installer\uninstall.bat") -Destination (Join-Path $DistDir "uninstall.bat") -Force

if (-not $SkipFfmpegBundle) {
    $DestFf = Join-Path $DistBinDir "ffmpeg.exe"
    $DestFp = Join-Path $DistBinDir "ffprobe.exe"
    if (-not ((Test-Path $DestFf) -and (Test-Path $DestFp))) {
        $SysFf = Get-Command ffmpeg.exe -ErrorAction SilentlyContinue
        $SysFp = Get-Command ffprobe.exe -ErrorAction SilentlyContinue
        if ($SysFf -and $SysFp) {
            Write-Host "Bundling ffmpeg.exe and ffprobe.exe from $($SysFf.Source)..." -ForegroundColor Green
            Copy-Item -Path $SysFf.Source -Destination $DestFf -Force
            Copy-Item -Path $SysFp.Source -Destination $DestFp -Force
        } else {
            Write-Host "FFmpeg not found in PATH — downloading release essentials..." -ForegroundColor Yellow
            $ZipPath = Join-Path $BuildDir "ffmpeg-release-essentials.zip"
            $ExtractDir = Join-Path $BuildDir "ffmpeg_tmp"
            if (Test-Path $ExtractDir) { Remove-Item $ExtractDir -Recurse -Force }
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -Uri "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip" -OutFile $ZipPath -UseBasicParsing
            Expand-Archive -LiteralPath $ZipPath -DestinationPath $ExtractDir -Force
            $FoundFf = Get-ChildItem -Path $ExtractDir -Filter "ffmpeg.exe" -Recurse | Select-Object -First 1
            $FoundFp = Get-ChildItem -Path $ExtractDir -Filter "ffprobe.exe" -Recurse | Select-Object -First 1
            Copy-Item -Path $FoundFf.FullName -Destination $DestFf -Force
            Copy-Item -Path $FoundFp.FullName -Destination $DestFp -Force
            Remove-Item $ZipPath -Force -ErrorAction SilentlyContinue
            Remove-Item $ExtractDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

Write-Host ""
Write-Host "Build & packaging complete!" -ForegroundColor Green
Write-Host "Portable / Installer package: $DistDir"
Get-ChildItem $DistDir | Select-Object Name, Length | Format-Table -AutoSize
