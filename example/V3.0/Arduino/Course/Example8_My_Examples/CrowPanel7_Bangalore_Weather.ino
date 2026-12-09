/*
 * CrowPanel 7.0" (ESP32-S3, 800x480) - Bangalore weather over Wi-Fi
 *
 * Data source: Open-Meteo (https://open-meteo.com) - free, no API key.
 * Refreshes every 10 minutes, shows on the LCD and logs to Serial (115200).
 *
 * Libraries (Arduino IDE -> Library Manager):
 *   - LovyanGFX   (by lovyan03)
 *   - ArduinoJson (by Benoit Blanchon, v7)
 *
 * Board settings:
 *   Board: ESP32S3 Dev Module
 *   PSRAM: OPI PSRAM            <- required for the 800x480 RGB frame buffer
 *   Flash Size: 4MB, Partition: Huge APP (3MB No OTA)
 */

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include "esp_timer.h"
#include "esp_sntp.h"

// ======== EDIT THESE ========
const char* WIFI_SSID = "SSID";
const char* WIFI_PASS = "PASS";
// ============================

// Bangalore (Bengaluru)
const char* WEATHER_URL =
  "https://api.open-meteo.com/v1/forecast"
  "?latitude=12.9716&longitude=77.5946"
  "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
  "weather_code,wind_speed_10m,is_day"
  "&daily=temperature_2m_max,temperature_2m_min"
  "&forecast_days=1&timezone=Asia%2FKolkata";

const unsigned long REFRESH_MS = 10UL * 60UL * 1000UL;   // weather: 10 minutes
const uint64_t CLOCK_PERIOD_US = 1000000ULL;             // clock timer: 1 second
const uint64_t NTP_PERIOD_US   = 10ULL * 60ULL * 1000000ULL;  // NTP resync: 10 minutes

// India Standard Time (UTC+5:30), POSIX TZ format
const char* TZ_INDIA = "IST-5:30";

#define LOG(fmt, ...) Serial.printf("[%8lu ms] " fmt "\n", millis(), ##__VA_ARGS__)

// ---------------- Display driver for CrowPanel 7.0 ----------------
class LGFX : public lgfx::LGFX_Device {
 public:
  lgfx::Bus_RGB   _bus;
  lgfx::Panel_RGB _panel;
  lgfx::Light_PWM _light;

  LGFX() {
    {
      auto cfg = _panel.config();
      cfg.memory_width  = 800;
      cfg.memory_height = 480;
      cfg.panel_width   = 800;
      cfg.panel_height  = 480;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      _panel.config(cfg);
    }
    {
      auto cfg = _bus.config();
      cfg.panel = &_panel;
      // Blue B0..B4
      cfg.pin_d0  = GPIO_NUM_15;
      cfg.pin_d1  = GPIO_NUM_7;
      cfg.pin_d2  = GPIO_NUM_6;
      cfg.pin_d3  = GPIO_NUM_5;
      cfg.pin_d4  = GPIO_NUM_4;
      // Green G0..G5
      cfg.pin_d5  = GPIO_NUM_9;
      cfg.pin_d6  = GPIO_NUM_46;
      cfg.pin_d7  = GPIO_NUM_3;
      cfg.pin_d8  = GPIO_NUM_8;
      cfg.pin_d9  = GPIO_NUM_16;
      cfg.pin_d10 = GPIO_NUM_1;
      // Red R0..R4
      cfg.pin_d11 = GPIO_NUM_14;
      cfg.pin_d12 = GPIO_NUM_21;
      cfg.pin_d13 = GPIO_NUM_47;
      cfg.pin_d14 = GPIO_NUM_48;
      cfg.pin_d15 = GPIO_NUM_45;

      cfg.pin_henable = GPIO_NUM_41;
      cfg.pin_vsync   = GPIO_NUM_40;
      cfg.pin_hsync   = GPIO_NUM_39;
      cfg.pin_pclk    = GPIO_NUM_0;
      cfg.freq_write  = 15000000;

      cfg.hsync_polarity    = 0;
      cfg.hsync_front_porch = 40;
      cfg.hsync_pulse_width = 48;
      cfg.hsync_back_porch  = 40;
      cfg.vsync_polarity    = 0;
      cfg.vsync_front_porch = 1;
      cfg.vsync_pulse_width = 31;
      cfg.vsync_back_porch  = 13;
      cfg.pclk_active_neg   = 1;
      cfg.de_idle_high      = 0;
      cfg.pclk_idle_high    = 0;
      _bus.config(cfg);
    }
    _panel.setBus(&_bus);
    {
      auto cfg = _light.config();
      cfg.pin_bl = GPIO_NUM_2;   // backlight
      _light.config(cfg);
    }
    _panel.light(&_light);
    setPanel(&_panel);
  }
};

