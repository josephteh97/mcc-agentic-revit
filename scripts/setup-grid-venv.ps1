# Creates an isolated Python venv for the vendored grid-detector (used by the detect_grids tool)
# and fetches the detector scripts at the pinned commit.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'fetch-grid-detector.ps1')
$venv = Join-Path $root 'vendor\.venv-grid'
if (-not (Test-Path $venv)) { python -m venv $venv }
$py = Join-Path $venv 'Scripts\python.exe'
& $py -m pip install --disable-pip-version-check -q pymupdf numpy opencv-python-headless matplotlib
if ($LASTEXITCODE -ne 0) { throw "pip install failed" }
Write-Host "grid-detector venv ready: $py"
