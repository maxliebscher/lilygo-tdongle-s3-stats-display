param(
    [string]$TaskName = "WakeStick Stats Agent",
    [int]$Port = 8765,
    [switch]$RunNow,
    [switch]$Remove
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$starterPath = Join-Path $projectRoot "scripts\start-wakestick-stats-agent.ps1"

if ($Remove) {
    $task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    if ($null -ne $task) {
        Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false
        Write-Host "Removed scheduled task '$TaskName'."
    } else {
        Write-Host "Scheduled task '$TaskName' was not installed."
    }
    return
}

if (-not (Test-Path -LiteralPath $starterPath)) {
    throw "Starter script not found: $starterPath"
}

$powershell = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
$argument = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$starterPath`" -Port $Port -ProjectRoot `"$projectRoot`""

$action = New-ScheduledTaskAction `
    -Execute $powershell `
    -Argument $argument `
    -WorkingDirectory $projectRoot

$trigger = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$settings = New-ScheduledTaskSettingsSet `
    -AllowStartIfOnBatteries `
    -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit (New-TimeSpan -Days 30) `
    -MultipleInstances IgnoreNew `
    -RestartCount 999 `
    -RestartInterval (New-TimeSpan -Minutes 1) `
    -StartWhenAvailable

Register-ScheduledTask `
    -TaskName $TaskName `
    -Action $action `
    -Trigger $trigger `
    -Settings $settings `
    -Description "Starts the WakeStick local stats HTTP agent after Windows logon." `
    -Force | Out-Null

Write-Host "Installed scheduled task '$TaskName'."
Write-Host "It starts at Windows logon and listens on http://0.0.0.0:$Port/stats."

if ($RunNow) {
    Start-ScheduledTask -TaskName $TaskName
    Write-Host "Started scheduled task '$TaskName'."
}
