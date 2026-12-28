# Puts an "MCC BIM Studio" shortcut on the desktop that runs "Start MCC BIM Studio.cmd" (New Project window).
$root = Split-Path $PSScriptRoot -Parent
$target = Join-Path $root 'Start MCC BIM Studio.cmd'
$exe = Join-Path $root 'build\x64-release\Release\MccBimStudio.exe'
$link = Join-Path ([Environment]::GetFolderPath('Desktop')) 'MCC BIM Studio.lnk'
$s = (New-Object -ComObject WScript.Shell).CreateShortcut($link)
$s.TargetPath = $target
$s.WorkingDirectory = $root
$s.WindowStyle = 7  # minimized: only the studio window shows
if (Test-Path $exe) { $s.IconLocation = "$exe,0" }
$s.Description = 'Start a new MCC BIM Studio project'
$s.Save()
"Shortcut created: $link"
