#include <Arduino.h>
#include <TFT_eSPI.h>
#include <WebServer.h>
#include <WiFi.h>

static constexpr uint8_t BACKLIGHT_PIN = 38;
static constexpr uint8_t BUTTON_PIN = 0;
static constexpr uint8_t BACKLIGHT_PWM_CHANNEL = 0;
static constexpr uint8_t BACKLIGHT_PWM_RESOLUTION = 8;
static constexpr uint32_t BACKLIGHT_PWM_HZ = 12000;
static constexpr uint8_t DEFAULT_BRIGHTNESS_PERCENT = 50;
static constexpr uint32_t SHORT_PRESS_MAX_MS = 800;
static constexpr uint32_t DEBOUNCE_MS = 35;
static constexpr uint32_t HEARTBEAT_MS = 2500;
static constexpr uint32_t HEARTBEAT_OFF_MS = 45;

#ifndef TFT_BACKLIGHT_ON
#define TFT_BACKLIGHT_ON LOW
#endif

TFT_eSPI tft;
WebServer server(80);

String apSsid;
String apPassword;
String currentStage = "boot";
bool tftReady = false;
bool heartbeatEnabled = true;
bool heartbeatOff = false;
uint8_t brightnessPercent = DEFAULT_BRIGHTNESS_PERCENT;
uint8_t testPage = 0;
uint8_t rotation = 1;
uint32_t lastHeartbeatMs = 0;
uint32_t heartbeatOffMs = 0;
uint32_t bootMs = 0;

bool buttonStableDown = false;
bool buttonLastRawDown = false;
uint32_t buttonRawChangedMs = 0;
uint32_t buttonPressedMs = 0;

String suffixFromMac() {
  const uint64_t chipId = ESP.getEfuseMac();
  char suffix[5];
  snprintf(suffix, sizeof(suffix), "%04X", static_cast<uint16_t>(chipId & 0xFFFF));
  return String(suffix);
}

const char *panelVariant() {
#if defined(ST7735_GREENTAB160x80)
  return "ST7735_GREENTAB160x80";
#elif defined(ST7735_REDTAB160x80)
  return "ST7735_REDTAB160x80";
#elif defined(ST7735_BLACKTAB)
  return "ST7735_BLACKTAB";
#elif defined(ST7735_GREENTAB)
  return "ST7735_GREENTAB";
#elif defined(ST7735_GREENTAB2)
  return "ST7735_GREENTAB2";
#elif defined(ST7735_GREENTAB3)
  return "ST7735_GREENTAB3";
#elif defined(ST7735_REDTAB)
  return "ST7735_REDTAB";
#else
  return "unknown";
#endif
}

const char *colorOrder() {
#if defined(TFT_RGB_ORDER) && TFT_RGB_ORDER == TFT_RGB
  return "RGB";
#elif defined(TFT_RGB_ORDER) && TFT_RGB_ORDER == TFT_BGR
  return "BGR";
#else
  return "default";
#endif
}

void setStage(const char *stage) {
  currentStage = stage;
  Serial.printf("[diag] %lu ms: %s\n", millis(), stage);
}

void setBacklight(bool on) {
  uint8_t duty = on ? map(brightnessPercent, 0, 100, 0, 255) : 0;
  if (TFT_BACKLIGHT_ON == LOW) {
    duty = 255 - duty;
  }
  ledcWrite(BACKLIGHT_PWM_CHANNEL, duty);
}

void setBrightness(uint8_t percent) {
  brightnessPercent = constrain(percent, 0, 100);
  setBacklight(true);
  Serial.printf("[diag] brightness: %u%%\n", brightnessPercent);
}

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

void drawLabel(int16_t x, int16_t y, const String &text, uint16_t fg = TFT_WHITE, uint16_t bg = TFT_BLACK) {
  tft.setTextColor(fg, bg);
  tft.setTextSize(1);
  tft.setCursor(x, y);
  tft.print(text);
}

void drawColorBars() {
  const int16_t width = tft.width();
  const int16_t height = tft.height();
  const uint16_t colors[] = {TFT_RED, TFT_GREEN, TFT_BLUE, TFT_WHITE, TFT_BLACK};
  const char *names[] = {"RED", "GREEN", "BLUE", "WHITE", "BLACK"};
  const int16_t barHeight = height / 5;

  for (uint8_t i = 0; i < 5; i++) {
    const int16_t y = i * barHeight;
    const int16_t h = i == 4 ? height - y : barHeight;
    tft.fillRect(0, y, width, h, colors[i]);
    drawLabel(4, y + 4, names[i], i == 3 ? TFT_BLACK : TFT_WHITE, colors[i]);
  }
}

