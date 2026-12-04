# Test-time tools venv: IfcOpenShell for validating exported IFC files (not needed at runtime).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$venv = Join-Path $root 'vendor\.venv-tools'
if (-not (Test-Path $venv)) { python -m venv $venv }
$py = Join-Path $venv 'Scripts\python.exe'
& $py -m pip install --disable-pip-version-check -q "ifcopenshell>=0.8,<0.9" pytest  # pytest: needed by EXPRESS rule validation
if ($LASTEXITCODE -ne 0) { throw "pip install failed" }
& $py -c "import ifcopenshell; print('ifcopenshell', ifcopenshell.version)"
