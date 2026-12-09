/*
 * CrowPanel 7.0" (ESP32-S3, 800x480) - microSD Photo Frame
 *
 *  - Shows photos from the microSD card one after another every 3 seconds
 *  - Touch the screen -> controls appear (Previous / Pause-Play / Next)
 *  - Controls hide automatically 5 seconds after the last touch
 *  - Everything is logged to Serial (115200)
 *
 * microSD card:
 *   - FAT32 formatted
 *   - Put photos in a folder named /photos (or in the root of the card)
 *   - Supported: .jpg .jpeg (baseline, NOT progressive), .png, .bmp
 *   - Best speed: resize photos to 800x480 (or smaller) before copying
 *
 * Libraries: LovyanGFX (by lovyan03)
 * Board settings:
 *   Board: ESP32S3 Dev Module
 *   PSRAM: OPI PSRAM            <- required
 *   Flash Size: 4MB, Partition: Huge APP (3MB No OTA)
 */

// SD.h MUST be included before LovyanGFX so drawJpgFile(SD, ...) is enabled
#include <SPI.h>
#include <SD.h>
#include <Wire.h>
#include <vector>
#include <algorithm>

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>

// ---------------- Settings ----------------
const unsigned long SLIDE_MS    = 3000;   // time per photo
const unsigned long CONTROLS_MS = 5000;   // controls auto-hide delay

// microSD (SPI) pins on CrowPanel 7.0
#define SD_CS   10
#define SD_MOSI 11
#define SD_SCK  12
#define SD_MISO 13

// Touch / I2C pins
#define TOUCH_SDA 19
#define TOUCH_SCL 20

#define SCREEN_W 800
#define SCREEN_H 480

#define LOG(fmt, ...) Serial.printf("[%8lu ms] " fmt "\n", millis(), ##__VA_ARGS__)

// ---------------- Display + touch driver ----------------
class LGFX : public lgfx::LGFX_Device {
 public:
  lgfx::Bus_RGB     _bus;
  lgfx::Panel_RGB   _panel;
  lgfx::Light_PWM   _light;
  lgfx::Touch_GT911 _touch;