void drawGeometry() {
  const int16_t width = tft.width();
  const int16_t height = tft.height();

  tft.fillScreen(TFT_BLACK);
  tft.drawRect(0, 0, width, height, TFT_WHITE);
  tft.drawRect(2, 2, width - 4, height - 4, TFT_CYAN);
  tft.drawLine(0, 0, width - 1, height - 1, TFT_YELLOW);
  tft.drawLine(width - 1, 0, 0, height - 1, TFT_MAGENTA);
  tft.fillCircle(6, 6, 4, TFT_RED);
  tft.fillCircle(width - 7, 6, 4, TFT_GREEN);
  tft.fillCircle(6, height - 7, 4, TFT_BLUE);
  tft.fillCircle(width - 7, height - 7, 4, TFT_WHITE);
  drawLabel(18, 8, "geometry", TFT_WHITE, TFT_BLACK);
  drawLabel(18, 20, String(width) + "x" + String(height), TFT_CYAN, TFT_BLACK);
  drawLabel(18, 32, "rot " + String(rotation), TFT_YELLOW, TFT_BLACK);
}

void drawUiPreview() {
  const int16_t width = tft.width();
  const int16_t height = tft.height();
  const uint16_t bg = 0x100F;
  const uint16_t panel = 0x2116;
  const uint16_t line = 0x39AA;
  const uint16_t accent = 0x8B7F;
  const uint16_t ok = 0x77EE;
  const uint16_t warn = 0xFEA0;
  const uint16_t text = 0xEF7D;

  tft.fillScreen(bg);
  tft.drawRoundRect(5, 4, width - 10, height - 8, 6, accent);
  drawLabel((width / 2) - 22, 8, "SYSTEM", text, bg);
  tft.drawFastHLine(14, 21, width - 28, line);
  tft.fillCircle(width - 20, 12, 2, ok);

  const char *labels[] = {"CPU", "GPU", "RAM"};
  const uint16_t colors[] = {accent, ok, warn};
  const uint8_t values[] = {42, 18, 63};
  for (uint8_t row = 0; row < 3; row++) {
    const int16_t y = 31 + row * 14;
    drawLabel(14, y, labels[row], text, bg);
    tft.fillRoundRect(44, y + 1, width - 78, 7, 2, panel);
    tft.drawRoundRect(44, y + 1, width - 78, 7, 2, line);
    tft.fillRoundRect(46, y + 3, map(values[row], 0, 100, 0, width - 82), 3, 1, colors[row]);
    drawLabel(width - 28, y, String(values[row]) + "%", text, bg);
  }

  drawLabel(14, height - 14, "skin 1/5 probe", 0x9CDA, bg);
}

void drawTestPage() {
  if (!tftReady) {
    return;
  }

  setBacklight(true);
  tft.setRotation(rotation);
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);

  if (testPage == 0) {
    setStage("draw color bars");
    drawColorBars();
  } else if (testPage == 1) {
    setStage("draw geometry");
    drawGeometry();
  } else {
    setStage("draw ui preview");
    drawUiPreview();
  }
}

void redirectHome() {
  server.sendHeader("Location", "/", true);
  server.send(302, "text/plain", "");
}

void handleRoot() {
  String html;
  html.reserve(1800);
  html += F("<!doctype html><html><head><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  html += F("<meta http-equiv=\"refresh\" content=\"3\"><title>WakeStick Display Diagnostic</title>");
  html += F("<style>body{font-family:system-ui,sans-serif;margin:24px;background:#101214;color:#f3f5f7}");
  html += F("main{max-width:520px}dt{color:#9aa3ad;margin-top:10px}dd{margin:2px 0 0}");
  html += F("a{display:inline-block;margin:10px 8px 0 0;padding:10px 12px;border-radius:6px;background:#2f7df6;color:#fff;text-decoration:none;font-weight:700}");
  html += F("code{background:#20242a;padding:2px 5px;border-radius:4px}</style></head><body><main>");
  html += F("<h1>Display Diagnostic</h1><dl>");
  html += F("<dt>Stage</dt><dd><code>");
  html += htmlEscape(currentStage);
  html += F("</code></dd><dt>TFT</dt><dd>");
  html += tftReady ? F("ready") : F("not ready");
  html += F("</dd><dt>Panel</dt><dd>");
  html += panelVariant();
  html += F(" / ");
  html += colorOrder();
  html += F("</dd><dt>Page</dt><dd>");
  html += String(testPage);
  html += F("</dd><dt>Rotation</dt><dd>");
  html += String(rotation);
  html += F("</dd><dt>Brightness</dt><dd>");
  html += String(brightnessPercent);
  html += F("%");
  html += F("</dd><dt>Size</dt><dd>");
  html += tftReady ? String(tft.width()) + "x" + String(tft.height()) : String("-");
  html += F("</dd><dt>AP</dt><dd>");
  html += htmlEscape(apSsid);
  html += F("</dd><dt>Uptime</dt><dd>");
  html += String((millis() - bootMs) / 1000);
  html += F("s</dd></dl>");
  html += F("<a href=\"/page\">Next page</a><a href=\"/rotate\">Rotate</a><a href=\"/heartbeat\">Backlight heartbeat ");
  html += heartbeatEnabled ? F("off") : F("on");
  html += F("</a><p>");
  html += F("<a href=\"/brightness?value=10\">10%</a>");
  html += F("<a href=\"/brightness?value=25\">25%</a>");
  html += F("<a href=\"/brightness?value=50\">50%</a>");
  html += F("<a href=\"/brightness?value=75\">75%</a>");
  html += F("<a href=\"/brightness?value=100\">100%</a>");
  html += F("</p></main></body></html>");
  server.send(200, "text/html", html);
}

