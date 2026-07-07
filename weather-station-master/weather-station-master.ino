#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7796S.h>
#include <math.h>
#include <esp32-hal-rgb-led.h>

#include <WiFiConnection.h>
#include <ThingSpeakBackend.h>
#include <CloudPublisher.h>
#include <GT24DipReceiver.h>
#include <Logger.h>

#define WEATHER_STATION_MASTER_CONFIG
#include <WeatherStationConfig.h>
#include "secrets.h"

static const int TFT_MOSI = 11;
static const int TFT_SCLK = 12;
static const int TFT_MISO = 13;
static const int TFT_CS = 10;
static const int TFT_RST = 14;
static const int TFT_DC = 15;

static const unsigned long UI_REFRESH_MS = 500;
static const uint16_t METRIC_HISTORY_POINTS = 120;
static const unsigned long LED_OFF_INTERVAL_MS = 500;
static const unsigned long MIN_OFFLINE_TIMEOUT_MS = 60000;

Adafruit_ST7796S tft(&SPI, TFT_CS, TFT_DC, TFT_RST);
WiFiConnection wifiConnection(ssid, password);
ThingSpeakBackend tsBackend(wifiConnection, channelID, writeAPIKey);
CloudPublisher cloudPublisher(&tsBackend, 15000);
GT24DipReceiver radioReceiver(21, 38, 39, 40, 47);

WeatherPacket lastPacket = {};
bool hasPacket = false;
bool radioOk = false;
unsigned long lastPacketAt = 0;
unsigned long lastUiAt = 0;
unsigned long lastLedOffAt = 0;

float tempHistory[METRIC_HISTORY_POINTS] = {0};
float humHistory[METRIC_HISTORY_POINTS] = {0};
float pressureHistory[METRIC_HISTORY_POINTS] = {0};
bool tempValidHistory[METRIC_HISTORY_POINTS] = {0};
bool humValidHistory[METRIC_HISTORY_POINTS] = {0};
bool pressureValidHistory[METRIC_HISTORY_POINTS] = {0};
uint16_t historyHead = 0;
bool historyInitialized = false;
bool hasLastTemp = false;
bool hasLastHum = false;
bool hasLastPressure = false;
float lastTemp = 0.0f;
float lastHum = 0.0f;
float lastPressure = 0.0f;

enum UiMode {
  UI_UNKNOWN = 0,
  UI_OFFLINE,
  UI_ONLINE
};

UiMode uiMode = UI_UNKNOWN;
char lineCache0[48] = {0};
char lineCache1[48] = {0};
char lineCache2[48] = {0};
char lineCache3[48] = {0};
char lineCache4[48] = {0};
char lineCache5[48] = {0};

#ifndef RGB_BUILTIN
#define RGB_BUILTIN 48
#endif

const char* rainText(uint8_t level) {
  switch (level) {
    case 0: return "No rain";
    case 1: return "Light rain";
    case 2: return "Heavy rain";
    default: return "Unknown";
  }
}

void clearLineCaches() {
  lineCache0[0] = '\0';
  lineCache1[0] = '\0';
  lineCache2[0] = '\0';
  lineCache3[0] = '\0';
  lineCache4[0] = '\0';
  lineCache5[0] = '\0';
}

float calculateDewPointC(float temperatureC, float humidityPercent) {
  if (isnan(temperatureC) || isnan(humidityPercent)) {
    return NAN;
  }

  if (humidityPercent < 1.0f) {
    humidityPercent = 1.0f;
  } else if (humidityPercent > 100.0f) {
    humidityPercent = 100.0f;
  }

  const float a = 17.62f;
  const float b = 243.12f;
  float gamma = log(humidityPercent / 100.0f) + ((a * temperatureC) / (b + temperatureC));
  return (b * gamma) / (a - gamma);
}

void keepBoardLedsOff() {
#ifdef RGB_BUILTIN
  neopixelWrite(RGB_BUILTIN, 0, 0, 0);
  pinMode(RGB_BUILTIN, OUTPUT);
  digitalWrite(RGB_BUILTIN, LOW);
#endif

#ifdef LED_BUILTIN
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);
#endif
}

void clearHistory() {
  for (uint16_t i = 0; i < METRIC_HISTORY_POINTS; ++i) {
    tempHistory[i] = 0.0f;
    humHistory[i] = 0.0f;
    pressureHistory[i] = 0.0f;
    tempValidHistory[i] = false;
    humValidHistory[i] = false;
    pressureValidHistory[i] = false;
  }
  historyHead = 0;
  historyInitialized = false;
  hasLastTemp = false;
  hasLastHum = false;
  hasLastPressure = false;
  lastTemp = 0.0f;
  lastHum = 0.0f;
  lastPressure = 0.0f;
}

