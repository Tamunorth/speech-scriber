# setup_diarizer.ps1 — Download ONNX Runtime + WeSpeaker speaker embedding model
# Run from sermon-scribe root: powershell -File scripts/setup_diarizer.ps1

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

# ── ONNX Runtime ─────────────────────────────────────────────
$ortVersion = "1.17.3"
$ortDir = Join-Path $root "third_party\onnxruntime"
$ortZip = Join-Path $root "third_party\onnxruntime.zip"
$ortUrl = "https://github.com/microsoft/onnxruntime/releases/download/v$ortVersion/onnxruntime-win-x64-$ortVersion.zip"

if (Test-Path (Join-Path $ortDir "include\onnxruntime_cxx_api.h")) {
    Write-Host "[OK] ONNX Runtime already present at $ortDir" -ForegroundColor Green
} else {
    Write-Host "Downloading ONNX Runtime v$ortVersion..." -ForegroundColor Cyan
    Invoke-WebRequest -Uri $ortUrl -OutFile $ortZip -UseBasicParsing

    Write-Host "Extracting..."
    Expand-Archive -Path $ortZip -DestinationPath "$root\third_party" -Force
    $extracted = Join-Path $root "third_party\onnxruntime-win-x64-$ortVersion"

    if (Test-Path $ortDir) { Remove-Item $ortDir -Recurse -Force }
    Rename-Item $extracted $ortDir

    Remove-Item $ortZip -Force
    Write-Host "[OK] ONNX Runtime installed at $ortDir" -ForegroundColor Green
}

# ── WeSpeaker ONNX model ────────────────────────────────────
$modelsDir = Join-Path $root "models"
if (!(Test-Path $modelsDir)) { New-Item -ItemType Directory -Path $modelsDir | Out-Null }

$modelFile = Join-Path $modelsDir "wespeaker_en_voxceleb_CAM++.onnx"
$modelUrl = "https://github.com/thewh1teagle/pyannote-rs/releases/download/v0.1.0/wespeaker_en_voxceleb_CAM++.onnx"

if (Test-Path $modelFile) {
    Write-Host "[OK] Speaker model already present at $modelFile" -ForegroundColor Green
} else {
    Write-Host "Downloading WeSpeaker ResNet34-LM ONNX model..." -ForegroundColor Cyan
    Write-Host "  Source: $modelUrl"
    try {
        Invoke-WebRequest -Uri $modelUrl -OutFile $modelFile -UseBasicParsing
        $size = (Get-Item $modelFile).Length / 1MB
        Write-Host "[OK] Model downloaded ($([math]::Round($size, 1)) MB)" -ForegroundColor Green
    } catch {
        Write-Host "[WARN] Auto-download failed. Please download manually:" -ForegroundColor Yellow
        Write-Host "  1. Go to https://huggingface.co/pyannote/wespeaker-vox-ceb-mel-resnet34"
        Write-Host "  2. Download pytorch_model.onnx"
        Write-Host "  3. Save as: $modelFile"
    }
}

# ── Verify ───────────────────────────────────────────────────
Write-Host ""
Write-Host "=== Setup Summary ===" -ForegroundColor White
$ortOk = Test-Path (Join-Path $ortDir "include\onnxruntime_cxx_api.h")
$modelOk = Test-Path $modelFile
Write-Host "  ONNX Runtime: $(if ($ortOk) { 'READY' } else { 'MISSING' })" -ForegroundColor $(if ($ortOk) { 'Green' } else { 'Red' })
Write-Host "  Speaker Model: $(if ($modelOk) { 'READY' } else { 'MISSING' })" -ForegroundColor $(if ($modelOk) { 'Green' } else { 'Red' })

if ($ortOk -and $modelOk) {
    Write-Host ""
    Write-Host "Build with:" -ForegroundColor Cyan
    Write-Host "  cmake -B build -G `"Visual Studio 17 2022`" -DUSE_DIARIZE=ON"
    Write-Host "  cmake --build build --config Release"
    Write-Host ""
    Write-Host "Run with:" -ForegroundColor Cyan
    Write-Host "  sermon_scribe.exe --json --diarize"
}
