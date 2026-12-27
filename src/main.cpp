#include <Arduino.h>
#include <DNSServer.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiMulti.h>
#include <WiFiUdp.h>
#include <ping/ping_sock.h>
#include <cstring>

#if !ARDUINO_USB_MODE
#include "USB.h"
#include "USBHIDKeyboard.h"
#include "USBHIDSystemControl.h"
#include "tusb.h"
#endif

// ========================= USER CONFIGURATION =========================
// These are only defaults/fallbacks. The first boot starts a setup WiFi
// where the real values can be stored on the dongle.
static const char *DEFAULT_WIFI_SSID = "CHANGE_ME_WIFI_SSID";

static const char *DEFAULT_WIFI_PASSWORD = "CHANGE_ME_WIFI_PASSWORD";

static const char *DEFAULT_TARGET_MAC = "CHANGE_ME_TARGET_MAC";

static const char *DEFAULT_TARGET_HOST = "CHANGE_ME_TARGET_IP";

static const char *DEFAULT_BROADCAST_IP = "255.255.255.255";

// Pick a port that is open while the workstation is awake. Common Windows choices:
// 3389 for Remote Desktop, 445 for SMB, 22 for SSH.
static const uint16_t TARGET_CHECK_PORT = 3389;

static const char *DEFAULT_WEB_TOKEN = "CHANGE_ME_LONG_RANDOM_WEB_TOKEN";

// Optional workstation stats endpoint. Leave empty until you run a tiny agent on the PC.
// Expected JSON: {"cpu":12,"gpu":34,"ram":56}
static const char *DEFAULT_STATS_URL = "";
static const char *DEFAULT_STATS_TOKEN = "";

// Optional public-domain wake relay. The web host never reaches into your LAN.
// The dongle polls this HTTPS endpoint from inside your WLAN and sends WoL locally.
// Example: "https://example.com/wakeup/?mode=poll"
static const char *DEFAULT_REMOTE_WAKE_URL = "";
static const char *DEFAULT_REMOTE_WAKE_DEVICE_TOKEN = "";

// Pin the CA certificate for TLS verification instead of setInsecure().
static const bool REMOTE_WAKE_ALLOW_INSECURE_TLS = false;
// Set to the PEM-encoded root CA certificate for REMOTE_WAKE_URL (or define in local_secrets.h).
static const char *REMOTE_WAKE_ROOT_CA_PEM = nullptr;
// ======================================================================

static constexpr uint8_t WIFI_PROFILE_COUNT = 16;
static constexpr bool DISPLAY_ENABLED = true;
static constexpr bool DISPLAY_TFT_DRIVER_ENABLED = true;

struct CompiledWifiProfile {
  const char *ssid;
  const char *password;
};

#if __has_include(<local_secrets.h>)
#include <local_secrets.h>
#endif

#ifndef LOCAL_SECRET_GENERATION
#define LOCAL_SECRET_GENERATION ""
#define LOCAL_TARGET_MAC ""
#define LOCAL_TARGET_HOST ""
#define LOCAL_BROADCAST_IP ""
#define LOCAL_WEB_TOKEN ""
#define LOCAL_REMOTE_WAKE_URL ""
#define LOCAL_REMOTE_WAKE_DEVICE_TOKEN ""
#define LOCAL_STATS_URL ""
#define LOCAL_STATS_TOKEN ""
#define LOCAL_WIFI_PROFILE_COUNT 0
static const CompiledWifiProfile LOCAL_WIFI_PROFILES[] = {{"", ""}};
#endif

#ifndef WAKESTICK_WAKE_ENABLED
#define WAKESTICK_WAKE_ENABLED 1
#endif

#ifndef WAKESTICK_STATS_ENABLED
#define WAKESTICK_STATS_ENABLED 1
#endif

#ifndef WAKESTICK_REMOTE_WAKE_ENABLED
#define WAKESTICK_REMOTE_WAKE_ENABLED 1
#endif

struct Settings {
  String wifiSsid[WIFI_PROFILE_COUNT];
  String wifiPassword[WIFI_PROFILE_COUNT];
  String targetMac = DEFAULT_TARGET_MAC;
  String targetHost = DEFAULT_TARGET_HOST;
  String broadcastIp = DEFAULT_BROADCAST_IP;
  String webToken = DEFAULT_WEB_TOKEN;
  String statsUrl = DEFAULT_STATS_URL;
  String statsToken = DEFAULT_STATS_TOKEN;
  String remoteWakeUrl = DEFAULT_REMOTE_WAKE_URL;
  String remoteWakeDeviceToken = DEFAULT_REMOTE_WAKE_DEVICE_TOKEN;
};

Settings settings;

#define TARGET_MAC settings.targetMac.c_str()
#define TARGET_HOST settings.targetHost.c_str()
#define BROADCAST_IP settings.broadcastIp.c_str()
#define WEB_TOKEN settings.webToken.c_str()
#define STATS_URL settings.statsUrl.c_str()
#define STATS_TOKEN settings.statsToken.c_str()
#define REMOTE_WAKE_URL settings.remoteWakeUrl.c_str()
#define REMOTE_WAKE_DEVICE_TOKEN settings.remoteWakeDeviceToken.c_str()

static constexpr uint8_t BUTTON_PIN = 0;
static constexpr uint8_t LCD_BACKLIGHT_PIN = 38;
static constexpr uint8_t LCD_BACKLIGHT_PWM_CHANNEL = 0;
static constexpr uint8_t LCD_BACKLIGHT_PWM_RESOLUTION = 8;
static constexpr uint32_t LCD_BACKLIGHT_PWM_HZ = 12000;
static constexpr uint8_t LCD_DEFAULT_BRIGHTNESS_PERCENT = 30;
static constexpr uint16_t WOL_PORTS[] = {9, 7};
static constexpr uint8_t WOL_BURSTS = 5;
static constexpr uint32_t WIFI_RETRY_MS = 15000;
static constexpr uint32_t WIFI_SETUP_FALLBACK_MS = 90000;
static constexpr uint32_t STATUS_CHECK_MS = 5000;
static constexpr uint32_t STATS_CHECK_MS = 10000;
static constexpr uint32_t REMOTE_WAKE_IDLE_POLL_MS = 60000;
static constexpr uint32_t REMOTE_WAKE_ACTIVE_POLL_MS = 10000;
static constexpr uint32_t REMOTE_WAKE_ACTIVE_WINDOW_MS = 120000;
static constexpr uint32_t REMOTE_WAKE_STATUS_CHANGE_MIN_MS = 5000;
static constexpr uint32_t REMOTE_WAKE_STATUS_REPORT_MS = 300000;
static constexpr uint32_t DISPLAY_REFRESH_MS = 60000;
static constexpr uint32_t DISPLAY_ANIMATION_MS = 160;
static constexpr uint32_t WAKE_VISIBLE_MS = 20000;
static constexpr uint32_t DEBOUNCE_MS = 35;
static constexpr uint32_t LONG_PRESS_MS = 900;
static constexpr uint32_t SESSION_TTL_MS = 24UL * 60UL * 60UL * 1000UL;

enum class TargetState {
  Unknown,
  Offline,
  Online,
  Waking,
};

enum class ScreenView {
  Wake,
  Stats,
  Network,
};

enum class StatsSkin : uint8_t {
  Bars,
  Frame,
  BigValues,
  NightLabels,
  ThreeColumn,
  CommandStrip,
  GraphiteMint,
  AmberConsole,
  CyanSlate,
  DimRose,
  SeventiesWarm,
  NeonNoir,
  MonoData,
  BrutalistStack,
  RedlineInstrument,
};

static constexpr uint8_t STATS_SKIN_COUNT = 15;

struct WorkstationStats {
  bool available = false;
  int cpu = -1;
  int gpu = -1;
  int ram = -1;
  String message = "no stats";
};

struct DisplayPalette {
  uint16_t bg;
  uint16_t panel;
  uint16_t line;
  uint16_t text;
  uint16_t muted;
  uint16_t accent;
  uint16_t ok;
  uint16_t warn;
};

TFT_eSPI tft;
WebServer server(80);
DNSServer dnsServer;
WiFiUDP udp;
WiFiMulti wifiMulti;
Preferences preferences;

#if !ARDUINO_USB_MODE
USBHIDKeyboard hidKeyboard;
USBHIDSystemControl hidSystemControl;
volatile bool usbSuspended = false;
volatile bool usbRemoteWakeupEnabled = false;
#endif

TargetState targetState = TargetState::Unknown;
WorkstationStats stats;
ScreenView screenView =
#if WAKESTICK_STATS_ENABLED
  ScreenView::Stats;
#else
  ScreenView::Wake;
#endif
StatsSkin statsSkin = StatsSkin::Bars;

bool screenEnabled = true;
bool displayInitialized = false;
uint8_t displayBrightnessPercent = LCD_DEFAULT_BRIGHTNESS_PERCENT;
bool configMode = false;
bool forceSetupMode = false;
bool wifiMultiConfigured = false;
bool mdnsStarted = false;
bool displayDirty = true;
bool displayNeedsFullRedraw = true;
uint32_t lastWifiAttemptMs = 0;
uint32_t bootMs = 0;
uint32_t lastStatusCheckMs = 0;
uint32_t lastStatsCheckMs = 0;
uint32_t lastRemoteWakePollMs = 0;
uint32_t lastRemoteWakeStatusReportMs = 0;
uint32_t remoteWakeActiveUntilMs = 0;
uint32_t lastDisplayRefreshMs = 0;
uint32_t lastDisplayAnimationMs = 0;
uint32_t lastWakeMs = 0;
String lastWakeResult = "never";
String lastUsbWakeResult = "never";
String lastRemoteWakeId;
String lastRemoteReportState;
String lastRemoteReportIp;
String lastRemoteReportWake;
String lastRemoteReportUsb;
String sessionToken;
uint32_t sessionIssuedMs = 0;

bool buttonStableDown = false;
bool buttonLastRawDown = false;
uint32_t buttonRawChangedMs = 0;
uint32_t buttonPressedMs = 0;

void startConfigPortal();
void setScreenEnabled(bool enabled);
uint16_t stateColor();
String ipText();
String targetStateText();

void requestDisplayRefresh(bool fullRedraw = false) {
  displayDirty = true;
  if (fullRedraw) {
    displayNeedsFullRedraw = true;
  }
}

static constexpr uint16_t COLOR_BG = 0x0001;
static constexpr uint16_t COLOR_PANEL = 0x1043;
static constexpr uint16_t COLOR_LINE = 0x28E8;
static constexpr uint16_t COLOR_TEXT = 0xCDFE;
static constexpr uint16_t COLOR_MUTED = 0x8392;
static constexpr uint16_t COLOR_ACCENT = 0x7317;
static constexpr uint16_t COLOR_OK = 0x3DD3;
static constexpr uint16_t COLOR_WARN = 0xC446;
static constexpr uint16_t COLOR_BAD = 0xC34F;

#if !ARDUINO_USB_MODE
void handleUsbEvent(void *handlerArg, esp_event_base_t eventBase, int32_t eventId, void *eventData) {
  (void)handlerArg;
  (void)eventBase;

  if (eventId == ARDUINO_USB_SUSPEND_EVENT) {
    usbSuspended = true;
    const arduino_usb_event_data_t *data = static_cast<const arduino_usb_event_data_t *>(eventData);
    usbRemoteWakeupEnabled = data && data->suspend.remote_wakeup_en;
    Serial.printf("USB suspended. Remote wakeup: %s\n", usbRemoteWakeupEnabled ? "enabled" : "disabled");
  } else if (eventId == ARDUINO_USB_RESUME_EVENT || eventId == ARDUINO_USB_STARTED_EVENT) {
    usbSuspended = false;
    Serial.println(F("USB resumed/started."));
  } else if (eventId == ARDUINO_USB_STOPPED_EVENT) {
    usbSuspended = false;
    usbRemoteWakeupEnabled = false;
    Serial.println(F("USB stopped."));
  }
}
#endif

String htmlEscape(const String &value) {
  String escaped;
  escaped.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); i++) {
    switch (value[i]) {
      case '&': escaped += F("&amp;"); break;
      case '<': escaped += F("&lt;"); break;
      case '>': escaped += F("&gt;"); break;
      case '"': escaped += F("&quot;"); break;
      default: escaped += value[i]; break;
    }
  }
  return escaped;
}