LGFX lcd;

// ---------------- Weather data ----------------
struct Weather {
  bool   valid = false;
  float  temp = 0, feels = 0, tmax = 0, tmin = 0, wind = 0;
  int    humidity = 0, code = -1, isDay = 1;
  String time;   // "2026-12-09T20:00"
} wx;

// WMO weather codes -> text
const char* weatherText(int c) {
  switch (c) {
    case 0:  return "Clear sky";
    case 1:  return "Mainly clear";
    case 2:  return "Partly cloudy";
    case 3:  return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: case 73: case 75: case 77: return "Snow";
    case 80: case 81: case 82: return "Rain showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunderstorm + hail";
    default: return "Unknown";
  }
}

uint16_t weatherColor(int c, int isDay) {
  if (c == 0 || c == 1) return isDay ? TFT_ORANGE : TFT_LIGHTGREY;
  if (c == 2 || c == 3) return TFT_SILVER;
  if (c >= 95)          return TFT_VIOLET;
  if (c >= 51)          return TFT_CYAN;
  return TFT_WHITE;
}

// ---------------- Wi-Fi ----------------
bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  LOG("Wi-Fi: connecting to \"%s\"...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    LOG("Wi-Fi: FAILED (status %d)", WiFi.status());
    return false;
  }
  LOG("Wi-Fi: connected, IP %s, RSSI %d dBm",
      WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
}

// ---------------- Internet time (NTP) ----------------
bool timeSynced = false;
String lastUpdateStr = "--:--:--";   // local time of last successful weather fetch

String nowString(const char* fmt) {
  struct tm t;
  if (!getLocalTime(&t, 50)) return "--:--:--";
  char buf[48];
  strftime(buf, sizeof(buf), fmt, &t);
  return String(buf);
}

// ---- Timers (callbacks only set flags; drawing happens in loop) ----
esp_timer_handle_t clockTimer = nullptr;
esp_timer_handle_t ntpTimer   = nullptr;
volatile bool clockTick  = false;   // set every 1 s
volatile bool ntpDue     = false;   // set every 10 min
volatile bool ntpJustSynced = false;
uint32_t ntpSyncCount = 0;

void onClockTimer(void*) { clockTick = true; }
void onNtpTimer(void*)   { ntpDue = true; }

// Called by the SNTP client each time it really receives internet time
void onNtpSynced(struct timeval* tv) {
  timeSynced = true;
  ntpJustSynced = true;
  ntpSyncCount++;
}

// Start (or restart) the 1 s clock timer aligned to the start of a second,
// so the display changes exactly when the second changes.
void startClockTimerAligned() {
  if (clockTimer) esp_timer_stop(clockTimer);
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  long waitUs = 1000000L - tv.tv_usec + 5000L;   // +5 ms margin past the boundary
  delayMicroseconds(waitUs % 1000);
  delay(waitUs / 1000);
  clockTick = true;                               // draw immediately
  esp_timer_start_periodic(clockTimer, CLOCK_PERIOD_US);
}

void createTimers() {
  esp_timer_create_args_t c = {};
  c.callback = &onClockTimer;
  c.name = "clock1s";
  esp_timer_create(&c, &clockTimer);

  esp_timer_create_args_t n = {};
  n.callback = &onNtpTimer;
  n.name = "ntp10m";
  esp_timer_create(&n, &ntpTimer);

  esp_timer_start_periodic(ntpTimer, NTP_PERIOD_US);
  esp_timer_start_periodic(clockTimer, CLOCK_PERIOD_US);
}

// Request internet time; waits up to timeoutMs for the result
bool syncTime(uint32_t timeoutMs = 10000) {
  LOG("NTP: requesting internet time...");
  uint32_t before = ntpSyncCount;
  sntp_set_time_sync_notification_cb(onNtpSynced);
  configTzTime(TZ_INDIA, "pool.ntp.org", "time.google.com", "time.nist.gov");

  unsigned long start = millis();
  while (ntpSyncCount == before && millis() - start < timeoutMs) delay(50);

  if (ntpSyncCount != before) {
    ntpJustSynced = false;
    LOG("NTP: synced #%u -> %s IST", (unsigned)ntpSyncCount,
        nowString("%a %d %b %Y %H:%M:%S").c_str());
    if (clockTimer) startClockTimerAligned();   // re-align 1 s tick
    return true;
  }
  LOG("NTP: sync FAILED (keeping internal clock)");
  return false;
}

