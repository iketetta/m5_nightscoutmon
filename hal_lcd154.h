#ifndef _HAL_LCD154_H
#define _HAL_LCD154_H
#if defined(DEVICE_WS_LCD_154) || defined(DEVICE_SP_LCD_154)

// 1.54" 240x240 ESP32-S3 "AI" boards - two near-twins with different pin maps:
//
//  DEVICE_WS_LCD_154  Waveshare ESP32-S3-LCD-1.54 / ESP32-S3-Touch-LCD-1.54 (SKU 33866-33869):
//                     ESP32-S3R8, 16 MB flash, 8 MB octal PSRAM, 1.54" 240x240 ST7789 IPS on
//                     4-wire SPI, CST816 touch (touch SKUs), ES8311 codec + NS4150B amp,
//                     QMI8658 IMU, microSD on SDMMC (4-bit), PLUS/PWR/BOOT buttons, battery
//                     header with a BAT_EN power latch, native USB.
//                     https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.54
//  DEVICE_SP_LCD_154  Spotpear ESP32-S3-LCD-1.54 "MUMA" N16R8 (touch / no-touch, battery /
//                     no-battery variants; sold on AliExpress as "DeepSeek XiaoZhi AI 1.54
//                     inch LCD N16R8"): same chip class and panel, CST816D touch on its own
//                     I2C bus, ES8311 codec, microSD on SDMMC (1-bit), BOOT button only,
//                     power hold on GPIO3. https://spotpear.com/wiki/ESP32-S3-AI-1.54-inch-LCD-Display-TouchScreen-N16R8-muma-DeepSeek.html
//
// Same porting strategy as the Waveshare Touch-LCD-3.5 shim (hal_ws_touchlcd35.h): the
// sketch keeps drawing its unchanged 320x240 landscape UI into an offscreen LGFX_Sprite and
// a background task composes it scaled exactly 0.75x (320x240 -> 240x180, letterboxed with
// 30-pixel black bands top and bottom) into a 240x240 frame pushed whole to the panel at
// 10 Hz. Everything is driven by M5GFX's own LovyanGFX classes (Bus_SPI + Panel_ST7789 +
// Light_PWM + Touch_CST816S) - no extra library.
//
// Buttons: the bottom thirds of the touch surface act as BtnA/B/C exactly as on
// Core2/CoreS3, and the physical buttons are OR-ed in (Waveshare: BOOT = A, PLUS = B,
// PWR = C; Spotpear: BOOT = A). Touch.isEnabled() is always true, so the sketch gives its
// 2-second CONFIG window at boot on the non-touch SKUs as well (press BOOT during it).
//
// Power: no PMIC. Battery level comes from the on-board divider on an ADC pin; power-off
// releases the board's power latch (cuts the battery) and falls back to deep sleep when
// running from USB (BOOT, or PWR on the Waveshare, wakes it up).
//
// SD: both boards wire the microSD to the S3's SDMMC host, not SPI, so the shim mounts
// SD_MMC and aliases the sketch's `SD` object to it (see the #define at the end).

#include <Arduino.h>
#include <SD_MMC.h>                           // before M5GFX: enables its fs::SDMMCFS drawJpgFile() overload
#include <M5GFX.h>                            // lgfx::LGFX_Sprite/LGFX_Device + fonts + Bus_SPI/Light_PWM
#include <lgfx/v1/panel/Panel_ST7789.hpp>
#include <lgfx/v1/touch/Touch_CST816S.hpp>

