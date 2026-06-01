param(
    [int]$Port = 8765,
    [string]$ProjectRoot = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

if ([string]::IsNullOrWhiteSpace($ProjectRoot)) {
    $ProjectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
} else {
    $ProjectRoot = [System.IO.Path]::GetFullPath($ProjectRoot)
}

$agentPath = Join-Path $ProjectRoot "scripts\wakestick-stats-agent.ps1"
$secretsPath = Join-Path $ProjectRoot "include\local_secrets.h"

if (-not (Test-Path -LiteralPath $agentPath)) {
    throw "Stats agent not found: $agentPath"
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

function Get-LocalStatsToken {
    if (-not (Test-Path -LiteralPath $secretsPath)) {
        return ""
    }

    $line = Get-Content -LiteralPath $secretsPath |
        Where-Object { $_ -match '^\s*#define\s+LOCAL_STATS_TOKEN\s+"(.*)"\s*$' } |
        Select-Object -First 1

    if ($null -eq $line) {
        return ""
    }

    $raw = [regex]::Match($line, '^\s*#define\s+LOCAL_STATS_TOKEN\s+"(.*)"\s*$').Groups[1].Value
    return ConvertFrom-CStringLiteral $raw
}

$token = Get-LocalStatsToken
& $agentPath -Port $Port -Token $token