// ---------------- Fetch weather ----------------
bool fetchWeather() {
  WiFiClientSecure client;
  client.setInsecure();          // skip certificate check (fine for public weather data)
  HTTPClient http;
  http.setTimeout(10000);

  LOG("HTTP: GET Open-Meteo...");
  if (!http.begin(client, WEATHER_URL)) {
    LOG("HTTP: begin() failed");
    return false;
  }
  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    LOG("HTTP: error %d (%s)", status, http.errorToString(status).c_str());
    http.end();
    return false;
  }
  String body = http.getString();
  http.end();
  LOG("HTTP: %u bytes received", (unsigned)body.length());

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err) {
    LOG("JSON: parse error: %s", err.c_str());
    return false;
  }

  JsonObject cur = doc["current"];
  wx.temp     = cur["temperature_2m"]       | 0.0f;
  wx.feels    = cur["apparent_temperature"] | 0.0f;
  wx.humidity = cur["relative_humidity_2m"] | 0;
  wx.wind     = cur["wind_speed_10m"]       | 0.0f;
  wx.code     = cur["weather_code"]         | -1;
  wx.isDay    = cur["is_day"]               | 1;
  wx.time     = (const char*)(cur["time"]   | "");
  wx.tmax     = doc["daily"]["temperature_2m_max"][0] | 0.0f;
  wx.tmin     = doc["daily"]["temperature_2m_min"][0] | 0.0f;
  wx.valid    = true;
  lastUpdateStr = nowString("%H:%M:%S");

  LOG("Weather: %.1f C (feels %.1f), %s, humidity %d%%, wind %.1f km/h, "
      "max %.1f / min %.1f, time %s",
      wx.temp, wx.feels, weatherText(wx.code), wx.humidity, wx.wind,
      wx.tmax, wx.tmin, wx.time.c_str());
  return true;
}

// ---------------- Drawing ----------------
void drawStatus(const char* msg, uint16_t color = TFT_YELLOW) {
  lcd.fillRect(0, 440, 800, 40, TFT_BLACK);
  lcd.setFont(&fonts::FreeSans12pt7b);
  lcd.setTextColor(color, TFT_BLACK);
  lcd.setTextDatum(middle_center);
  lcd.drawString(msg, 400, 460);
}

const uint16_t HEADER_BG = 0x18E3;   // dark blue-grey

// Redraws only the clock area (no flicker on the rest of the screen)
void drawClock() {
  lcd.fillRect(380, 0, 420, 70, HEADER_BG);
  lcd.setTextDatum(middle_right);
  lcd.setFont(&fonts::FreeSansBold12pt7b);
  if (timeSynced) {
    lcd.setTextColor(TFT_WHITE, HEADER_BG);
    lcd.drawString(nowString("%a %d %b %Y   %H:%M:%S"), 775, 35);
  } else {
    lcd.setTextColor(TFT_RED, HEADER_BG);
    lcd.drawString("Time not synced", 775, 35);
  }
}