void pushHistorySample(const WeatherPacket& p) {
  if (!historyInitialized) {
    historyInitialized = true;
    historyHead = 0;
  } else {
    historyHead = (historyHead + 1) % METRIC_HISTORY_POINTS;
  }

  if (p.climateValid) {
    lastTemp = p.temperature;
    lastHum = p.humidity;
    hasLastTemp = true;
    hasLastHum = true;
  }
  if (p.pressureValid) {
    lastPressure = p.pressure;
    hasLastPressure = true;
  }

  if (hasLastTemp) {
    tempHistory[historyHead] = lastTemp;
    tempValidHistory[historyHead] = true;
  } else {
    tempValidHistory[historyHead] = false;
  }

  if (hasLastHum) {
    humHistory[historyHead] = lastHum;
    humValidHistory[historyHead] = true;
  } else {
    humValidHistory[historyHead] = false;
  }

  if (hasLastPressure) {
    pressureHistory[historyHead] = lastPressure;
    pressureValidHistory[historyHead] = true;
  } else {
    pressureValidHistory[historyHead] = false;
  }
}

bool findMinMax(
  const float* values,
  const bool* valid,
  float& outMin,
  float& outMax
) {
  bool hasData = false;
  float minV = 0.0f;
  float maxV = 0.0f;

  for (uint16_t i = 0; i < METRIC_HISTORY_POINTS; ++i) {
    if (!valid[i]) {
      continue;
    }
    float v = values[i];
    if (!hasData) {
      minV = v;
      maxV = v;
      hasData = true;
    } else {
      if (v < minV) minV = v;
      if (v > maxV) maxV = v;
    }
  }

  if (!hasData) {
    return false;
  }

  if ((maxV - minV) < 0.01f) {
    maxV = minV + 1.0f;
  }

  outMin = minV;
  outMax = maxV;
  return true;
}

void drawMiniGraph(
  int16_t x,
  int16_t y,
  int16_t w,
  int16_t h,
  const float* values,
  const bool* valid,
  uint16_t color
) {
  tft.drawRect(x, y, w, h, ST77XX_BLUE);
  tft.fillRect(x + 1, y + 1, w - 2, h - 2, ST77XX_BLACK);

  float minV = 0.0f;
  float maxV = 0.0f;
  if (!findMinMax(values, valid, minV, maxV)) {
    return;
  }

  int16_t prevX = -1;
  int16_t prevY = -1;
  for (int16_t col = 0; col < w - 2; ++col) {
    uint16_t srcIdx = (historyHead + 1 + ((uint32_t)col * METRIC_HISTORY_POINTS) / (uint32_t)(w - 2)) % METRIC_HISTORY_POINTS;
    if (!valid[srcIdx]) {
      prevX = -1;
      prevY = -1;
      continue;
    }

    float norm = (values[srcIdx] - minV) / (maxV - minV);
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;

    int16_t px = x + 1 + col;
    int16_t py = y + (h - 2) - (int16_t)(norm * (h - 3));

    if (prevX >= 0) {
      tft.drawLine(prevX, prevY, px, py, color);
    } else {
      tft.drawPixel(px, py, color);
    }

    prevX = px;
    prevY = py;
  }
}

void ensureMode(UiMode mode) {
  if (uiMode == mode) {
    return;
  }

  uiMode = mode;
  clearLineCaches();
  tft.fillScreen(ST77XX_BLACK);
}

void drawCachedLine(int16_t x, int16_t y, int16_t w, const char* text, uint16_t color, char* cache) {
  if (strcmp(text, cache) == 0) {
    return;
  }

  strncpy(cache, text, 47);
  cache[47] = '\0';

  tft.fillRect(x, y, w, 20, ST77XX_BLACK);
  tft.setTextColor(color);
  tft.setCursor(x, y);
  tft.print(text);
}

void drawOffline() {
  ensureMode(UI_OFFLINE);
  tft.setTextSize(2);

  drawCachedLine(12, 24, 460, "Master OFFLINE", ST77XX_YELLOW, lineCache0);

  char line[48];
  if (!radioOk) {
    drawCachedLine(12, 56, 460, "Radio init failed", ST77XX_WHITE, lineCache1);
    drawCachedLine(12, 88, 460, "Check CE/CSN/SPI", ST77XX_WHITE, lineCache2);
  } else {
    drawCachedLine(12, 56, 460, "No recent packets", ST77XX_WHITE, lineCache1);
    drawCachedLine(12, 88, 460, "Waiting for packet", ST77XX_WHITE, lineCache2);
  }

  GT24DipReceiver::DebugCounters d = radioReceiver.debugCounters();

  snprintf(line, sizeof(line), "RX raw: %lu", (unsigned long)d.rawPayloads);
  drawCachedLine(12, 120, 460, line, ST77XX_CYAN, lineCache3);

  snprintf(line, sizeof(line), "RX ok: %lu", (unsigned long)d.validPackets);
  drawCachedLine(12, 152, 460, line, ST77XX_CYAN, lineCache4);

  snprintf(line, sizeof(line), "RX bad: %lu", (unsigned long)d.invalidPackets);
  drawCachedLine(12, 184, 460, line, ST77XX_CYAN, lineCache5);
}