String jsonEscape(const String &value) {
  String escaped;
  escaped.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); i++) {
    const char c = value[i];
    if (c == '"' || c == '\\') {
      escaped += '\\';
      escaped += c;
    } else if (c == '\n') {
      escaped += F("\\n");
    } else if (c == '\r') {
      escaped += F("\\r");
    } else {
      escaped += c;
    }
  }
  return escaped;
}

String urlEncode(const String &value) {
  static const char *hex = "0123456789ABCDEF";
  String encoded;
  encoded.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); i++) {
    const uint8_t c = static_cast<uint8_t>(value[i]);
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      encoded += static_cast<char>(c);
    } else {
      encoded += '%';
      encoded += hex[c >> 4];
      encoded += hex[c & 0x0F];
    }
  }
  return encoded;
}

String appendQueryParam(const String &url, const String &name, const String &value) {
  String next = url;
  next += (next.indexOf('?') >= 0) ? '&' : '?';
  next += name;
  next += '=';
  next += urlEncode(value);
  return next;
}

bool shouldReportRemoteStatus() {
  const String state = targetStateText();
  const String ip = ipText();
  if (state != lastRemoteReportState || ip != lastRemoteReportIp ||
      lastWakeResult != lastRemoteReportWake || lastUsbWakeResult != lastRemoteReportUsb) {
    return true;
  }

  return millis() - lastRemoteWakeStatusReportMs >= REMOTE_WAKE_STATUS_REPORT_MS;
}

void rememberRemoteStatusReport() {
  lastRemoteReportState = targetStateText();
  lastRemoteReportIp = ipText();
  lastRemoteReportWake = lastWakeResult;
  lastRemoteReportUsb = lastUsbWakeResult;
  lastRemoteWakeStatusReportMs = millis();
}

uint32_t remoteWakePollIntervalMs() {
  return millis() < remoteWakeActiveUntilMs ? REMOTE_WAKE_ACTIVE_POLL_MS : REMOTE_WAKE_IDLE_POLL_MS;
}

String indexedKey(const char *prefix, uint8_t index) {
  return String(prefix) + String(index);
}

void loadSettings() {
  preferences.begin("cfg", true);
  settings.wifiSsid[0] = preferences.getString("ssid0", preferences.getString("ssid", DEFAULT_WIFI_SSID));
  settings.wifiPassword[0] = preferences.getString("pass0", preferences.getString("pass", DEFAULT_WIFI_PASSWORD));
  for (uint8_t i = 1; i < WIFI_PROFILE_COUNT; i++) {
    settings.wifiSsid[i] = preferences.getString(indexedKey("ssid", i).c_str(), "");
    settings.wifiPassword[i] = preferences.getString(indexedKey("pass", i).c_str(), "");
  }
  settings.targetMac = preferences.getString("mac", DEFAULT_TARGET_MAC);
  settings.targetHost = preferences.getString("host", DEFAULT_TARGET_HOST);
  settings.broadcastIp = preferences.getString("bcast", DEFAULT_BROADCAST_IP);
  settings.webToken = preferences.getString("webtok", DEFAULT_WEB_TOKEN);
  settings.statsUrl = preferences.getString("statsurl", DEFAULT_STATS_URL);
  settings.statsToken = preferences.getString("statstok", DEFAULT_STATS_TOKEN);
  settings.remoteWakeUrl = preferences.getString("remoteurl", DEFAULT_REMOTE_WAKE_URL);
  settings.remoteWakeDeviceToken = preferences.getString("remotetok", DEFAULT_REMOTE_WAKE_DEVICE_TOKEN);
  const uint8_t savedBrightness = preferences.getUChar("bright", LCD_DEFAULT_BRIGHTNESS_PERCENT);
  displayBrightnessPercent = savedBrightness <= 100 ? savedBrightness : LCD_DEFAULT_BRIGHTNESS_PERCENT;
  preferences.end();
}

void saveSettings() {
  preferences.begin("cfg", false);
  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    preferences.putString(indexedKey("ssid", i).c_str(), settings.wifiSsid[i]);
    preferences.putString(indexedKey("pass", i).c_str(), settings.wifiPassword[i]);
  }
  preferences.putString("mac", settings.targetMac);
  preferences.putString("host", settings.targetHost);
  preferences.putString("bcast", settings.broadcastIp);
  preferences.putString("webtok", settings.webToken);
  preferences.putString("statsurl", settings.statsUrl);
  preferences.putString("statstok", settings.statsToken);
  preferences.putString("remoteurl", settings.remoteWakeUrl);
  preferences.putString("remotetok", settings.remoteWakeDeviceToken);
  preferences.putUChar("bright", displayBrightnessPercent);
  preferences.end();
}

void applyCompiledLocalSecrets() {
  const String generation = LOCAL_SECRET_GENERATION;
  if (generation.length() == 0) {
    return;
  }

  preferences.begin("cfg", true);
  const String storedGeneration = preferences.getString("localgen", "");
  preferences.end();

  if (storedGeneration == generation) {
    return;
  }

  bool changed = false;

  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    settings.wifiSsid[i] = "";
    settings.wifiPassword[i] = "";
  }

  const uint8_t profileCount = min(static_cast<uint8_t>(WIFI_PROFILE_COUNT), static_cast<uint8_t>(LOCAL_WIFI_PROFILE_COUNT));
  for (uint8_t i = 0; i < profileCount; i++) {
    settings.wifiSsid[i] = LOCAL_WIFI_PROFILES[i].ssid;
    settings.wifiPassword[i] = LOCAL_WIFI_PROFILES[i].password;
  }
  changed = true;

  auto applyLocalValue = [&](String &setting, const char *localValue) {
    if (strlen(localValue) > 0 && setting != localValue) {
      setting = localValue;
      changed = true;
    }
  };

  if (strlen(LOCAL_TARGET_MAC) > 0) {
    applyLocalValue(settings.targetMac, LOCAL_TARGET_MAC);
  }
  if (strlen(LOCAL_TARGET_HOST) > 0) {
    applyLocalValue(settings.targetHost, LOCAL_TARGET_HOST);
  }
  if (strlen(LOCAL_BROADCAST_IP) > 0) {
    applyLocalValue(settings.broadcastIp, LOCAL_BROADCAST_IP);
  }
  if (strlen(LOCAL_WEB_TOKEN) > 0) {
    applyLocalValue(settings.webToken, LOCAL_WEB_TOKEN);
  }
  if (strlen(LOCAL_REMOTE_WAKE_URL) > 0) {
    applyLocalValue(settings.remoteWakeUrl, LOCAL_REMOTE_WAKE_URL);
  }
  if (strlen(LOCAL_REMOTE_WAKE_DEVICE_TOKEN) > 0) {
    applyLocalValue(settings.remoteWakeDeviceToken, LOCAL_REMOTE_WAKE_DEVICE_TOKEN);
  }
  if (strlen(LOCAL_STATS_URL) > 0) {
    applyLocalValue(settings.statsUrl, LOCAL_STATS_URL);
  }
  if (strlen(LOCAL_STATS_TOKEN) > 0) {
    applyLocalValue(settings.statsToken, LOCAL_STATS_TOKEN);
  }

  if (changed) {
    saveSettings();
  }

  preferences.begin("cfg", false);
  preferences.putString("localgen", generation);
  preferences.end();
  Serial.printf("Applied compiled local configuration generation %s\n", generation.c_str());
}

bool hasAnyWifiProfile() {
  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    if (settings.wifiSsid[i].length() > 0 && settings.wifiSsid[i] != DEFAULT_WIFI_SSID) {
      return true;
    }
  }
  return false;
}

bool settingsNeedSetup() {
  return !hasAnyWifiProfile();
}

String setupApSsid() {
  uint64_t chipId = ESP.getEfuseMac();
  char suffix[5];
  snprintf(suffix, sizeof(suffix), "%04X", static_cast<uint16_t>(chipId & 0xFFFF));
  return String("WakeStick-Setup-") + suffix;
}

String setupApPassword() {
#ifdef LOCAL_SETUP_AP_PASSWORD
  if (strlen(LOCAL_SETUP_AP_PASSWORD) >= 8) {
    return String(LOCAL_SETUP_AP_PASSWORD);
  }
#endif
  static String cachedPassword;
  if (cachedPassword.length() == 0) {
    static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    constexpr size_t kAlphabetLen = sizeof(kAlphabet) - 1;
    constexpr size_t kPassLen = 12;
    cachedPassword.reserve(kPassLen);
    for (size_t i = 0; i < kPassLen; i++) {
      cachedPassword += kAlphabet[esp_random() % kAlphabetLen];
    }
  }
  return cachedPassword;
}

struct PingProbeResult {
  volatile bool done = false;
  volatile bool success = false;
};

void onTargetPingSuccess(esp_ping_handle_t hdl, void *args) {
  (void)hdl;
  PingProbeResult *result = static_cast<PingProbeResult *>(args);
  result->success = true;
}

void onTargetPingEnd(esp_ping_handle_t hdl, void *args) {
  (void)hdl;
  PingProbeResult *result = static_cast<PingProbeResult *>(args);
  result->done = true;
}

String ipText() {
  if (WiFi.status() != WL_CONNECTED) {
    return "not connected";
  }
  return WiFi.localIP().toString();
}

String targetStateText() {
  if (targetState == TargetState::Waking && millis() - lastWakeMs > WAKE_VISIBLE_MS) {
    return "checking";
  }

  switch (targetState) {
    case TargetState::Online: return "online";
    case TargetState::Offline: return "offline";
    case TargetState::Waking: return "waking";
    default: return "unknown";
  }
}

String uptimeText(uint32_t ageMs) {
  if (ageMs == 0) {
    return "never";
  }
  const uint32_t seconds = (millis() - ageMs) / 1000;
  if (seconds < 60) {
    return String(seconds) + "s ago";
  }
  if (seconds < 3600) {
    return String(seconds / 60) + "m ago";
  }
  return String(seconds / 3600) + "h ago";
}

bool webTokenConfigured() {
  return strlen(WEB_TOKEN) > 0;
}

bool webTokenLooksDefault() {
  return strcmp(WEB_TOKEN, "CHANGE_ME_LONG_RANDOM_WEB_TOKEN") == 0;
}

bool constantTimeEquals(const String &left, const String &right) {
  if (left.length() != right.length()) {
    return false;
  }

  uint8_t diff = 0;
  for (size_t i = 0; i < left.length(); i++) {
    diff |= left[i] ^ right[i];
  }
  return diff == 0;
}

String randomHexToken(size_t bytes) {
  static const char *hex = "0123456789abcdef";
  String token;
  token.reserve(bytes * 2);
  for (size_t i = 0; i < bytes; i++) {
    const uint8_t value = static_cast<uint8_t>(esp_random() & 0xFF);
    token += hex[value >> 4];
    token += hex[value & 0x0F];
  }
  return token;
}

String cookieValue(const String &name) {
  if (!server.hasHeader("Cookie")) {
    return "";
  }

  const String cookies = server.header("Cookie");
  int start = 0;
  while (start < cookies.length()) {
    int end = cookies.indexOf(';', start);
    if (end < 0) {
      end = cookies.length();
    }

    String pair = cookies.substring(start, end);
    pair.trim();
    const int equals = pair.indexOf('=');
    if (equals > 0 && pair.substring(0, equals) == name) {
      return pair.substring(equals + 1);
    }

    start = end + 1;
  }
  return "";
}

bool sessionIsValid() {
  if (sessionToken.length() == 0 || sessionIssuedMs == 0) {
    return false;
  }

  if (millis() - sessionIssuedMs > SESSION_TTL_MS) {
    sessionToken = "";
    sessionIssuedMs = 0;
    return false;
  }

  const String cookie = cookieValue("wakestick_session");
  return constantTimeEquals(cookie, sessionToken);
}

bool requestIsAuthenticated() {
  if (!webTokenConfigured()) {
    return true;
  }

  if (webTokenLooksDefault()) {
    return false;
  }

  if (sessionIsValid()) {
    return true;
  }

  const String expectedToken(WEB_TOKEN);
  if (server.hasArg("token") && constantTimeEquals(server.arg("token"), expectedToken)) {
    return true;
  }

  if (server.hasHeader("X-Auth-Token") && constantTimeEquals(server.header("X-Auth-Token"), expectedToken)) {
    return true;
  }

  if (server.hasHeader("Authorization")) {
    const String header = server.header("Authorization");
    const String expected = String("Bearer ") + expectedToken;
    return constantTimeEquals(header, expected);
  }

  return false;
}

