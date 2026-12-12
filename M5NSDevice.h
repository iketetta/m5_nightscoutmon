#ifndef _M5NSDEVICE_H
#define _M5NSDEVICE_H

// Single include point for the device layer. M5Stack boards go through M5Unified
// (auto-detect Basic/Fire/Core2/CoreS3); non-M5 boards (Guition JC3248W535, Waveshare
// ESP32-Touch-LCD-3.5, the 1.54" Waveshare/Spotpear ESP32-S3 boards) get a shim that exposes the
// same `M5` object surface (Lcd/Display/BtnA-C/Touch/Speaker/Power/begin/update),
// so the sketch and the web-config code compile unchanged for every target.

#include <SD.h>          // must precede M5GFX/M5Unified so the fs::FS (SD) image overloads are enabled

#if defined(DEVICE_JC3248W535)
  #include "hal_jc3248w535.h"
#elif defined(DEVICE_WS_TOUCH_LCD_35)
  #include "hal_ws_touchlcd35.h"
#elif defined(DEVICE_WS_LCD_154) || defined(DEVICE_SP_LCD_154)
  #include "hal_lcd154.h"     // Waveshare ESP32-S3-(Touch-)LCD-1.54 / Spotpear ESP32-S3-LCD-1.54 (SDMMC card: aliases SD to SD_MMC)
#else
  #include <M5Unified.h>
  // SD wiring differs per device: M5 boards are handled by the variant's default CS,
  // the shim boards bring their own SPI bus (see their halSDBegin()).
  inline bool halSDBegin() { return SD.begin(); }
#endif

#endif
