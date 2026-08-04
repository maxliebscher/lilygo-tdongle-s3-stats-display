param(
    [int]$Port = 8765,
    [string]$ProjectRoot = "",
    [string]$DongleUrl = "http://wakestick.local",
    [switch]$CliOnly,
    [switch]$Once,
    [switch]$NoStart,
    [switch]$NoDongleUpdate
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

if ([string]::IsNullOrWhiteSpace($ProjectRoot)) {
    $ProjectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
} else {
    $ProjectRoot = [System.IO.Path]::GetFullPath($ProjectRoot)
}

$starterPath = Join-Path $ProjectRoot "scripts\start-wakestick-stats-agent.ps1"
$secretsPath = Join-Path $ProjectRoot "include\local_secrets.h"
$pidPath = Join-Path $ProjectRoot ".wakestick-stats-agent.pid"

if (-not (Test-Path -LiteralPath $starterPath)) {
    throw "Stats starter not found: $starterPath"
}

function ConvertFrom-CStringLiteral {
    param([string]$Value)

    $result = New-Object System.Text.StringBuilder
    for ($i = 0; $i -lt $Value.Length; $i++) {
        $char = $Value[$i]
        if ($char -ne '\') {
            [void]$result.Append($char)
            continue
        }

        $i++
        if ($i -ge $Value.Length) {
            [void]$result.Append('\')
            break
        }

        switch ($Value[$i]) {
            '"' { [void]$result.Append('"') }
            '\' { [void]$result.Append('\') }
            'n' { [void]$result.Append("`n") }
            'r' { [void]$result.Append("`r") }
            't' { [void]$result.Append("`t") }
            default { [void]$result.Append($Value[$i]) }
        }
    }
    return $result.ToString()
}

function Get-LocalSecretValue {
    param([string]$Name)

    if (-not (Test-Path -LiteralPath $secretsPath)) {
        return ""
    }

    $escapedName = [regex]::Escape($Name)
    $line = Get-Content -LiteralPath $secretsPath |
        Where-Object { $_ -match "^\s*#define\s+$escapedName\s+`"(.*)`"\s*$" } |
        Select-Object -First 1

    if ($null -eq $line) {
        return ""
    }

    $raw = [regex]::Match($line, "^\s*#define\s+$escapedName\s+`"(.*)`"\s*$").Groups[1].Value
    return ConvertFrom-CStringLiteral $raw
}

function Get-StatsToken {
    return Get-LocalSecretValue "LOCAL_STATS_TOKEN"
}

function Get-WebToken {
    return Get-LocalSecretValue "LOCAL_WEB_TOKEN"
}

function Get-ConfiguredStatsUrl {
    return Get-LocalSecretValue "LOCAL_STATS_URL"
}

function Get-LocalIPv4Addresses {
    $addresses = @()
    try {
        $addresses = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction Stop |
            Where-Object {
                $_.IPAddress -ne "127.0.0.1" -and
                $_.IPAddress -notlike "169.254*" -and
                $_.IPAddress -notlike "100.*" -and
                $_.InterfaceAlias -notmatch "Tailscale|Loopback|Bluetooth|vEthernet|Virtual" -and
                $_.PrefixOrigin -ne "WellKnown"
            } |
            Sort-Object InterfaceMetric, InterfaceAlias |
            Select-Object -ExpandProperty IPAddress -Unique
    } catch {
        $addresses = ipconfig |
            Select-String -Pattern "IPv4" |
            ForEach-Object {
                if ($_.Line -match '(\d{1,3}(?:\.\d{1,3}){3})') {
                    $matches[1]
                }
            } |
            Where-Object { $_ -ne "127.0.0.1" -and $_ -notlike "169.254*" -and $_ -notlike "100.*" } |
            Select-Object -Unique
    }

    return @($addresses)
}

function Get-StatsUrls {
    $urls = New-Object System.Collections.Generic.List[string]
    foreach ($address in Get-LocalIPv4Addresses) {
        $urls.Add("http://$address`:$Port/stats")
    }
    $urls.Add("http://127.0.0.1:$Port/stats")
    return $urls.ToArray()
}

function Get-PrimaryStatsUrl {
    $urls = @(Get-StatsUrls)
    if ($urls.Count -gt 0) {
        return $urls[0]
    }
    return "http://127.0.0.1:$Port/stats"
}

function Get-PrimaryIPv4Address {
    $addresses = @(Get-LocalIPv4Addresses)
    if ($addresses.Count -gt 0) {
        return $addresses[0]
    }
    return ""
}

function Get-SubnetScanHosts {
    $address = Get-PrimaryIPv4Address
    if ($address -notmatch '^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$') {
        return @()
    }

    $prefix = "$($matches[1]).$($matches[2]).$($matches[3])"
    $self = [int]$matches[4]
    $hosts = New-Object System.Collections.Generic.List[string]
    for ($i = 1; $i -le 254; $i++) {
        if ($i -eq $self) {
            continue
        }
        $hosts.Add("$prefix.$i")
    }
    return $hosts.ToArray()
}

function Test-TcpPort {
    param(
        [string]$HostName,
        [int]$PortNumber,
        [int]$TimeoutMs = 1000
    )

    $client = [System.Net.Sockets.TcpClient]::new()
    try {
        $async = $client.BeginConnect($HostName, $PortNumber, $null, $null)
        if (-not $async.AsyncWaitHandle.WaitOne($TimeoutMs)) {
            return $false
        }
        $client.EndConnect($async)
        return $true
    } catch {
        return $false
    } finally {
        $client.Close()
    }
}

function Test-AgentListening {
    return (Test-TcpPort -HostName "127.0.0.1" -PortNumber $Port)
}

function Test-DongleStatus {
    param([string]$BaseUrl)

    $webToken = Get-WebToken
    if ([string]::IsNullOrWhiteSpace($webToken)) {
        return [pscustomobject]@{
            Ok = $false
            Message = "missing web token"
            Body = ""
        }
    }

    try {
        $response = Invoke-WebRequest `
            -Uri ($BaseUrl.TrimEnd('/') + "/status") `
            -Headers @{ "X-Auth-Token" = $webToken } `
            -UseBasicParsing `
            -TimeoutSec 2

        $body = [string]$response.Content
        return [pscustomobject]@{
            Ok = ($response.StatusCode -eq 200 -and $body -match '"wifi"' -and $body -match '"target_status"')
            Message = "$($response.StatusCode)"
            Body = $body
        }
    } catch {
        return [pscustomobject]@{
            Ok = $false
            Message = $_.Exception.Message
            Body = ""
        }
    }
}

function Find-DongleBaseUrl {
    $direct = Test-DongleStatus $DongleUrl
    if ($direct.Ok) {
        return $DongleUrl.TrimEnd('/')
    }

    foreach ($hostAddress in Get-SubnetScanHosts) {
        if (-not (Test-TcpPort -HostName $hostAddress -PortNumber 80 -TimeoutMs 80)) {
            continue
        }

        $candidate = "http://$hostAddress"
        $probe = Test-DongleStatus $candidate
        if ($probe.Ok) {
            return $candidate
        }
    }

    return ""
}

function Invoke-StatsRequest {
    param([string]$Url)

    $token = Get-StatsToken
    try {
        $headers = @{}
        if (-not [string]::IsNullOrWhiteSpace($token)) {
            $headers["Authorization"] = "Bearer $token"
        }
        $response = Invoke-WebRequest -Uri $Url -Headers $headers -UseBasicParsing -TimeoutSec 3
        return [pscustomobject]@{
            Ok = $true
            Body = $response.Content
            Error = ""
        }
    } catch {
        return [pscustomobject]@{
            Ok = $false
            Body = ""
            Error = $_.Exception.Message
        }
    }
}

function Update-DongleStatsUrl {
    if ($NoDongleUpdate) {
        return [pscustomobject]@{
            Ok = $false
            Message = "disabled"
        }
    }

    $webToken = Get-WebToken
    if ([string]::IsNullOrWhiteSpace($webToken)) {
        return [pscustomobject]@{
            Ok = $false
            Message = "missing web token"
        }
    }

    $statsUrl = Get-PrimaryStatsUrl
    try {
        $dongleBaseUrl = Find-DongleBaseUrl
        if ([string]::IsNullOrWhiteSpace($dongleBaseUrl)) {
            return [pscustomobject]@{
                Ok = $false
                Message = "dongle not found"
            }
        }

        $endpoint = $dongleBaseUrl + "/stats-url"
        $body = "statsurl=$([uri]::EscapeDataString($statsUrl))"
        $response = Invoke-WebRequest `
            -Uri $endpoint `
            -Method Post `
            -Headers @{ "X-Auth-Token" = $webToken } `
            -Body $body `
            -ContentType "application/x-www-form-urlencoded" `
            -UseBasicParsing `
            -TimeoutSec 4

        return [pscustomobject]@{
            Ok = ($response.StatusCode -ge 200 -and $response.StatusCode -lt 300)
            Message = "$($response.StatusCode) $dongleBaseUrl -> $statsUrl"
        }
    } catch {
        return [pscustomobject]@{
            Ok = $false
            Message = $_.Exception.Message
        }
    }
}

function Start-Agent {
    if (Test-AgentListening) {
        return $null
    }

    $powershell = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
    $arguments = @(
        "-NoProfile",
        "-ExecutionPolicy", "Bypass",
        "-WindowStyle", "Hidden",
        "-File", "`"$starterPath`"",
        "-Port", "$Port",
        "-ProjectRoot", "`"$ProjectRoot`""
    ) -join " "

    $process = Start-Process -FilePath $powershell -ArgumentList $arguments -WorkingDirectory $ProjectRoot -WindowStyle Hidden -PassThru
    Set-Content -LiteralPath $pidPath -Value $process.Id -Encoding ASCII

    for ($i = 0; $i -lt 20; $i++) {
        if (Test-AgentListening) {
            return $process
        }
        Start-Sleep -Milliseconds 250
    }

    return $process
}

function Stop-RunnerAgent {
    if (-not (Test-Path -LiteralPath $pidPath)) {
        return
    }

    $pidText = (Get-Content -LiteralPath $pidPath -Raw).Trim()
    if ($pidText -match '^\d+$') {
        $process = Get-Process -Id ([int]$pidText) -ErrorAction SilentlyContinue
        if ($null -ne $process) {
            Stop-Process -Id $process.Id -Force
        }
    }

    Remove-Item -LiteralPath $pidPath -Force -ErrorAction SilentlyContinue
}

function Restart-Agent {
    Stop-RunnerAgent
    Start-Sleep -Milliseconds 500
    [void](Start-Agent)
}

function Write-Status {
    Clear-Host
    Write-Host "WakeStick Stats Runner" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "Project: $ProjectRoot"
    Write-Host "Port:    $Port"
    Write-Host "Agent:   $(if (Test-AgentListening) { 'listening' } else { 'not listening' })"
    $foundDongle = Find-DongleBaseUrl
    Write-Host "Dongle:  $(if ([string]::IsNullOrWhiteSpace($foundDongle)) { $DongleUrl + ' / not found' } else { $foundDongle })"
    Write-Host ""

    $configuredUrl = Get-ConfiguredStatsUrl
    if (-not [string]::IsNullOrWhiteSpace($configuredUrl)) {
        Write-Host "Configured in local_secrets.h:"
        Write-Host "  $configuredUrl"
        Write-Host ""
    }

    Write-Host "Current URLs for the dongle setup:"
    foreach ($url in Get-StatsUrls) {
        Write-Host "  $url"
    }
    Write-Host ""

    $probe = Invoke-StatsRequest "http://127.0.0.1:$Port/stats"
    if ($probe.Ok) {
        Write-Host "Local test: OK $($probe.Body)" -ForegroundColor Green
    } else {
        Write-Host "Local test: FAILED $($probe.Error)" -ForegroundColor Red
    }

    $dongleUpdate = Update-DongleStatsUrl
    if ($dongleUpdate.Ok) {
        Write-Host "Dongle update: OK $($dongleUpdate.Message)" -ForegroundColor Green
    } else {
        Write-Host "Dongle update: $($dongleUpdate.Message)" -ForegroundColor Yellow
    }
}

if (-not $NoStart) {
    [void](Start-Agent)
}

if ($Once) {
    Write-Status
    return
}

if ($CliOnly) {
    while ($true) {
        Write-Status
        Write-Host ""
        Write-Host "Press Ctrl+C to close this runner. The agent keeps running if it was already started elsewhere."
        Start-Sleep -Seconds 5
    }
}

try {
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing

    $notifyIcon = [System.Windows.Forms.NotifyIcon]::new()
    $notifyIcon.Icon = [System.Drawing.SystemIcons]::Application
    $notifyIcon.Visible = $true

    $menu = [System.Windows.Forms.ContextMenuStrip]::new()
    $statusItem = $menu.Items.Add("Starting...")
    $statusItem.Enabled = $false

    $copyItem = $menu.Items.Add("Copy current stats URL")
    $copyItem.add_Click({
        [System.Windows.Forms.Clipboard]::SetText((Get-PrimaryStatsUrl))
    })

    $restartItem = $menu.Items.Add("Restart agent")
    $restartItem.add_Click({
        Restart-Agent
    })

    $openItem = $menu.Items.Add("Open local stats JSON")
    $openItem.add_Click({
        Start-Process "http://127.0.0.1:$Port/stats"
    })

    $pushItem = $menu.Items.Add("Update dongle stats URL")
    $pushItem.add_Click({
        [void](Update-DongleStatsUrl)
        Update-TrayStatus
    })

    [void]$menu.Items.Add("-")
    $exitItem = $menu.Items.Add("Exit runner")
    $exitItem.add_Click({
        $notifyIcon.Visible = $false
        [System.Windows.Forms.Application]::Exit()
    })

    $notifyIcon.ContextMenuStrip = $menu

    function Update-TrayStatus {
        $primaryUrl = Get-PrimaryStatsUrl
        $listening = Test-AgentListening
        if ($listening) {
            [void](Update-DongleStatsUrl)
        }
        $statusItem.Text = if ($listening) { "Agent listening on $primaryUrl" } else { "Agent not listening" }
        $notifyIcon.Text = if ($listening) { "WakeStick stats: $primaryUrl" } else { "WakeStick stats: offline" }
    }

    $timer = [System.Windows.Forms.Timer]::new()
    $timer.Interval = 5000
    $timer.add_Tick({
        Update-TrayStatus
    })
    $timer.Start()
    Update-TrayStatus

    Write-Status
    Write-Host ""
    Write-Host "Tray icon is running. Right-click it for Copy URL, Restart and Exit."
    [System.Windows.Forms.Application]::Run()
} catch {
    Write-Warning "Tray UI could not start: $($_.Exception.Message)"
    Write-Status
}