String authHiddenInput() {
  if (!webTokenConfigured() || webTokenLooksDefault() || sessionIsValid()) {
    return "";
  }
  return String("<input type=\"hidden\" name=\"token\" value=\"") + htmlEscape(WEB_TOKEN) + "\">";
}

void sendAuthFailure() {
  server.sendHeader("Location", "/login", true);
  server.send(303, "text/plain", "Login required");
}

bool parseMacAddress(const char *text, uint8_t mac[6]) {
  String normalized(text);
  normalized.trim();
  normalized.replace("-", ":");

  int values[6] = {0};
  if (sscanf(normalized.c_str(), "%x:%x:%x:%x:%x:%x",
             &values[0], &values[1], &values[2], &values[3], &values[4], &values[5]) != 6) {
    return false;
  }

  for (uint8_t i = 0; i < 6; i++) {
    if (values[i] < 0 || values[i] > 255) {
      return false;
    }
    mac[i] = static_cast<uint8_t>(values[i]);
  }
  return true;
}

IPAddress localSubnetBroadcast() {
  if (WiFi.status() != WL_CONNECTED) {
    return IPAddress(255, 255, 255, 255);
  }

  const uint32_t ip = static_cast<uint32_t>(WiFi.localIP());
  const uint32_t mask = static_cast<uint32_t>(WiFi.subnetMask());
  return IPAddress(ip | ~mask);
}

bool ipAlreadyQueued(const IPAddress destinations[], uint8_t count, const IPAddress &candidate) {
  for (uint8_t i = 0; i < count; i++) {
    if (destinations[i] == candidate) {
      return true;
    }
  }
  return false;
}

bool queueWakeDestination(IPAddress destinations[], uint8_t &count, const IPAddress &candidate) {
  if (count >= 4 || ipAlreadyQueued(destinations, count, candidate)) {
    return false;
  }
  destinations[count++] = candidate;
  return true;
}

bool pingTargetHost() {
  IPAddress targetIp;
  if (!(targetIp.fromString(TARGET_HOST) || WiFi.hostByName(TARGET_HOST, targetIp))) {
    return false;
  }

  ip_addr_t pingAddress;
  IP_ADDR4(&pingAddress, targetIp[0], targetIp[1], targetIp[2], targetIp[3]);

  esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
  config.count = 1;
  config.interval_ms = 100;
  config.timeout_ms = 850;
  config.data_size = 16;
  config.target_addr = pingAddress;

  static PingProbeResult result;
  result.done = false;
  result.success = false;
  esp_ping_callbacks_t callbacks = {};
  callbacks.cb_args = &result;
  callbacks.on_ping_success = onTargetPingSuccess;
  callbacks.on_ping_end = onTargetPingEnd;

  esp_ping_handle_t handle = nullptr;
  if (esp_ping_new_session(&config, &callbacks, &handle) != ESP_OK || handle == nullptr) {
    return false;
  }

  if (esp_ping_start(handle) != ESP_OK) {
    esp_ping_delete_session(handle);
    return false;
  }

  const uint32_t startedMs = millis();
  while (!result.done && millis() - startedMs < 1200) {
    delay(10);
  }

  esp_ping_stop(handle);
  const uint32_t stopWaitMs = millis();
  while (!result.done && millis() - stopWaitMs < 200) {
    delay(5);
  }
  esp_ping_delete_session(handle);
  return result.success;
}

bool sendWakePacketTo(const uint8_t packet[102], const IPAddress &destination, uint16_t port) {
  udp.beginPacket(destination, port);
  udp.write(packet, 102);
  return udp.endPacket() == 1;
}

bool sendWakePacket() {
#if !WAKESTICK_WAKE_ENABLED
  lastWakeMs = millis();
  lastWakeResult = "wake disabled";
  requestDisplayRefresh(false);
  return false;
#else
  uint8_t mac[6];
  if (!parseMacAddress(TARGET_MAC, mac)) {
    lastWakeResult = "bad mac";
    Serial.println(F("Wake failed: TARGET_MAC is invalid."));
    return false;
  }

  IPAddress broadcastIp;
  if (!broadcastIp.fromString(BROADCAST_IP)) {
    lastWakeResult = "bad broadcast";
    Serial.println(F("Wake failed: BROADCAST_IP is invalid."));
    return false;
  }

  IPAddress destinations[4];
  uint8_t destinationCount = 0;
  IPAddress targetIp;
  if (targetIp.fromString(TARGET_HOST) || WiFi.hostByName(TARGET_HOST, targetIp)) {
    queueWakeDestination(destinations, destinationCount, targetIp);
  }
  queueWakeDestination(destinations, destinationCount, broadcastIp);
  queueWakeDestination(destinations, destinationCount, localSubnetBroadcast());
  queueWakeDestination(destinations, destinationCount, IPAddress(255, 255, 255, 255));

  uint8_t packet[102];
  memset(packet, 0xFF, 6);
  for (uint8_t i = 1; i <= 16; i++) {
    memcpy(&packet[i * 6], mac, 6);
  }

  udp.begin(0);
  uint16_t sent = 0;
  uint16_t attempts = 0;
  for (uint8_t burst = 0; burst < WOL_BURSTS; burst++) {
    for (uint8_t destinationIndex = 0; destinationIndex < destinationCount; destinationIndex++) {
      for (uint8_t portIndex = 0; portIndex < sizeof(WOL_PORTS) / sizeof(WOL_PORTS[0]); portIndex++) {
        attempts++;
        if (sendWakePacketTo(packet, destinations[destinationIndex], WOL_PORTS[portIndex])) {
          sent++;
        }
      }
    }
    delay(15);
  }

  const bool ok = sent > 0;

  lastWakeMs = millis();
  lastWakeResult = ok ? String("sent ") + sent + "/" + attempts : "send failed";
  targetState = TargetState::Waking;
  displayDirty = true;

  Serial.printf("Wake-on-WLAN/LAN %s to %s: %u/%u UDP packets sent\n",
                ok ? "sent" : "failed", TARGET_MAC, sent, attempts);
  return ok;
#endif
}

bool sendUsbWakeSignal() {
#if !WAKESTICK_WAKE_ENABLED
  lastUsbWakeResult = "wake disabled";
  return false;
#else
#if !ARDUINO_USB_MODE
  bool ok = false;
  bool remoteWakeAttempted = false;

  if (usbSuspended || tud_suspended()) {
    if (usbRemoteWakeupEnabled || tud_suspended()) {
      Serial.println(F("USB is suspended; sending USB remote wakeup."));
      tud_remote_wakeup();
      remoteWakeAttempted = true;
      delay(350);
    } else {
      Serial.println(F("USB is suspended, but host did not enable remote wakeup."));
    }
  }

  for (uint8_t attempt = 0; attempt < 3 && !ok; attempt++) {
    if (hidSystemControl.press(SYSTEM_CONTROL_WAKE_HOST) > 0) {
      delay(45);
      hidSystemControl.release();
      ok = true;
    }

    if (hidKeyboard.press(KEY_LEFT_SHIFT) > 0) {
      delay(55);
      hidKeyboard.release(KEY_LEFT_SHIFT);
      ok = true;
    }
    hidKeyboard.releaseAll();

    if (!ok) {
      delay(180);
    }
  }

  if (ok && remoteWakeAttempted) {
    lastUsbWakeResult = "usb remote+hid sent";
  } else if (ok) {
    lastUsbWakeResult = "usb hid sent";
  } else if (remoteWakeAttempted) {
    lastUsbWakeResult = "usb remote sent, hid failed";
  } else {
    lastUsbWakeResult = "usb hid failed";
  }
  Serial.printf("USB HID wake signal: %s\n", lastUsbWakeResult.c_str());
  return ok;
#else
  lastUsbWakeResult = "usb hid unavailable";
  Serial.println(F("USB HID wake signal unavailable in current USB mode."));
  return false;
#endif
#endif
}

void configureWifiMulti() {
  wifiMulti = WiFiMulti();
  wifiMultiConfigured = false;

  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    settings.wifiSsid[i].trim();
    if (settings.wifiSsid[i].length() == 0 || settings.wifiSsid[i] == DEFAULT_WIFI_SSID) {
      continue;
    }

    wifiMulti.addAP(settings.wifiSsid[i].c_str(), settings.wifiPassword[i].c_str());
    wifiMultiConfigured = true;
    Serial.printf("Configured WiFi profile %u: %s\n", i + 1, settings.wifiSsid[i].c_str());
  }
}

void connectWifiIfNeeded() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!mdnsStarted) {
      mdnsStarted = MDNS.begin("wakestick");
      if (mdnsStarted) {
        MDNS.addService("http", "tcp", 80);
        Serial.println(F("mDNS responder started: http://wakestick.local/"));
      } else {
        Serial.println(F("mDNS responder failed to start."));
      }
    }
    return;
  }

  const uint32_t now = millis();
  if (lastWifiAttemptMs != 0 && now - lastWifiAttemptMs < WIFI_RETRY_MS) {
    return;
  }

  lastWifiAttemptMs = now;
  if (!wifiMultiConfigured) {
    configureWifiMulti();
  }

  Serial.println(F("Connecting WiFi using stored profiles..."));
  WiFi.mode(configMode ? WIFI_AP_STA : WIFI_STA);
  WiFi.setHostname("wakestick");
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);
  wifiMulti.run(12000);
  if (WiFi.status() == WL_CONNECTED && !mdnsStarted) {
    mdnsStarted = MDNS.begin("wakestick");
    if (mdnsStarted) {
      MDNS.addService("http", "tcp", 80);
      Serial.println(F("mDNS responder started: http://wakestick.local/"));
    } else {
      Serial.println(F("mDNS responder failed to start."));
    }
  }
  requestDisplayRefresh(true);
}

void checkTargetReachability() {
  const TargetState previousState = targetState;

  if (configMode) {
    targetState = TargetState::Unknown;
    if (previousState != targetState) {
      displayDirty = true;
    }
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    targetState = TargetState::Unknown;
    if (previousState != targetState) {
      displayDirty = true;
    }
    return;
  }

  const bool pingOk = pingTargetHost();

  WiFiClient client;
  client.setTimeout(750);
  const bool tcpOk = pingOk ? false : client.connect(TARGET_HOST, TARGET_CHECK_PORT, 750);
  client.stop();

  if (pingOk || tcpOk) {
    targetState = TargetState::Online;
  } else if (targetState != TargetState::Waking || millis() - lastWakeMs > WAKE_VISIBLE_MS) {
    targetState = TargetState::Offline;
  }

  Serial.printf("Target %s is %s (ping=%s, tcp/%u=%s)\n",
                TARGET_HOST, targetStateText().c_str(),
                pingOk ? "ok" : "fail", TARGET_CHECK_PORT, tcpOk ? "ok" : "fail");
  if (previousState != targetState) {
    displayDirty = true;
  }
}

void fetchStats() {
  const bool previousAvailable = stats.available;
  const int previousCpu = stats.cpu;
  const int previousGpu = stats.gpu;
  const int previousRam = stats.ram;
  const String previousMessage = stats.message;

  auto markStatsDirtyIfChanged = [&]() {
    if (previousAvailable != stats.available ||
        previousCpu != stats.cpu ||
        previousGpu != stats.gpu ||
        previousRam != stats.ram ||
        previousMessage != stats.message) {
      displayDirty = true;
    }
  };

#if !WAKESTICK_STATS_ENABLED
  stats.available = false;
  stats.message = "stats off";
  markStatsDirtyIfChanged();
  return;
#else
  if (WiFi.status() != WL_CONNECTED || strlen(STATS_URL) == 0) {
    stats.available = false;
    stats.message = strlen(STATS_URL) == 0 ? "stats off" : "wifi down";
    markStatsDirtyIfChanged();
    return;
  }

  HTTPClient http;
  http.setTimeout(5000);
  if (!http.begin(STATS_URL)) {
    stats.available = false;
    stats.message = "bad url";
    markStatsDirtyIfChanged();
    return;
  }

  if (strlen(STATS_TOKEN) > 0) {
    http.addHeader("Authorization", String("Bearer ") + STATS_TOKEN);
  }

  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    stats.available = false;
    stats.message = "http " + String(code);
    http.end();
    markStatsDirtyIfChanged();
    return;
  }

  StaticJsonDocument<512> doc;
  const DeserializationError err = deserializeJson(doc, http.getString());
  http.end();

  if (err) {
    stats.available = false;
    stats.message = "bad json";
    markStatsDirtyIfChanged();
    return;
  }

  stats.cpu = doc["cpu"] | -1;
  stats.gpu = doc["gpu"] | -1;
  stats.ram = doc["ram"] | -1;
  stats.available = true;
  stats.message = "ok";
  markStatsDirtyIfChanged();
