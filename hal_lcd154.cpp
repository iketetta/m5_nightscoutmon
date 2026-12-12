#if defined(DEVICE_WS_LCD_154) || defined(DEVICE_SP_LCD_154)

#include "hal_lcd154.h"

#include <Wire.h>
#include <driver/i2s.h>
#include <driver/gpio.h>
#include <esp_sleep.h>

LCD154_M5 M5;

// ---- Device (LovyanGFX: SPI bus + ST7789 + PWM backlight + CST816 touch) ---------------

class LGFX_LCD154 : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789   _panel;
  lgfx::Bus_SPI        _bus;
  lgfx::Light_PWM      _light;
  lgfx::Touch_CST816S  _touch;
public:
  LGFX_LCD154(void) {
    {
      auto cfg = _bus.config();
      cfg.spi_host    = SPI2_HOST;     // the panel is alone on this bus (SD is on SDMMC)
      cfg.spi_mode    = LCD154_SPI_MODE;
      cfg.freq_write  = 40000000;
      cfg.freq_read   = 16000000;
      cfg.spi_3wire   = true;          // no MISO wired
      cfg.use_lock    = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk    = LCD154_LCD_SCK;
      cfg.pin_mosi    = LCD154_LCD_MOSI;
      cfg.pin_miso    = -1;
      cfg.pin_dc      = LCD154_LCD_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs           = LCD154_LCD_CS;
      cfg.pin_rst          = LCD154_LCD_RST;
      cfg.pin_busy         = -1;
      cfg.memory_width     = 240;      // ST7789 GRAM is 240x320; this glass shows the first 240 rows
      cfg.memory_height    = 320;
      cfg.panel_width      = LCD154_PANEL_W;
      cfg.panel_height     = LCD154_PANEL_H;
      cfg.offset_x         = 0;
      cfg.offset_y         = 0;
      cfg.offset_rotation  = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable         = false;
      cfg.invert           = true;     // IPS glass: both vendors init with invert-colour on
      cfg.rgb_order        = false;    // flip if red/blue are swapped
      cfg.dlen_16bit       = false;
      cfg.bus_shared       = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl      = LCD154_LCD_BL;
      cfg.invert      = LCD154_BL_INVERT;
      cfg.freq        = 5000;
      cfg.pwm_channel = LCD154_BL_LEDC_CHANNEL;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    {
      auto cfg = _touch.config();
      cfg.x_min = 0;  cfg.x_max = LCD154_PANEL_W - 1;
      cfg.y_min = 0;  cfg.y_max = LCD154_PANEL_H - 1;
      cfg.pin_int         = LCD154_TP_INT;
      cfg.pin_rst         = LCD154_TP_RST;
      cfg.bus_shared      = false;     // touch is on I2C, the panel on SPI (see hal_ws_touchlcd35.cpp)
      cfg.offset_rotation = 0;
      cfg.i2c_port = LCD154_TP_I2C_PORT; // LovyanGFX rides on Wire (0) / Wire1 (1) on Arduino-ESP32
      cfg.i2c_addr = LCD154_TP_ADDR;
      cfg.pin_sda  = LCD154_TP_SDA;
      cfg.pin_scl  = LCD154_TP_SCL;
      cfg.freq     = 400000;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

static LGFX_LCD154 s_dev;

// Panel rotation (0..3). The glass is square, so this only decides which edge is "down";
// the sketch's own display_rotation setting flips the UI 180 degrees on top of it.
#define LCD154_PANEL_ROT 0

// ---- Small I2C helpers (ES8311 registers over Wire) -------------------------------------

static bool i2cWrite8(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

static bool i2cRead8(uint8_t addr, uint8_t reg, uint8_t &val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)1) != 1) return false;
  val = Wire.read();
  return true;
}

// ---- Compose: UI sprite (320x240) -> 0.75x letterboxed frame (240x240) -> panel ---------

static lgfx::LGFX_Sprite s_comp;
static SemaphoreHandle_t s_gfxMutex = nullptr;
static volatile bool s_displayReady = false;

static void composeAndPush() {
  // UI sprite centre lands on the frame centre; exact 0.75x maps 320x240 -> 240x180, the
  // 30-pixel bands above and below stay black from the one-time frame clear. The
  // anti-aliased variant averages the source pixels, which keeps small text readable
  // when shrinking (plain pushRotateZoom drops every fourth row/column).
  M5.Lcd.pushRotateZoomWithAA(&s_comp, LCD154_PANEL_W / 2.0f, LCD154_PANEL_H / 2.0f,
                              0.0f, LCD154_UI_ZOOM, LCD154_UI_ZOOM);
  s_comp.pushSprite(&s_dev, 0, 0);
}

static void compositorTask(void *) {
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(100));
    if (!s_displayReady) continue;
    xSemaphoreTake(s_gfxMutex, portMAX_DELAY);
    composeAndPush();
    xSemaphoreGive(s_gfxMutex);
  }
}

