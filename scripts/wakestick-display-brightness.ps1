param(
  [Parameter(Mandatory = $false)]
  [ValidateRange(0, 100)]
  [int]$Brightness = 50,

  [Parameter(Mandatory = $false)]
  [string]$Url = "http://192.168.4.1",

  [Parameter(Mandatory = $false)]
  [string]$Token = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Token)) {
  $secretsPath = Join-Path (Split-Path -Parent $PSScriptRoot) "include\local_secrets.h"
  if (Test-Path -LiteralPath $secretsPath) {
    $match = Select-String -Path $secretsPath -Pattern '^\s*#define\s+LOCAL_WEB_TOKEN\s+"([^"]*)"' | Select-Object -First 1
    if ($match) {
      $Token = $match.Matches[0].Groups[1].Value
    }
  }
}

$base = $Url.TrimEnd("/")
$target = "$base/brightness?value=$Brightness"
$headers = @{}
if (-not [string]::IsNullOrWhiteSpace($Token)) {
  $headers["X-Auth-Token"] = $Token
}

Write-Host "Setting WakeStick display brightness to $Brightness% via $target"
Invoke-WebRequest -Uri $target -Method Post -Headers $headers -UseBasicParsing | Out-Null
Write-Host "Done."