#endif
}

void pollRemoteWake() {
#if !WAKESTICK_REMOTE_WAKE_ENABLED || !WAKESTICK_WAKE_ENABLED
  return;
#else
  if (WiFi.status() != WL_CONNECTED || strlen(REMOTE_WAKE_URL) == 0) {
    return;
  }

  String pollUrl = REMOTE_WAKE_URL;
  const bool reportStatus = shouldReportRemoteStatus();
  if (reportStatus) {
    pollUrl = appendQueryParam(pollUrl, "state", targetStateText());
    pollUrl = appendQueryParam(pollUrl, "ip", ipText());
    pollUrl = appendQueryParam(pollUrl, "wake", lastWakeResult);
    pollUrl = appendQueryParam(pollUrl, "usb", lastUsbWakeResult);
  }

  WiFiClientSecure secureClient;
  if (REMOTE_WAKE_ALLOW_INSECURE_TLS) {
    secureClient.setInsecure();
  } else if (REMOTE_WAKE_ROOT_CA_PEM != nullptr && strlen(REMOTE_WAKE_ROOT_CA_PEM) > 0) {
    secureClient.setCACert(REMOTE_WAKE_ROOT_CA_PEM);
  } else {
    static bool warnedMissingCaCert = false;
    if (!warnedMissingCaCert) {
      Serial.println(F("Remote wake poll aborted: REMOTE_WAKE_ROOT_CA_PEM is not configured."));
      warnedMissingCaCert = true;
    }
    if (reportStatus) {
      rememberRemoteStatusReport();
    }
    return;
  }

  HTTPClient http;
  http.setTimeout(1500);
  if (!http.begin(secureClient, pollUrl)) {
    Serial.println(F("Remote wake poll failed: bad URL."));
    return;
  }

  if (strlen(REMOTE_WAKE_DEVICE_TOKEN) > 0) {
    http.addHeader("Authorization", String("Bearer ") + REMOTE_WAKE_DEVICE_TOKEN);
    http.addHeader("X-Device-Token", REMOTE_WAKE_DEVICE_TOKEN);
  }

  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("Remote wake poll HTTP %d\n", code);
    http.end();
    return;
  }

  if (reportStatus) {
    rememberRemoteStatusReport();
  }

  StaticJsonDocument<384> doc;
  const DeserializationError err = deserializeJson(doc, http.getString());
  http.end();

  if (err) {
    Serial.println(F("Remote wake poll failed: bad JSON."));
    return;
  }

  const bool wake = doc["wake"] | false;
  const char *id = doc["id"] | "";
  if (!wake || strlen(id) == 0 || lastRemoteWakeId == id) {
    return;
  }

  lastRemoteWakeId = id;
  Serial.printf("Remote wake command received: %s\n", id);
  sendWakePacket();
  sendUsbWakeSignal();
  remoteWakeActiveUntilMs = millis() + REMOTE_WAKE_ACTIVE_WINDOW_MS;
  lastRemoteWakeStatusReportMs = 0;
#endif
}

void drawHeader(const char *title) {
  tft.fillScreen(COLOR_BG);
  tft.setTextColor(COLOR_ACCENT, COLOR_BG);
  tft.setTextSize(1);
  tft.setCursor(4, 3);
  tft.print(title);
  tft.drawFastHLine(4, 14, 152, COLOR_LINE);
}

void drawLine(uint8_t row, const String &label, const String &value, uint16_t color = COLOR_TEXT) {
  const int16_t y = 19 + row * 11;
  tft.fillRect(0, y - 1, 160, 10, COLOR_BG);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(4, y);
  tft.print(label);
  tft.setTextColor(color, COLOR_BG);
  tft.setCursor(54, y);
  String clipped = value;
  if (clipped.length() > 16) {
    clipped = clipped.substring(0, 15) + "~";
  }
  tft.print(clipped);
}

void drawBar(uint8_t row, const char *label, int value, uint16_t color) {
  const int16_t y = 20 + row * 17;
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;

  tft.fillRect(0, y - 1, 160, 13, COLOR_BG);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(4, y);
  tft.print(label);

  tft.fillRoundRect(34, y + 1, 86, 8, 2, COLOR_PANEL);
  tft.drawRoundRect(34, y + 1, 86, 8, 2, COLOR_LINE);
  if (hasValue) {
    tft.fillRoundRect(36, y + 3, map(safeValue, 0, 100, 0, 82), 4, 1, color);
  }

  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(126, y);
  if (!hasValue) {
    tft.print("--%");
    return;
  }
  if (safeValue < 100) {
    tft.print(' ');
  }
  if (safeValue < 10) {
    tft.print(' ');
  }
  tft.print(safeValue);
  tft.print('%');
}

void drawFrameBar(uint8_t row, const char *label, int value, uint16_t color) {
  const int16_t y = 27 + row * 15;
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  const uint8_t litSegments = hasValue ? static_cast<uint8_t>((safeValue * 8 + 99) / 100) : 0;

  tft.fillRect(14, y - 1, 132, 11, COLOR_BG);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(16, y);
  tft.print(label);

  for (uint8_t i = 0; i < 8; i++) {
    const int16_t x = 45 + i * 8;
    tft.drawRect(x, y, 6, 7, COLOR_LINE);
    if (i < litSegments) {
      tft.fillRect(x + 1, y + 1, 4, 5, color);
    }
  }

  tft.setCursor(116, y);
  if (!hasValue) {
    tft.print("--");
  } else {
    if (safeValue < 100) {
      tft.print(' ');
    }
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
  }
}

void drawSmallMeter(int16_t x, int16_t y, int16_t w, int value, uint16_t color) {
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  tft.fillRoundRect(x, y, w, 5, 1, COLOR_PANEL);
  if (hasValue) {
    tft.fillRoundRect(x, y, map(safeValue, 0, 100, 0, w), 5, 1, color);
  }
}

void drawSmallMeter(int16_t x, int16_t y, int16_t w, int value, uint16_t panel, uint16_t color) {
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  tft.fillRoundRect(x, y, w, 5, 1, panel);
  if (hasValue) {
    tft.fillRoundRect(x, y, map(safeValue, 0, 100, 0, w), 5, 1, color);
  }
}

void drawBigMetric(int16_t x, const char *label, int value, uint16_t color) {
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  tft.setTextSize(1);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(x, 3);
  tft.print(label);

  tft.setTextSize(2);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(x, 13);
  if (!hasValue) {
    tft.print("--");
  } else {
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
  }

  tft.setTextSize(1);
  tft.setTextColor(color, COLOR_BG);
  tft.setCursor(x + 27, 20);
  tft.print('%');
  drawSmallMeter(x, 34, 40, value, color);
}

void drawCardMetric(int16_t x, const char *label, int value, uint16_t color) {
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  tft.fillRoundRect(x, 7, 46, 66, 4, COLOR_PANEL);
  tft.drawRoundRect(x, 7, 46, 66, 4, COLOR_LINE);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_MUTED, COLOR_PANEL);
  tft.setCursor(x + 9, 15);
  tft.print(label);
  tft.setTextSize(2);
  tft.setTextColor(COLOR_TEXT, COLOR_PANEL);
  tft.setCursor(x + 5, 29);
  if (!hasValue) {
    tft.print("--");
  } else {
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
  }
  drawSmallMeter(x + 7, 55, 32, value, color);
}

void drawCommandRow(uint8_t row, const char *label, int value, uint16_t color) {
  const int16_t y = 25 + row * 18;
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;

  tft.fillRect(0, y - 1, 160, 12, COLOR_BG);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(5, y + 2);
  tft.print("> ");
  tft.print(label);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(45, y + 2);
  if (!hasValue) {
    tft.print("--%");
  } else {
    if (safeValue < 100) {
      tft.print(' ');
    }
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
    tft.print('%');
  }
  drawSmallMeter(76, y + 2, 70, value, color);
}

void drawPaletteBar(uint8_t row, const char *label, int value, uint16_t color, const DisplayPalette &palette) {
  const int16_t y = 23 + row * 18;
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;

  tft.fillRect(0, y - 1, 160, 14, palette.bg);
  tft.setTextSize(1);
  tft.setTextColor(palette.text, palette.bg);
  tft.setCursor(4, y + 1);
  tft.print(label);

  tft.fillRoundRect(34, y, 82, 10, 2, palette.panel);
  tft.drawRoundRect(34, y, 82, 10, 2, palette.line);
  if (hasValue) {
    tft.fillRoundRect(36, y + 3, map(safeValue, 0, 100, 0, 78), 4, 1, color);
  }

  tft.setTextColor(palette.text, palette.bg);
  tft.setCursor(123, y + 1);
  if (!hasValue) {
    tft.print("--%");
    return;
  }
  if (safeValue < 100) {
    tft.print(' ');
  }
  if (safeValue < 10) {
    tft.print(' ');
  }
  tft.print(safeValue);
  tft.print('%');
}

void drawPaletteCommandRow(uint8_t row, const char *label, int value, uint16_t color, const DisplayPalette &palette) {
  const int16_t y = 25 + row * 18;
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;

  tft.fillRect(0, y - 1, 160, 12, palette.bg);
  tft.setTextSize(1);
  tft.setTextColor(palette.muted, palette.bg);
  tft.setCursor(5, y + 2);
  tft.print("> ");
  tft.print(label);
  tft.setTextColor(palette.text, palette.bg);
  tft.setCursor(45, y + 2);
  if (!hasValue) {
    tft.print("--%");
  } else {
    if (safeValue < 100) {
      tft.print(' ');
    }
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
    tft.print('%');
  }
  drawSmallMeter(76, y + 2, 70, value, palette.panel, color);
}

void drawPaletteCardMetric(int16_t x, const char *label, int value, uint16_t color, const DisplayPalette &palette) {
  const bool hasValue = value >= 0;
  const int safeValue = hasValue ? constrain(value, 0, 100) : 0;
  tft.fillRoundRect(x, 7, 46, 66, 4, palette.panel);
  tft.drawRoundRect(x, 7, 46, 66, 4, palette.line);
  tft.setTextSize(1);
  tft.setTextColor(palette.muted, palette.panel);
  tft.setCursor(x + 9, 15);
  tft.print(label);
  tft.setTextSize(2);
  tft.setTextColor(palette.text, palette.panel);
  tft.setCursor(x + 5, 29);
  if (!hasValue) {
    tft.print("--");
  } else {
    if (safeValue < 10) {
      tft.print(' ');
    }
    tft.print(safeValue);
  }
  drawSmallMeter(x + 7, 55, 32, value, palette.bg, color);
}

void renderStatsBars(bool fullRedraw) {
  if (fullRedraw) {
    drawHeader("System");
  }
  drawBar(0, "CPU", stats.available ? stats.cpu : -1, COLOR_ACCENT);
  drawBar(1, "GPU", stats.available ? stats.gpu : -1, COLOR_OK);
  drawBar(2, "RAM", stats.available ? stats.ram : -1, COLOR_WARN);
  drawLine(4, stats.available ? "PC" : "Stats", stats.available ? targetStateText() : stats.message,
           stats.available ? stateColor() : COLOR_WARN);
}

void renderStatsFrame(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(COLOR_BG);
    tft.drawRoundRect(5, 4, 150, 72, 6, COLOR_ACCENT);
    tft.setTextSize(1);
    tft.setTextColor(COLOR_TEXT, COLOR_BG);
    tft.setCursor(49, 7);
    tft.print("SYSTEM");
    tft.drawFastHLine(16, 20, 128, COLOR_LINE);
  }
  tft.fillRect(129, 6, 11, 10, COLOR_BG);
  if (targetState == TargetState::Online) {
    tft.fillCircle(134, 11, 2, COLOR_OK);
  } else if (targetState == TargetState::Waking) {
    tft.fillCircle(134, 11, 2, COLOR_WARN);
  } else {
    tft.fillCircle(134, 11, 2, COLOR_BAD);
  }

  drawFrameBar(0, "CPU", stats.available ? stats.cpu : -1, COLOR_ACCENT);
  drawFrameBar(1, "GPU", stats.available ? stats.gpu : -1, COLOR_OK);
  drawFrameBar(2, "RAM", stats.available ? stats.ram : -1, COLOR_WARN);

  if (!stats.available) {
    tft.fillRect(16, 73, 128, 8, COLOR_BG);
    tft.setTextColor(COLOR_MUTED, COLOR_BG);
    tft.setCursor(16, 73);
    String clipped = stats.message;
    if (clipped.length() > 18) {
      clipped = clipped.substring(0, 17) + "~";
    }
    tft.print(clipped);
  } else {
    tft.fillRect(16, 73, 128, 8, COLOR_BG);
  }
}

