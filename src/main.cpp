// main.cpp — CNC32-TFT app : interface ESP32 pilotant FluidNC (GRBL) en UART.
//
// Boucle : LVGL (tâches + rendu) -> lecture UART FluidNC -> streaming d'un job
// G-code éventuel -> requête d'état périodique -> rafraîchissement de l'UI.
#include <Arduino.h>
#include <lvgl.h>
#include <esp_task_wdt.h>

#include "board_config.h"
#include "display/Display.h"
#include "fluidnc/FluidNC.h"
#include "gcode/GcodeThumb.h"
#include "job/JobRunner.h"
#include "storage/Storage.h"
#include "ui/ui.h"
#include "led/LedControl.h"
#include "nunchuk/NunchukCtrl.h"
#include "memlog.h"

static FluidNC   fluid;
static JobRunner job;
static NunchukCtrl nunchuk;
static uint32_t  lastStatusReq = 0;
static const uint32_t STATUS_PERIOD_MS = 200;  // 5 Hz de rafraîchissement DRO

// Commandes de maintenance sur le port série USB (outil tools/screenshot.py) :
//   SHOT       capture de l'écran (voir display_screenshot)
//   TAP x y    appui simulé au point (x, y)
static void serial_commands() {
  static char line[32];
  static uint8_t len = 0;
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c != '\n' && c != '\r') {
      if (len < sizeof(line) - 1) line[len++] = c;
      continue;
    }
    if (len == 0) continue;
    line[len] = '\0';
    len = 0;
    int x = 0, y = 0;
    if (strcmp(line, "SHOT") == 0) {
      display_screenshot();
    } else if (sscanf(line, "TAP %d %d", &x, &y) == 2) {
      display_tap(x, y);
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println(F("CNC32-TFT app — démarrage"));

  // Watchdog 5s
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t twdt_config = {
      .timeout_ms = 5000,
      .idle_core_mask = (1 << portNUM_PROCESSORS) - 1,
      .trigger_panic = true,
  };
  esp_task_wdt_init(&twdt_config);
#else
  esp_task_wdt_init(5, true);
#endif

  // Carte SD : on initialise la SD en premier pour que
  // la librairie Arduino SPI prenne la main sur le bus VSPI. LovyanGFX
  // (display_init) s'y greffera ensuite en mode partagé (bus_shared = true).
  if (!storage_begin()) {
    Serial.println(F("SD: absente ou non montee"));
  }

  display_init();              // LovyanGFX + LVGL
  fluid.begin(FLUIDNC_SERIAL); // UART + relecture position outil persistée (NVS)
  job.begin(&fluid);           // streaming de jobs
  
  led_init(255);               // Init LED (UI will override brightness from preferences)
  
  ui_init(&fluid, &job);       // rail + 5 écrans
  nunchuk.begin();             // I2C Nunchuk
  mem_log("demarrage");        // memoire libre une fois tout construit
  
  fluid.requestStatus();       // premier rapport au plus tôt
  
  // On active le watchdog de la boucle courante tout à la fin,
  // pour ne pas déclencher de timeout pendant les délais (splash screen) ou la calibration initiale.
  esp_task_wdt_add(NULL);
}

void loop() {
  lv_timer_handler();          // moteur LVGL (rendu + entrées tactiles)
  fluid.update();              // consomme l'UART entrant (état + accusés)
  job.pump();                  // streaming du job en cours (send-response)
  esp_task_wdt_reset();        // Pet the watchdog

  const uint32_t now = millis();
  if (now - lastStatusReq >= STATUS_PERIOD_MS) {
    fluid.requestStatus();
    lastStatusReq = now;
  }

  if (fluid.hasNewStatus()) {
    ui_update(fluid.status());
    led_update_state(fluid.status().state);
  }
  ui_task();                   // progression / temps d'usinage
  led_tick();                  // animation LED
  nunchuk.update(&fluid);      // polling nunchuk
  serial_commands();           // capture d'écran / appui simulé (USB)

  delay(5);
}
