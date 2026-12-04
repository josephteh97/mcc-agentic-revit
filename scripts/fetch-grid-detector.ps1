# Fetches the grid-detector Python files at a pinned commit into vendor/grid-detector.
# (A git submodule would pull the whole 272 MB repo, including test PDFs; we only need the scripts.)
param([string]$Commit = (Get-Content (Join-Path $PSScriptRoot '..\vendor\grid-detector.lock') -Raw).Trim())
$ErrorActionPreference = 'Stop'
$dest = Join-Path $PSScriptRoot '..\vendor\grid-detector'
New-Item -ItemType Directory -Force $dest | Out-Null
foreach ($f in 'grid_detector.py', 'radial_grid_detector.py') {
  $url = "https://raw.githubusercontent.com/josephteh97/grid-detector/$Commit/$f"
  curl.exe -sSfL --retry 5 -o (Join-Path $dest $f) $url
  if ($LASTEXITCODE -ne 0) { throw "download failed: $url" }
}
Set-Content -Encoding ascii (Join-Path $dest 'COMMIT') $Commit
Write-Host "grid-detector $Commit -> $dest"
