// Display.cpp — pilote LovyanGFX (ST7796 + XPT2046) connecté à LVGL 8.3.
#include "Display.h"

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <Arduino.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include "board_config.h"
#include "../splash_screen.h"

// --- Périphérique LovyanGFX spécifique à la carte maker.fr V2 ---------------
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796   _panel;
  lgfx::Bus_SPI        _bus;
  lgfx::Light_PWM      _light;
  lgfx::Touch_XPT2046  _touch;

 public:
  LGFX() {
    {  // Bus SPI de l'écran (HSPI)
      auto cfg = _bus.config();
      cfg.spi_host    = TFT_HOST;
      cfg.spi_mode    = 0;
      cfg.freq_write  = TFT_SPI_FREQ;
      cfg.freq_read   = 16000000;
      cfg.spi_3wire   = false;
      cfg.use_lock    = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk    = PIN_TFT_SCLK;
      cfg.pin_mosi    = PIN_TFT_MOSI;
      cfg.pin_miso    = PIN_TFT_MISO;
      cfg.pin_dc      = PIN_TFT_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {  // Panneau ST7796
      auto cfg = _panel.config();
      cfg.pin_cs          = PIN_TFT_CS;
      cfg.pin_rst         = PIN_TFT_RST;
      cfg.pin_busy        = -1;
      cfg.panel_width     = TFT_PANEL_W;
      cfg.panel_height    = TFT_PANEL_H;
      cfg.offset_x        = 0;
      cfg.offset_y        = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable        = true;
      cfg.invert          = false;
      cfg.rgb_order       = false;
      cfg.dlen_16bit      = false;
      cfg.bus_shared      = false;  // bus dédié à l'écran
      _panel.config(cfg);
    }
    {  // Rétroéclairage PWM
      auto cfg = _light.config();
      cfg.pin_bl      = PIN_TFT_BL;
      cfg.invert      = false;
      cfg.freq        = 44100;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    {  // Tactile XPT2046 sur bus VSPI séparé
      auto cfg = _touch.config();
      cfg.x_min      = TOUCH_RAW_XMIN;
      cfg.x_max      = TOUCH_RAW_XMAX;
      cfg.y_min      = TOUCH_RAW_YMIN;
      cfg.y_max      = TOUCH_RAW_YMAX;
      cfg.pin_int    = PIN_TOUCH_IRQ;
      cfg.bus_shared = true;
      cfg.offset_rotation = 0;
      cfg.spi_host   = TOUCH_HOST;
      cfg.freq       = TOUCH_SPI_FREQ;
      cfg.pin_sclk   = PIN_TOUCH_SCLK;
      cfg.pin_mosi   = PIN_TOUCH_MOSI;
      cfg.pin_miso   = PIN_TOUCH_MISO;
      cfg.pin_cs     = PIN_TOUCH_CS;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

static LGFX lcd;

// --- Tampon de rendu LVGL (40 lignes, simple tampon) ------------------------
static constexpr uint32_t BUF_LINES = 40;
static lv_disp_draw_buf_t draw_buf;
static lv_color_t buf1[SCREEN_W * BUF_LINES];

// --- Capture d'écran et appui simulé (maintenance, port série USB) ----------
// Pendant une capture, chaque zone rendue par LVGL est aussi envoyée sur le
// port série : ligne « SHOT x1 y1 x2 y2 », puis les pixels RGB565 en plages
// (1 octet de longueur 1..255, puis la couleur sur 2 octets, poids faible
// d'abord), jusqu'à couvrir la zone. Voir tools/screenshot.py.
static bool     shot_active = false;
static bool     tap_pending = false;
static int16_t  tap_x = 0, tap_y = 0;
static uint32_t tap_until = 0;

static void shot_send_area(const lv_area_t* area, const lv_color_t* px) {
  const uint32_t w = area->x2 - area->x1 + 1;
  const uint32_t h = area->y2 - area->y1 + 1;
  Serial.printf("SHOT %d %d %d %d\n", area->x1, area->y1, area->x2, area->y2);
  const uint16_t* p = reinterpret_cast<const uint16_t*>(px);
  const uint32_t n = w * h;
  uint8_t out[3];
  uint32_t i = 0;
  while (i < n) {
    const uint16_t c = p[i];
    uint32_t run = 1;
    while (i + run < n && run < 255 && p[i + run] == c) ++run;
    out[0] = static_cast<uint8_t>(run);
    out[1] = static_cast<uint8_t>(c & 0xFF);
    out[2] = static_cast<uint8_t>(c >> 8);
    Serial.write(out, 3);
    i += run;
    if ((i & 0x3FF) < run) esp_task_wdt_reset();  // envoi lent à 115200 bauds
  }
  Serial.flush();
}

static void disp_flush(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* px) {
  const uint32_t w = area->x2 - area->x1 + 1;
  const uint32_t h = area->y2 - area->y1 + 1;
  if (shot_active) shot_send_area(area, px);
  lcd.startWrite();
  lcd.setAddrWindow(area->x1, area->y1, w, h);
  lcd.pushPixelsDMA(reinterpret_cast<uint16_t*>(px), w * h);
  lcd.endWrite();
  lv_disp_flush_ready(drv);
}

static void touch_read(lv_indev_drv_t*, lv_indev_data_t* data) {
  uint16_t x = 0, y = 0;
  if (tap_pending) {               // appui simulé (commande série TAP)
    if (millis() < tap_until) {
      data->state   = LV_INDEV_STATE_PRESSED;
      data->point.x = tap_x;
      data->point.y = tap_y;
      return;
    }
    tap_pending = false;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  if (lcd.getTouch(&x, &y)) {
    data->state   = LV_INDEV_STATE_PRESSED;
    data->point.x = x;
    data->point.y = y;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

void display_init() {
  lv_init();

  lcd.init();
  lcd.setRotation(TFT_ROTATION);

  // Splash screen avant LVGL
  lcd.fillScreen(TFT_BLACK);
  display_set_brightness(220);
  lcd.drawPng(splash_screen_png, splash_screen_png_size, 0, 0);
  // LovyanGFX garde son decodeur PNG (~50 Ko, dont un dictionnaire de 32 Ko)
  // pour le reutiliser : le splash est le seul PNG, on le rend tout de suite.
  // Sans cela, il manque cette memoire a LVGL, a la carte SD et aux miniatures.
  lcd.releasePngMemory();
  delay(3000);
  lcd.fillScreen(TFT_BLACK);

  Preferences prefs;
  prefs.begin("display", true);
  uint16_t cal[8];
  bool needs_cal = false;
  if (prefs.getBytes("touch_cal", cal, sizeof(cal)) == sizeof(cal)) {
    lcd.setTouchCalibrate(cal);
    Serial.println("Touch cal: chargee depuis NVS");
  } else {
    needs_cal = true;
  }
  prefs.end();

  lcd.setSwapBytes(true);          // LVGL pousse du RGB565 octet-inversé

  lv_disp_draw_buf_init(&draw_buf, buf1, nullptr, SCREEN_W * BUF_LINES);

  static lv_disp_drv_t disp_drv;
  lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res  = SCREEN_W;
  disp_drv.ver_res  = SCREEN_H;
  disp_drv.flush_cb = disp_flush;
  disp_drv.draw_buf = &draw_buf;
  lv_disp_drv_register(&disp_drv);

  static lv_indev_drv_t indev_drv;
  lv_indev_drv_init(&indev_drv);
  indev_drv.type    = LV_INDEV_TYPE_POINTER;
  indev_drv.read_cb = touch_read;
  lv_indev_drv_register(&indev_drv);

  if (needs_cal) {
    display_calibrate();
  }
}

void display_screenshot() {
  esp_task_wdt_reset();
  shot_active = true;
  lv_obj_invalidate(lv_scr_act());
  lv_refr_now(nullptr);
  shot_active = false;
  Serial.println("SHOT END");
  esp_task_wdt_reset();
}

void display_tap(int16_t x, int16_t y, uint16_t ms) {
  tap_x = x;
  tap_y = y;
  tap_until = millis() + ms;
  tap_pending = true;
}

void display_set_brightness(uint8_t value) {
  lcd.setBrightness(value);
}

void display_calibrate() {
  // La calibration est bloquante (attente des appuis). On suspend le watchdog
  // pour éviter un crash si l'utilisateur met plus de 5 secondes à toucher l'écran.
  esp_task_wdt_delete(NULL);

  uint16_t cal[8];
  lcd.fillScreen(TFT_BLACK);
  lcd.setTextColor(TFT_WHITE);
  lcd.setCursor(10, 10);
  lcd.print("Touchez les coins...");
  lcd.calibrateTouch(cal, TFT_WHITE, TFT_BLACK, 20);
  Serial.print("Touch cal: ");
  for (int i = 0; i < 8; ++i) { Serial.print(cal[i]); Serial.print(' '); }
  Serial.println();

  Preferences prefs;
  prefs.begin("display", false);
  prefs.putBytes("touch_cal", cal, sizeof(cal));
  prefs.end();
  Serial.println("Touch cal: sauvegardee dans NVS");

  lv_obj_invalidate(lv_scr_act());

  // On réactive le watchdog
  esp_task_wdt_add(NULL);
}