void renderStatsBigValues(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(COLOR_BG);
  } else {
    tft.fillRect(0, 0, 160, 42, COLOR_BG);
    tft.fillRect(0, 52, 160, 18, COLOR_BG);
  }

  drawBigMetric(4, "CPU", stats.available ? stats.cpu : -1, COLOR_ACCENT);
  drawBigMetric(58, "GPU", stats.available ? stats.gpu : -1, COLOR_OK);
  drawBigMetric(112, "RAM", stats.available ? stats.ram : -1, COLOR_WARN);

  tft.drawFastHLine(4, 51, 152, COLOR_LINE);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(4, 64);
  tft.print("PC");
  tft.setTextColor(stats.available ? stateColor() : COLOR_WARN, COLOR_BG);
  tft.setCursor(31, 64);
  tft.print(stats.available ? targetStateText() : stats.message);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(116, 64);
  tft.print(String(displayBrightnessPercent) + "%");
}

void renderStatsNightLabels(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(COLOR_BG);
  } else {
    tft.fillRect(0, 18, 160, 45, COLOR_BG);
    tft.fillRect(0, 68, 160, 10, COLOR_BG);
  }

  const int cpu = stats.available ? stats.cpu : -1;
  const int gpu = stats.available ? stats.gpu : -1;
  const int ram = stats.available ? stats.ram : -1;

  tft.setTextSize(1);
  tft.setTextColor(COLOR_ACCENT, COLOR_BG);
  tft.setCursor(5, 5);
  tft.print("CPU");
  drawSmallMeter(5, 20, 145, cpu, COLOR_ACCENT);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(130, 24);
  if (cpu >= 0) {
    tft.print(cpu);
  } else {
    tft.print("--");
  }

  tft.setTextColor(COLOR_ACCENT, COLOR_BG);
  tft.setCursor(5, 35);
  tft.print("GPU");
  drawSmallMeter(5, 50, 68, gpu, COLOR_OK);
  tft.setTextColor(COLOR_MUTED, COLOR_BG);
  tft.setCursor(84, 54);
  tft.print("RAM");
  drawSmallMeter(112, 50, 38, ram, COLOR_WARN);

  tft.setTextColor(stats.available ? COLOR_OK : COLOR_WARN, COLOR_BG);
  tft.setCursor(5, 70);
  tft.print(stats.available ? targetStateText() : stats.message);
  tft.setTextColor(COLOR_TEXT, COLOR_BG);
  tft.setCursor(112, 70);
  if (ram >= 0) {
    tft.print(ram);
  } else {
    tft.print("--");
  }
  tft.print(" RAM");
}

void renderStatsThreeColumn(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(COLOR_BG);
  } else {
    tft.fillRect(0, 24, 160, 43, COLOR_BG);
  }

  drawCardMetric(4, "CPU", stats.available ? stats.cpu : -1, COLOR_ACCENT);
  drawCardMetric(57, "GPU", stats.available ? stats.gpu : -1, COLOR_OK);
  drawCardMetric(110, "RAM", stats.available ? stats.ram : -1, COLOR_WARN);
}

void renderStatsCommandStrip(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(COLOR_BG);
    tft.fillRect(0, 0, 160, 15, COLOR_PANEL);
    tft.setTextSize(1);
    tft.setTextColor(COLOR_ACCENT, COLOR_PANEL);
    tft.setCursor(5, 4);
    tft.print("WS");
  }

  tft.fillRect(109, 2, 48, 11, COLOR_PANEL);
  tft.setTextSize(1);
  tft.setTextColor(stats.available ? stateColor() : COLOR_WARN, COLOR_PANEL);
  tft.setCursor(111, 4);
  tft.print(stats.available ? targetStateText() : "stats");

  drawCommandRow(0, "cpu", stats.available ? stats.cpu : -1, COLOR_ACCENT);
  drawCommandRow(1, "gpu", stats.available ? stats.gpu : -1, COLOR_OK);
  drawCommandRow(2, "ram", stats.available ? stats.ram : -1, COLOR_WARN);
}

void renderPaletteBars(bool fullRedraw, const DisplayPalette &palette, const char *title) {
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
    tft.setTextSize(1);
    tft.setTextColor(palette.accent, palette.bg);
    tft.setCursor(4, 4);
    tft.print(title);
    tft.setTextColor(palette.ok, palette.bg);
    tft.setCursor(112, 4);
    tft.print(stats.available ? targetStateText() : "stats");
    tft.drawFastHLine(4, 16, 152, palette.line);
  }

  drawPaletteBar(0, "CPU", stats.available ? stats.cpu : -1, palette.accent, palette);
  drawPaletteBar(1, "GPU", stats.available ? stats.gpu : -1, palette.ok, palette);
  drawPaletteBar(2, "RAM", stats.available ? stats.ram : -1, palette.warn, palette);
}

void renderPaletteCommandStrip(bool fullRedraw, const DisplayPalette &palette, const char *title) {
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
    tft.fillRect(0, 0, 160, 15, palette.panel);
    tft.setTextSize(1);
    tft.setTextColor(palette.accent, palette.panel);
    tft.setCursor(5, 4);
    tft.print(title);
  }

  tft.fillRect(109, 2, 48, 11, palette.panel);
  tft.setTextSize(1);
  tft.setTextColor(stats.available ? palette.ok : palette.warn, palette.panel);
  tft.setCursor(111, 4);
  tft.print(stats.available ? targetStateText() : "stats");

  drawPaletteCommandRow(0, "cpu", stats.available ? stats.cpu : -1, palette.accent, palette);
  drawPaletteCommandRow(1, "gpu", stats.available ? stats.gpu : -1, palette.ok, palette);
  drawPaletteCommandRow(2, "ram", stats.available ? stats.ram : -1, palette.warn, palette);
}

void renderPaletteThreeColumn(bool fullRedraw, const DisplayPalette &palette) {
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
  } else {
    tft.fillRect(0, 24, 160, 43, palette.bg);
  }

  drawPaletteCardMetric(4, "CPU", stats.available ? stats.cpu : -1, palette.accent, palette);
  drawPaletteCardMetric(57, "GPU", stats.available ? stats.gpu : -1, palette.ok, palette);
  drawPaletteCardMetric(110, "RAM", stats.available ? stats.ram : -1, palette.warn, palette);
}

void renderStatsGraphiteMint(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0020, 0x0081, 0x1185, 0xC6B9, 0x85D4, 0x5CF0, 0x7D38, 0xB4AB};
  renderPaletteBars(fullRedraw, palette, "System");
}

void renderStatsAmberConsole(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0000, 0x1040, 0x28A1, 0xDE56, 0x8BAB, 0xC447, 0x8DB4, 0xB348};
  renderPaletteCommandStrip(fullRedraw, palette, "WAKE");
}

void renderStatsCyanSlate(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0021, 0x0083, 0x1189, 0xC6BC, 0x7CD5, 0x5C78, 0x55B5, 0x9D2D};
  renderPaletteThreeColumn(fullRedraw, palette);
}

void renderStatsDimRose(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0000, 0x1021, 0x38A4, 0xD5F9, 0xBCB4, 0xA2CE, 0x6D52, 0xAC0A};
  renderPaletteBars(fullRedraw, palette, "System");
}

void renderStatsSeventiesWarm(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0820, 0x1881, 0x4942, 0xDE14, 0xD50C, 0xC427, 0x8CEC, 0xA2E7};
  renderPaletteBars(fullRedraw, palette, "SYSTEM");
}

void renderStatsEightiesGrid(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0001, 0x1064, 0x192A, 0xDE9F, 0xB53F, 0x6ADA, 0x8ED9, 0xC468};
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
    tft.setTextSize(1);
    tft.setTextColor(palette.muted, palette.bg);
    tft.setCursor(5, 4);
    tft.print("SYS GRID");
    for (uint8_t i = 0; i < 5; i++) {
      tft.drawFastHLine(0, 64 + i * 4, 160, palette.line);
    }
  } else {
    tft.fillRect(0, 18, 160, 43, palette.bg);
  }

  tft.setTextSize(2);
  tft.setTextColor(palette.text, palette.bg);
  tft.setCursor(8, 22);
  tft.print(stats.available && stats.cpu >= 0 ? String(stats.cpu) : "--");
  tft.setCursor(67, 22);
  tft.print(stats.available && stats.gpu >= 0 ? String(stats.gpu) : "--");
  tft.setCursor(116, 22);
  tft.print(stats.available && stats.ram >= 0 ? String(stats.ram) : "--");
  tft.setTextSize(1);
  tft.setTextColor(palette.accent, palette.bg);
  tft.setCursor(35, 25);
  tft.print("CPU");
  tft.setTextColor(palette.ok, palette.bg);
  tft.setCursor(94, 25);
  tft.print("GPU");
  tft.setTextColor(palette.warn, palette.bg);
  tft.setCursor(139, 25);
  tft.print("RAM");
  drawSmallMeter(8, 51, 144, stats.available ? stats.cpu : -1, palette.panel, palette.accent);
}

void renderStatsSmartwatchRings(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0000, 0x0841, 0x2106, 0xD69D, 0x83D3, 0x6B19, 0x4553, 0xB449};
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
  } else {
    tft.fillRect(0, 14, 160, 52, palette.bg);
  }

  const int values[3] = {
    stats.available ? stats.cpu : -1,
    stats.available ? stats.gpu : -1,
    stats.available ? stats.ram : -1,
  };
  const int16_t cx[3] = {31, 85, 130};
  const int16_t r[3] = {22, 18, 18};
  const char *labels[3] = {"CPU", "GPU", "RAM"};
  const uint16_t colors[3] = {palette.accent, palette.ok, palette.warn};

  for (uint8_t i = 0; i < 3; i++) {
    const bool hasValue = values[i] >= 0;
    const int safeValue = hasValue ? constrain(values[i], 0, 100) : 0;
    tft.fillCircle(cx[i], 40, r[i], palette.panel);
    tft.drawCircle(cx[i], 40, r[i], palette.line);
    const int16_t meterY = 40 + r[i] - 5;
    drawSmallMeter(cx[i] - r[i] + 5, meterY, (r[i] - 5) * 2, safeValue, palette.bg, colors[i]);
    tft.setTextSize(2);
    tft.setTextColor(palette.text, palette.panel);
    tft.setCursor(cx[i] - 10, 34);
    if (hasValue) {
      if (safeValue < 10) {
        tft.print(' ');
      }
      tft.print(safeValue);
    } else {
      tft.print("--");
    }
    tft.setTextSize(1);
    tft.setTextColor(palette.muted, palette.panel);
    tft.setCursor(cx[i] - 10, 53);
    tft.print(labels[i]);
  }
}

void renderStatsNeonNoir(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0001, 0x1084, 0x2949, 0xE73F, 0x94BA, 0x52B4, 0x3C92, 0x9B88};
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
    tft.fillRoundRect(4, 5, 152, 70, 3, palette.panel);
    tft.drawRoundRect(4, 5, 152, 70, 3, palette.line);
    tft.setTextSize(1);
    tft.setTextColor(palette.muted, palette.panel);
    tft.setCursor(9, 10);
    tft.print("NOIR SYS");
    tft.setTextColor(palette.ok, palette.panel);
    tft.setCursor(118, 10);
    tft.print(stats.available ? "ON" : "--");
  } else {
    tft.fillRect(7, 25, 147, 44, palette.panel);
  }

  const int values[3] = {
    stats.available ? stats.cpu : -1,
    stats.available ? stats.gpu : -1,
    stats.available ? stats.ram : -1,
  };
  const char *labels[3] = {"CPU", "GPU", "RAM"};
  const uint16_t colors[3] = {palette.accent, palette.ok, palette.warn};

  for (uint8_t i = 0; i < 3; i++) {
    const int16_t y = 27 + i * 16;
    tft.fillRoundRect(9, y, 142, 8, 1, palette.bg);
    if (values[i] >= 0) {
      tft.fillRoundRect(9, y, map(constrain(values[i], 0, 100), 0, 100, 0, 142), 8, 1, colors[i]);
    }
    tft.setTextColor(palette.text, colors[i]);
    tft.setCursor(12, y + 1);
    tft.print(labels[i]);
    tft.print(' ');
    if (values[i] >= 0) {
      tft.print(values[i]);
    } else {
      tft.print("--");
    }
  }
}