void drawOnline(const WeatherPacket& p) {
  ensureMode(UI_ONLINE);
  tft.setTextSize(2);
  drawCachedLine(12, 24, 460, "Weather Master", ST77XX_WHITE, lineCache0);

  const int16_t leftX = 12;
  const int16_t leftW = 260;
  const int16_t rightX = 300;
  const int16_t rightW = 170;

  char line[48];

  snprintf(line, sizeof(line), "T: %.1f C", p.climateValid ? (double)p.temperature : NAN);
  if (p.climateValid) drawCachedLine(leftX, 56, leftW, line, ST77XX_CYAN, lineCache1);
  else drawCachedLine(leftX, 56, leftW, "T: --", ST77XX_CYAN, lineCache1);

  snprintf(line, sizeof(line), "H: %.0f %%", p.climateValid ? (double)p.humidity : NAN);
  if (p.climateValid) drawCachedLine(leftX, 88, leftW, line, ST77XX_CYAN, lineCache2);
  else drawCachedLine(leftX, 88, leftW, "H: --", ST77XX_CYAN, lineCache2);

  snprintf(line, sizeof(line), "P: %.1f mmHg", p.pressureValid ? (double)p.pressure : NAN);
  if (p.pressureValid) drawCachedLine(leftX, 120, leftW, line, ST77XX_CYAN, lineCache3);
  else drawCachedLine(leftX, 120, leftW, "P: --", ST77XX_CYAN, lineCache3);

  if (p.climateValid) {
    snprintf(line, sizeof(line), "DP: %.1f C", (double)calculateDewPointC(p.temperature, p.humidity));
    drawCachedLine(leftX, 152, leftW, line, ST77XX_CYAN, lineCache4);
  } else {
    drawCachedLine(leftX, 152, leftW, "DP: --", ST77XX_CYAN, lineCache4);
  }

  snprintf(line, sizeof(line), "Rain: %s", rainText(p.rainLevel));
  drawCachedLine(leftX, 184, leftW, line, ST77XX_CYAN, lineCache5);

  // Right-side mini history graphs (temp/humidity/pressure), similar to old master UI behavior.
  drawMiniGraph(rightX, 56, rightW, 26, tempHistory, tempValidHistory, ST77XX_GREEN);
  drawMiniGraph(rightX, 88, rightW, 26, humHistory, humValidHistory, ST77XX_CYAN);
  drawMiniGraph(rightX, 120, rightW, 26, pressureHistory, pressureValidHistory, ST77XX_YELLOW);
}

void setup() {
  Logger::begin(DEBUG_BAUD_RATE);
  keepBoardLedsOff();

  pinMode(TFT_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);

  SPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.setSPISpeed(8000000);
  tft.init(320, 480, 0, 0, ST7796S_BGR);
  delay(50);
  tft.setRotation(1);
  tft.invertDisplay(false);
  tft.setTextWrap(false);

  tft.fillScreen(ST77XX_BLACK);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(12, 24);
  tft.print("Starting master...");

  clearHistory();

  radioOk = radioReceiver.begin();
  cloudPublisher.begin();

  if (!radioOk) {
    Logger::error("master", "radio init failed");
  } else {
    Logger::info("master", "radio init ok");
  }
}

void loop() {
  WeatherPacket pkt;
  while (radioReceiver.receive(pkt)) {
    lastPacket = pkt;
    hasPacket = true;
    lastPacketAt = millis();
    pushHistorySample(pkt);
  }

  unsigned long offlineTimeoutMs = DISPLAY_OFFLINE_TIMEOUT_MS;
  if (offlineTimeoutMs < MIN_OFFLINE_TIMEOUT_MS) {
    offlineTimeoutMs = MIN_OFFLINE_TIMEOUT_MS;
  }

  bool isOnline = hasPacket && ((millis() - lastPacketAt) <= offlineTimeoutMs);
  if (isOnline) {
    cloudPublisher.publishIfDue(lastPacket);
  }

  if ((millis() - lastUiAt) >= UI_REFRESH_MS) {
    lastUiAt = millis();
    if (isOnline) {
      drawOnline(lastPacket);
    } else {
      drawOffline();
    }
  }

  if ((millis() - lastLedOffAt) >= LED_OFF_INTERVAL_MS) {
    lastLedOffAt = millis();
    keepBoardLedsOff();
  }
}
