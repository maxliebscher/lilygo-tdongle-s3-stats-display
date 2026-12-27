param(
    [int]$MaxProfiles = 16,
    [string]$TargetMac = "",
    [string]$TargetHost = "",
    [string]$BroadcastIp = "",
    [string]$RemoteWakeUrl = "",
    [string]$RemoteWakeDeviceToken = "",
    [string]$StatsUrl = "",
    [string]$StatsToken = "",
    [string]$SecretPath = (Join-Path (Split-Path -Parent $PSScriptRoot) "wakestick-secret.txt"),
    [string]$OutputPath = (Join-Path (Split-Path -Parent $PSScriptRoot) "include\local_secrets.h")
)

$ErrorActionPreference = "Stop"

function Convert-ToCString {
    param([string]$Value)

    if ($null -eq $Value) {
        return ""
    }

    $builder = New-Object System.Text.StringBuilder
    foreach ($ch in $Value.ToCharArray()) {
        switch ($ch) {
            '"' { [void]$builder.Append('\"') }
            '\' { [void]$builder.Append('\\') }
            "`r" { [void]$builder.Append('\r') }
            "`n" { [void]$builder.Append('\n') }
            "`t" { [void]$builder.Append('\t') }
            default { [void]$builder.Append($ch) }
        }
    }
    return $builder.ToString()
}

function Get-WlanProfileNodeText {
    param(
        [xml]$Xml,
        [string]$XPath
    )

    $namespace = New-Object System.Xml.XmlNamespaceManager($Xml.NameTable)
    $namespace.AddNamespace("w", "http://www.microsoft.com/networking/WLAN/profile/v1")
    $node = $Xml.SelectSingleNode($XPath, $namespace)
    if ($node) {
        return $node.InnerText
    }
    return ""
}