void renderStatsMonoData(bool fullRedraw) {
  static constexpr DisplayPalette palette = {0x0000, 0x18C3, 0x18C3, 0xD699, 0x7BCE, 0xAD33, 0x738D, 0xC50C};
  if (fullRedraw) {
    tft.fillScreen(palette.bg);
    tft.setTextSize(1);
    tft.setTextColor(palette.muted, palette.bg);
    tft.setCursor(6, 5);
    tft.print("SYSTEM LOAD");
  } else {
    tft.fillRect(0, 23, 160, 47, palette.bg);
  }

  drawPaletteCommandRow(0, "cpu", stats.available ? stats.cpu : -1, palette.accent, palette);
  drawPaletteCommandRow(1, "gpu", stats.available ? stats.gpu : -1, palette.ok, palette);
  drawPaletteCommandRow(2, "ram", stats.available ? stats.ram : -1, palette.warn, palette);
}

void renderStatsBrutalistStack(bool fullRedraw) {
  const int cpu = stats.available ? constrain(stats.cpu, 0, 100) : -1;
  const int gpu = stats.available ? constrain(stats.gpu, 0, 100) : -1;
  const int ram = stats.available ? constrain(stats.ram, 0, 100) : -1;
  const int16_t cpuW = cpu >= 0 ? map(cpu, 0, 100, 42, 148) : 148;
  const int16_t gpuW = gpu >= 0 ? map(gpu, 0, 100, 42, 148) : 98;
  const int16_t ramW = ram >= 0 ? map(ram, 0, 100, 42, 148) : 129;

  if (fullRedraw) {
    tft.fillScreen(0x0020);
  } else {
    tft.fillRect(0, 0, 160, 80, 0x0020);
  }

  tft.fillRect(6, 7, cpuW, 18, 0x2104);
  tft.fillRect(6, 31, gpuW, 18, 0x5251);
  tft.fillRect(6, 55, ramW, 18, 0x8B67);
  tft.setTextSize(1);
  tft.setTextColor(0xDEB9, 0x2104);
  tft.setCursor(11, 14);
  tft.print("CPU ");
  tft.print(cpu >= 0 ? String(cpu) : "--");
  tft.setTextColor(0xF77F, 0x5251);
  tft.setCursor(11, 38);
  tft.print("GPU ");
  tft.print(gpu >= 0 ? String(gpu) : "--");
  tft.setTextColor(0xFF9A, 0x8B67);
  tft.setCursor(11, 62);
  tft.print("RAM ");
  tft.print(ram >= 0 ? String(ram) : "--");
}

void renderStatsEditorialIndex(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(0x0000);
    tft.setTextSize(2);
    tft.setTextColor(0xD699, 0x0000);
    tft.setCursor(6, 3);
    tft.print("System");
    tft.setTextSize(1);
    tft.setTextColor(0x8CEC, 0x0000);
    tft.setCursor(116, 8);
    tft.print(stats.available ? "online" : "stats");
    tft.drawFastHLine(6, 23, 148, 0x3906);
  } else {
    tft.fillRect(0, 30, 160, 42, 0x0000);
  }

  const int cpu = stats.available ? stats.cpu : -1;
  const int gpu = stats.available ? stats.gpu : -1;
  const int ram = stats.available ? stats.ram : -1;

  tft.setTextSize(3);
  tft.setTextColor(0xD699, 0x0000);
  tft.setCursor(7, 30);
  tft.print(cpu >= 0 ? String(cpu) : "--");
  tft.setTextSize(1);
  tft.setTextColor(0x8C4E, 0x0000);
  tft.setCursor(45, 38);
  tft.print("CPU");

  tft.setTextSize(2);
  tft.setTextColor(0xC5F6, 0x0000);
  tft.setCursor(72, 34);
  tft.print(gpu >= 0 ? String(gpu) : "--");
  tft.setTextSize(1);
  tft.setTextColor(0x64D0, 0x0000);
  tft.setCursor(103, 38);
  tft.print("GPU");

  tft.setTextSize(2);
  tft.setTextColor(0xDDAA, 0x0000);
  tft.setCursor(122, 34);
  tft.print(ram >= 0 ? String(ram) : "--");
  tft.setTextSize(1);
  tft.setTextColor(0x6B4D, 0x0000);
  tft.setCursor(7, 65);
  tft.print(stats.available ? "wake-ready / stats" : stats.message);
}

void renderStatsWaveformStudio(bool fullRedraw) {
  if (fullRedraw) {
    tft.fillScreen(0x0000);
    tft.setTextSize(1);
    tft.setTextColor(0xB596, 0x0000);
    tft.setCursor(6, 5);
    tft.print("STUDIO BUS");
  }

  tft.fillRect(0, 18, 160, 31, 0x0000);
  const uint8_t phase = (millis() / 70) % 48;
  auto waveY = [&](int16_t x) -> int16_t {
    const uint8_t p = (x + phase) % 48;
    if (p < 8) {
      return 39;
    }
    if (p < 13) {
      return 39 - (p - 8) * 4;
    }
    if (p < 18) {
      return 19 + (p - 13) * 7;
    }
    if (p < 23) {
      return 54 - (p - 18) * 3;
    }
    if (p < 32) {
      return 39 + ((p & 1) ? 2 : -2);
    }
    return 39;
  };

  int16_t lastX = 6;
  int16_t lastY = waveY(lastX);
  for (int16_t x = 10; x <= 154; x += 4) {
    const int16_t y = waveY(x);
    tft.drawLine(lastX, lastY, x, y, 0x8B98);
    lastX = x;
    lastY = y;
  }

  tft.fillRect(0, 53, 160, 20, 0x0000);
  tft.setTextSize(2);
  tft.setTextColor(0xD699, 0x0000);
  tft.setCursor(8, 54);
  tft.print(stats.available && stats.cpu >= 0 ? String(stats.cpu) : "--");
  tft.setTextSize(1);
  tft.setTextColor(0x7352, 0x0000);
  tft.setCursor(34, 57);
  tft.print("CPU");
  tft.setTextColor(0xD699, 0x0000);
  tft.setTextSize(2);
  tft.setCursor(67, 54);
  tft.print(stats.available && stats.gpu >= 0 ? String(stats.gpu) : "--");
  tft.setTextSize(1);
  tft.setTextColor(0x64B2, 0x0000);
  tft.setCursor(93, 57);
  tft.print("GPU");
  tft.setTextSize(2);
  tft.setTextColor(0xD699, 0x0000);
  tft.setCursor(124, 54);
  tft.print(stats.available && stats.ram >= 0 ? String(stats.ram) : "--");
}

void renderStatsRedlineInstrument(bool fullRedraw) {
  const int cpu = stats.available ? constrain(stats.cpu, 0, 100) : -1;
  const int gpu = stats.available ? constrain(stats.gpu, 0, 100) : -1;
  const int ram = stats.available ? constrain(stats.ram, 0, 100) : -1;
  if (fullRedraw) {
    tft.fillScreen(0x0000);
  } else {
    tft.fillRect(0, 8, 160, 64, 0x0000);
  }

  tft.drawRect(7, 9, 146, 18, 0x38A5);
  tft.drawRect(7, 35, 146, 18, 0x38A5);
  tft.drawRect(7, 61, 146, 8, 0x38A5);
  tft.fillRect(8, 10, 144, 16, 0x1041);
  tft.fillRect(8, 36, 144, 16, 0x1041);
  tft.fillRect(8, 62, 144, 6, 0x1041);
  if (cpu >= 0) {
    tft.fillRect(11, 14, map(cpu, 0, 100, 0, 132), 8, 0xA986);
  }
  if (gpu >= 0) {
    tft.fillRect(11, 40, map(gpu, 0, 100, 0, 132), 8, 0x5CF2);
  }
  if (ram >= 0) {
    tft.fillRect(11, 64, map(ram, 0, 100, 0, 132), 3, 0xB449);
  }
  tft.setTextSize(1);
  tft.setTextColor(0xD699, 0x1041);
  tft.setCursor(96, 15);
  tft.print("CPU ");
  tft.print(cpu >= 0 ? String(cpu) : "--");
  tft.setTextColor(0xC6BA, 0x1041);
  tft.setCursor(96, 41);
  tft.print("GPU ");
  tft.print(gpu >= 0 ? String(gpu) : "--");
  tft.setTextColor(0xC50C, 0x1041);
  tft.setCursor(119, 62);
  tft.print("RAM");
}

uint16_t stateColor() {
  switch (targetState) {
    case TargetState::Online: return COLOR_OK;
    case TargetState::Offline: return COLOR_BAD;
    case TargetState::Waking: return COLOR_WARN;
    default: return COLOR_MUTED;
  }
}

void setDisplayBacklight(bool enabled) {
  uint8_t duty = enabled ? map(displayBrightnessPercent, 0, 100, 0, 255) : 0;
  if (TFT_BACKLIGHT_ON == LOW) {
    duty = 255 - duty;
  }
  ledcWrite(LCD_BACKLIGHT_PWM_CHANNEL, duty);
}

void renderDisplay() {
  if (!DISPLAY_ENABLED) {
    return;
  }

  if (!screenEnabled || !displayInitialized) {
    return;
  }

  const bool fullRedraw = displayNeedsFullRedraw;
  tft.startWrite();

  if (configMode) {
    drawHeader("Setup AP");
    drawLine(0, "WiFi", setupApSsid());
    drawLine(1, "Pass", setupApPassword());
    drawLine(2, "Open", "192.168.4.1");
    drawLine(3, "Save", "then reboot");
    tft.endWrite();
    displayDirty = false;
    displayNeedsFullRedraw = false;
    lastDisplayRefreshMs = millis();
    return;
  }

  if (screenView == ScreenView::Wake) {
    drawHeader("WakeStick");
    drawLine(0, "WiFi", WiFi.status() == WL_CONNECTED ? "connected" : "offline",
             WiFi.status() == WL_CONNECTED ? COLOR_OK : COLOR_BAD);
    drawLine(1, "IP", ipText());
    drawLine(2, "Target", targetStateText(), stateColor());
    drawLine(3, "Wake", lastWakeResult);
    drawLine(4, "Last", uptimeText(lastWakeMs));
  } else if (screenView == ScreenView::Stats) {
    switch (statsSkin) {
      case StatsSkin::Frame:
        renderStatsFrame(fullRedraw);
        break;
      case StatsSkin::BigValues:
        renderStatsBigValues(fullRedraw);
        break;
      case StatsSkin::NightLabels:
        renderStatsNightLabels(fullRedraw);
        break;
      case StatsSkin::ThreeColumn:
        renderStatsThreeColumn(fullRedraw);
        break;
      case StatsSkin::CommandStrip:
        renderStatsCommandStrip(fullRedraw);
        break;
      case StatsSkin::GraphiteMint:
        renderStatsGraphiteMint(fullRedraw);
        break;
      case StatsSkin::AmberConsole:
        renderStatsAmberConsole(fullRedraw);
        break;
      case StatsSkin::CyanSlate:
        renderStatsCyanSlate(fullRedraw);
        break;
      case StatsSkin::DimRose:
        renderStatsDimRose(fullRedraw);
        break;
      case StatsSkin::SeventiesWarm:
        renderStatsSeventiesWarm(fullRedraw);
        break;
      case StatsSkin::NeonNoir:
        renderStatsNeonNoir(fullRedraw);
        break;
      case StatsSkin::MonoData:
        renderStatsMonoData(fullRedraw);
        break;
      case StatsSkin::BrutalistStack:
        renderStatsBrutalistStack(fullRedraw);
        break;
      case StatsSkin::RedlineInstrument:
        renderStatsRedlineInstrument(fullRedraw);
        break;
      case StatsSkin::Bars:
      default:
        renderStatsBars(fullRedraw);
        break;
    }
  } else {
    drawHeader("Network");
    drawLine(0, "SSID", WiFi.SSID());
    drawLine(1, "IP", ipText());
    drawLine(2, "Host", TARGET_HOST);
    drawLine(3, "Port", String(TARGET_CHECK_PORT));
    drawLine(4, "Auth", webTokenConfigured() ? "token" : "off", webTokenConfigured() ? COLOR_OK : COLOR_WARN);
  }

  tft.endWrite();
  displayDirty = false;
  displayNeedsFullRedraw = false;
  lastDisplayRefreshMs = millis();
}

