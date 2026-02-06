# package.ps1 - Build and package Blend for distribution
# Usage: .\scripts\package.ps1 [-Version "1.0.0"]

param(
    [string]$Version = "1.0.0"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root "build"
$ReleaseDir = Join-Path $BuildDir "Release"
$PackageName = "Blend-v$Version"
$StageDir = Join-Path $Root $PackageName
$ZipPath = Join-Path $Root "$PackageName.zip"

# Find cmake
$cmake = Get-Command cmake -ErrorAction SilentlyContinue |
         Select-Object -ExpandProperty Source
if (-not $cmake) {
    # Fallback: VS 2022 bundled cmake
    $cmake = Get-ChildItem "C:\Program Files\Microsoft Visual Studio" `
        -Recurse -Filter "cmake.exe" -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match "CMake\\bin" } |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $cmake) {
    Write-Error "cmake not found. Install CMake or use VS Developer Prompt."
    exit 1
}
Write-Host "Using cmake: $cmake" -ForegroundColor Cyan

# Detect vcpkg toolchain
$toolchain = ""
if ($env:VCPKG_ROOT) {
    $toolchain = "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
}

# Configure (if needed)
if (-not (Test-Path (Join-Path $BuildDir "CMakeCache.txt"))) {
    Write-Host "Configuring..." -ForegroundColor Yellow
    & $cmake -S $Root -B $BuildDir $toolchain
    if ($LASTEXITCODE -ne 0) { exit 1 }
}

# Build
Write-Host "Building Release..." -ForegroundColor Yellow
& $cmake --build $BuildDir --config Release
if ($LASTEXITCODE -ne 0) { exit 1 }

# Verify exe exists
if (-not (Test-Path (Join-Path $ReleaseDir "blend_gui.exe"))) {
    Write-Error "blend_gui.exe not found in $ReleaseDir"
    exit 1
}

# Clean old package
if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
if (Test-Path $ZipPath)  { Remove-Item $ZipPath -Force }
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null

# Copy executables
Copy-Item (Join-Path $ReleaseDir "blend_gui.exe") $StageDir
Copy-Item (Join-Path $ReleaseDir "blend_cli.exe") $StageDir

# Copy FFmpeg DLLs
$dlls = @(
    "avcodec-62.dll",
    "avfilter-11.dll",
    "avformat-62.dll",
    "avutil-60.dll",
    "swresample-6.dll",
    "swscale-9.dll"
)
foreach ($dll in $dlls) {
    $src = Join-Path $ReleaseDir $dll
    if (-not (Test-Path $src)) {
        # Try vcpkg bin directory
        $src = Join-Path "$env:VCPKG_ROOT\installed\x64-windows\bin" $dll
    }
    if (Test-Path $src) {
        Copy-Item $src $StageDir
    } else {
        Write-Warning "DLL not found: $dll"
    }
}

# Copy docs
Copy-Item (Join-Path $Root "README.md") $StageDir
Copy-Item (Join-Path $Root "LICENSE")   $StageDir

# Create zip
Write-Host "Creating $PackageName.zip..." -ForegroundColor Yellow
Compress-Archive -Path $StageDir -DestinationPath $ZipPath -Force

# Summary
$zipSize = [math]::Round((Get-Item $ZipPath).Length / 1MB, 1)
$fileCount = (Get-ChildItem $StageDir).Count
Write-Host ""
Write-Host "=== Package complete ===" -ForegroundColor Green
Write-Host "  Folder: $StageDir ($fileCount files)"
Write-Host "  Zip:    $ZipPath ($zipSize MB)"
Write-Host ""
Write-Host "Contents:" -ForegroundColor Cyan
Get-ChildItem $StageDir | ForEach-Object {
    $sz = [math]::Round($_.Length / 1MB, 1)
    Write-Host ("  {0,-25} {1,6} MB" -f $_.Name, $sz)
}
