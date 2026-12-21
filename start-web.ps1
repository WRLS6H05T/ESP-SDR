# Serve the Cyber Deck Plus SDR web UI on localhost.
# WebSerial needs a secure context; http://localhost is accepted by browsers.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File start-web.ps1
param(
    [int]$Port = 8080
)
$ErrorActionPreference = 'Stop'
$WebDir = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'web'
if (-not (Get-Command python -ErrorAction SilentlyContinue)) {
    throw 'Python 3 is required to serve the local web UI.'
}
Write-Output "Cyber Deck Plus SDR web UI: http://localhost:$Port/"
Write-Output "Firmware installer:          http://localhost:$Port/flash.html"
Write-Output 'Press Ctrl+C to stop.'
Set-Location $WebDir
& python -m http.server $Port --bind 127.0.0.1
