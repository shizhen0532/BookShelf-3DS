# start-comfy.ps1 - start the LOCAL ComfyUI server headless for the v1.8 art
# pipeline (BookShelf 3DS).  The Comfy Desktop launcher was unreliable in this
# environment (it crashed/stalled on the disabled custom-node packs), so we run
# the installed ComfyUI directly and point it at the shared model directory.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools\comfy_v18\start-comfy.ps1
#
# Notes:
#   * only the IPAdapter custom node is whitelisted (the Impact/Aux packs stall
#     on import in this offline setup); everything else is core ComfyUI.
#   * --lowvram keeps SDXL + ControlNet Union inside the 8 GB laptop GPU
#     (normal VRAM mode thrashes and drops to ~30 s/step).
#   * nothing is written to C: - models/output/temp are on G:, the extra model
#     path config and the server logs live in cache\v18-auto\.
#   * the install directory name is found dynamically (it contains non-ASCII
#     characters, which Windows PowerShell 5.1 mangles when read from a
#     BOM-less .ps1 file).

$ErrorActionPreference = 'Stop'
$installRoot = 'G:\Comfy-Desktop\ComfyUI-Installs'
$cache = 'cache\v18-auto'
$extra = Join-Path $cache 'comfy_extra_paths.yaml'

$comfy = Get-ChildItem $installRoot -Directory -ErrorAction Stop |
    Where-Object { Test-Path (Join-Path $_.FullName 'ComfyUI\main.py') } |
    Select-Object -First 1 -ExpandProperty FullName
if (-not $comfy) { throw "ComfyUI install not found under $installRoot" }
$comfy = Join-Path $comfy 'ComfyUI'
$venv = Join-Path $comfy '.venv\Scripts\python.exe'

if (-not (Test-Path $venv)) { throw "ComfyUI venv not found: $venv" }
if (-not (Test-Path $extra)) { throw "extra model paths config not found: $extra" }

$env:TMP = 'G:\Comfy-Desktop\ComfyUI-Cache\tmp'
$env:TEMP = $env:TMP
New-Item -ItemType Directory -Force -Path $env:TMP | Out-Null

# already listening? then we are done
try {
    Invoke-WebRequest -Uri 'http://127.0.0.1:8188/system_stats' -TimeoutSec 2 -UseBasicParsing | Out-Null
    Write-Host 'ComfyUI already running on http://127.0.0.1:8188'
    exit 0
} catch { }

$args = @(
    'main.py', '--listen', '127.0.0.1', '--port', '8188',
    '--extra-model-paths-config', $extra,
    '--output-directory', 'G:\Comfy-Desktop\ComfyUI-Shared\output',
    '--input-directory', 'G:\Comfy-Desktop\ComfyUI-Shared\input',
    '--disable-auto-launch',
    '--disable-all-custom-nodes',
    '--whitelist-custom-nodes', 'ComfyUI_IPAdapter_plus',
    '--lowvram'
)
Write-Host "starting ComfyUI headless (lowvram) from: $comfy"
$p = Start-Process -FilePath $venv -ArgumentList $args -WorkingDirectory $comfy `
    -RedirectStandardOutput (Join-Path $cache 'comfy-headless.out.log') `
    -RedirectStandardError (Join-Path $cache 'comfy-headless.err.log') `
    -WindowStyle Hidden -PassThru

for ($i = 0; $i -lt 80; $i++) {
    Start-Sleep -Seconds 3
    try {
        Invoke-WebRequest -Uri 'http://127.0.0.1:8188/system_stats' -TimeoutSec 2 -UseBasicParsing | Out-Null
        Write-Host "ComfyUI ready after $($i * 3 + 3)s (pid $($p.Id))"
        exit 0
    } catch { }
}
Write-Host 'ComfyUI did not become ready, see cache\v18-auto\comfy-headless.err.log'
exit 1
