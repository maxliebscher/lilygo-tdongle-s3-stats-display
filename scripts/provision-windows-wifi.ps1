param(
    [string]$SetupSsid = "",
    [string]$SetupPassword = "",
    [string]$SetupUrl = "http://192.168.4.1/config",
    [int]$MaxProfiles = 16,
    [string]$TargetMac = "",
    [string]$TargetHost = "",
    [string]$BroadcastIp = "",
    [string]$ResultPath = (Join-Path (Split-Path -Parent $PSScriptRoot) "wakestick-provision-result.txt"),
    [string]$SecretPath = (Join-Path (Split-Path -Parent $PSScriptRoot) "wakestick-secret.txt")
)

$ErrorActionPreference = "Stop"

function Invoke-Netsh {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Args)
    $output = & netsh @Args 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw ($output | Out-String)
    }
    return $output
}

function Get-SavedWifiProfiles {
    $profiles = Invoke-Netsh wlan show profiles
    $names = New-Object System.Collections.Generic.List[string]

    foreach ($line in $profiles) {
        if ($line -match '^\s*[^:]+:\s*(.+?)\s*$') {
            $name = $Matches[1].Trim()
            if ($name.Length -gt 0 -and
                $name -ne "<Kein>" -and
                $name -notmatch '^\s*$' -and
                -not $names.Contains($name)) {
                $names.Add($name)
            }
        }
    }

    return @($names)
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
            try {
                [xml]$xml = Get-Content -LiteralPath $file.FullName -Raw
                $ssid = (Get-WlanProfileNodeText -Xml $xml -XPath "/w:WLANProfile/w:name").Trim()
                if ([string]::IsNullOrWhiteSpace($ssid)) {
                    continue
                }
                if ($ssid -like "WakeStick-Setup*") {
                    continue
                }

                $password = Get-WlanProfileNodeText -Xml $xml -XPath "/w:WLANProfile/w:MSM/w:security/w:sharedKey/w:keyMaterial"
                $profiles += [pscustomobject]@{
                    Ssid = $ssid
                    Password = $password
                    HasPassword = -not [string]::IsNullOrWhiteSpace($password)
                }
            } catch {
                Write-Host "Could not parse one exported WLAN profile; skipping it."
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
    $interfaces = [System.Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()

    foreach ($nic in $interfaces) {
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

        $ipValue = Convert-IPv4ToUInt32 -Address $unicast.Address
        $maskValue = Convert-IPv4ToUInt32 -Address $unicast.IPv4Mask
        $broadcastValue = [uint32]($ipValue -bor ($maskValue -bxor [uint32]0xFFFFFFFF))

        return @{
            Interface = $nic.Name
            Mac = Format-MacAddress -Address $nic.GetPhysicalAddress()
            Host = $unicast.Address.ToString()
            Broadcast = Convert-UInt32ToIPv4 -Value $broadcastValue
        }
    }

    return $null
}

function Ensure-SetupWifiProfile {
    param(
        [string]$Ssid,
        [string]$Passphrase
    )

    if ([string]::IsNullOrWhiteSpace($Ssid)) {
        throw "Setup SSID is required."
    }
    if ([string]::IsNullOrWhiteSpace($Passphrase) -or $Passphrase.Length -lt 8) {
        throw "Setup WPA2 passphrase must be at least 8 characters."
    }

    $escapedSsid = [System.Security.SecurityElement]::Escape($Ssid)
    $escapedPass = [System.Security.SecurityElement]::Escape($Passphrase)

    $profileXml = @"
<?xml version="1.0"?>
<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1">
  <name>$escapedSsid</name>
  <SSIDConfig>
    <SSID>
      <name>$escapedSsid</name>
    </SSID>
  </SSIDConfig>
  <connectionType>ESS</connectionType>
  <connectionMode>manual</connectionMode>
  <MSM>
    <security>
      <authEncryption>
        <authentication>WPA2PSK</authentication>
        <encryption>AES</encryption>
        <useOneX>false</useOneX>
      </authEncryption>
      <sharedKey>
        <keyType>passPhrase</keyType>
        <protected>false</protected>
        <keyMaterial>$escapedPass</keyMaterial>
      </sharedKey>
    </security>
  </MSM>
</WLANProfile>
"@

    $path = Join-Path $env:TEMP ("wakestick-wpa2-wifi-profile-" + [guid]::NewGuid().ToString("N") + ".xml")
    Set-Content -LiteralPath $path -Value $profileXml -Encoding UTF8
    try {
        Invoke-Netsh wlan add profile filename="$path" | Out-Null
    } finally {
        Remove-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
    }
}

function Test-WakeStickSetupTarget {
    param(
        [string]$ExpectedSsid,
        [string]$BaseUrl = "http://192.168.4.1/"
    )

    $ifaceOutput = (& netsh wlan show interfaces 2>&1) | Out-String
    $ssidMatch = [regex]::Match($ifaceOutput, '(?m)^\s*SSID\s*:\s*(.+?)\s*$')
    if (-not $ssidMatch.Success -or $ssidMatch.Groups[1].Value.Trim() -ne $ExpectedSsid) {
        throw "Refusing to send WiFi credentials: active WLAN SSID does not match expected setup AP '$ExpectedSsid'."
    }

    $response = Invoke-WebRequest -UseBasicParsing -Uri $BaseUrl -TimeoutSec 5
    $html = [string]$response.Content
    if ($response.StatusCode -ne 200 -or $html -notmatch 'Workstation Dongle Setup' -or $html -notmatch 'action="/config"') {
        throw "Refusing to send WiFi credentials: target at $BaseUrl did not verify as the WakeStick setup portal."
    }
}

function Wait-ForHttp {
    param(
        [string]$Url,
        [int]$Seconds = 30
    )

    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        try {
            $response = Invoke-WebRequest -UseBasicParsing -Uri $Url -TimeoutSec 3
            if ($response.StatusCode -ge 200 -and $response.StatusCode -lt 500) {
                return $true
            }
        } catch {
            Start-Sleep -Milliseconds 700
        }
    }
    return $false
}

function Get-ExistingSetupValues {
    param([string]$Url)

    $values = @{}
    try {
        $html = (Invoke-WebRequest -UseBasicParsing -Uri $Url -TimeoutSec 8).Content
    } catch {
        return $values
    }

    $matches = [regex]::Matches($html, '<input[^>]+name="([^"]+)"[^>]*value="([^"]*)"')
    foreach ($match in $matches) {
        $name = [System.Net.WebUtility]::HtmlDecode($match.Groups[1].Value)
        $value = [System.Net.WebUtility]::HtmlDecode($match.Groups[2].Value)
        $values[$name] = $value
    }

    return $values
}

Write-Host "WakeStick provisioning started."
Write-Host "All saved Windows WiFi profiles will be copied up to the firmware limit."
Write-Host "WiFi passwords will not be printed."

$preferredWebToken = ""
if (Test-Path -LiteralPath $SecretPath) {
    $preferredWebToken = (Get-Content -LiteralPath $SecretPath -Raw).Trim()
    if ($preferredWebToken.Length -gt 0) {
        Write-Host "Using local web token from wakestick-secret.txt."
    }
}

$targetInfo = Get-CurrentWirelessTargetInfo
if ($targetInfo) {
    if ($targetInfo.Host -like "192.168.4.*") {
        Write-Host "Current WiFi is the WakeStick setup network; not using it as wake target."
        $targetInfo = $null
    } else {
        Write-Host "Detected wake target from current WiFi adapter: $($targetInfo.Host) / $($targetInfo.Mac)"
    }
} else {
    Write-Host "Could not auto-detect current WiFi target adapter."
}

if (-not [string]::IsNullOrWhiteSpace($TargetMac) -or
    -not [string]::IsNullOrWhiteSpace($TargetHost) -or
    -not [string]::IsNullOrWhiteSpace($BroadcastIp)) {
    Write-Host "Using wake target overrides supplied as script parameters where present."
}

$form = @{}
$profileSummary = New-Object System.Collections.Generic.List[string]
for ($i = 0; $i -lt $MaxProfiles; $i++) {
    $form["ssid$i"] = ""
    $form["pass$i"] = ""
}

$savedProfiles = @(Get-ExportedWifiProfiles)

if ($savedProfiles.Count -eq 0) {
    Write-Host "Could not export WLAN keys; falling back to SSID list without passwords."
    $savedProfiles = @(Get-SavedWifiProfiles |
        Where-Object { $_ -notlike "WakeStick-Setup*" } |
        ForEach-Object {
            [pscustomobject]@{
                Ssid = $_
                Password = ""
                HasPassword = $false
            }
        })
}

if ($savedProfiles.Count -eq 0) {
    throw "No saved Windows WiFi profiles found."
}

if ($savedProfiles.Count -gt $MaxProfiles) {
    Write-Host "Found $($savedProfiles.Count) profiles; sending first $MaxProfiles."
} else {
    Write-Host "Found $($savedProfiles.Count) profiles."
}

for ($i = 0; $i -lt $savedProfiles.Count -and $i -lt $MaxProfiles; $i++) {
    $ssid = $savedProfiles[$i].Ssid
    $form["ssid$i"] = $ssid
    $form["pass$i"] = $savedProfiles[$i].Password
    if ($savedProfiles[$i].HasPassword) {
        Write-Host "Found '$ssid' with stored key."
        $profileSummary.Add("$i`t$ssid`tkey=yes")
    } else {
        Write-Host "Found '$ssid' without stored key or as open network."
        $profileSummary.Add("$i`t$ssid`tkey=no")
    }
}

if ([string]::IsNullOrWhiteSpace($SetupSsid)) {
    $SetupSsid = (Read-Host "Enter the WakeStick setup SSID shown on the dongle (e.g. WakeStick-Setup-XXXX)").Trim()
}
if ([string]::IsNullOrWhiteSpace($SetupSsid)) {
    throw "Setup SSID is required."
}

if ([string]::IsNullOrWhiteSpace($SetupPassword)) {
    $SetupPassword = (Read-Host "Enter the WPA2 setup passphrase shown on the dongle").Trim()
}
if ([string]::IsNullOrWhiteSpace($SetupPassword) -or $SetupPassword.Length -lt 8) {
    throw "A valid WPA2 setup passphrase (at least 8 characters) is required."
}

Write-Host "Connecting to WPA2 setup WiFi '$SetupSsid'..."
Ensure-SetupWifiProfile -Ssid $SetupSsid -Passphrase $SetupPassword
Invoke-Netsh wlan connect name="$SetupSsid" ssid="$SetupSsid" | Out-Null

if (-not (Wait-ForHttp -Url "http://192.168.4.1/" -Seconds 40)) {
    Write-Host ""
    Write-Host "Automatic WiFi switch did not reach the WakeStick."
    Write-Host "Please connect this PC manually to '$SetupSsid' now."
    Write-Host "If it is not visible, unplug/replug the stick normally and wait 30 seconds."
    Read-Host "Press Enter after Windows is connected to '$SetupSsid'"

    if (-not (Wait-ForHttp -Url "http://192.168.4.1/" -Seconds 60)) {
        throw "Could not reach WakeStick setup page at http://192.168.4.1/."
    }
}

$existing = Get-ExistingSetupValues -Url "http://192.168.4.1/"
foreach ($name in @("mac", "host", "bcast", "webtok", "remoteurl", "remotetok", "statsurl", "statstok")) {
    if ($existing.ContainsKey($name)) {
        $form[$name] = $existing[$name]
    }
}

if ($targetInfo) {
    $form["mac"] = $targetInfo.Mac
    $form["host"] = $targetInfo.Host
    $form["bcast"] = $targetInfo.Broadcast
}

if (-not [string]::IsNullOrWhiteSpace($TargetMac)) {
    $form["mac"] = $TargetMac
}
if (-not [string]::IsNullOrWhiteSpace($TargetHost)) {
    $form["host"] = $TargetHost
}
if (-not [string]::IsNullOrWhiteSpace($BroadcastIp)) {
    $form["bcast"] = $BroadcastIp
}

if (-not $form.ContainsKey("bcast") -or [string]::IsNullOrWhiteSpace($form["bcast"])) {
    $form["bcast"] = "255.255.255.255"
}

foreach ($name in @("mac", "host", "webtok")) {
    if (-not $form.ContainsKey($name) -or [string]::IsNullOrWhiteSpace($form[$name])) {
        if ($name -eq "mac") {
            if ($targetInfo -and -not [string]::IsNullOrWhiteSpace($targetInfo.Mac)) {
                $form[$name] = $targetInfo.Mac
                Write-Host "Using detected target MAC."
            } else {
                $form[$name] = Read-Host "Target MAC is empty; enter wake target MAC, e.g. AA:BB:CC:DD:EE:FF"
            }
        } elseif ($name -eq "host") {
            if ($targetInfo -and -not [string]::IsNullOrWhiteSpace($targetInfo.Host)) {
                $form[$name] = $targetInfo.Host
                Write-Host "Using detected target IP."
            } else {
                $form[$name] = Read-Host "Target IP/hostname is empty; enter target IP/hostname, e.g. 192.168.2.50"
            }
        } else {
            if (-not [string]::IsNullOrWhiteSpace($preferredWebToken)) {
                $form[$name] = $preferredWebToken
                Write-Host "Using local web token from secret file."
            } else {
                $generatedToken = [guid]::NewGuid().ToString("N") + [guid]::NewGuid().ToString("N")
                $enteredToken = Read-Host "Web token is empty; press Enter to use generated token or type your own"
                if ([string]::IsNullOrWhiteSpace($enteredToken)) {
                    $form[$name] = $generatedToken
                    Write-Host "Generated web token will be stored on the dongle."
                    Set-Content -LiteralPath $ResultPath -Value @(
                        "WakeStick provision result",
                        "Generated: $(Get-Date -Format s)",
                        "WebToken=$generatedToken"
                    ) -Encoding UTF8
                    Write-Host "Generated web token saved locally to: $ResultPath"
                } else {
                    $form[$name] = $enteredToken
                }
            }
        }
    }
}

Test-WakeStickSetupTarget -ExpectedSsid $SetupSsid -BaseUrl "http://192.168.4.1/"

Write-Host "Sending configuration to WakeStick..."
Invoke-WebRequest -UseBasicParsing -Uri $SetupUrl -Method Post -Body $form -TimeoutSec 15 | Out-Null
$summaryPath = Join-Path (Split-Path -Parent $PSScriptRoot) "wakestick-provision-summary.txt"
Set-Content -LiteralPath $summaryPath -Value @(
    "WakeStick provision summary",
    "Generated: $(Get-Date -Format s)",
    "TargetHost=$($form["host"])",
    "TargetMac=$($form["mac"])",
    "Broadcast=$($form["bcast"])",
    "",
    "Profiles:"
) -Encoding UTF8
Add-Content -LiteralPath $summaryPath -Value $profileSummary.ToArray() -Encoding UTF8
Write-Host "Non-secret summary saved locally to: $summaryPath"
Write-Host "Configuration sent. WakeStick is rebooting."

Write-Host "Done. Please reconnect this PC to your normal internet WiFi manually."