void drawWeather() {
  lcd.fillScreen(TFT_BLACK);

  // Header
  lcd.fillRect(0, 0, 800, 70, HEADER_BG);
  lcd.setTextDatum(middle_left);
  lcd.setFont(&fonts::FreeSansBold18pt7b);
  lcd.setTextColor(TFT_WHITE);
  lcd.drawString("Bengaluru, India", 25, 35);
  drawClock();

  if (!wx.valid) {
    drawStatus("No data yet", TFT_RED);
    return;
  }

  // Big temperature
  char buf[48];
  snprintf(buf, sizeof(buf), "%.1f", wx.temp);
  lcd.setTextDatum(top_left);
  lcd.setFont(&fonts::FreeSansBold24pt7b);
  lcd.setTextSize(3);
  lcd.setTextColor(TFT_WHITE);
  lcd.drawString(buf, 40, 100);
  int w = lcd.textWidth(buf);
  lcd.setTextSize(1);
  lcd.drawString("o", 40 + w + 5, 105);
  lcd.drawString("C", 40 + w + 30, 110);

  // Condition
  lcd.setFont(&fonts::FreeSansBold18pt7b);
  lcd.setTextColor(weatherColor(wx.code, wx.isDay));
  lcd.drawString(weatherText(wx.code), 45, 270);

  // Right-hand detail panel
  lcd.drawRoundRect(470, 95, 305, 320, 12, TFT_DARKGREY);
  lcd.setFont(&fonts::FreeSans18pt7b);
  int y = 120, step = 75;

  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString("Feels", 495, y);
  snprintf(buf, sizeof(buf), "%.1f C", wx.feels);
  lcd.setTextColor(TFT_WHITE);
  lcd.setTextDatum(top_right);
  lcd.drawString(buf, 755, y);

  y += step;
  lcd.setTextDatum(top_left);
  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString("Humidity", 495, y);
  snprintf(buf, sizeof(buf), "%d %%", wx.humidity);
  lcd.setTextColor(TFT_CYAN);
  lcd.setTextDatum(top_right);
  lcd.drawString(buf, 755, y);

  y += step;
  lcd.setTextDatum(top_left);
  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString("Wind", 495, y);
  snprintf(buf, sizeof(buf), "%.0f km/h", wx.wind);
  lcd.setTextColor(TFT_WHITE);
  lcd.setTextDatum(top_right);
  lcd.drawString(buf, 755, y);

  y += step;
  lcd.setTextDatum(top_left);
  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString("Hi / Lo", 495, y);
  snprintf(buf, sizeof(buf), "%.0f / %.0f", wx.tmax, wx.tmin);
  lcd.setTextColor(TFT_ORANGE);
  lcd.setTextDatum(top_right);
  lcd.drawString(buf, 755, y);

  // Footer
  lcd.setTextDatum(middle_left);
  lcd.setFont(&fonts::FreeSans9pt7b);
  lcd.setTextColor(TFT_DARKGREY);
  String footer = "Weather updated " + lastUpdateStr + " IST  |  open-meteo.com";
  lcd.drawString(footer, 25, 460);
  snprintf(buf, sizeof(buf), "Wi-Fi %d dBm", WiFi.RSSI());
  lcd.setTextDatum(middle_right);
  lcd.drawString(buf, 775, 460);
}

// ---------------- Setup / loop ----------------
unsigned long lastFetch = 0;

void setup() {
  Serial.begin(115200);
  delay(300);
  LOG("CrowPanel 7.0 Bangalore weather starting");
  LOG("PSRAM: %u bytes", (unsigned)ESP.getPsramSize());

  lcd.begin();
  lcd.setBrightness(200);
  lcd.fillScreen(TFT_BLACK);
  drawWeather();
  drawStatus("Connecting to Wi-Fi...");

  createTimers();   // 1 s clock timer + 10 min NTP timer

  if (connectWiFi()) {
    drawStatus("Syncing time...");
    syncTime();
    drawClock();
    drawStatus("Getting weather...");
    if (fetchWeather()) drawWeather();
    else drawStatus("Weather fetch failed - retrying in 1 min", TFT_RED);
  } else {
    drawStatus("Wi-Fi failed - check SSID / password", TFT_RED);
  }
  lastFetch = millis();
}

void loop() {
  // ---- 1 s timer tick: redraw the clock ----
  if (clockTick) {
    clockTick = false;
    drawClock();
    struct tm t;
    if (getLocalTime(&t, 0) && t.tm_sec == 0)        // log once a minute
      LOG("Clock: %s IST", nowString("%d-%m-%Y %H:%M:%S").c_str());
  }

  // ---- 10 min timer: resync with internet time ----
  // (also retries every 10 s while time has never been synced)
  static unsigned long lastRetry = 0;
  bool retryUnsynced = !timeSynced && millis() - lastRetry >= 10000;
  if (ntpDue || retryUnsynced) {
    ntpDue = false;
    lastRetry = millis();
    if (connectWiFi()) {
      String before = nowString("%H:%M:%S");
      if (syncTime(5000)) LOG("NTP: resync done (was %s)", before.c_str());
    }
  }

  // Background SNTP syncs (if any) are logged here
  if (ntpJustSynced) {
    ntpJustSynced = false;
    LOG("NTP: background sync -> %s IST", nowString("%H:%M:%S").c_str());
  }

  // Weather: every 10 min; retry after 1 min if last attempt failed
  unsigned long interval = wx.valid ? REFRESH_MS : 60000UL;
  if (millis() - lastFetch >= interval) {
    lastFetch = millis();
    if (connectWiFi() && fetchWeather()) {
      drawWeather();
    } else {
      LOG("Update failed, will retry");
      drawStatus("Update failed - retrying", TFT_RED);
    }
  }
  delay(10);
}