void setupWebServer() {
  server.on("/", handleRoot);
  server.on("/page", []() {
    testPage = (testPage + 1) % 3;
    drawTestPage();
    redirectHome();
  });
  server.on("/rotate", []() {
    rotation = (rotation + 1) % 4;
    drawTestPage();
    redirectHome();
  });
  server.on("/heartbeat", []() {
    heartbeatEnabled = !heartbeatEnabled;
    setBacklight(true);
    redirectHome();
  });
  server.on("/brightness", []() {
    const int value = server.arg("value").toInt();
    setBrightness(static_cast<uint8_t>(constrain(value, 0, 100)));
    redirectHome();
  });
  server.begin();
}

void setupAccessPoint() {
  apSsid = String("WakeStick-DIAG-") + suffixFromMac();
  apPassword = String("wake-") + suffixFromMac();

  setStage("starting AP");
  WiFi.mode(WIFI_AP);
  const bool apOk = WiFi.softAP(apSsid.c_str(), apPassword.c_str());
  Serial.printf("[diag] AP: %s\n", apOk ? "started" : "failed");
  Serial.printf("[diag] SSID: %s\n", apSsid.c_str());
  Serial.printf("[diag] Password: %s\n", apPassword.c_str());
  Serial.printf("[diag] IP: %s\n", WiFi.softAPIP().toString().c_str());
}

void setupDisplay() {
  setStage("pin setup");
  pinMode(BACKLIGHT_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  ledcSetup(BACKLIGHT_PWM_CHANNEL, BACKLIGHT_PWM_HZ, BACKLIGHT_PWM_RESOLUTION);
  ledcAttachPin(BACKLIGHT_PIN, BACKLIGHT_PWM_CHANNEL);
  setBacklight(false);
  delay(120);
  setBacklight(true);
  delay(120);
  setBacklight(false);
  delay(120);
  setBacklight(true);

  Serial.printf("[diag] panel: %s\n", panelVariant());
  Serial.printf("[diag] color order: %s\n", colorOrder());
  Serial.println("[diag] before tft.init()");
  currentStage = "before tft.init";
  tft.init();
  Serial.println("[diag] after tft.init()");
  setStage("after tft.init");
  tftReady = true;
  drawTestPage();
}

void handleHeartbeat() {
  if (!heartbeatEnabled) {
    return;
  }

  const uint32_t now = millis();
  if (heartbeatOff && now - heartbeatOffMs >= HEARTBEAT_OFF_MS) {
    heartbeatOff = false;
    setBacklight(true);
    return;
  }

  if (!heartbeatOff && now - lastHeartbeatMs >= HEARTBEAT_MS) {
    lastHeartbeatMs = now;
    heartbeatOffMs = now;
    heartbeatOff = true;
    setBacklight(false);
  }
}

void handleButton() {
  const uint32_t now = millis();
  const bool rawDown = digitalRead(BUTTON_PIN) == LOW;

  if (rawDown != buttonLastRawDown) {
    buttonLastRawDown = rawDown;
    buttonRawChangedMs = now;
  }

  if (now - buttonRawChangedMs < DEBOUNCE_MS || rawDown == buttonStableDown) {
    return;
  }

  buttonStableDown = rawDown;
  if (buttonStableDown) {
    buttonPressedMs = now;
    return;
  }

  const uint32_t heldMs = now - buttonPressedMs;
  if (heldMs <= SHORT_PRESS_MAX_MS) {
    testPage = (testPage + 1) % 3;
    Serial.printf("[diag] button short: page %u\n", testPage);
  } else {
    rotation = (rotation + 1) % 4;
    Serial.printf("[diag] button long: rotation %u\n", rotation);
  }
  drawTestPage();
}

void setup() {
  bootMs = millis();
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("T-Dongle-S3 display diagnostic firmware");

  setupAccessPoint();
  setupWebServer();
  setupDisplay();
}

void loop() {
  server.handleClient();
  handleButton();
  handleHeartbeat();
  delay(2);
}