void LCD154_Lcd::setBrightness(uint8_t b) { s_dev.setBrightness(b); }

void LCD154_Lcd::invertDisplay(bool i) {
  if (s_gfxMutex) xSemaphoreTake(s_gfxMutex, portMAX_DELAY);
  s_dev.invertDisplay(i);
  if (s_gfxMutex) xSemaphoreGive(s_gfxMutex);
}

// ---- Touch (CST816 via LovyanGFX, in panel coordinates) ---------------------------------

static uint8_t  s_touchCount = 0;
static int16_t  s_touchX = 0, s_touchY = 0;   // in UI (sketch) coordinates

// Panel coords -> current UI coordinates (inverse of the letterbox + zoom + UI rotation).
static void touchToUI(int32_t px, int32_t py, int16_t &ux, int16_t &uy) {
  int32_t x = (int32_t)(px / LCD154_UI_ZOOM);
  int32_t y = (int32_t)((py - LCD154_UI_TOP) / LCD154_UI_ZOOM);
  if (x < 0) x = 0; if (x > LCD154_UI_W - 1) x = LCD154_UI_W - 1;
  if (y < 0) y = 0; if (y > LCD154_UI_H - 1) y = LCD154_UI_H - 1;   // bands count as the nearest row
  uint_fast8_t r = M5.Lcd.getRotation();
  if (r & 2) { x = (LCD154_UI_W - 1) - x; y = (LCD154_UI_H - 1) - y; }   // 180
  if (r & 4) { x = (LCD154_UI_W - 1) - x; }                             // mirrored
  ux = (int16_t)x; uy = (int16_t)y;
}

uint8_t LCD154_Touch::getCount() { return s_touchCount; }

void LCD154_Button::setRawState(bool pressed, uint32_t ms) {
  if (pressed != _raw) { _raw = pressed; _lastChange = ms; }
  if (ms - _lastChange >= DEBOUNCE_MS && _raw != _stable) {
    _stable = _raw;
    if (_stable) _edge = true;
  }
}

// ---- Speaker (ES8311 codec on I2S, tone synth in a background task) ---------------------
//
// Codec setup is the fixed configuration already proven on the Waveshare Touch-LCD-3.5
// (condensed from Espressif's es8311 driver, Apache-2.0): slave mode, I2S format, 16 kHz,
// 32-bit slots, MCLK derived from BCLK (so the MCLK pin stays idle). The NS4150B amplifier
// is enabled only while a tone plays, which also avoids the idle hiss.

#define LCD154_I2S_PORT   I2S_NUM_0
#define LCD154_I2S_RATE   16000
#define LCD154_TONE_CHUNK 160     // 10 ms of frames

static volatile bool     s_spkEnabled = false;
static volatile bool     s_tonePlaying = false;
static volatile uint32_t s_toneFreq = 440;
static volatile uint32_t s_toneEnd = 0;
static volatile uint8_t  s_volume = 128;

