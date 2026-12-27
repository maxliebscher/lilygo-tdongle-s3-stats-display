param(
    [int]$Port = 8765,
    [string]$Token = ""
)

$ErrorActionPreference = "Stop"

function Get-GpuLoad {
    try {
        $samples = Get-Counter '\GPU Engine(*)\Utilization Percentage' -ErrorAction Stop
        $sum = ($samples.CounterSamples |
            Where-Object { $_.InstanceName -match 'engtype_3d|engtype_compute|engtype_copy|engtype_video' } |
            Measure-Object -Property CookedValue -Sum).Sum

        if ($null -eq $sum) {
            return -1
        }
        return [Math]::Min(100, [Math]::Max(0, [int][Math]::Round($sum)))
    } catch {
        return -1
    }
}

function Get-ProcessCpuLoad {
    try {
        $cores = [Math]::Max(1, [Environment]::ProcessorCount)
        $first = (Get-Process | Measure-Object -Property CPU -Sum).Sum
        $start = Get-Date
        Start-Sleep -Milliseconds 750
        $second = (Get-Process | Measure-Object -Property CPU -Sum).Sum
        $elapsed = [Math]::Max(0.1, ((Get-Date) - $start).TotalSeconds)
        $value = (($second - $first) / $elapsed / $cores) * 100
        return [Math]::Min(100, [Math]::Max(0, [int][Math]::Round($value)))
    } catch {
        return -1
    }
}

function Get-RamLoad {
    try {
        Add-Type -AssemblyName Microsoft.VisualBasic -ErrorAction Stop
        $info = [Microsoft.VisualBasic.Devices.ComputerInfo]::new()
        $total = [double]$info.TotalPhysicalMemory
        $free = [double]$info.AvailablePhysicalMemory
        if ($total -le 0) {
            return -1
        }
        return [Math]::Min(100, [Math]::Max(0, [int][Math]::Round((($total - $free) / $total) * 100)))
    } catch {
        return -1
    }
}

function Get-Stats {
    return [ordered]@{
        cpu = Get-ProcessCpuLoad
        gpu = Get-GpuLoad
        ram = Get-RamLoad
        ts = (Get-Date).ToUniversalTime().ToString("o")
    }
}

function Read-BoundedLine {
    param(
        [System.IO.StreamReader]$Reader,
        [int]$MaxLength = 4096
    )

    $sb = [System.Text.StringBuilder]::new()
    while ($true) {
        $ch = $Reader.Read()
        if ($ch -eq -1) {
            if ($sb.Length -eq 0) {
                return $null
            }
            return $sb.ToString()
        }
        if ($ch -eq 10) {
            if ($sb.Length -gt 0 -and $sb[$sb.Length - 1] -eq "`r") {
                $sb.Length -= 1
            }
            return $sb.ToString()
        }
        if ($sb.Length -ge $MaxLength) {
            throw [System.IO.InvalidDataException]::new("HTTP line exceeds maximum length")
        }
        [void]$sb.Append([char]$ch)
    }
}

function Read-HttpRequest {
    param([System.IO.Stream]$Stream)

    $maxHeaders = 32
    $maxLineLength = 4096

    try {
        $reader = [System.IO.StreamReader]::new($Stream, [System.Text.Encoding]::ASCII, $false, 1024, $true)
        $requestLine = Read-BoundedLine -Reader $reader -MaxLength $maxLineLength
        if ([string]::IsNullOrWhiteSpace($requestLine)) {
            return $null
        }

        $headers = @{}
        $headerCount = 0
        while ($true) {
            $line = Read-BoundedLine -Reader $reader -MaxLength $maxLineLength
            if ([string]::IsNullOrEmpty($line)) {
                break
            }
            $headerCount++
            if ($headerCount -gt $maxHeaders) {
                return $null
            }
            $separator = $line.IndexOf(':')
            if ($separator -gt 0) {
                $name = $line.Substring(0, $separator).Trim().ToLowerInvariant()
                $value = $line.Substring($separator + 1).Trim()
                $headers[$name] = $value
            }
        }

        $parts = $requestLine -split ' '
        if ($parts.Count -lt 2) {
            return $null
        }

        return [pscustomobject]@{
            Method = $parts[0]
            Target = $parts[1]
            Headers = $headers
        }
    } catch {
        return $null
    }
}