bool animatedStatsSkinActive() {
  return false;
}

void setScreenEnabled(bool enabled) {
  screenEnabled = enabled;
  if (!DISPLAY_ENABLED) {
    return;
  }

  if (!DISPLAY_TFT_DRIVER_ENABLED) {
    return;
  }

  if (enabled && !displayInitialized) {
    Serial.println(F("Display init starting."));
    tft.init();
    tft.setRotation(1);
    tft.setTextDatum(TL_DATUM);
    tft.setTextSize(1);
    displayInitialized = true;
    Serial.println(F("Display init done."));
  }

  setDisplayBacklight(enabled);
  if (enabled) {
    requestDisplayRefresh(true);
  } else {
    if (displayInitialized) {
      tft.fillScreen(TFT_BLACK);
    }
  }
}

void openRecoverySetupPortal() {
  Serial.println(F("Opening recovery setup access point."));
  startConfigPortal();
}

void toggleScreen() {
  setScreenEnabled(!screenEnabled);
  Serial.printf("Display %s\n", screenEnabled ? "on" : "off");
}

void cycleScreen() {
  if (!screenEnabled || !displayInitialized) {
    setScreenEnabled(true);
    return;
  }

#if WAKESTICK_STATS_ENABLED
  if (screenView == ScreenView::Stats && static_cast<uint8_t>(statsSkin) < STATS_SKIN_COUNT - 1) {
    statsSkin = static_cast<StatsSkin>(static_cast<uint8_t>(statsSkin) + 1);
  } else if (screenView == ScreenView::Stats) {
    statsSkin = StatsSkin::Bars;
    screenView = ScreenView::Wake;
  } else if (screenView == ScreenView::Wake) {
    screenView = ScreenView::Network;
  } else {
    screenView = ScreenView::Stats;
    statsSkin = StatsSkin::Bars;
  }
#else
  screenView = (screenView == ScreenView::Wake) ? ScreenView::Network : ScreenView::Wake;
#endif
  requestDisplayRefresh(true);
}

void handleButton() {
  const uint32_t now = millis();
  const bool rawDown = digitalRead(BUTTON_PIN) == LOW;

  if (rawDown != buttonLastRawDown) {
    buttonLastRawDown = rawDown;
    buttonRawChangedMs = now;
  }

  if (now - buttonRawChangedMs >= DEBOUNCE_MS && rawDown != buttonStableDown) {
    buttonStableDown = rawDown;

    if (buttonStableDown) {
      buttonPressedMs = now;
    } else {
      const uint32_t heldMs = now - buttonPressedMs;
      if (heldMs >= LONG_PRESS_MS) {
        toggleScreen();
      } else {
        cycleScreen();
      }
    }
  }
}

String tokenQuerySuffix() {
  if (!webTokenConfigured() || webTokenLooksDefault() || sessionIsValid()) {
    return "";
  }
  return String("?token=") + urlEncode(WEB_TOKEN);
}

void handleLoginGet() {
  if (!webTokenConfigured()) {
    server.sendHeader("Location", "/", true);
    server.send(303, "text/plain", "Auth disabled");
    return;
  }

  String html;
  html.reserve(1800);
  html += F("<!doctype html><html><head><meta charset=\"utf-8\">");
  html += F("<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  html += F("<title>WakeStick Login</title><style>");
  html += F(":root{font-family:system-ui,-apple-system,Segoe UI,sans-serif;color:#eef;background:#101418}");
  html += F("body{margin:0;min-height:100vh;display:grid;place-items:center;padding:24px}");
  html += F("main{width:min(420px,100%);display:grid;gap:14px}");
  html += F("section,form{border:1px solid #2a3440;border-radius:8px;padding:16px;background:#151b22}");
  html += F("h1{font-size:1.35rem;margin:0 0 6px}p{margin:0;color:#aab6c2}");
  html += F("label{display:grid;gap:6px;color:#aab6c2}input{box-sizing:border-box;width:100%;border:1px solid #344050;border-radius:6px;background:#0d1117;color:#eef;padding:12px;font:inherit}");
  html += F("button{width:100%;border:0;border-radius:6px;background:#2f7df6;color:#fff;padding:13px 16px;font-weight:750;font:inherit}");
  html += F(".bad{color:#ff8585}</style></head><body><main>");
  html += F("<section><h1>WakeStick</h1><p>Login fuer lokales Wake-Webinterface.</p>");
  if (server.hasArg("failed")) {
    html += F("<p class=\"bad\">Token stimmt nicht.</p>");
  }
  html += F("</section><form method=\"post\" action=\"/login\">");
  html += F("<label>Web Token<input type=\"password\" name=\"token\" autocomplete=\"current-password\" autofocus></label>");
  html += F("<button type=\"submit\">Einloggen</button></form></main></body></html>");
  server.send(200, "text/html", html);
}

void handleLoginPost() {
  if (!webTokenConfigured()) {
    server.sendHeader("Location", "/", true);
    server.send(303, "text/plain", "Auth disabled");
    return;
  }

  if (webTokenLooksDefault() || !server.hasArg("token") || !constantTimeEquals(server.arg("token"), WEB_TOKEN)) {
    server.sendHeader("Location", "/login?failed=1", true);
    server.send(303, "text/plain", "Login failed");
    return;
  }

  sessionToken = randomHexToken(24);
  sessionIssuedMs = millis();
  server.sendHeader("Set-Cookie", String("wakestick_session=") + sessionToken + "; Max-Age=86400; SameSite=Strict; HttpOnly; Path=/");
  server.sendHeader("Location", "/", true);
  server.send(303, "text/plain", "Logged in");
}

void handleLogout() {
  sessionToken = "";
  sessionIssuedMs = 0;
  server.sendHeader("Set-Cookie", "wakestick_session=; Max-Age=0; SameSite=Strict; HttpOnly; Path=/");
  server.sendHeader("Location", "/login", true);
  server.send(303, "text/plain", "Logged out");
}

String formInput(const String &label, const String &name, const String &value,
                 const String &type = "text", const String &hint = "") {
  String html;
  html.reserve(220);
  html += F("<label><span>");
  html += htmlEscape(label);
  html += F("</span><input name=\"");
  html += htmlEscape(name);
  html += F("\" type=\"");
  html += htmlEscape(type);
  html += F("\" value=\"");
  html += htmlEscape(value);
  html += F("\"");
  if (hint.length() > 0) {
    html += F(" placeholder=\"");
    html += htmlEscape(hint);
    html += F("\"");
  }
  html += F("></label>");
  return html;
}

bool configAccessAllowed() {
  if (requestIsAuthenticated()) {
    return true;
  }
  if (!webTokenConfigured()) {
    return true;
  }
  return configMode && (settingsNeedSetup() || forceSetupMode || webTokenLooksDefault());
}

void handleConfigGet() {
  if (!configAccessAllowed()) {
    sendAuthFailure();
    return;
  }

  String html;
  html.reserve(5200);
  html += F("<!doctype html><html><head><meta charset=\"utf-8\">");
  html += F("<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  html += F("<title>Dongle Setup</title><style>");
  html += F(":root{font-family:system-ui,-apple-system,Segoe UI,sans-serif;color:#eef;background:#101418}");
  html += F("body{margin:0;padding:20px;max-width:720px}main,form{display:grid;gap:14px}");
  html += F("section{border:1px solid #2a3440;border-radius:8px;padding:16px;background:#151b22}");
  html += F("h1{font-size:1.35rem;margin:0 0 6px}p{margin:0;color:#aab6c2}");
  html += F("label{display:grid;gap:6px}span{color:#aab6c2;font-size:.9rem}");
  html += F("input{box-sizing:border-box;width:100%;border:1px solid #344050;border-radius:6px;background:#0d1117;color:#eef;padding:11px;font:inherit}");
  html += F("button{border:0;border-radius:6px;background:#2f7df6;color:#fff;padding:13px 16px;font-weight:750;font:inherit}");
  html += F("code{background:#0d1117;border-radius:4px;padding:2px 5px}</style></head><body><main>");
  html += F("<section><h1>Workstation Dongle Setup</h1>");
  html += F("<p>Diese Werte werden im Flash des Dongles gespeichert. Der Dongle nimmt spaeter automatisch ein sichtbares bekanntes WLAN.</p></section>");
  html += F("<form method=\"post\" action=\"/config\">");
  html += authHiddenInput();
  html += F("<section>");
  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    html += formInput(String("WLAN ") + (i + 1) + " SSID", indexedKey("ssid", i), settings.wifiSsid[i], "text", "gespeichertes WLAN");
    html += formInput(
      String("WLAN ") + (i + 1) + " Passwort",
      indexedKey("pass", i),
      "",
      "password",
      settings.wifiPassword[i].length() > 0 ? "(gespeichert - leer lassen zum Behalten)" : ""
    );
  }
  html += F("</section><section>");
  html += formInput("Ziel MAC", "mac", settings.targetMac == DEFAULT_TARGET_MAC ? "" : settings.targetMac, "text", "AA:BB:CC:DD:EE:FF");
  html += formInput("Ziel IP/Hostname", "host", settings.targetHost == DEFAULT_TARGET_HOST ? "" : settings.targetHost, "text", "192.168.178.50");
  html += formInput("Broadcast IP", "bcast", settings.broadcastIp, "text", "192.168.178.255");
  html += formInput(
    "Web Token",
    "webtok",
    "",
    "password",
    (webTokenConfigured() && !webTokenLooksDefault()) ? "(gespeichert - leer lassen zum Behalten)" : "lang-und-zufaellig"
  );
  html += F("</section><section>");
  html += formInput("Public Wake URL", "remoteurl", settings.remoteWakeUrl, "url", "https://example.com/wakeup/?mode=poll");
  html += formInput(
    "Public Wake Device Token",
    "remotetok",
    "",
    "password",
    settings.remoteWakeDeviceToken.length() > 0 ? "(gespeichert - leer lassen zum Behalten)" : ""
  );
  html += formInput("Stats URL", "statsurl", settings.statsUrl, "url", "http://192.168.178.50:8765/stats");
  html += formInput(
    "Stats Token",
    "statstok",
    "",
    "password",
    settings.statsToken.length() > 0 ? "(gespeichert - leer lassen zum Behalten)" : ""
  );
  html += F("</section><button type=\"submit\">Speichern und neu starten</button></form></main></body></html>");
  server.send(200, "text/html", html);
}

void handleConfigPost() {
  if (!configAccessAllowed()) {
    sendAuthFailure();
    return;
  }

  for (uint8_t i = 0; i < WIFI_PROFILE_COUNT; i++) {
    String submittedSsid = server.arg(indexedKey("ssid", i));
    String submittedPass = server.arg(indexedKey("pass", i));
    submittedSsid.trim();
    if (submittedSsid.length() == 0) {
      settings.wifiSsid[i] = "";
      settings.wifiPassword[i] = "";
    } else {
      settings.wifiSsid[i] = submittedSsid;
      if (submittedPass.length() > 0) {
        settings.wifiPassword[i] = submittedPass;
      }
    }
  }
  settings.targetMac = server.arg("mac");
  settings.targetHost = server.arg("host");
  settings.broadcastIp = server.arg("bcast");
  String submittedWebToken = server.arg("webtok");
  settings.remoteWakeUrl = server.arg("remoteurl");
  String submittedRemoteToken = server.arg("remotetok");
  settings.statsUrl = server.arg("statsurl");
  String submittedStatsToken = server.arg("statstok");

  settings.targetMac.trim();
  settings.targetHost.trim();
  settings.broadcastIp.trim();
  submittedWebToken.trim();
  settings.remoteWakeUrl.trim();
  submittedRemoteToken.trim();
  settings.statsUrl.trim();
  submittedStatsToken.trim();

  if (submittedWebToken.length() > 0) {
    settings.webToken = submittedWebToken;
  }
  if (submittedRemoteToken.length() > 0) {
    settings.remoteWakeDeviceToken = submittedRemoteToken;
  }
  if (submittedStatsToken.length() > 0) {
    settings.statsToken = submittedStatsToken;
  }

  if (settings.broadcastIp.length() == 0) {
    settings.broadcastIp = DEFAULT_BROADCAST_IP;
  }

  saveSettings();
  server.send(200, "text/html", "<!doctype html><meta charset=\"utf-8\"><p>Gespeichert. Dongle startet neu...</p>");
  delay(500);
  ESP.restart();
}

void handleRoot() {
  if (configMode) {
    handleConfigGet();
    return;
  }

  if (!requestIsAuthenticated()) {
    sendAuthFailure();
    return;
  }

  const String statusJsonUrl = String("/status") + tokenQuerySuffix();
  String html;
  html.reserve(3200);
  html += F("<!doctype html><html><head><meta charset=\"utf-8\">");
  html += F("<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  html += F("<title>Workstation Dongle</title><style>");
  html += F(":root{font-family:system-ui,-apple-system,Segoe UI,sans-serif;color:#eef;background:#101418}");
  html += F("body{margin:0;padding:24px;max-width:680px}main{display:grid;gap:16px}");
  html += F("section{border:1px solid #2a3440;border-radius:8px;padding:16px;background:#151b22}");
  html += F("h1{font-size:1.4rem;margin:0 0 8px}dl{display:grid;grid-template-columns:120px 1fr;gap:8px;margin:0}");
  html += F("dt{color:#9fb0c0}dd{margin:0;font-weight:650}.row{display:flex;gap:12px;flex-wrap:wrap}");
  html += F("button,a.button{border:0;border-radius:6px;background:#2f7df6;color:#fff;padding:12px 16px;font-weight:700;text-decoration:none}");
  html += F("a{color:#80b7ff}.warn{color:#ffd166}.ok{color:#7bd88f}.bad{color:#ff7b7b}");
  html += F("code{background:#0d1117;border-radius:4px;padding:2px 5px}</style></head><body><main>");
  html += F("<section><h1>Workstation Dongle</h1><dl>");
  html += F("<dt>WiFi</dt><dd>");
  html += ((WiFi.status() == WL_CONNECTED) ? F("<span class=\"ok\">connected</span>") : F("<span class=\"bad\">offline</span>"));
  html += F("</dd><dt>Dongle IP</dt><dd>");
  html += htmlEscape(ipText());
  html += F("</dd><dt>Target</dt><dd>");
  html += htmlEscape(TARGET_HOST);
  html += F("</dd><dt>Status</dt><dd>");
  html += htmlEscape(targetStateText());
  html += F("</dd><dt>Last wake</dt><dd>");
  html += htmlEscape(lastWakeResult + " / " + uptimeText(lastWakeMs));
  html += F("</dd><dt>USB wake</dt><dd>");
  html += htmlEscape(lastUsbWakeResult);
  html += F("</dd></dl></section>");
  html += F("<section><form class=\"row\" action=\"/wake\" method=\"post\">");
  html += authHiddenInput();
  html += F("<button type=\"submit\">Wake workstation</button>");
  html += F("<a class=\"button\" href=\"");
  html += htmlEscape(statusJsonUrl);
  html += F("\">Status JSON</a></form></section>");
  html += F("<section><dl><dt>MAC</dt><dd><code>");
  html += htmlEscape(TARGET_MAC);
  html += F("</code></dd><dt>Broadcast</dt><dd><code>");
  html += htmlEscape(BROADCAST_IP);
  html += F("</code></dd><dt>Check port</dt><dd><code>");
  html += String(TARGET_CHECK_PORT);
  html += F("</code></dd><dt>Stats</dt><dd>");
  html += (stats.available ? htmlEscape(String("CPU ") + stats.cpu + "% GPU " + stats.gpu + "% RAM " + stats.ram + "%") : htmlEscape(stats.message));
  html += F("</dd></dl></section>");
  html += F("<section><a href=\"/logout\">Logout</a></section>");
  html += F("</main></body></html>");

  server.send(200, "text/html", html);
}

void handleWake() {
  if (!requestIsAuthenticated()) {
    sendAuthFailure();
    return;
  }

#if !WAKESTICK_WAKE_ENABLED
  server.send(404, "application/json", "{\"ok\":false,\"error\":\"wake disabled\"}");
  return;
#else
  const bool wolOk = sendWakePacket();
  const bool usbOk = sendUsbWakeSignal();
  const bool ok = wolOk || usbOk;
  if (server.method() == HTTP_POST) {
    server.sendHeader("Location", String("/") + tokenQuerySuffix(), true);
    server.send(ok ? 303 : 500, "text/plain", ok ? "Wake sent" : "Wake failed");
  } else {
    server.send(ok ? 200 : 500, "application/json",
                String("{\"ok\":") + (ok ? "true" : "false") + ",\"wol\":\"" +
                  jsonEscape(lastWakeResult) + "\",\"usb\":\"" + jsonEscape(lastUsbWakeResult) + "\"}");
  }
#endif
}

void handleStatsUrlPost() {
  if (!requestIsAuthenticated()) {
    sendAuthFailure();
    return;
  }

  String submitted = server.arg("statsurl");
  submitted.trim();
  if (submitted.length() > 0 && !submitted.startsWith("http://") && !submitted.startsWith("https://")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid statsurl\"}");
    return;
  }

  settings.statsUrl = submitted;
  saveSettings();
  lastStatsCheckMs = 0;
  server.send(200, "application/json",
              String("{\"ok\":true,\"stats_url\":\"") + jsonEscape(settings.statsUrl) + "\"}");
}

void handleBrightness() {
  if (!requestIsAuthenticated()) {
    sendAuthFailure();
    return;
  }

  if (!server.hasArg("value")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing value\"}");
    return;
  }

  String raw = server.arg("value");
  raw.trim();
  if (raw.length() == 0) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid value\"}");
    return;
  }
  for (size_t i = 0; i < raw.length(); i++) {
    if (!isDigit(static_cast<unsigned char>(raw[i]))) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid value\"}");
      return;
    }
  }

  const int parsed = raw.toInt();
  if (parsed < 0 || parsed > 100) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"value out of range\"}");
    return;
  }

  displayBrightnessPercent = static_cast<uint8_t>(parsed);
  saveSettings();
  setDisplayBacklight(screenEnabled);
  requestDisplayRefresh(true);
  server.send(200, "application/json",
              String("{\"ok\":true,\"brightness\":") + String(displayBrightnessPercent) + "}");
}