static bool es8311Init() {
  uint8_t v;
  if (!i2cRead8(LCD154_ES8311_ADDR, 0xFD, v)) return false;   // chip ID1 (0x83) - presence check
  i2cWrite8(LCD154_ES8311_ADDR, 0x00, 0x1F); delay(20);
  i2cWrite8(LCD154_ES8311_ADDR, 0x00, 0x00);
  i2cWrite8(LCD154_ES8311_ADDR, 0x00, 0x80);
  i2cWrite8(LCD154_ES8311_ADDR, 0x01, 0xBF);                  // all clocks on, MCLK from BCLK
  if (i2cRead8(LCD154_ES8311_ADDR, 0x02, v)) i2cWrite8(LCD154_ES8311_ADDR, 0x02, (v & 0x07) | (0 << 5) | (2 << 3));
  i2cWrite8(LCD154_ES8311_ADDR, 0x03, 0x10);
  i2cWrite8(LCD154_ES8311_ADDR, 0x04, 0x10);
  i2cWrite8(LCD154_ES8311_ADDR, 0x05, 0x00);
  if (i2cRead8(LCD154_ES8311_ADDR, 0x06, v)) i2cWrite8(LCD154_ES8311_ADDR, 0x06, (v & 0xC0) | (4 - 1));
  if (i2cRead8(LCD154_ES8311_ADDR, 0x07, v)) i2cWrite8(LCD154_ES8311_ADDR, 0x07, (v & 0xC0) | 0x00);
  i2cWrite8(LCD154_ES8311_ADDR, 0x08, 0xFF);
  if (i2cRead8(LCD154_ES8311_ADDR, 0x00, v)) i2cWrite8(LCD154_ES8311_ADDR, 0x00, v & 0xBF);
  i2cWrite8(LCD154_ES8311_ADDR, 0x09, 4 << 2);                // I2S, 32-bit
  i2cWrite8(LCD154_ES8311_ADDR, 0x0A, 4 << 2);
  i2cWrite8(LCD154_ES8311_ADDR, 0x0D, 0x01);
  i2cWrite8(LCD154_ES8311_ADDR, 0x0E, 0x02);
  i2cWrite8(LCD154_ES8311_ADDR, 0x12, 0x00);
  i2cWrite8(LCD154_ES8311_ADDR, 0x13, 0x10);
  i2cWrite8(LCD154_ES8311_ADDR, 0x1C, 0x6A);
  i2cWrite8(LCD154_ES8311_ADDR, 0x37, 0x08);
  i2cWrite8(LCD154_ES8311_ADDR, 0x32, 0xCC);                  // DAC volume ~80 %; the sketch scales the samples
  if (i2cRead8(LCD154_ES8311_ADDR, 0x31, v)) i2cWrite8(LCD154_ES8311_ADDR, 0x31, v & ~0x60);   // unmute
  return true;
}

