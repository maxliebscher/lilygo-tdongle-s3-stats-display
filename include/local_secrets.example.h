#pragma once

// Copy this file to include/local_secrets.h for a fully preconfigured build.
// Keep include/local_secrets.h private. It is ignored by .gitignore.
//
// You can also skip this file and configure the dongle through its setup WiFi.

#define LOCAL_SECRET_GENERATION "example"
#define LOCAL_TARGET_MAC "AA:BB:CC:DD:EE:FF"
#define LOCAL_TARGET_HOST "192.168.1.50"
#define LOCAL_BROADCAST_IP "192.168.1.255"
#define LOCAL_WEB_TOKEN "CHANGE_ME_LONG_RANDOM_LOCAL_WEB_TOKEN"
#define LOCAL_REMOTE_WAKE_URL "https://example.com/wakeup/?mode=poll"
#define LOCAL_REMOTE_WAKE_DEVICE_TOKEN "CHANGE_ME_LONG_RANDOM_DEVICE_TOKEN"
#define LOCAL_STATS_URL "http://192.168.1.50:8765/stats"
#define LOCAL_STATS_TOKEN ""
#define LOCAL_WIFI_PROFILE_COUNT 1

static const CompiledWifiProfile LOCAL_WIFI_PROFILES[] = {
  {"YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD"},
};
