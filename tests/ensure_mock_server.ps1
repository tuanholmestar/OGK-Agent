#!/usr/bin/env pwsh
# Ensures the mock Ollama/Strata server is running and HTTP-ready on the given
# port before a dependent step (probe or CTest) runs. If the server is already
# healthy it is reused; otherwise any stale listener on the port is stopped and
# a fresh server is started. This makes each dependent step self-sufficient so
# the server cannot disappear between workflow steps. Polls with a deadline
# rather than relying on a fixed sleep.
#
# Usage: pwsh -File tests/ensure_mock_server.ps1 [-Port 8000] [-TimeoutSec 30]

param(
    [int]$Port = 8000,
    [int]$TimeoutSec = 30,
    [string]$ServerScript = "tests/mock_server.py",
    [string]$LogOut = "mock_server.log",
    [string]$LogErr = "mock_server.err",
    [string]$PidFile = "mock_server.pid"
)

$ErrorActionPreference = "Stop"

function Test-ServerReady {
    try {
        $health = Invoke-WebRequest -Uri "http://127.0.0.1:$Port/health" `
            -UseBasicParsing -TimeoutSec 2 -ErrorAction Stop
        if ($health.StatusCode -ne 200) { return $false }

        # Prove the server can serve a real POST, not just GET /health.
        $body = '{"model":"mock-echo-request","messages":[]}'
        $chat = Invoke-WebRequest -Uri "http://127.0.0.1:$Port/api/chat" `
            -Method Post -Body $body -ContentType "application/json" `
            -UseBasicParsing -TimeoutSec 5 -ErrorAction Stop
        return ($chat.StatusCode -eq 200)
    }
    catch {
        return $false
    }
}

function Stop-StaleListeners {
    if (Test-Path $PidFile) {
        $recorded = Get-Content $PidFile -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($recorded) {
            Stop-Process -Id ([int]$recorded) -Force -ErrorAction SilentlyContinue
        }
    }
    try {
        Get-NetTCPConnection -LocalPort $Port -State Listen -ErrorAction SilentlyContinue |
            ForEach-Object {
                Stop-Process -Id $_.OwningProcess -Force -ErrorAction SilentlyContinue
            }
    }
    catch {
        # Get-NetTCPConnection unavailable; nothing further to do.
    }
}

if (Test-ServerReady) {
    Write-Host "Mock server already ready on port $Port"
    exit 0
}

Write-Host "Mock server not ready on port $Port; restarting..."
Stop-StaleListeners
Start-Sleep -Milliseconds 300

$proc = Start-Process python `
    -ArgumentList $ServerScript `
    -PassThru `
    -RedirectStandardOutput $LogOut `
    -RedirectStandardError $LogErr
if ($proc) {
    try { $proc.Id | Set-Content $PidFile } catch { }
}

$deadline = (Get-Date).AddSeconds($TimeoutSec)
while ((Get-Date) -lt $deadline) {
    if (Test-ServerReady) {
        Write-Host "Mock server ready (PID $($proc.Id)) on port $Port"
        exit 0
    }
    Start-Sleep -Milliseconds 500
}

Write-Error "Mock server did not become ready within $TimeoutSec s"
if (Test-Path $LogOut) { Get-Content $LogOut -ErrorAction SilentlyContinue | Select-Object -Last 50 }
if (Test-Path $LogErr) { Get-Content $LogErr -ErrorAction SilentlyContinue | Select-Object -Last 50 }
exit 1