static void speakerTask(void *) {
  float phase = 0.0f;
  int32_t buf[LCD154_TONE_CHUNK * 2];   // stereo, 32-bit slots
  bool paOn = false;
  uint32_t idleSince = 0;
  for (;;) {
    if (s_tonePlaying) {
      if ((int32_t)(millis() - s_toneEnd) >= 0) {
        s_tonePlaying = false;
        i2s_zero_dma_buffer(LCD154_I2S_PORT);
        idleSince = millis();
        continue;
      }
      if (!paOn) { digitalWrite(LCD154_PA_EN, HIGH); paOn = true; }
      float step = 2.0f * PI * (float)s_toneFreq / (float)LCD154_I2S_RATE;
      int32_t amp = (int32_t)s_volume * 128;   // 0..32640 in the int16 domain
      for (int i = 0; i < LCD154_TONE_CHUNK; ++i) {
        int32_t s = (int32_t)(sinf(phase) * amp) << 16;
        buf[2 * i] = s;
        buf[2 * i + 1] = s;
        phase += step;
        if (phase > 2.0f * PI) phase -= 2.0f * PI;
      }
      size_t written = 0;
      i2s_write(LCD154_I2S_PORT, buf, sizeof(buf), &written, portMAX_DELAY);
    } else {
      phase = 0.0f;
      // keep the amplifier on through the short gaps of a tone sequence, then switch off
      if (paOn && millis() - idleSince > 300) { digitalWrite(LCD154_PA_EN, LOW); paOn = false; }
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
}

static void speakerInit() {
  pinMode(LCD154_PA_EN, OUTPUT);
  digitalWrite(LCD154_PA_EN, LOW);
  if (!es8311Init()) {
    Serial.println(LCD154_NAME ": ES8311 codec not found, speaker disabled");
    return;
  }
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = LCD154_I2S_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 4;
  cfg.dma_buf_len = 256;
  cfg.tx_desc_auto_clear = true;
  cfg.use_apll = false;
  if (i2s_driver_install(LCD154_I2S_PORT, &cfg, 0, nullptr) != ESP_OK) {
    Serial.println(LCD154_NAME ": I2S install failed, speaker disabled");
    return;
  }
  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;    // codec takes MCLK from BCLK (reg 0x01 bit 7)
  pins.bck_io_num = LCD154_I2S_BCLK;
  pins.ws_io_num = LCD154_I2S_LRCK;
  pins.data_out_num = LCD154_I2S_DOUT;
  pins.data_in_num = I2S_PIN_NO_CHANGE;
  i2s_set_pin(LCD154_I2S_PORT, &pins);
  i2s_zero_dma_buffer(LCD154_I2S_PORT);
  s_spkEnabled = true;
  xTaskCreatePinnedToCore(speakerTask, "lcd154_spk", 3072, nullptr, 2, nullptr, 1);
}

void LCD154_Speaker::tone(uint16_t freq, uint32_t duration_ms) {
  if (!s_spkEnabled || freq == 0 || duration_ms == 0) return;
  s_volume = _volume;
  s_toneFreq = freq;
  s_toneEnd = millis() + duration_ms;
  s_tonePlaying = true;
}

bool LCD154_Speaker::isPlaying() { return s_tonePlaying; }

void LCD154_Speaker::mute() {
  s_tonePlaying = false;
  if (s_spkEnabled) i2s_zero_dma_buffer(LCD154_I2S_PORT);
}

// ---- Power (battery divider on an ADC pin, power latch GPIO, charger status pin) ---------

static void powerInit() {
  // Hold the power latch first thing: on battery the board only stays on while PWR is
  // held until this pin goes high (Waveshare BAT_EN) / the hold line is driven (Spotpear).
  pinMode(LCD154_PWR_HOLD, OUTPUT);
  digitalWrite(LCD154_PWR_HOLD, HIGH);
  pinMode(LCD154_CHG_PIN, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetPinAttenuation(LCD154_BAT_ADC, ADC_11db);
}

int LCD154_Power::getBatteryVoltage() {
  uint32_t mv = 0;
  for (int i = 0; i < 4; ++i) mv += analogReadMilliVolts(LCD154_BAT_ADC);
  return (int)((mv / 4) * LCD154_BAT_DIV);
}

int LCD154_Power::getBatteryLevel() {
#if defined(DEVICE_SP_LCD_154)
  // Raw-count table from the vendor firmware (xiaozhi power_manager.h, 12-bit, 12 dB).
  static const struct { uint16_t adc; uint8_t level; } levels[] = {
    {1980, 0}, {2081, 20}, {2163, 40}, {2250, 60}, {2340, 80}, {2480, 100} };
  uint32_t raw = 0;
  for (int i = 0; i < 4; ++i) raw += analogRead(LCD154_BAT_ADC);
  raw /= 4;
  if (raw < 1500) return -1;                 // nothing on the divider: no battery fitted
  if (raw < levels[0].adc) return 0;
  if (raw >= levels[5].adc) return 100;
  for (int i = 0; i < 5; ++i)
    if (raw >= levels[i].adc && raw < levels[i + 1].adc)
      return levels[i].level + (int)((raw - levels[i].adc) * (levels[i + 1].level - levels[i].level)
                                     / (levels[i + 1].adc - levels[i].adc));
  return 0;
#else
  int mv = getBatteryVoltage();
  if (mv < 3000) return -1;                  // no battery on the header
  int pct = (mv - 3300) * 100 / (4200 - 3300);   // Li-ion 3.3 V empty .. 4.2 V full
  return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
#endif
}

bool LCD154_Power::isCharging() {
  return digitalRead(LCD154_CHG_PIN) == LCD154_CHG_ACTIVE;
}

void LCD154_Power::powerOff() {
  M5.Speaker.mute();
  s_dev.setBrightness(0);
  if (s_gfxMutex) xSemaphoreTake(s_gfxMutex, portMAX_DELAY);
  s_dev.sleep();
  // The user is still holding the button that triggered this: wait for the release, or
  // the deep-sleep wake-up below would fire at once.
  if (LCD154_BTN_C >= 0) while (digitalRead(LCD154_BTN_C) == LOW) delay(20);
  if (LCD154_BTN_A >= 0) while (digitalRead(LCD154_BTN_A) == LOW) delay(20);
  delay(100);
  // On battery this cuts the power (the hold line is kept low through deep sleep in
  // case the latch is slow); on USB the regulator stays up, so deep-sleep instead and let
  // the wake button restart the firmware.
  digitalWrite(LCD154_PWR_HOLD, LOW);
  gpio_hold_en((gpio_num_t)LCD154_PWR_HOLD);
  gpio_deep_sleep_hold_en();
  delay(500);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)LCD154_WAKE_PIN, 0);
  esp_deep_sleep_start();
}

// ---- SD (SDMMC host) --------------------------------------------------------------------

bool halSDBegin() {
#if LCD154_SD_1BIT
  SD_MMC.setPins(LCD154_SD_CLK, LCD154_SD_CMD, LCD154_SD_D0);
  return SD_MMC.begin("/sdcard", true);
#else
  SD_MMC.setPins(LCD154_SD_CLK, LCD154_SD_CMD, LCD154_SD_D0, LCD154_SD_D1, LCD154_SD_D2, LCD154_SD_D3);
  return SD_MMC.begin("/sdcard", false);
#endif
}

// ---- M5 facade ----------------------------------------------------------------------------

void LCD154_M5::begin(const LCD154_Config &cfg) {
  powerInit();                // before anything slow: keeps the board on when booted from PWR
  Serial.begin(115200);       // M5Unified does this inside M5.begin(); the sketch relies on it

  // Codec (and on the Waveshare also touch + IMU) bus; claim it first - the sketch's
  // later bare Wire.begin() is a no-op on core 2.x once the bus is up.
  Wire.begin(LCD154_I2C_SDA, LCD154_I2C_SCL, 400000);

  if (LCD154_BTN_A >= 0) pinMode(LCD154_BTN_A, INPUT_PULLUP);
  if (LCD154_BTN_B >= 0) pinMode(LCD154_BTN_B, INPUT_PULLUP);
  if (LCD154_BTN_C >= 0) pinMode(LCD154_BTN_C, INPUT_PULLUP);

  if (!s_dev.init()) {
    Serial.println(LCD154_NAME ": panel init FAILED");
  }
  s_dev.setRotation(LCD154_PANEL_ROT);
  s_dev.fillScreen(TFT_BLACK);
  s_dev.setBrightness(255);

  Lcd.setPsram(true);
  Lcd.setColorDepth(16);
  if (!Lcd.createSprite(LCD154_UI_W, LCD154_UI_H)) Serial.println(LCD154_NAME ": UI sprite alloc FAILED");
  Lcd.setPivot(LCD154_UI_W / 2.0f - 0.5f, LCD154_UI_H / 2.0f - 0.5f);
  if (cfg.clear_display) Lcd.fillScreen(TFT_BLACK);

  s_comp.setPsram(true);
  s_comp.setColorDepth(16);
  if (!s_comp.createSprite(LCD154_PANEL_W, LCD154_PANEL_H)) Serial.println(LCD154_NAME ": frame sprite alloc FAILED");
  s_comp.fillScreen(TFT_BLACK);

  s_gfxMutex = xSemaphoreCreateMutex();
  s_displayReady = true;
  xTaskCreatePinnedToCore(compositorTask, "lcd154_disp", 4096, nullptr, 1, nullptr, 1);

  if (cfg.internal_spk) speakerInit();
}

void LCD154_M5::update() {
  // Called from tight loops (web/OTA waits) - keep the I2C traffic to ~100 Hz.
  static uint32_t lastPoll = 0;
  uint32_t now = millis();
  if (now - lastPoll >= 10) {
    lastPoll = now;
    int32_t px, py;
    if (s_dev.getTouch(&px, &py)) {
      touchToUI(px, py, s_touchX, s_touchY);
      s_touchCount = 1;
    } else {
      s_touchCount = 0;
    }
  }

  // Bottom-of-screen thirds -> A/B/C, matching the sketch's on-screen affordances
  // (CONFIG button 0-110, snooze label centre, OFF right) and M5Unified's touch zones;
  // the physical keys are OR-ed in (active low).
  bool touching = s_touchCount > 0;
  bool inBar = touching && s_touchY >= 200;
  bool a = inBar && s_touchX < 110;
  bool b = inBar && s_touchX >= 110 && s_touchX <= 210;
  bool c = inBar && s_touchX > 210;
  if (LCD154_BTN_A >= 0 && digitalRead(LCD154_BTN_A) == LOW) a = true;
  if (LCD154_BTN_B >= 0 && digitalRead(LCD154_BTN_B) == LOW) b = true;
  if (LCD154_BTN_C >= 0 && digitalRead(LCD154_BTN_C) == LOW) c = true;
  M5.BtnA.setRawState(a, now);
  M5.BtnB.setRawState(b, now);
  M5.BtnC.setRawState(c, now);
}

#endif // DEVICE_WS_LCD_154 || DEVICE_SP_LCD_154