// ---- Pin maps -------------------------------------------------------------------------
#if defined(DEVICE_WS_LCD_154)
  // docs.waveshare.com/ESP32-S3-Touch-LCD-1.54 + github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54
  #define LCD154_NAME        "WS-LCD154"
  #define LCD154_LCD_CS       21
  #define LCD154_LCD_SCK      38
  #define LCD154_LCD_MOSI     39
  #define LCD154_LCD_DC       45
  #define LCD154_LCD_RST      40
  #define LCD154_LCD_BL       46
  #define LCD154_BL_INVERT    false      // active high
  #define LCD154_SPI_MODE     3
  #define LCD154_TP_I2C_PORT  0          // CST816 shares the Wire bus with codec + IMU
  #define LCD154_TP_SDA       42
  #define LCD154_TP_SCL       41
  #define LCD154_TP_RST       47
  #define LCD154_TP_INT       48
  #define LCD154_I2C_SDA      42         // Wire: ES8311 (0x18), ES7210 (0x40), QMI8658 (0x6B), CST816 (0x15)
  #define LCD154_I2C_SCL      41
  #define LCD154_PA_EN         7         // NS4150B amplifier enable
  #define LCD154_I2S_MCLK      8
  #define LCD154_I2S_BCLK      9
  #define LCD154_I2S_LRCK     10
  #define LCD154_I2S_DOUT     12         // ESP -> codec DSDIN
  #define LCD154_SD_CLK       16
  #define LCD154_SD_CMD       15
  #define LCD154_SD_D0        17
  #define LCD154_SD_D1        18
  #define LCD154_SD_D2        13
  #define LCD154_SD_D3        14
  #define LCD154_SD_1BIT      false
  #define LCD154_BTN_A         0         // BOOT (KEY_MINUS)
  #define LCD154_BTN_B         4         // PLUS
  #define LCD154_BTN_C         5         // PWR
  #define LCD154_PWR_HOLD      2         // BAT_EN: HIGH keeps the battery switched on
  #define LCD154_BAT_ADC       1         // battery / 3
  #define LCD154_BAT_DIV       3.0f
  #define LCD154_CHG_PIN       3         // CHG_STAT, open-drain, LOW while charging
  #define LCD154_CHG_ACTIVE    LOW
  #define LCD154_WAKE_PIN      5         // PWR button wakes from deep sleep
  #define LCD154_BOARD_ID     997
#else
  // Spotpear wiki pin table + xiaozhi-esp32 main/boards/spotpear/sp-esp32-s3-1.54-muma/config.h
  #define LCD154_NAME        "SP-LCD154"
  #define LCD154_LCD_CS        5
  #define LCD154_LCD_SCK       4
  #define LCD154_LCD_MOSI      2
  #define LCD154_LCD_DC       47
  #define LCD154_LCD_RST      38
  #define LCD154_LCD_BL       42
  #define LCD154_BL_INVERT    true       // active LOW
  #define LCD154_SPI_MODE     0
  #define LCD154_TP_I2C_PORT  1          // CST816D on its own bus (Wire1)
  #define LCD154_TP_SDA       11
  #define LCD154_TP_SCL        7
  #define LCD154_TP_RST        6
  #define LCD154_TP_INT       12
  #define LCD154_I2C_SDA      15         // Wire: ES8311 (0x18), QMI8658
  #define LCD154_I2C_SCL      14
  #define LCD154_PA_EN        46
  #define LCD154_I2S_MCLK     16
  #define LCD154_I2S_BCLK      9
  #define LCD154_I2S_LRCK     45
  #define LCD154_I2S_DOUT      8         // ESP -> codec DIN
  #define LCD154_SD_CLK       17
  #define LCD154_SD_CMD       18
  #define LCD154_SD_D0        21
  #define LCD154_SD_D1        -1
  #define LCD154_SD_D2        -1
  #define LCD154_SD_D3        13
  #define LCD154_SD_1BIT      true
  #define LCD154_BTN_A         0         // BOOT
  #define LCD154_BTN_B        -1         // (the PLUS key's GPIO is not documented)
  #define LCD154_BTN_C        -1         // no PWR key: the side switch is the EN line
  #define LCD154_PWR_HOLD      3         // HIGH keeps the board powered from the battery
  #define LCD154_BAT_ADC       1         // ADC1_CH0; the vendor firmware maps raw counts to %
  #define LCD154_BAT_DIV       2.0f      // divider ratio is not documented: 1:2 assumed for the voltage read-out
  #define LCD154_CHG_PIN      41         // HIGH while charging (vendor firmware)
  #define LCD154_CHG_ACTIVE    HIGH
  #define LCD154_WAKE_PIN      0         // BOOT wakes from deep sleep
  #define LCD154_BOARD_ID     996
