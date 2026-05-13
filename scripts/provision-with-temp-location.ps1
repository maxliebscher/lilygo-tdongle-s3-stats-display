$ErrorActionPreference = "Stop"

$paths = @(
    "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\location",
    "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\location"
)

$previous = @{}

try {
    foreach ($path in $paths) {
        $item = Get-ItemProperty -Path $path -ErrorAction SilentlyContinue
        if ($item) {
            $previous[$path] = $item.Value
            Set-ItemProperty -Path $path -Name Value -Value Allow
        }
    }

    Start-Sleep -Seconds 2

    $script = Join-Path $PSScriptRoot "provision-windows-wifi.ps1"
    & $script
} finally {
    foreach ($path in $previous.Keys) {
        try {
            Set-ItemProperty -Path $path -Name Value -Value $previous[$path]
        } catch {
            Write-Warning "Could not restore $path to $($previous[$path])."
        }
    }
}

