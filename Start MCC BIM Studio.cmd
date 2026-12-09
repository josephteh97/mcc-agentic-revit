@echo off
rem Easy start: double-click to open MCC BIM Studio with the New Project window.
rem Pick the PDF drawings, name the project, choose the model, and press "Create project and build".
setlocal
set "ROOT=%~dp0"
set "EXE=%ROOT%build\x64-debug\Debug\MccBimStudio.exe"
if not exist "%EXE%" (
  echo MCC BIM Studio is not built yet. Build it first:
  echo     cmake --preset x64-debug
  echo     cmake --build --preset x64-debug
  pause
  exit /b 1
)
rem The agent needs Ollama. Start it if it is not answering (the Ollama tray app usually runs it already).
powershell -NoProfile -Command "try { Invoke-RestMethod http://127.0.0.1:11434/api/version -TimeoutSec 3 | Out-Null; exit 0 } catch { exit 1 }"
if errorlevel 1 (
  where ollama >nul 2>nul && (
    echo Starting Ollama...
    start "Ollama" /min ollama serve
    timeout /t 5 /nobreak >nul
  ) || echo Ollama was not found: the studio opens, but the agent stays offline until Ollama runs.
)
start "" "%EXE%" --new-project