  LGFX() {
    {
      auto cfg = _panel.config();
      cfg.memory_width  = SCREEN_W;
      cfg.memory_height = SCREEN_H;
      cfg.panel_width   = SCREEN_W;
      cfg.panel_height  = SCREEN_H;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      _panel.config(cfg);
    }
    {
      auto cfg = _bus.config();
      cfg.panel = &_panel;
      cfg.pin_d0  = GPIO_NUM_15;  // B0
      cfg.pin_d1  = GPIO_NUM_7;
      cfg.pin_d2  = GPIO_NUM_6;
      cfg.pin_d3  = GPIO_NUM_5;
      cfg.pin_d4  = GPIO_NUM_4;   // B4
      cfg.pin_d5  = GPIO_NUM_9;   // G0
      cfg.pin_d6  = GPIO_NUM_46;
      cfg.pin_d7  = GPIO_NUM_3;
      cfg.pin_d8  = GPIO_NUM_8;
      cfg.pin_d9  = GPIO_NUM_16;
      cfg.pin_d10 = GPIO_NUM_1;   // G5
      cfg.pin_d11 = GPIO_NUM_14;  // R0
      cfg.pin_d12 = GPIO_NUM_21;
      cfg.pin_d13 = GPIO_NUM_47;
      cfg.pin_d14 = GPIO_NUM_48;
      cfg.pin_d15 = GPIO_NUM_45;  // R4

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
      cfg.pin_bl = GPIO_NUM_2;
      _light.config(cfg);
    }
    _panel.light(&_light);
    {
      auto cfg = _touch.config();
      cfg.x_min = 0;
      cfg.x_max = SCREEN_W - 1;
      cfg.y_min = 0;
      cfg.y_max = SCREEN_H - 1;
      cfg.pin_int  = -1;
      cfg.pin_rst  = -1;
      cfg.bus_shared = false;
      cfg.offset_rotation = 0;
      cfg.i2c_port = I2C_NUM_1;
      cfg.i2c_addr = 0x5D;        // auto-detected in setup()
      cfg.pin_sda  = TOUCH_SDA;
      cfg.pin_scl  = TOUCH_SCL;
      cfg.freq     = 400000;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

LGFX lcd;
LGFX_Sprite frame(&lcd);   // full-screen buffer in PSRAM holding the current photo

// ---------------- State ----------------
std::vector<String> photos;
int  current = -1;
bool paused = false;
bool controlsVisible = false;
unsigned long lastSlide = 0;
unsigned long lastTouch = 0;
bool wasTouched = false;

// ---------------- Control layout ----------------
const int BAR_Y = 350, BAR_H = 130;
const int BTN_Y = 425, BTN_R = 40;
const int BTN_PREV_X = 260, BTN_PLAY_X = 400, BTN_NEXT_X = 540;

// ---------------- Touch controller reset ----------------
// CrowPanel 7.0 V3.0 resets the GT911 through a PCA9557 I/O expander (0x18).
// Older versions have no expander; then we simply probe the touch address.
bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

void pcaWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(0x18);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

uint8_t prepareTouch() {
  Wire.begin(TOUCH_SDA, TOUCH_SCL, 400000);
  delay(10);

  if (i2cPresent(0x18)) {
    LOG("Touch: PCA9557 found (board V3.x) - resetting GT911");
    pcaWrite(0x01, 0x00);   // outputs low: IO0 = RST, IO1 = INT
    pcaWrite(0x03, 0xFC);   // IO0, IO1 as outputs
    delay(20);
    pcaWrite(0x01, 0x01);   // release RST (INT low -> address 0x5D)
    delay(100);
    pcaWrite(0x03, 0xFE);   // IO1 (INT) back to input
    delay(50);
  }

  uint8_t addr = 0;
  if (i2cPresent(0x5D))      addr = 0x5D;
  else if (i2cPresent(0x14)) addr = 0x14;

  if (addr) LOG("Touch: GT911 at 0x%02X", addr);
  else      LOG("Touch: GT911 NOT found - touch may not work");

  Wire.end();               // release the bus for LovyanGFX
  return addr ? addr : 0x5D;
}

// ---------------- SD card scanning ----------------
bool isImage(const String& nameIn) {
  String n = nameIn;
  n.toLowerCase();
  return n.endsWith(".jpg") || n.endsWith(".jpeg") ||
         n.endsWith(".png") || n.endsWith(".bmp");
}

void scanDir(const char* path, int depth) {
  File dir = SD.open(path);
  if (!dir || !dir.isDirectory()) return;

  File entry;
  while ((entry = dir.openNextFile())) {
    String full = entry.path();
    String name = full.substring(full.lastIndexOf('/') + 1);

    // Skip hidden files, macOS "._" files and system folders
    if (name.startsWith(".") || name.startsWith("._") ||
        name == "System Volume Information") {
      entry.close();
      continue;
    }
    if (entry.isDirectory()) {
      if (depth < 3) scanDir(full.c_str(), depth + 1);
    } else if (isImage(name)) {
      photos.push_back(full);
    }
    entry.close();
  }
  dir.close();
}

bool initSD() {
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS, SPI, 25000000)) {
    LOG("SD: mount FAILED - check card is inserted and FAT32");
    return false;
  }
  LOG("SD: card %llu MB, type %d", SD.cardSize() / (1024ULL * 1024ULL), SD.cardType());

  if (SD.exists("/photos")) scanDir("/photos", 0);
  else                      scanDir("/", 0);

  std::sort(photos.begin(), photos.end());
  LOG("SD: %u photos found", (unsigned)photos.size());
  for (size_t i = 0; i < photos.size() && i < 20; i++)
    LOG("   %s", photos[i].c_str());
  if (photos.size() > 20) LOG("   ... and %u more", (unsigned)(photos.size() - 20));
  return true;
}

// ---------------- Drawing ----------------
void showMessage(const char* line1, const char* line2 = "") {
  lcd.fillScreen(TFT_BLACK);
  lcd.setTextDatum(middle_center);
  lcd.setFont(&fonts::FreeSansBold18pt7b);
  lcd.setTextColor(TFT_WHITE);
  lcd.drawString(line1, SCREEN_W / 2, SCREEN_H / 2 - 25);
  lcd.setFont(&fonts::FreeSans12pt7b);
  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString(line2, SCREEN_W / 2, SCREEN_H / 2 + 25);
}

void drawButton(int cx, uint16_t ring) {
  lcd.fillCircle(cx, BTN_Y, BTN_R, 0x2104);
  lcd.drawCircle(cx, BTN_Y, BTN_R, ring);
  lcd.drawCircle(cx, BTN_Y, BTN_R - 1, ring);
}

void drawControls() {
  lcd.fillRoundRect(20, BAR_Y, SCREEN_W - 40, BAR_H, 18, 0x10A2);   // dark panel
  lcd.drawRoundRect(20, BAR_Y, SCREEN_W - 40, BAR_H, 18, TFT_DARKGREY);

  // Info line
  String name = photos.empty() ? "" : photos[current];
  name = name.substring(name.lastIndexOf('/') + 1);
  char info[96];
  snprintf(info, sizeof(info), "%d / %u   %s", current + 1, (unsigned)photos.size(), name.c_str());
  lcd.setFont(&fonts::FreeSans9pt7b);
  lcd.setTextDatum(top_left);
  lcd.setTextColor(TFT_LIGHTGREY);
  lcd.drawString(info, 40, BAR_Y + 10);
  lcd.setTextDatum(top_right);
  lcd.setTextColor(paused ? TFT_ORANGE : TFT_GREEN);
  lcd.drawString(paused ? "PAUSED" : "PLAYING", SCREEN_W - 40, BAR_Y + 10);

  // Previous  |<
  drawButton(BTN_PREV_X, TFT_WHITE);
  lcd.fillRect(BTN_PREV_X - 18, BTN_Y - 15, 5, 30, TFT_WHITE);
  lcd.fillTriangle(BTN_PREV_X - 12, BTN_Y, BTN_PREV_X + 14, BTN_Y - 15,
                   BTN_PREV_X + 14, BTN_Y + 15, TFT_WHITE);

  // Play / Pause
  drawButton(BTN_PLAY_X, paused ? TFT_GREEN : TFT_ORANGE);
  if (paused) {   // show "Play" triangle
    lcd.fillTriangle(BTN_PLAY_X - 10, BTN_Y - 18, BTN_PLAY_X - 10, BTN_Y + 18,
                     BTN_PLAY_X + 18, BTN_Y, TFT_GREEN);
  } else {        // show "Pause" bars
    lcd.fillRect(BTN_PLAY_X - 14, BTN_Y - 17, 9, 34, TFT_ORANGE);
    lcd.fillRect(BTN_PLAY_X + 5,  BTN_Y - 17, 9, 34, TFT_ORANGE);
  }

  // Next  >|
  drawButton(BTN_NEXT_X, TFT_WHITE);
  lcd.fillTriangle(BTN_NEXT_X - 14, BTN_Y - 15, BTN_NEXT_X - 14, BTN_Y + 15,
                   BTN_NEXT_X + 12, BTN_Y, TFT_WHITE);
  lcd.fillRect(BTN_NEXT_X + 13, BTN_Y - 15, 5, 30, TFT_WHITE);
}

// Redraw the screen: photo + (controls or nothing)
void refreshScreen() {
  frame.pushSprite(0, 0);
  if (controlsVisible) drawControls();
}

// Decode photo #index into the PSRAM buffer, then show it
bool loadPhoto(int index) {
  if (photos.empty()) return false;
  index = (index % (int)photos.size() + (int)photos.size()) % (int)photos.size();
  const char* path = photos[index].c_str();

  String lower = photos[index];
  lower.toLowerCase();

  unsigned long t0 = millis();
  frame.fillScreen(TFT_BLACK);
  bool ok;
  if (lower.endsWith(".png"))
    ok = frame.drawPngFile(SD, path, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 0.0f, 0.0f, datum_t::middle_center);
  else if (lower.endsWith(".bmp"))
    ok = frame.drawBmpFile(SD, path, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 0.0f, 0.0f, datum_t::middle_center);
  else
    ok = frame.drawJpgFile(SD, path, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 0.0f, 0.0f, datum_t::middle_center);

  if (!ok) {
    LOG("Photo %d FAILED to decode: %s (progressive JPEG?)", index + 1, path);
    return false;
  }
  current = index;
  refreshScreen();
  LOG("Photo %d/%u: %s (%lu ms)", current + 1, (unsigned)photos.size(), path, millis() - t0);
  return true;
}

// Move forward/backward, skipping files that fail to decode
void stepPhoto(int dir) {
  for (size_t tries = 0; tries < photos.size(); tries++) {
    if (loadPhoto(current + dir * (int)(tries + 1))) break;
  }
  lastSlide = millis();
}

// ---------------- Touch handling ----------------
bool inButton(int x, int y, int cx) {
  int dx = x - cx, dy = y - BTN_Y;
  return dx * dx + dy * dy <= (BTN_R + 15) * (BTN_R + 15);   // a bit larger hit area
}

void handleTouch() {
  int32_t x, y;
  bool touched = lcd.getTouch(&x, &y);

  if (touched && !wasTouched) {          // new press only
    lastTouch = millis();
    LOG("Touch at (%d, %d)", (int)x, (int)y);

    if (!controlsVisible) {
      controlsVisible = true;            // first touch just shows controls
      drawControls();
      LOG("Controls shown");
    } else if (inButton(x, y, BTN_PLAY_X)) {
      paused = !paused;
      lastSlide = millis();
      LOG("%s", paused ? "PAUSED" : "PLAYING");
      drawControls();
    } else if (inButton(x, y, BTN_NEXT_X)) {
      LOG("Next");
      stepPhoto(+1);
    } else if (inButton(x, y, BTN_PREV_X)) {
      LOG("Previous");
      stepPhoto(-1);
    }
    // touching anywhere else keeps the controls visible for another 5 s
  }
  wasTouched = touched;
}

// ---------------- Setup / loop ----------------
void setup() {
  Serial.begin(115200);
  delay(300);
  LOG("CrowPanel 7.0 Photo Frame starting");
  LOG("PSRAM: %u bytes free", (unsigned)ESP.getFreePsram());

  uint8_t touchAddr = prepareTouch();
  {
    auto cfg = lcd._touch.config();
    cfg.i2c_addr = touchAddr;
    lcd._touch.config(cfg);
  }

  lcd.begin();
  lcd.setBrightness(220);
  showMessage("Photo Frame", "Reading microSD card...");

  frame.setColorDepth(16);
  frame.setPsram(true);
  if (!frame.createSprite(SCREEN_W, SCREEN_H)) {
    LOG("PSRAM buffer FAILED - set Tools > PSRAM to OPI PSRAM");
    showMessage("Not enough memory", "Set Tools > PSRAM: OPI PSRAM");
    while (true) delay(1000);
  }

  if (!initSD()) {
    showMessage("No microSD card", "Insert a FAT32 card and press RESET");
    while (true) delay(1000);
  }
  if (photos.empty()) {
    showMessage("No photos found", "Put .jpg / .png / .bmp files in /photos");
    while (true) delay(1000);
  }

  current = -1;
  stepPhoto(+1);
}

void loop() {
  handleTouch();

  // Auto-hide controls 5 s after the last touch
  if (controlsVisible && millis() - lastTouch >= CONTROLS_MS) {
    controlsVisible = false;
    refreshScreen();
    LOG("Controls hidden");
  }

  // Next photo every 3 s unless paused
  if (!paused && millis() - lastSlide >= SLIDE_MS) {
    stepPhoto(+1);
  }

  delay(10);
}
