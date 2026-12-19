$ErrorActionPreference = 'Stop'
$base = Join-Path $env:LOCALAPPDATA 'MijiaPower'
$runtime = Join-Path $base 'runtime'
python -m venv --without-pip $runtime
if ($LASTEXITCODE) { throw "Python venv failed" }
python -m pip --python "$runtime\Scripts\python.exe" install mijiaAPI==5.0.0 qrcode==8.3.1 pillow==13.0.0 pywin32==312
if ($LASTEXITCODE) { throw "Cloud dependencies failed" }
Copy-Item -LiteralPath "$PSScriptRoot\panel.py" -Destination "$base\panel.py" -Force
Copy-Item -LiteralPath "$PSScriptRoot\sync.py" -Destination "$base\sync.py" -Force
