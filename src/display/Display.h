// Display.h — initialisation de l'écran (LovyanGFX) et pont vers LVGL.
#pragma once

#include <lvgl.h>

// Initialise le panneau ST7796, le tactile XPT2046 et enregistre les pilotes
// d'affichage et d'entrée LVGL. À appeler une fois après lv_init() interne.
void display_init();

// Règle la luminosité du rétroéclairage (0..255).
void display_set_brightness(uint8_t value);

// Maintenance par le port série USB (voir tools/screenshot.py) :
// envoie l'écran complet sur Serial (zones « SHOT x1 y1 x2 y2 » + pixels RGB565
// compressés en plages, terminé par « SHOT END ») ...
void display_screenshot();
// ... et simule un appui de `ms` millisecondes au point (x, y).
void display_tap(int16_t x, int16_t y, uint16_t ms = 120);

// Lance la calibration tactile interactive de LovyanGFX et imprime les valeurs
// brutes sur le port série (à reporter dans board_config.h si besoin).
void display_calibrate();
