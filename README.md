# LilyGO T-Dongle-S3 Stats Display

System stats display firmware for the LilyGO T-Dongle-S3. The dongle connects
to WiFi, polls a tiny local Windows HTTP agent, and renders CPU/GPU/RAM on the
160x80 color TFT.

The current stats path is WiFi/LAN HTTP. It does not read system metrics over
USB. USB is used for power and flashing.

This repository is intentionally the stats-only package. The build preset
`stats_display` disables wake and public remote-wake polling.

The reference hardware is the LilyGO T-Dongle-S3. Other ESP32 boards need
different pins, display settings and possibly button logic.

## What it does

- Shows CPU, GPU and RAM percentages on the built-in color TFT.
- Includes multiple button-switchable display skins.
- Keeps the firmware non-blocking if the stats agent is unreachable.
- Provides a local setup WiFi for WiFi and stats endpoint configuration.
- Ships with a display diagnostic build for TFT bring-up.

## Hardware

- LilyGO T-Dongle-S3.
- A free USB-A port. The dongle plugs in directly; a USB-A extension cable is optional.
- Windows PC on the same WiFi/LAN for `scripts/wakestick-stats-agent.ps1`.

## Quick start

Install PlatformIO, then build:

```powershell
pio run -e stats_display
```

To flash, put the dongle into bootloader mode if normal upload fails:

1. Unplug the dongle.
2. Hold BOOT.
3. Plug it back in.
4. Release BOOT.
5. Run:

```powershell
pio run -e stats_display -t upload
```

On first boot the dongle opens a setup WiFi named `WakeStick-Setup-XXXX`.
Connect to it and open:

```text
http://192.168.4.1/
```

Enter WiFi and the stats endpoint.

## Windows stats agent

Start the agent on the PC you want to monitor:

```powershell
.\scripts\wakestick-stats-agent.ps1 -Token "CHANGE_ME_LONG_RANDOM_STATS_TOKEN"
```

Then configure the dongle:

```text
Stats URL:   http://YOUR-PC-LAN-IP:8765/stats
Stats token: CHANGE_ME_LONG_RANDOM_STATS_TOKEN
```

CPU and RAM are usually reliable. GPU is best effort because Windows exposes
different counters depending on driver and hardware.

The agent remains listening after Windows logon, but blocks while no client is
connected. System counters are refreshed only after an authorized stats request,
so a disconnected dongle does not cause continuous background CPU usage.

To start the stats agent automatically after Windows logon, install the
scheduled task:

```powershell
.\scripts\install-wakestick-stats-agent-task.ps1 -RunNow
```

The starter reads `LOCAL_STATS_TOKEN` from `include/local_secrets.h`, so the
token is not stored in the Task Scheduler arguments. Remove it with:

```powershell
.\scripts\install-wakestick-stats-agent-task.ps1 -Remove
```

If your router, hotspot or local IP address changes often, use the runner:

```powershell
.\scripts\wakestick-stats-runner.cmd
```

It starts the agent when needed, discovers the dongle on the current subnet,
updates the dongle's stats URL and adds a tray menu with Copy URL, Restart and
Exit. Console-only mode:

```powershell
.\scripts\wakestick-stats-runner.ps1 -CliOnly
```

For a one-shot health check without starting another agent or updating the
dongle, run:

```powershell
.\scripts\wakestick-stats-runner.ps1 -Once -NoStart -NoDongleUpdate
```

The runner also handles a disconnected dongle cleanly and reports it as not
found instead of failing under PowerShell StrictMode.

## Display

The firmware is tuned for the LilyGO T-Dongle-S3 ST7735 160x80 TFT. Backlight
defaults to 30 percent. A short BOOT press cycles display skins; a long press
toggles the display.

<p>
  <img src="docs/display-mockups/10-deep-violet-readable-bars.svg" alt="Deep Violet Readable Bars" width="260">
  <img src="docs/display-mockups/34-mono-data.svg" alt="Mono Data" width="260">
  <img src="docs/display-mockups/51-redline-instrument.svg" alt="Redline Instrument" width="260">
</p>

More renderings are in `docs/display-mockups`.

## Brightness helper

While connected to the dongle setup WiFi, you can change brightness from
Windows:

```powershell
.\scripts\wakestick-display-brightness.ps1 -Brightness 30 -Url "http://192.168.4.1"
```

After normal WiFi setup, replace the URL with the dongle LAN IP.

## Files you must keep private

Never commit:

- `include/local_secrets.h`
- `wakestick-secret.txt`
- `wakestick-provision-result.txt`
- local logs

Use `include/local_secrets.example.h` as a template only.

## Useful checks before publishing changes

```powershell
pio run -e stats_display
pio run -e diagnostic
rg -n "CHANGE_ME|local_secrets.h|YOUR_REAL_DOMAIN|token" .
```
