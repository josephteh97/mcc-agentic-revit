# Creates an isolated Python venv for the vendored grid-detector (used by detect_grids).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$venv = Join-Path $root 'vendor\.venv-grid'
if (-not (Test-Path $venv)) { python -m venv $venv }
$py = Join-Path $venv 'Scripts\python.exe'
& $py -m pip install --upgrade pip
& $py -m pip install pymupdf numpy opencv-python-headless matplotlib
Write-Host "grid-detector venv ready: $py"
