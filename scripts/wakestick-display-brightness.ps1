param(
  [Parameter(Mandatory = $false)]
  [ValidateRange(0, 100)]
  [int]$Brightness = 50,

  [Parameter(Mandatory = $false)]
  [string]$Url = "http://192.168.4.1"
)

$ErrorActionPreference = "Stop"

$base = $Url.TrimEnd("/")
$target = "$base/brightness?value=$Brightness"

Write-Host "Setting WakeStick display brightness to $Brightness% via $target"
Invoke-WebRequest -Uri $target -UseBasicParsing | Out-Null
Write-Host "Done."