#endif

#define LCD154_ES8311_ADDR  0x18
#define LCD154_TP_ADDR      0x15

// Panel native size and the sketch's UI size. 240x180 = exactly 0.75 * 320x240.
#define LCD154_PANEL_W     240
#define LCD154_PANEL_H     240
#define LCD154_UI_W        320
#define LCD154_UI_H        240
#define LCD154_UI_ZOOM     0.75f
#define LCD154_UI_TOP      30          // (240 - 180) / 2 letterbox band

#define LCD154_BL_LEDC_CHANNEL 7       // sketch's vibration uses LEDC channel 14 - no clash

// The sketch's UI: any drawing API it uses comes straight from LGFX_Sprite.
// Only rotation, brightness and invert need device-specific handling.
class LCD154_Lcd : public lgfx::LGFX_Sprite {
public:
  // cfg.display_rotation carries M5-panel values 1/3/5/7 ("buttons down/up" x mirror).
  // The UI sprite is landscape-native, so those map to sprite rotations 0/2/4/6.
  void setRotation(uint_fast8_t r) { lgfx::LGFX_Sprite::setRotation(r & ~1u); }
  void setBrightness(uint8_t b);      // backlight PWM via the LGFX device
  void invertDisplay(bool i);         // panel command, forwarded to the device under the gfx mutex
};

class LCD154_Button {
public:
  void setRawState(bool pressed, uint32_t ms);
  bool wasPressed()  { bool e = _edge; _edge = false; return e; }
  bool isPressed()   { return _stable; }
private:
  bool _raw = false, _stable = false, _edge = false;
  uint32_t _lastChange = 0;
  static const uint32_t DEBOUNCE_MS = 20;
};

class LCD154_Touch {
public:
  bool isEnabled() { return true; }   // also on no-touch SKUs: keeps the boot-time CONFIG window
  uint8_t getCount();
};

class LCD154_Speaker {
public:
  void setVolume(uint8_t v) { _volume = v; }
  void tone(uint16_t freq, uint32_t duration_ms);
  bool isPlaying();
  void mute();
private:
  uint8_t _volume = 128;
  friend class LCD154_M5;
};

class LCD154_Power {
public:
  int  getBatteryLevel();      // % from the battery ADC, -1 when no battery is seen (sketch hides the icon)
  int  getBatteryVoltage();    // mV
  bool isCharging();
  void powerOff();             // release the power latch (battery) / deep sleep (USB)
};

struct LCD154_Config {
  bool clear_display = true;
  bool internal_spk  = true;
};

class LCD154_M5 {
public:
  LCD154_Config config() { return LCD154_Config(); }
  void begin(const LCD154_Config &cfg);
  void update();                             // touch + physical buttons -> BtnA/B/C
  int  getBoard() { return LCD154_BOARD_ID; } // sketch only serial-prints this

  LCD154_Lcd  Lcd;
  LCD154_Lcd  &Display = Lcd;
  LCD154_Button BtnA, BtnB, BtnC;
  LCD154_Touch  Touch;
  LCD154_Speaker Speaker;
  LCD154_Power   Power;
};

extern LCD154_M5 M5;

bool halSDBegin();

// The sketch talks to `SD` (the SDFS object from SD.h, SPI). These boards have their card
// on the SDMMC host instead, so route every `SD.xxx()` to the SD_MMC object - same fs::FS
// API (exists/open/remove/cardType/cardSize, drawJpgFile(SD, ...)). SD.h must already have
// been included when this macro appears (M5NSDevice.h does that), or its own
// `extern fs::SDFS SD;` would get renamed.
#define SD SD_MMC

#endif // DEVICE_WS_LCD_154 || DEVICE_SP_LCD_154
#endif // _HAL_LCD154_H
