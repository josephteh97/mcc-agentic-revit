@echo off
rem Easy start: double-click to open MCC BIM Studio with the New Project window.
rem Pick the PDF drawings, name the project, choose the model, and press "Create project and build".
setlocal
set "ROOT=%~dp0"
set "EXE=%ROOT%build\x64-release\Release\MccBimStudio.exe"
if not exist "%EXE%" (
  echo MCC BIM Studio is not built yet. Build it first:
  echo     cmake --preset x64-release
  echo     cmake --build --preset x64-release
  pause
  exit /b 1
)
if not exist "%ROOT%config\studio.local.json" (
  echo No API key yet: copy config\studio.local.example.json to config\studio.local.json and paste your SEA-LION key in it.
  pause
  exit /b 1
)
start "" "%EXE%" --new-project