void handleStatus() {
  if (!requestIsAuthenticated()) {
    sendAuthFailure();
    return;
  }

  String json;
  json.reserve(512);
  json += F("{\"wifi\":\"");
  json += ((WiFi.status() == WL_CONNECTED) ? "connected" : "offline");
  json += F("\",\"ip\":\"");
  json += jsonEscape(ipText());
  json += F("\",\"target_host\":\"");
  json += jsonEscape(TARGET_HOST);
  json += F("\",\"target_status\":\"");
  json += jsonEscape(targetStateText());
  json += F("\",\"last_wake\":\"");
  json += jsonEscape(lastWakeResult);
  json += F("\",\"last_usb_wake\":\"");
  json += jsonEscape(lastUsbWakeResult);
  json += F("\",\"stats\":{\"available\":");
  json += (stats.available ? "true" : "false");
  json += F(",\"cpu\":");
  json += String(stats.cpu);
  json += F(",\"gpu\":");
  json += String(stats.gpu);
  json += F(",\"ram\":");
  json += String(stats.ram);
  json += F(",\"message\":\"");
  json += jsonEscape(stats.message);
  json += F("\"}}");

  server.send(200, "application/json", json);
}

void setupWebServer() {
  const char *headers[] = {"X-Auth-Token", "Authorization", "Cookie"};
  server.collectHeaders(headers, 3);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/login", HTTP_GET, handleLoginGet);
  server.on("/login", HTTP_POST, handleLoginPost);
  server.on("/logout", HTTP_GET, handleLogout);
  server.on("/config", HTTP_GET, handleConfigGet);
  server.on("/config", HTTP_POST, handleConfigPost);
  server.on("/wake", HTTP_GET, handleWake);
  server.on("/wake", HTTP_POST, handleWake);
  server.on("/stats-url", HTTP_POST, handleStatsUrlPost);
  server.on("/brightness", HTTP_GET, handleBrightness);
  server.on("/brightness", HTTP_POST, handleBrightness);
  server.on("/status", HTTP_GET, handleStatus);
  server.onNotFound([]() {
    server.send(404, "text/plain", "Not found");
  });
  server.begin();
}

void startConfigPortal() {
  configMode = true;
  WiFi.mode(WIFI_AP_STA);
  const String apSsid = setupApSsid();
  const String apPassword = setupApPassword();

  const bool apStarted = apPassword.length() > 0
                           ? WiFi.softAP(apSsid.c_str(), apPassword.c_str())
                           : WiFi.softAP(apSsid.c_str());
  dnsServer.start(53, "*", WiFi.softAPIP());
  setScreenEnabled(true);

  Serial.println(F("Starting setup access point."));
  Serial.printf("SSID: %s\n", apSsid.c_str());
  Serial.printf("Password: %s\n", apPassword.length() > 0 ? apPassword.c_str() : "(open)");
  Serial.printf("AP started: %s\n", apStarted ? "yes" : "no");
  Serial.println(F("Open http://192.168.4.1/"));
  requestDisplayRefresh(true);
}

void setupDisplay() {
  pinMode(LCD_BACKLIGHT_PIN, OUTPUT);
  ledcSetup(LCD_BACKLIGHT_PWM_CHANNEL, LCD_BACKLIGHT_PWM_HZ, LCD_BACKLIGHT_PWM_RESOLUTION);
  ledcAttachPin(LCD_BACKLIGHT_PIN, LCD_BACKLIGHT_PWM_CHANNEL);
  screenEnabled = false;
  setDisplayBacklight(false);
  displayInitialized = false;
}

void setup() {
  bootMs = millis();
  Serial.begin(115200);
  delay(150);
  Serial.println();
  Serial.println(F("LILYGO T-Dongle-S3 Workstation Control Dongle"));

#if !ARDUINO_USB_MODE
  USB.usbAttributes(TUSB_DESC_CONFIG_ATT_SELF_POWERED | TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP);
  USB.productName("WakeStick");
  USB.manufacturerName("WakeStick");
  USB.onEvent(handleUsbEvent);
  hidKeyboard.begin();
  hidSystemControl.begin();
  USB.begin();
  Serial.println(F("USB HID keyboard/system-control enabled."));
#endif

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  setupDisplay();
  loadSettings();
  applyCompiledLocalSecrets();

  const bool forceSetup = digitalRead(BUTTON_PIN) == LOW;
  forceSetupMode = forceSetup;
  if (settingsNeedSetup() || forceSetup) {
    startConfigPortal();
  } else {
    connectWifiIfNeeded();
  }

  setupWebServer();

  if (!webTokenConfigured()) {
    Serial.println(F("WARNING: WEB_TOKEN is empty. Web wake is unauthenticated."));
  } else if (webTokenLooksDefault()) {
    Serial.println(F("WARNING: WEB_TOKEN still uses the default placeholder. Set a long random token."));
  }
}

void loop() {
  const uint32_t now = millis();

  connectWifiIfNeeded();
  server.handleClient();
  if (configMode) {
    dnsServer.processNextRequest();
  }
  handleButton();

  if (now - lastStatusCheckMs >= STATUS_CHECK_MS) {
    lastStatusCheckMs = now;
    checkTargetReachability();
  }

  if (now - lastStatsCheckMs >= STATS_CHECK_MS) {
    lastStatsCheckMs = now;
    fetchStats();
  }

  const bool remoteStatusChanged = shouldReportRemoteStatus() &&
    now - lastRemoteWakePollMs >= REMOTE_WAKE_STATUS_CHANGE_MIN_MS;
  if (lastRemoteWakePollMs == 0 || remoteStatusChanged || now - lastRemoteWakePollMs >= remoteWakePollIntervalMs()) {
    lastRemoteWakePollMs = now;
    pollRemoteWake();
  }

  if (animatedStatsSkinActive() && now - lastDisplayAnimationMs >= DISPLAY_ANIMATION_MS) {
    lastDisplayAnimationMs = now;
    displayDirty = true;
  }

  if (displayDirty) {
    renderDisplay();
  }

  delay(2);
}