function Get-ExportedWifiProfiles {
    $tempRoot = Join-Path $env:TEMP ("wakestick-wifi-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $tempRoot | Out-Null

    try {
        $exportOutput = & netsh wlan export profile key=clear folder="$tempRoot" 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw ($exportOutput | Out-String)
        }

        $profiles = @()
        foreach ($file in Get-ChildItem -LiteralPath $tempRoot -Filter "*.xml" -File) {
            [xml]$xml = Get-Content -LiteralPath $file.FullName -Raw
            $ssid = (Get-WlanProfileNodeText -Xml $xml -XPath "/w:WLANProfile/w:name").Trim()
            if ([string]::IsNullOrWhiteSpace($ssid) -or $ssid -like "WakeStick-Setup*") {
                continue
            }

            $password = Get-WlanProfileNodeText -Xml $xml -XPath "/w:WLANProfile/w:MSM/w:security/w:sharedKey/w:keyMaterial"
            $profiles += [pscustomobject]@{
                Ssid = $ssid
                Password = $password
                HasPassword = -not [string]::IsNullOrWhiteSpace($password)
            }
        }
        return $profiles
    } finally {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Convert-IPv4ToUInt32 {
    param([System.Net.IPAddress]$Address)

    $bytes = $Address.GetAddressBytes()
    [array]::Reverse($bytes)
    return [BitConverter]::ToUInt32($bytes, 0)
}

function Convert-UInt32ToIPv4 {
    param([uint32]$Value)

    $bytes = [BitConverter]::GetBytes($Value)
    [array]::Reverse($bytes)
    return [System.Net.IPAddress]::new($bytes).ToString()
}

function Format-MacAddress {
    param([System.Net.NetworkInformation.PhysicalAddress]$Address)

    $raw = $Address.ToString()
    if ([string]::IsNullOrWhiteSpace($raw)) {
        return ""
    }

    return (($raw -split '(.{2})' | Where-Object { $_ }) -join ':').ToUpperInvariant()
}

function Get-CurrentWirelessTargetInfo {
    foreach ($nic in [System.Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
        if ($nic.NetworkInterfaceType -ne [System.Net.NetworkInformation.NetworkInterfaceType]::Wireless80211) {
            continue
        }
        if ($nic.OperationalStatus -ne [System.Net.NetworkInformation.OperationalStatus]::Up) {
            continue
        }

        $props = $nic.GetIPProperties()
        $gateway = $props.GatewayAddresses |
            Where-Object { $_.Address.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork } |
            Select-Object -First 1
        if (-not $gateway) {
            continue
        }

        $unicast = $props.UnicastAddresses |
            Where-Object {
                $_.Address.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork -and
                $_.IPv4Mask -ne $null -and
                -not $_.Address.ToString().StartsWith("169.254.")
            } |
            Select-Object -First 1
        if (-not $unicast) {
            continue
        }

        $hostIp = $unicast.Address.ToString()
        if ($hostIp -like "192.168.4.*") {
            continue
        }

        $ipValue = Convert-IPv4ToUInt32 -Address $unicast.Address
        $maskValue = Convert-IPv4ToUInt32 -Address $unicast.IPv4Mask
        $broadcastValue = [uint32]($ipValue -bor ($maskValue -bxor [uint32]0xFFFFFFFF))

        return @{
            Mac = Format-MacAddress -Address $nic.GetPhysicalAddress()
            Host = $hostIp
            Broadcast = Convert-UInt32ToIPv4 -Value $broadcastValue
        }
    }
    return $null
}

Write-Host "Generating local WakeStick secrets header."
Write-Host "WiFi passwords will not be printed."

$profiles = @(Get-ExportedWifiProfiles | Select-Object -First $MaxProfiles)
if ($profiles.Count -eq 0) {
    throw "No saved Windows WiFi profiles with exportable settings found."
}

$targetInfo = Get-CurrentWirelessTargetInfo
if ([string]::IsNullOrWhiteSpace($TargetMac) -and $targetInfo) {
    $TargetMac = $targetInfo.Mac
}
if ([string]::IsNullOrWhiteSpace($TargetHost) -and $targetInfo) {
    $TargetHost = $targetInfo.Host
}
if ([string]::IsNullOrWhiteSpace($BroadcastIp) -and $targetInfo) {
    $BroadcastIp = $targetInfo.Broadcast
}

if ([string]::IsNullOrWhiteSpace($TargetMac) -or [string]::IsNullOrWhiteSpace($TargetHost)) {
    throw "Target MAC/IP could not be detected. Run from normal WiFi or pass -TargetMac and -TargetHost."
}
if ([string]::IsNullOrWhiteSpace($BroadcastIp)) {
    $BroadcastIp = "255.255.255.255"
}

$webToken = ""
if (Test-Path -LiteralPath $SecretPath) {
    $webToken = (Get-Content -LiteralPath $SecretPath -Raw).Trim()
}
if ([string]::IsNullOrWhiteSpace($webToken)) {
    $webToken = [guid]::NewGuid().ToString("N") + [guid]::NewGuid().ToString("N")
    Set-Content -LiteralPath $SecretPath -Value $webToken -Encoding UTF8
    Write-Host "Created local wakestick-secret.txt."
}

$generation = Get-Date -Format "yyyyMMddHHmmss"
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("#pragma once")
$lines.Add("")
$lines.Add("#define LOCAL_SECRET_GENERATION `"$generation`"")
$lines.Add("#define LOCAL_TARGET_MAC `"$(Convert-ToCString $TargetMac)`"")
$lines.Add("#define LOCAL_TARGET_HOST `"$(Convert-ToCString $TargetHost)`"")
$lines.Add("#define LOCAL_BROADCAST_IP `"$(Convert-ToCString $BroadcastIp)`"")
$lines.Add("#define LOCAL_WEB_TOKEN `"$(Convert-ToCString $webToken)`"")
$lines.Add("#define LOCAL_REMOTE_WAKE_URL `"$(Convert-ToCString $RemoteWakeUrl)`"")
$lines.Add("#define LOCAL_REMOTE_WAKE_DEVICE_TOKEN `"$(Convert-ToCString $RemoteWakeDeviceToken)`"")
$lines.Add("#define LOCAL_STATS_URL `"$(Convert-ToCString $StatsUrl)`"")
$lines.Add("#define LOCAL_STATS_TOKEN `"$(Convert-ToCString $StatsToken)`"")
$lines.Add("#define LOCAL_WIFI_PROFILE_COUNT $($profiles.Count)")
$lines.Add("")
$lines.Add("static const CompiledWifiProfile LOCAL_WIFI_PROFILES[] = {")
foreach ($profile in $profiles) {
    $ssid = Convert-ToCString $profile.Ssid
    $password = Convert-ToCString $profile.Password
    $lines.Add("  {`"$ssid`", `"$password`"},")
}
$lines.Add("};")

$outputDir = Split-Path -Parent $OutputPath
if (-not (Test-Path -LiteralPath $outputDir)) {
    New-Item -ItemType Directory -Path $outputDir | Out-Null
}
Set-Content -LiteralPath $OutputPath -Value $lines.ToArray() -Encoding UTF8

Write-Host "Wrote local secrets header: $OutputPath"
Write-Host "Profiles embedded: $($profiles.Count)"
Write-Host "Target embedded: $TargetHost / $TargetMac"
Write-Host "Broadcast embedded: $BroadcastIp"
if (-not [string]::IsNullOrWhiteSpace($RemoteWakeUrl)) {
    Write-Host "Public wake URL embedded: $RemoteWakeUrl"
}
if (-not [string]::IsNullOrWhiteSpace($RemoteWakeDeviceToken)) {
    Write-Host "Public wake device token embedded: yes"
}
if (-not [string]::IsNullOrWhiteSpace($StatsUrl)) {
    Write-Host "Stats URL embedded: $StatsUrl"
}
if (-not [string]::IsNullOrWhiteSpace($StatsToken)) {
    Write-Host "Stats token embedded: yes"
}
