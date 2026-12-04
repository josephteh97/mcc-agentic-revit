# Downloads grid-detector's reference sheets (pinned commit) into data/test-plan/ (git-ignored:
# these are project drawings and must not be committed to this repository).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$commit = (Get-Content (Join-Path $root 'vendor\grid-detector.lock') -Raw).Trim()
$dest = Join-Path $root 'data\test-plan'
New-Item -ItemType Directory -Force $dest | Out-Null
foreach ($f in 'MRS-326-CJY-CS-RRC6-SHD-2003 - RRC6-00.pdf', 'TGCH-TD-S-200-L3-00.pdf') {
  $out = Join-Path $dest $f
  if (Test-Path $out) { continue }
  $url = "https://raw.githubusercontent.com/josephteh97/grid-detector/$commit/test-plan/" + [uri]::EscapeDataString($f)
  for ($i = 0; $i -lt 20; $i++) {
    curl.exe -sSfL -C - --retry 5 -o $out $url
    if ($LASTEXITCODE -eq 0) { break }
  }
  if ($LASTEXITCODE -ne 0) { throw "download failed: $f" }
  Write-Host "fetched $f"
}