function Write-HttpResponse {
    param(
        [System.IO.Stream]$Stream,
        [int]$Status,
        [string]$Reason,
        [string]$Body,
        [string]$ContentType = "application/json; charset=utf-8"
    )

    $bodyBytes = [System.Text.Encoding]::UTF8.GetBytes($Body)
    $header = "HTTP/1.1 $Status $Reason`r`nContent-Type: $ContentType`r`nContent-Length: $($bodyBytes.Length)`r`nCache-Control: no-store`r`nConnection: close`r`n`r`n"
    $headerBytes = [System.Text.Encoding]::ASCII.GetBytes($header)
    $Stream.Write($headerBytes, 0, $headerBytes.Length)
    $Stream.Write($bodyBytes, 0, $bodyBytes.Length)
}

function Test-Token {
    param(
        [hashtable]$Headers,
        [string]$ExpectedToken
    )

    if ([string]::IsNullOrWhiteSpace($ExpectedToken)) {
        return $true
    }

    $auth = $Headers['authorization']
    if ([string]::IsNullOrWhiteSpace($auth)) {
        return $false
    }

    return [System.String]::Equals($auth, "Bearer $ExpectedToken", [System.StringComparison]::Ordinal)
}

$listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Any, $Port)
$listener.Start()
Write-Host "WakeStick stats agent listening on http://0.0.0.0:$Port/stats"
if (-not [string]::IsNullOrWhiteSpace($Token)) {
    Write-Host "Bearer token required."
}

$cachedBody = (@{ cpu = -1; gpu = -1; ram = -1; ts = (Get-Date).ToUniversalTime().ToString("o") } | ConvertTo-Json -Compress)
$lastStatsRefresh = [DateTime]::MinValue

function Update-StatsCache {
    try {
        $script:cachedBody = Get-Stats | ConvertTo-Json -Compress
        $script:lastStatsRefresh = Get-Date
    } catch {
        $script:cachedBody = (@{ cpu = -1; gpu = -1; ram = -1; error = "stats_failed"; ts = (Get-Date).ToUniversalTime().ToString("o") } | ConvertTo-Json -Compress)
        $script:lastStatsRefresh = Get-Date
    }
}

Update-StatsCache

try {
    while ($true) {
        # Block until a client connects. This keeps the autostart agent effectively
        # idle when no dongle is present instead of polling and collecting stats.
        $client = $listener.AcceptTcpClient()
        $client.ReceiveTimeout = 2000
        $client.SendTimeout = 2000
        $refreshAfterResponse = $false
        try {
            $stream = $client.GetStream()
            $stream.ReadTimeout = 2000
            $stream.WriteTimeout = 2000
            $request = Read-HttpRequest -Stream $stream
            if ($null -eq $request) {
                continue
            }

            $target = [Uri]::UnescapeDataString(($request.Target -split '\?')[0])
            if ($request.Method -ne 'GET' -or $target -ne '/stats') {
                Write-HttpResponse -Stream $stream -Status 404 -Reason "Not Found" -Body '{"ok":false,"error":"not_found"}'
                continue
            }

            if (-not (Test-Token -Headers $request.Headers -ExpectedToken $Token)) {
                Write-HttpResponse -Stream $stream -Status 403 -Reason "Forbidden" -Body '{"ok":false,"error":"forbidden"}'
                continue
            }

            $refreshAfterResponse = (((Get-Date) - $lastStatsRefresh).TotalSeconds -ge 5)
            Write-HttpResponse -Stream $stream -Status 200 -Reason "OK" -Body $cachedBody
        } catch {
            try {
                Write-HttpResponse -Stream $client.GetStream() -Status 500 -Reason "Internal Server Error" -Body '{"ok":false,"error":"internal"}'
            } catch {
            }
        } finally {
            $client.Close()
            if ($refreshAfterResponse) {
                # Refresh after responding so a slow performance-counter sample
                # never delays the dongle's HTTP request.
                Update-StatsCache
            }
        }
    }
} finally {
    $listener.Stop()
}
