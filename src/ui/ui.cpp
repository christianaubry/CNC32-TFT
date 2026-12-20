// ui.cpp — interface LVGL v3 (480x320). Rail de navigation + 6 ecrans.
//
// Disposition generale :
//   [ rail 62px ][ contenu 418px ]
// Le contenu heberge 8 « pages » empilees (une visible a la fois) :
//   PILOT, ORIG, FILES, DETAIL (sous-page de FILES), JOB, PROBE, SETTINGS,
//   MESURE (sous-page de SETTINGS : mesure du decalage du pointeur laser).
//
// Pointeur laser en croix (option REGL) : pastille LASER sur PILOT / ORIG /
// Mesure, allumage automatique sur ces ecrans (voir laser_task), origine X/Y
// prise a la croix avec compensation du decalage, coches verte / orange.
//
// v3 — refonte du pilotage tactile :
//   * Ecran PILOT epure pour le doigt : croix de jog XY + Z en cibles 60 px,
//     molette de pas agrandie, Homing + Deverrouiller pleine largeur. Les
//     boutons de definition de point ont quitte cet ecran.
//   * Nouvel ecran ORIG « Origines & points » : definition + deplacement de
//     l'origine piece (= point de palpage) et du point de changement d'outil.
//   * REGL : section Broche supprimee (regime fixe) ; carte « Position chgt.
//     outil » deplacee vers ORIG. PALP : section « Vitesse de palpage »
//     supprimee (vitesses fixes).
//
// Le code reste en positionnement absolu (comme la v1) pour un controle fin sur
// un petit ecran tactile resistif (cibles genereuses).
#include <errno.h>
#include "ui.h"

#include <lvgl.h>
#include <Arduino.h>
#include <SD.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "display/Display.h"
#include "memlog.h"
#include "storage/Storage.h"
#include "gcode/GcodeThumb.h"
#include <Preferences.h>
#include "led/LedControl.h"

// --- Reglages -------------------------------------------------------------- //
// Pas de jog : 9 crans, valeur active centree dans la molette.
// (Plus de "CONT" : le deplacement continu est gere par l'appui long.)
static const float STEP_VALUES[4] = {0.01f, 0.1f, 1.0f, 10.0f};
static const char* STEP_LABELS[4] = {"0.01", "0.1", "1", "10"};
static const int   STEP_COUNT     = 4;
static const float JOG_FEED_XY    = 1500.0f;
static const float JOG_FEED_Z     = 500.0f;
// Appui long (>= seuil) -> jog continu : grand deplacement, annule au relachement.
static const uint32_t JOG_LONG_MS      = 1000;     // seuil d'appui long (ms)
static const float    JOG_CONT_DIST_XY = 1000.0f;  // distance "continue" XY
static const float    JOG_CONT_DIST_Z  = 200.0f;   // distance "continue" Z
static const float PROBE_FEED_FAST  = 150.0f;
static const float PROBE_FEED_SLOW  = 30.0f;
// Hauteur de securite (coord. piece) au-dessus de l'origine avant traverse XY.
static const float ORIGIN_SAFE_Z    = 5.0f;
// Pointeur laser : veille apres 3 min sans action (toucher, jog, Nunchuk).
static const uint32_t LASER_IDLE_MS = 3UL * 60UL * 1000UL;
// Croix hors de portee de la fraise : clignotement (demi-periode, ms).
static const uint32_t LASER_BLINK_MS = 250;
// Reglage de l'intensite (REGL) : la croix s'allume pendant le reglage et
// jusqu'a 3 s apres. Ecart minimal entre deux commandes laser (ms).
static const uint32_t LASER_PREVIEW_MS = 3000;
static const uint32_t LASER_CMD_MS     = 100;
// Mesure du decalage laser : pas de la mini-croix de jog.
static const float MES_STEPS[3]  = {0.1f, 1.0f, 10.0f};
static const char* MES_LABELS[3] = {"0.1", "1", "10"};
static char g_currentDir[128]     = "/";     // dossier scanne pour les G-code
static const int   MAX_FILES      = 24;

// --- Palette : mode sombre (graphite) ou clair, accent configurable --------- //
// Le mode est choisi dans REGL, persiste en NVS ("ui" / "light") et applique au
// demarrage, avant la construction des pages : en changer redemarre l'ecran.
// Les couleurs du mode clair sont assombries pour garder un contraste d'au
// moins 4.5:1 sur le blanc des cartes (textes d'etat, d'accent, d'axes).
struct Theme {
  bool     dark;
  uint32_t bg, rail, card, card2, border, line;     // fonds et traits
  uint32_t txt, sub, mute;                          // textes : principal, second, discret
  uint32_t x, y, z;                                 // axes (X rouge, Y vert, Z bleu)
  uint32_t ok, warn, err;                           // etats
  uint32_t okBg, warnBg, errBg, errPress;           // fonds teintes des etats
  uint32_t well;                                    // creux de l'apercu (DETAIL, USIN)
  uint32_t thumbBg, thumbInk;                       // miniatures : fond -> trace
  uint32_t laserOnBg, laserOnBd, laserOnTx, laserNaTx;
  uint32_t knob;                                    // bouton des interrupteurs
  uint32_t accTx;                                   // texte sur un aplat d'accent
  uint8_t  accTint;                                 // part d'accent du fond teinte (/255)
  uint8_t  veilOpa;                                 // voile sous les messages
};
static const Theme THEME_DARK = {
  true,
  0x111113, 0x16161A, 0x1B1B1E, 0x232327, 0x2C2C31, 0x34343A,
  0xF0F0F2, 0xA8A8AE, 0x6E6E73,
  0xFF5A5F, 0x39C77D, 0x5B8DEF,
  0x2ECC71, 0xFFB020, 0xFF5A5F,
  0x16301F, 0x2A2210, 0x301618, 0x4A1C20,
  0x0E0E10,
  0x1E2328, 0xFFEBC8,
  0x3A1416, 0xFF4A4A, 0xFF7070, 0x5E5E64,
  0xF0F0F2,
  0x071018,
  42, LV_OPA_70,
};
static const Theme THEME_LIGHT = {
  false,
  0xF1F1F4, 0xE7E7EC, 0xFFFFFF, 0xF4F4F7, 0xD4D4DB, 0xC4C4CD,
  0x17171B, 0x4E4E56, 0x6E6E78,
  0xC42A31, 0x177A43, 0x2F64CC,
  0x177A43, 0x8F5B00, 0xC42A31,
  0xE3F3E9, 0xFFF1D6, 0xFCE4E5, 0xF6CDD0,
  0xF5F5F8,
  0xEDEFF2, 0x232D3C,
  0xFDE4E4, 0xD93030, 0xC62828, 0x9A9AA3,
  0xFFFFFF,
  0xFFFFFF,
  31, LV_OPA_50,
};
static const Theme* g_th = &THEME_DARK;
static bool g_lightMode = false;    // mode applique depuis le demarrage

#define C_BG      lv_color_hex(g_th->bg)
#define C_RAIL    lv_color_hex(g_th->rail)
#define C_CARD    lv_color_hex(g_th->card)
#define C_CARD2   lv_color_hex(g_th->card2)
#define C_BORDER  lv_color_hex(g_th->border)
#define C_LINE    lv_color_hex(g_th->line)
// Accent runtime (« couleur de reference ») : choisi dans REGL, persiste en NVS,
// applique au boot. C_ACC / C_ACC_BG / C_ACC_TX sont des variables pour pouvoir
// etre recalculees — cf. apply_accent().
static lv_color_t C_ACC;        // accent principal
static lv_color_t C_ACC_BG;     // fond teinte de l'accent
static lv_color_t C_ACC_TX;     // texte lisible sur un aplat d'accent
#define C_TXT     lv_color_hex(g_th->txt)
#define C_MUTE    lv_color_hex(g_th->mute)
#define C_SUB     lv_color_hex(g_th->sub)
#define C_X       lv_color_hex(g_th->x)
#define C_Y       lv_color_hex(g_th->y)
#define C_Z       lv_color_hex(g_th->z)    // axe Z : bleu fixe (convention X rouge / Y vert / Z bleu)
#define C_OK      lv_color_hex(g_th->ok)
#define C_WARN    lv_color_hex(g_th->warn)
#define C_ERR     lv_color_hex(g_th->err)
#define C_OK_BG   lv_color_hex(g_th->okBg)
#define C_WARN_BG lv_color_hex(g_th->warnBg)
#define C_ERR_BG  lv_color_hex(g_th->errBg)
#define C_ERR_PR  lv_color_hex(g_th->errPress)
#define C_WELL    lv_color_hex(g_th->well)
#define C_KNOB    lv_color_hex(g_th->knob)

#define F12 &lv_font_montserrat_12
#define F14 &lv_font_montserrat_14
#define F16 &lv_font_montserrat_16
#define F18 &lv_font_montserrat_18
#define F20 &lv_font_montserrat_20
#define F22 &lv_font_montserrat_22
#define F24 &lv_font_montserrat_24
#define F28 &lv_font_montserrat_28

// --- Pages ------------------------------------------------------------------ //
// PG_MESURE : mesure assistee du decalage laser (sous-page de REGL).
enum Page { PG_PILOT = 0, PG_ORIG, PG_FILES, PG_DETAIL, PG_JOB, PG_PROBE, PG_SETTINGS, PG_MESURE, PG_COUNT };

// --- Etat du module --------------------------------------------------------- //
static FluidNC*   g_fluid = nullptr;
static JobRunner* g_job   = nullptr;
float      g_probeThk = 20.0f;
uint8_t    g_ledBright = 255;
int        g_nunchukSensitivity = 50;

// --- Couleur de reference (accent) ---------------------------------------- //
// Palette proposee dans l'ecran REGL. L'index choisi est persiste en NVS
// ("ui" / "accent_idx") et relu au boot par ui_init(). C_ACC etant utilise a la
// construction de TOUTES les pages, un changement n'est visible qu'apres reboot.
// Chaque accent a sa variante pour le mode clair, plus sombre (texte d'accent
// lisible sur blanc, texte blanc lisible sur l'accent).
struct AccentDef { const char* name; uint32_t hex, light; };
static const AccentDef g_accentPalette[] = {
  { "Bleu",   0x2E90FF, 0x1A64C0 },
  { "Cyan",   0x22C3D6, 0x0A7280 },
  { "Vert",   0x2ECC71, 0x177A43 },
  { "Ambre",  0xFFB020, 0x8F5B00 },
  { "Orange", 0xFF7A1A, 0xB24900 },
  { "Violet", 0x9B7BFF, 0x6A4ED6 },
};
static const uint8_t ACCENT_COUNT = sizeof(g_accentPalette) / sizeof(g_accentPalette[0]);
static const uint8_t ACCENT_DEFAULT = 4;   // 0=Bleu 1=Cyan 2=Vert 3=Ambre 4=Orange 5=Violet
static uint8_t g_accentIdx = ACCENT_DEFAULT;

// Recalcule l'accent et ses derives a partir de l'index choisi.
static void apply_accent(uint8_t idx) {
  if (idx >= ACCENT_COUNT) idx = 0;
  g_accentIdx = idx;
  C_ACC    = lv_color_hex(g_th->dark ? g_accentPalette[idx].hex : g_accentPalette[idx].light);
  // Fond teinte : ~16 % d'accent sur le fond sombre, ~12 % sur le blanc.
  C_ACC_BG = lv_color_mix(C_ACC, g_th->dark ? C_BG : C_CARD, g_th->accTint);
  C_ACC_TX = lv_color_hex(g_th->accTx);
}

static lv_obj_t* g_content;
static lv_obj_t* g_pages[PG_COUNT];
static lv_obj_t* g_railBtn[6];          // PILOT/ORIG/PALP/FICH/USIN/REGL
static const int g_railOfPage[PG_COUNT] = {0, 1, 3, 3, 4, 2, 5, 5};
static Page g_curPage = PG_PILOT;

static uint8_t g_stepIndex = 2;        // 1 mm par defaut
static lv_obj_t* g_stepCenter;         // valeur active (centre de la molette)
static lv_obj_t* g_jogStepLbl;         // lecture du pas au centre de la croix

// Pilotage : DRO
static lv_obj_t* g_lblMach[3];
static lv_obj_t* g_lblPiece[3];
static lv_obj_t* g_lblState;
static lv_obj_t* g_dotState;           // pastille d'etat (voyant, non cliquable)
static lv_obj_t* g_btnHoming;
static lv_obj_t* g_btnUnlock;          // Bouton Homing pour maj de l'icone

// Origines & points
static lv_obj_t* g_origDot;
static lv_obj_t* g_origStatusLbl;
static lv_obj_t* g_origBtnXY;          // « Definir origine (X, Y) » (coche)
static lv_obj_t* g_origBtnAxis[3];     // X / Y / Z (coches)
static lv_obj_t* g_origBtnLaser;       // « Pointeur a l'origine (X, Y) »
static lv_obj_t* g_tcpDot;
static lv_obj_t* g_tcpStatusLbl;
static lv_obj_t* g_tcpBtnSet;          // « Definir ici » (coche)
static lv_obj_t* g_origOverlay;        // Voile grisé quand homing non fait
static uint32_t  g_origMsgUntil = 0;   // message transitoire (refus) dans l'encadre

// Pointeur laser (option REGL, decalage croix -> broche, persistes en NVS "ui")
enum LaserView : uint8_t { LZ_INIT, LZ_HIDDEN, LZ_UNAVAIL, LZ_OFF, LZ_ON };
static bool      g_laserEnabled  = false;  // option « Pointeur laser »
static float     g_laserOfs[2]   = {0, 0}; // decalage X/Y = broche memorisee - position croix
static bool      g_orgByLaser    = false;  // origine X/Y prise a la croix (NVS)
static bool      g_laserManualOff = false; // coupee a la main (pastille)
static bool      g_laserFinalOff  = false; // extinction unique a envoyer apres desactivation
static uint8_t   g_laserPct       = 100;   // intensite de la croix (PWM, %), NVS "laser_pct"
static uint32_t  g_laserPreviewUntil = 0;  // apercu de l'intensite (REGL) jusqu'a cet instant
static uint32_t  g_lastActivityMs = 0;     // derniere action hors tactile (Nunchuk)
static LaserView g_laserView = LZ_INIT;    // etat logique (allumee, eteinte...)
static LaserView g_laserShown = LZ_INIT;   // etat affiche (suit le clignotement)
static uint32_t  g_lastJogMs = 0;          // dernier jog envoye depuis l'ecran
static LaserView g_laserViewAtPress = LZ_INIT; // etat vu au moment de l'appui
static lv_obj_t* g_laserPill[3];           // pastilles LASER : PILOT, ORIG, Mesure
static lv_obj_t* g_laserSub;               // REGL : sous-titre « actif | X .. Y .. »
static lv_obj_t* g_laserPctLbl;            // REGL : valeur de l'intensite « 60 % »

// Dimensions d'usinage (zone utilisable depuis le 0 du homing), NVS "ui".
// X et Y obligatoires, Z en option ; 0 = non renseigne. En coordonnees
// machine : X dans [0, dimX], Y dans [0, dimY], Z dans [-dimZ, 0].
static float     g_workDim[3] = {0, 0, 0};
static lv_obj_t* g_setList;                 // REGL : liste defilante
static lv_obj_t* g_dimBtn[3];               // REGL : boutons X / Y / Z
static lv_obj_t* g_dimSub;                  // REGL : sous-titre (a completer...)

// Mesure assistee du decalage laser
static uint8_t   g_mesStepIdx = 0;          // pas de la mini-croix (0.1 mm)
static lv_obj_t* g_mesStepBtn[3];
static lv_obj_t* g_mesStepLbl;              // pas au centre de la mini-croix
static lv_obj_t* g_mesPosLbl;               // position machine de la broche
static uint8_t   g_mesStep = 0;             // 0 ouverture, 1 broche memorisee, 2 enregistre
static float     g_mesMem[2] = {0, 0};      // position broche memorisee (etape 1)
static float     g_mesSaved[2] = {0, 0};    // decalage enregistre (etape 2)
static bool      g_mesWarnOrigin = false;   // origine prise avec l'ancien decalage
struct MesCard { lv_obj_t* card; lv_obj_t* badge; lv_obj_t* badgeLbl; lv_obj_t* title;
                 lv_obj_t* desc; lv_obj_t* status; lv_obj_t* cap; lv_obj_t* value; };
static MesCard   g_mesCard[2];

// Fichiers / detail
static char      g_selPath[128] = {0};
static lv_obj_t* g_fileList;
static lv_obj_t* g_detailName;
static lv_obj_t* g_detailImg;
static lv_obj_t* g_detailBtnGo;         // « Lancer l'usinage »
static lv_obj_t* g_detailMsg;           // message si conditions non remplies
// Etats de DETAIL : texte precede d'un symbole (coche / triangle / croix).
static lv_obj_t* g_detailHomeIcon;      // « Homing »
static lv_obj_t* g_detailZeroIcon;      // « Zero piece »
static lv_obj_t* g_detailFitIcon;       // « Zone usinage »
static lv_obj_t* g_detailTime;
static lv_obj_t* g_fitPlan;             // mini plan : zone machine + piece
static lv_obj_t* g_fitLine1;            // verdict (couleur de l'etat)
static lv_obj_t* g_fitLine2;            // precision (taille, origine possible...)
// Mini plan, dans le cadre d'apercu de DETAIL (a droite de la miniature).
static const int FIT_PLAN_X = 200, FIT_PLAN_Y = 24, FIT_PLAN_W = 186, FIT_PLAN_H = 78;

// Usinage
static lv_obj_t* g_jobName;
static lv_obj_t* g_jobPct;
static lv_obj_t* g_jobTimes;
static lv_obj_t* g_jobLine;
static lv_obj_t* g_jobBar;
static lv_obj_t* g_jobPosLbl;
static lv_obj_t* g_jobBtnPause;
static lv_obj_t* g_jobImg;
static uint32_t g_jobEstTimeSec = 0;

// Palpage
static lv_obj_t* g_probeThkLbl;
static lv_obj_t* g_probeLastLbl;

// Miniatures : tampons alloues dynamiquement (palette + bitmap 1bpp) + dsc.
struct ThumbBuf { uint8_t* data; lv_img_dsc_t dsc; };
static ThumbBuf g_thumbs[MAX_FILES + 2];   // +2 : apercu detail et usinage
// Lignes dont la miniature n'a pas pu etre chargee : pas de nouvel essai a
// chaque tour de boucle, seulement apres un defilement ou une nouvelle liste.
static uint32_t g_thumbFailMask = 0;
static_assert(MAX_FILES <= 32, "g_thumbFailMask : un bit par ligne");

// ========================================================================== //
//  Helpers de creation
// ========================================================================== //
static lv_obj_t* panel(lv_obj_t* parent, int x, int y, int w, int h,
                       int radius, lv_color_t bg, lv_color_t border) {
  lv_obj_t* o = lv_obj_create(parent);
  if (!o) return nullptr;
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_set_style_radius(o, radius, 0);
  lv_obj_set_style_bg_color(o, bg, 0);
  lv_obj_set_style_border_color(o, border, 0);
  lv_obj_set_style_border_width(o, 1, 0);
  lv_obj_set_style_pad_all(o, 0, 0);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  return o;
}

static lv_obj_t* label(lv_obj_t* parent, const char* txt, int x, int y,
                       const lv_font_t* font, lv_color_t color) {
  lv_obj_t* l = lv_label_create(parent);
  if (!l) return nullptr;
  lv_obj_set_pos(l, x, y);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, color, 0);
  lv_label_set_text(l, txt);
  return l;
}

// Convention (tous les ecrans) : un bouton a toujours la bordure et le texte
// colores, de la meme couleur `fg` (accent en general ; ambre / rouge pour
// Pause / Stop). Pas de bouton gris, sauf quand il est desactive. Vaut aussi
// pour les onglets du rail, la pastille LASER, les cartes d'etapes de la mesure
// et les lignes de la liste FICH. Element choisi / actif : fond teinte
// (C_ACC_BG) et bordure de 2 px, jamais de fond plein.
static lv_obj_t* button(lv_obj_t* parent, const char* txt, int x, int y, int w, int h,
                        const lv_font_t* font, lv_event_cb_t cb, void* user,
                        lv_color_t bg, lv_color_t fg) {
  lv_obj_t* b = lv_btn_create(parent);
  if (!b) return nullptr;
  lv_obj_set_pos(b, x, y);
  lv_obj_set_size(b, w, h);
  lv_obj_set_style_radius(b, 7, 0);
  lv_obj_set_style_bg_color(b, bg, 0);
  lv_obj_set_style_bg_color(b, C_ACC, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(b, 1, 0);
  lv_obj_set_style_border_color(b, fg, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
  lv_obj_t* l = lv_label_create(b);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, fg, 0);
  lv_label_set_text(l, txt);
  lv_obj_center(l);
  return b;
}

// Pool de memoire statique pour eviter la fragmentation du tas (heap) de l'ESP32
#define THUMB_POOL_SIZE 5
static uint8_t* g_thumb_pool[THUMB_POOL_SIZE] = {nullptr};
static bool g_thumb_pool_used[THUMB_POOL_SIZE] = {false};
// Memoire a laisser libre quand on alloue un tampon de miniature : la carte
// SD (4 Ko par fichier ouvert, dossiers), LVGL (memes malloc, LV_MEM_CUSTOM)
// et les popups en ont besoin. Sans elle, la SD ne peut plus ouvrir de dossier.
static const size_t THUMB_HEAP_MARGIN = 16 * 1024;

static uint8_t* alloc_thumb_buffer() {
  const size_t tc_size = gthumb::THUMB_BYTES * sizeof(lv_color_t);
  for (int i = 0; i < THUMB_POOL_SIZE; i++) {
    if (!g_thumb_pool[i]) {
      if (mem_free8() < tc_size + THUMB_HEAP_MARGIN) continue;
      g_thumb_pool[i] = (uint8_t*)malloc(tc_size);
    }
    if (g_thumb_pool[i] && !g_thumb_pool_used[i]) {
      g_thumb_pool_used[i] = true;
      return g_thumb_pool[i];
    }
  }
  return nullptr; // Plus de blocs dispo dans le pool
}

static void free_thumb_buffer(uint8_t* ptr) {
  if (!ptr) return;
  for (int i = 0; i < THUMB_POOL_SIZE; i++) {
    if (g_thumb_pool[i] == ptr) {
      g_thumb_pool_used[i] = false;
      return;
    }
  }
  free(ptr); // Fallback au cas ou
}

static lv_obj_t* make_thumb(lv_obj_t* parent, const char* gpath, int targetPx, int slot, uint32_t* estTimeSec = nullptr, lv_obj_t* existing_img = nullptr) {
  if (slot < 0 || slot >= MAX_FILES + 2) return nullptr;

  const size_t bytes = gthumb::THUMB_BYTES;
  const size_t tc_size = bytes * sizeof(lv_color_t);

  if (g_thumbs[slot].data) {
    free_thumb_buffer(g_thumbs[slot].data);
    g_thumbs[slot].data = nullptr;
  }

  uint8_t* buf = alloc_thumb_buffer();
  if (!buf) {
    Serial.printf("Miniature %s : memoire insuffisante\n", gpath);
    mem_log("miniature");
    return nullptr;
  }

  uint16_t w = gthumb::THUMB_W, h = gthumb::THUMB_H;

  // Le cache 8 bits est lu a la fin du tampon couleur puis etendu sur place,
  // du debut vers la fin : l'octet i est lu avant que l'ecriture du pixel i
  // ne l'atteigne, et aucun tampon intermediaire n'est alloue.
  uint8_t* raw = buf + tc_size - bytes;
  if (!gthumb::load(gpath, raw, bytes, &w, &h, estTimeSec)) {
    free_thumb_buffer(buf); return nullptr;
  }

  // Conversion 8-bit cache -> TRUE_COLOR : degrade du fond de la miniature
  // (val 0) vers la couleur du trace (val 255), selon le mode.
  lv_color_t* cbuf = (lv_color_t*)buf;
  const int r0 = (g_th->thumbBg >> 16) & 0xFF, g0 = (g_th->thumbBg >> 8) & 0xFF, b0 = g_th->thumbBg & 0xFF;
  const int r1 = (g_th->thumbInk >> 16) & 0xFF, g1 = (g_th->thumbInk >> 8) & 0xFF, b1 = g_th->thumbInk & 0xFF;
  for (size_t i = 0; i < bytes; ++i) {
    const int val = raw[i];
    cbuf[i] = lv_color_make((uint8_t)(r0 + ((r1 - r0) * val) / 255),
                            (uint8_t)(g0 + ((g1 - g0) * val) / 255),
                            (uint8_t)(b0 + ((b1 - b0) * val) / 255));
  }

  ThumbBuf& tb = g_thumbs[slot];
  tb.data = buf;
  memset(&tb.dsc, 0, sizeof(tb.dsc));
  tb.dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
  tb.dsc.header.w  = w;
  tb.dsc.header.h  = h;
  tb.dsc.data_size = tc_size;
  tb.dsc.data      = buf;

  lv_obj_t* img = existing_img ? existing_img : lv_img_create(parent);
  if (!img) { free_thumb_buffer(buf); tb.data = nullptr; return nullptr; }
  lv_img_set_src(img, &tb.dsc);

  if (targetPx > 0 && targetPx != w) {
    lv_img_set_zoom(img, (uint16_t)(256 * targetPx / w));
  }
  return img;
}

static void free_thumbs() {
  for (int i = 0; i < MAX_FILES; ++i) {
    if (g_thumbs[i].data) { free_thumb_buffer(g_thumbs[i].data); g_thumbs[i].data = nullptr; }
  }
}

// ========================================================================== //
//  Navigation
// ========================================================================== //
static void refresh_orig();   // fwd
static void laser_task();     // fwd

// Ecrans de positionnement : la croix laser s'y allume toute seule.
static bool laser_page(Page p) { return p == PG_PILOT || p == PG_ORIG || p == PG_MESURE; }

static void show_page(Page p) {
  // Coupure manuelle : valable tant qu'on reste sur les ecrans de positionnement.
  if (!laser_page(p)) g_laserManualOff = false;
  g_curPage = p;

  // Purge de la grande miniature si on quitte la vue détaillée
  if (p != PG_DETAIL && g_detailImg) {
    lv_obj_del(g_detailImg);
    g_detailImg = nullptr;
    if (g_thumbs[MAX_FILES].data) {
      free_thumb_buffer(g_thumbs[MAX_FILES].data);
      g_thumbs[MAX_FILES].data = nullptr;
    }
  }

  for (int i = 0; i < PG_COUNT; ++i) {
    if (i == (int)p) lv_obj_clear_flag(g_pages[i], LV_OBJ_FLAG_HIDDEN);
    else             lv_obj_add_flag(g_pages[i], LV_OBJ_FLAG_HIDDEN);
  }
  int rail = g_railOfPage[p];
  for (int i = 0; i < 6; ++i) {
    // Onglet actif : fond teinte et bordure epaisse ; bordure et texte d'accent
    // pour tous (convention des boutons).
    bool on = (i == rail);
    lv_obj_set_style_bg_color(g_railBtn[i], on ? C_ACC_BG : C_RAIL, 0);
    lv_obj_set_style_border_width(g_railBtn[i], on ? 2 : 1, 0);
  }
  laser_task();   // extinction / allumage immediat au changement d'ecran
}

static void rebuild_file_list();   // fwd
static void open_detail(const char* path);  // fwd
static void fit_compute(const char* path);  // fwd (capacite d'usinage)
static void fit_show_detail();              // fwd
static void fit_launch_request();           // fwd

static void cb_nav(lv_event_t* e) {
  Page p = (Page)(intptr_t)lv_event_get_user_data(e);
  show_page(p); // Affiche la page instantanement pour eviter un gel de l'UI

  if (p == PG_ORIG) {
    refresh_orig();
  } else if (p == PG_FILES) {
    if (g_job && !g_job->isRunning()) {
      storage_refresh();
      if (storage_ready()) {
        rebuild_file_list();  // 1. Construit la liste avec les caches existants
        // lv_refr_now(NULL); // DANGER: Unsafe inside event handler!

        const uint32_t t0 = millis();
        int n = gthumb::scanAndGenerate(g_currentDir);
        Serial.printf("SD: %d miniature(s) generee(s)/nettoyee(s) en %lu ms\n", n, millis() - t0);

        if (n > 0) {
          rebuild_file_list(); // 3. Reconstruit si des modifications ont eu lieu
        }
      } else {
        rebuild_file_list();
      }
    } else {
      rebuild_file_list();
    }
  }
}

// ========================================================================== //
//  Callbacks — Pilotage
// ========================================================================== //
// mes = true : mini-croix de l'ecran Mesure (pas 0.1 / 1 / 10 propres a l'ecran).
struct JogDesc { uint8_t axis; float dir; bool mes; };
static JogDesc g_jog[6]    = {{0, +1, false}, {0, -1, false}, {1, +1, false},
                              {1, -1, false}, {2, +1, false}, {2, -1, false}};
static JogDesc g_jogMes[6] = {{0, +1, true},  {0, -1, true},  {1, +1, true},
                              {1, -1, true},  {2, +1, true},  {2, -1, true}};

// Met a jour l'affichage de la molette de pas (valeur active au centre).
static void update_step() {
  lv_label_set_text(g_stepCenter, STEP_LABELS[g_stepIndex]);
  if (g_jogStepLbl) lv_label_set_text(g_jogStepLbl, STEP_LABELS[g_stepIndex]);
}

static void cb_jog(lv_event_t* e);

static lv_obj_t* jog_button(lv_obj_t* parent, const char* txt, int x, int y, int w, int h,
                            const lv_font_t* font, JogDesc* user, lv_color_t bg, lv_color_t fg) {
  lv_obj_t* b = button(parent, txt, x, y, w, h, font, nullptr, nullptr, bg, fg);
  lv_obj_set_style_border_color(b, C_ACC, 0);          // bord bleu : bouton cliquable
  lv_obj_add_event_cb(b, cb_jog, LV_EVENT_PRESSED, user);
  lv_obj_add_event_cb(b, cb_jog, LV_EVENT_PRESSING, user);   // detection appui long
  lv_obj_add_event_cb(b, cb_jog, LV_EVENT_RELEASED, user);
  lv_obj_add_event_cb(b, cb_jog, LV_EVENT_PRESS_LOST, user);
  return b;
}

// Appui court = un pas incremental ; appui long (>= JOG_LONG_MS) = jog continu.
static JogDesc*  g_jogActive  = nullptr;
static uint32_t  g_jogPressMs = 0;
static bool      g_jogCont    = false;

// Apres homing, FluidNC::jog borne la cible a la zone d'usinage (dimensions de
// REGL, cf. setWorkZone) ; sans homing, le jog reste libre.
static void send_jog(uint8_t axis, float dist, float feed) {
  if (g_fluid->jog(axis, dist, feed)) g_lastJogMs = millis();
}

static void cb_jog(lv_event_t* e) {
  lv_event_code_t code = lv_event_get_code(e);
  JogDesc* d = (JogDesc*)lv_event_get_user_data(e);

  if (g_fluid->status().state != MachineState::Idle &&
      g_fluid->status().state != MachineState::Jog &&
      g_fluid->status().state != MachineState::Alarm) { // Autoriser le Jog en alarme pour dégager une butée
    return;
  }

  if (code == LV_EVENT_PRESSED) {
    g_jogActive  = d;
    g_jogPressMs = millis();
    g_jogCont    = false;
  } else if (code == LV_EVENT_PRESSING) {
    // Appui maintenu : au-dela du seuil, bascule en deplacement continu.
    if (!g_jogCont && g_jogActive == d && (millis() - g_jogPressMs) >= JOG_LONG_MS) {
      g_jogCont  = true;
      float feed = (d->axis == 2) ? JOG_FEED_Z : JOG_FEED_XY;
      float dist = d->dir * ((d->axis == 2) ? JOG_CONT_DIST_Z : JOG_CONT_DIST_XY);
      send_jog(d->axis, dist, feed);
    }
  } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
    if (g_jogCont) {
      g_fluid->jogCancel();                              // fin du deplacement continu
    } else if (g_jogActive == d) {
      // Appui court : un pas incremental.
      float feed = (d->axis == 2) ? JOG_FEED_Z : JOG_FEED_XY;
      float step = d->mes ? MES_STEPS[g_mesStepIdx] : STEP_VALUES[g_stepIndex];
      send_jog(d->axis, d->dir * step, feed);
    }
    g_jogActive = nullptr;
    g_jogCont   = false;
  }
}

static void cb_step_prev(lv_event_t*) { if (g_stepIndex > 0)              { g_stepIndex--; update_step(); } }
static void cb_step_next(lv_event_t*) { if (g_stepIndex < STEP_COUNT - 1) { g_stepIndex++; update_step(); } }
static void cb_homing(lv_event_t*)  { g_fluid->home(); }
static void cb_unlock(lv_event_t*)  { g_fluid->unlock(); }

// ========================================================================== //
//  Callbacks — Origines & points
// ========================================================================== //
// Persistance du pointeur laser (espace NVS "ui").
static void save_laser_prefs() {
  Preferences prefs;
  prefs.begin("ui", false);
  prefs.putBool("laser_en", g_laserEnabled);
  prefs.putFloat("laser_dx", g_laserOfs[0]);
  prefs.putFloat("laser_dy", g_laserOfs[1]);
  prefs.putBool("org_laser", g_orgByLaser);
  prefs.end();
}

static void set_org_by_laser(bool v) {
  if (g_orgByLaser == v) return;
  g_orgByLaser = v;
  save_laser_prefs();
}

// Message transitoire (refus) dans l'encadre d'etat de l'origine piece.
static void orig_flash(const char* msg) {
  if (!g_origStatusLbl) return;
  lv_label_set_text(g_origStatusLbl, msg);
  lv_obj_set_style_text_color(g_origStatusLbl, C_ERR, 0);
  lv_obj_set_style_bg_color(g_origDot, C_ERR, 0);
  g_origMsgUntil = millis() + 3000;
  if (g_origMsgUntil == 0) g_origMsgUntil = 1;
}

// Une position machine X/Y est-elle dans la course de la broche ? Bas de course
// a 0 ; haut de course lu dans FluidNC (ignore tant qu'il n'est pas connu).
static bool spindle_reach_ok(uint8_t axis, float machinePos) {
  if (machinePos < -0.001f) return false;
  if (g_fluid->hasMaxTravel(axis) && machinePos > g_fluid->maxTravel(axis) + 0.001f) return false;
  return true;
}

// Le point vise par la croix (broche + decalage) est-il atteignable par la
// fraise ? Inconnu (donc accepte) tant que le homing n'est pas fait.
static bool laser_target_ok(uint8_t axis) {
  if (!g_fluid->isHomed()) return true;
  return spindle_reach_ok(axis, g_fluid->status().mpos[axis] + g_laserOfs[axis]);
}

// Axes ou la croix vise hors de portee de la fraise : bit 0 = X, bit 1 = Y.
// Toujours 0 si l'option laser est coupee.
static uint8_t laser_out_mask() {
  if (!g_laserEnabled || !g_fluid) return 0;
  uint8_t m = 0;
  if (!laser_target_ok(0)) m |= 1;
  if (!laser_target_ok(1)) m |= 2;
  return m;
}

// X, Y ou Z seul. Avec l'option laser, X et Y se prennent a la croix ; Z
// reste a la pointe de l'outil.
static void cb_zero_axis(lv_event_t* e) {
  uint8_t a = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (a < 2 && g_laserEnabled) {
    if (!laser_target_ok(a)) { orig_flash("hors course"); return; }
    g_fluid->zeroAxis(a, -g_laserOfs[a]);
  } else {
    g_fluid->zeroAxis(a);
  }
  if (a < 2) set_org_by_laser(g_laserEnabled);
  refresh_orig();
}

// Definir origine (X, Y) : sous la croix laser si l'option est active
// (G10 L20 P0 X-dX Y-dY), sinon sous la broche comme avant.
static void cb_zeroall(lv_event_t*) {
  if (g_laserEnabled) {
    if (!laser_target_ok(0) || !laser_target_ok(1)) { orig_flash("hors course"); return; }
    g_fluid->zeroAll(-g_laserOfs[0], -g_laserOfs[1]);
  } else {
    g_fluid->zeroAll();
  }
  set_org_by_laser(g_laserEnabled);
  refresh_orig();
}

// Pointeur a l'origine (X, Y) : remonte Z puis amene la croix sur l'origine
// (la broche se place a -decalage en coordonnees piece).
static void cb_laser_to_origin(lv_event_t*) {
  if (!g_laserEnabled || !g_fluid->isWorkZeroSet()) return;
  float tx = -g_laserOfs[0];
  float ty = -g_laserOfs[1];
  if (g_fluid->isHomed()) {
    const MachineStatus& st = g_fluid->status();
    float wcoX = st.mpos[0] - st.wpos[0];
    float wcoY = st.mpos[1] - st.wpos[1];
    if (!spindle_reach_ok(0, tx + wcoX) || !spindle_reach_ok(1, ty + wcoY)) {
      orig_flash("hors course");
      return;
    }
  }
  char buf[32];
  g_fluid->sendLine("G53 G0 Z0");
  g_fluid->sendLine("G90");
  snprintf(buf, sizeof(buf), "G0 Y%.3f", ty);
  g_fluid->sendLine(buf);
  snprintf(buf, sizeof(buf), "G0 X%.3f", tx);
  g_fluid->sendLine(buf);
}

// Aller a l'origine piece (= point de palpage) : on remonte au-dessus de
// l'origine puis on se place en XY. On NE descend PAS jusqu'a Z0 (le palpeur /
// la matiere s'y trouvent) : on s'arrete a ORIGIN_SAFE_Z au-dessus.
static void cb_goto_origin(lv_event_t*) {
  if (!g_fluid->isWorkZeroSet()) return;             // garde-fou : origine requise
  
  float target_y_wpos = 0.0f;
  float target_x_wpos = 0.0f;

  if (g_fluid->isHomed()) {
    float wco[3];
    for (int i=0; i<3; ++i) wco[i] = g_fluid->status().mpos[i] - g_fluid->status().wpos[i];

    if (target_y_wpos + wco[1] < 0.0f) target_y_wpos = -wco[1];
    if (target_x_wpos + wco[0] < 0.0f) target_x_wpos = -wco[0];
  }

  char buf[32];
  g_fluid->sendLine("G53 G0 Z0");                    // remonte Z au maximum (machine)
  g_fluid->sendLine("G90");                          // coordonnees absolues (WCS)
  snprintf(buf, sizeof(buf), "G0 Y%.3f", target_y_wpos);
  g_fluid->sendLine(buf);                            // se placer sur l'origine en Y
  snprintf(buf, sizeof(buf), "G0 X%.3f", target_x_wpos);
  g_fluid->sendLine(buf);                            // se placer sur l'origine en X
}

// Definir / aller au point de changement d'outil.
static void cb_tcp_set(lv_event_t*)   { g_fluid->setToolChangePos();         refresh_orig(); }
static void cb_tcp_goto(lv_event_t*)  { g_fluid->gotoToolChangePos(JOG_FEED_XY); }

// Couleur d'une coche : 2 = reglee dans la session (vert), 1 = sauvegardee
// mais pas revalidee depuis la mise sous tension (orange), 0 = jamais.
static lv_color_t check_color(uint8_t level) {
  return level >= 2 ? C_OK : (level == 1 ? C_WARN : C_MUTE);
}

// Texte d'un bouton suivi d'une coche coloree (recolor LVGL active).
static void set_check_label(lv_obj_t* btn, const char* base, uint8_t level) {
  if (!btn) return;
  lv_obj_t* l = lv_obj_get_child(btn, 0);
  if (!l) return;
  char b[64];
  if (level >= 2)      snprintf(b, sizeof(b), "%s #%06lX " LV_SYMBOL_OK "#", base, (unsigned long)g_th->ok);
  else if (level == 1) snprintf(b, sizeof(b), "%s #%06lX " LV_SYMBOL_OK "#", base, (unsigned long)g_th->warn);
  else                 snprintf(b, sizeof(b), "%s", base);
  lv_label_set_text(l, b);
}

// Grise / reactive un bouton de l'ecran ORIG (texte C_ACC <-> C_MUTE).
static void set_btn_enabled(lv_obj_t* btn, bool on) {
  if (!btn) return;
  if (on == !lv_obj_has_state(btn, LV_STATE_DISABLED)) return;
  if (on) lv_obj_clear_state(btn, LV_STATE_DISABLED);
  else    lv_obj_add_state(btn, LV_STATE_DISABLED);
  lv_obj_t* l = lv_obj_get_child(btn, 0);
  if (l) lv_obj_set_style_text_color(l, on ? C_ACC : C_MUTE, 0);
}

// Met a jour l'ecran ORIG (etat origine piece + point chgt. outil + coches).
static void refresh_orig() {
  if (!g_origStatusLbl || !g_fluid) return;

  uint8_t c[3];
  for (int i = 0; i < 3; ++i) c[i] = g_fluid->axisCheck(i);
  uint8_t cxy = c[0] < c[1] ? c[0] : c[1];   // la plus faible de X et Y
  const uint8_t out = laser_out_mask();      // croix hors de portee de la fraise

  if (g_origMsgUntil == 0) {
    if (out) {
      lv_label_set_text(g_origStatusLbl, "croix hors course");
      lv_obj_set_style_text_color(g_origStatusLbl, C_WARN, 0);
      lv_obj_set_style_bg_color(g_origDot, C_WARN, 0);
    } else {
      const char* txt = "non definie";
      if (cxy > 0) txt = g_orgByLaser ? "definie au laser" : "definie a la broche";
      lv_label_set_text(g_origStatusLbl, txt);
      lv_obj_set_style_text_color(g_origStatusLbl, C_SUB, 0);
      lv_obj_set_style_bg_color(g_origDot, check_color(cxy), 0);
    }
  }
  set_check_label(g_origBtnXY, "Definir origine (X, Y)", cxy);
  static const char* AX[3] = {"X", "Y", "Z"};
  for (int i = 0; i < 3; ++i) set_check_label(g_origBtnAxis[i], AX[i], c[i]);
  // Prise d'origine interdite sur l'axe ou la croix sort de la portee de la
  // fraise (Z, pris a la pointe de l'outil, n'est pas concerne).
  set_btn_enabled(g_origBtnXY, out == 0);
  set_btn_enabled(g_origBtnAxis[0], (out & 1) == 0);
  set_btn_enabled(g_origBtnAxis[1], (out & 2) == 0);
  if (g_origBtnLaser) {
    if (g_laserEnabled) lv_obj_clear_flag(g_origBtnLaser, LV_OBJ_FLAG_HIDDEN);
    else                lv_obj_add_flag(g_origBtnLaser, LV_OBJ_FLAG_HIDDEN);
  }

  uint8_t ct = g_fluid->toolChangeCheck();
  if (g_fluid->hasToolChangePos()) {
    const float* p = g_fluid->toolChangePos();
    char b[48]; snprintf(b, sizeof(b), "X%.1f Y%.1f Z%.1f", p[0], p[1], p[2]);
    lv_label_set_text(g_tcpStatusLbl, b);
  } else {
    lv_label_set_text(g_tcpStatusLbl, "non defini");
  }
  lv_obj_set_style_bg_color(g_tcpDot, check_color(ct), 0);
  set_check_label(g_tcpBtnSet, "Definir ici", ct);
}

// ========================================================================== //
//  Callbacks — Usinage
// ========================================================================== //
static void cb_feed_minus(lv_event_t*) { g_fluid->feedOverrideAdd(-10); }
static void cb_feed_plus (lv_event_t*) { g_fluid->feedOverrideAdd(+10); }
static void cb_feed_reset(lv_event_t*) { g_fluid->feedOverrideReset(); }
static void cb_job_pause(lv_event_t*) {
  if (!g_job->isActive()) return;
  
  if (g_job->isPaused()) {
    if (g_job->m6State() == JobRunner::M6State::WaitToolChange) {
      // Étape 1 : L'outil a été changé physiquement.
      // Retour au-dessus du dernier palpage Z (coord. machine, Y puis X) pour
      // repalper au même endroit ; à défaut, à l'origine pièce X0 Y0.
      g_fluid->sendLine("G53 G0 Z0");
      if (g_fluid->hasProbeXY()) {
        const float* p = g_fluid->probeXY();
        char b[32];
        snprintf(b, sizeof(b), "G53 G0 Y%.3f", p[1]);
        g_fluid->sendLine(b);
        snprintf(b, sizeof(b), "G53 G0 X%.3f", p[0]);
        g_fluid->sendLine(b);
      } else {
        g_fluid->sendLine("G90 G0 Y0");
        g_fluid->sendLine("G90 G0 X0");
      }
      
      // On bascule dans l'état attente palpage et on affiche l'onglet PALP
      g_job->setM6State(JobRunner::M6State::WaitProbe);
      show_page(PG_PROBE);
      return; // On ne reprend pas l'usinage !
    } 
    else if (g_job->m6State() == JobRunner::M6State::WaitProbe) {
      // Étape 2 : Le palpage a été fait, on reprend vraiment.
      // (Le redémarrage broche est fait dans g_job->resume())
      g_job->resume();
    }
    else {
      g_job->resume();
    }
  } else {
    g_job->pause();
  }
}
static void cb_job_stop(lv_event_t*) {
  g_job->stop();
  show_page(PG_FILES);
  rebuild_file_list();
}

// ========================================================================== //
//  Callbacks — Palpage
// ========================================================================== //
static void save_probe_thk() {
  Preferences prefs;
  prefs.begin("ui", false);
  prefs.putFloat("probe_thk", g_probeThk);
  prefs.end();
}

static void cb_thk_minus(lv_event_t*) {
  g_probeThk -= 0.1f; if (g_probeThk < 0) g_probeThk = 0;
  char b[16]; snprintf(b, sizeof(b), "%.2f", g_probeThk);
  lv_label_set_text(g_probeThkLbl, b);
  save_probe_thk();
}
static void cb_thk_plus(lv_event_t*) {
  g_probeThk += 0.1f;
  char b[16]; snprintf(b, sizeof(b), "%.2f", g_probeThk);
  lv_label_set_text(g_probeThkLbl, b);
  save_probe_thk();
}
static void cb_probe(lv_event_t*) {
  g_fluid->probeZ(g_probeThk, PROBE_FEED_FAST, PROBE_FEED_SLOW);
  char b[32]; snprintf(b, sizeof(b), "Z = %.3f", g_probeThk);
  lv_label_set_text(g_probeLastLbl, b);
  
  if (g_job->m6State() == JobRunner::M6State::WaitProbe) {
    g_job->setProbeRunningForM6(true);
  }
}

// ========================================================================== //
//  Callbacks — Reglages
// ========================================================================== //
static void cb_calibrate(lv_event_t*) { display_calibrate(); }

// ========================================================================== //
//  Pointeur laser en croix
// ========================================================================== //
// Le TFT decide seul (regles de la plus forte a la plus faible) :
//   option desactivee -> jamais (une seule extinction a la desactivation) ;
//   homing pas fait, alarme, porte, homing en cours -> eteinte ;
//   usinage, pause, M6 -> eteinte (extinction juste avant le fichier) ;
//   reglage de l'intensite dans REGL -> allumee (apercu, jusqu'a 3 s apres) ;
//   ecran autre que PILOT / ORIG / Mesure -> eteinte ;
//   aucune action depuis 3 min -> eteinte (toucher, jog, Nunchuk : rallume) ;
//   coupee a la main (pastille) -> eteinte tant qu'on reste sur ces ecrans ;
//   sinon allumee.
// La sortie est en PWM : M67 E0 Q<intensite> allume, M67 E0 Q0 eteint. Ces
// commandes ne partent qu'au repos (Idle), hors job, et seulement quand l'etat
// voulu differe de l'etat envoye (renvoye apres alarme / reset, ou quand
// l'intensite change).
#define LASER_ON_BG  lv_color_hex(g_th->laserOnBg)
#define LASER_ON_BD  lv_color_hex(g_th->laserOnBd)
#define LASER_ON_TX  lv_color_hex(g_th->laserOnTx)
#define LASER_NA_TX  lv_color_hex(g_th->laserNaTx)

static void cb_laser_pill(lv_event_t* e) {
  if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
    // Memorise l'etat affiche AVANT que ce toucher ne reveille la croix.
    g_laserViewAtPress = g_laserView;
    return;
  }
  if (g_laserViewAtPress != LZ_ON && g_laserViewAtPress != LZ_OFF) return;
  g_laserManualOff = (g_laserViewAtPress == LZ_ON);
  laser_task();   // le toucher lui-meme a deja reveille la croix
}

// Pastille LASER (72x28 en haut a droite) : icone croix + texte.
static lv_obj_t* laser_pill(lv_obj_t* parent) {
  lv_obj_t* b = lv_btn_create(parent);
  if (!b) return nullptr;
  lv_obj_set_pos(b, 338, 6);
  lv_obj_set_size(b, 72, 28);
  lv_obj_set_style_radius(b, 6, 0);
  lv_obj_set_style_border_width(b, 1, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  lv_obj_set_style_pad_all(b, 0, 0);
  lv_obj_set_style_pad_column(b, 3, 0);
  lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_add_event_cb(b, cb_laser_pill, LV_EVENT_PRESSED, nullptr);
  lv_obj_add_event_cb(b, cb_laser_pill, LV_EVENT_CLICKED, nullptr);

  // Icone 13x13 : cercle de 7 px + 4 traits (enfant 0 = cercle).
  lv_obj_t* ic = lv_obj_create(b);
  lv_obj_set_size(ic, 13, 13);
  lv_obj_set_style_bg_opa(ic, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ic, 0, 0);
  lv_obj_set_style_pad_all(ic, 0, 0);
  lv_obj_clear_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* ring = lv_obj_create(ic);
  lv_obj_set_pos(ring, 3, 3);
  lv_obj_set_size(ring, 7, 7);
  lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ring, 1, 0);
  lv_obj_set_style_pad_all(ring, 0, 0);
  lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
  static const uint8_t TICK[4][4] = {{6, 0, 1, 2}, {6, 11, 1, 2}, {0, 6, 2, 1}, {11, 6, 2, 1}};
  for (int i = 0; i < 4; ++i) {
    lv_obj_t* t = lv_obj_create(ic);
    lv_obj_set_pos(t, TICK[i][0], TICK[i][1]);
    lv_obj_set_size(t, TICK[i][2], TICK[i][3]);
    lv_obj_set_style_radius(t, 0, 0);
    lv_obj_set_style_border_width(t, 0, 0);
    lv_obj_set_style_pad_all(t, 0, 0);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_CLICKABLE);
  }
  lv_obj_t* l = lv_label_create(b);
  lv_obj_set_style_text_font(l, F12, 0);
  lv_label_set_text(l, "LASER");
  return b;
}

static void laser_style_pill(lv_obj_t* b, LaserView v) {
  if (!b) return;
  if (v == LZ_HIDDEN) { lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN); return; }
  lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
  lv_color_t bg = C_CARD, bd = C_BORDER, tx = LASER_NA_TX;   // indisponible
  if (v == LZ_ON)       { bg = LASER_ON_BG; bd = LASER_ON_BD; tx = LASER_ON_TX; }
  else if (v == LZ_OFF) { bg = C_CARD2;     bd = C_ACC;       tx = C_ACC; }
  lv_obj_set_style_bg_color(b, bg, 0);
  lv_obj_set_style_bg_color(b, bg, LV_STATE_PRESSED);
  lv_obj_set_style_border_color(b, bd, 0);
  // Halo rouge quand la croix est allumee.
  lv_obj_set_style_shadow_width(b, v == LZ_ON ? 6 : 0, 0);
  lv_obj_set_style_shadow_color(b, LASER_ON_BD, 0);
  lv_obj_set_style_shadow_opa(b, 115, 0);
  lv_obj_t* ic = lv_obj_get_child(b, 0);
  if (ic) {
    uint32_t n = lv_obj_get_child_cnt(ic);
    for (uint32_t i = 0; i < n; ++i) {
      lv_obj_t* part = lv_obj_get_child(ic, i);
      if (i == 0) lv_obj_set_style_border_color(part, tx, 0);   // cercle
      else        lv_obj_set_style_bg_color(part, tx, 0);       // traits
    }
  }
  lv_obj_t* l = lv_obj_get_child(b, 1);
  if (l) lv_obj_set_style_text_color(l, tx, 0);
}

static void laser_task() {
  if (!g_fluid || !g_job) return;
  const MachineStatus& st = g_fluid->status();
  const bool idle      = st.state == MachineState::Idle;
  const bool jobActive = g_job->isActive();

  const uint32_t now = millis();
  const uint8_t  out = laser_out_mask();   // croix hors de portee de la fraise
  LaserView view;
  bool phaseOn = true;                     // phase du clignotement
  if (!g_laserEnabled) {
    view = LZ_HIDDEN;
    // Un seul M65 apres la desactivation de l'option, des que possible.
    if (g_laserFinalOff && idle && !jobActive) {
      g_fluid->setLaserOutput(false);
      g_laserFinalOff = false;
    }
  } else {
    const bool ready = g_fluid->isHomed() && !jobActive &&
                       (idle || st.state == MachineState::Jog);
    const bool asleep = lv_disp_get_inactive_time(nullptr) >= LASER_IDLE_MS &&
                        (now - g_lastActivityMs) >= LASER_IDLE_MS;
    // Apercu pendant le reglage de l'intensite dans REGL.
    const bool preview = g_curPage == PG_SETTINGS &&
                         (int32_t)(g_laserPreviewUntil - now) > 0;
    const bool want = ready && (preview ||
                      (laser_page(g_curPage) && !asleep && !g_laserManualOff));
    view = !ready ? LZ_UNAVAIL : (want ? LZ_ON : LZ_OFF);
    // Croix sur un point que la fraise ne peut pas atteindre : elle clignote
    // (PILOT et ORIG ; pas pendant la mesure du decalage ni l'apercu).
    const bool blink = want && !preview && out != 0 && g_curPage != PG_MESURE;
    if (blink) phaseOn = ((now / LASER_BLINK_MS) & 1u) == 0;
    const bool outOn = want && phaseOn;
    // G-code refuse en alarme et pendant un jog : commande seulement au repos,
    // et pas juste apres l'envoi d'un jog (l'etat Idle affiche peut dater).
    // Ecart minimal entre deux commandes : le curseur d'intensite en envoie
    // une par valeur sinon.
    static uint32_t lastCmdMs = 0;
    const bool jogBusy = (now - g_lastActivityMs) < 300 || (now - g_lastJogMs) < 300;
    if (idle && !jobActive && !jogBusy && (now - lastCmdMs) >= LASER_CMD_MS &&
        !g_fluid->laserOutputIs(outOn)) {
      g_fluid->setLaserOutput(outOn);
      lastCmdMs = now;
    }
  }

  // Etat logique (pour l'appui sur la pastille) et etat affiche (clignotant).
  g_laserView = view;
  const LaserView shown = (view == LZ_ON && !phaseOn) ? LZ_OFF : view;
  if (shown != g_laserShown) {
    g_laserShown = shown;
    for (int i = 0; i < 3; ++i) laser_style_pill(g_laserPill[i], shown);
  }

  // Entree / sortie de la zone hors de portee : grise ou reactive les boutons.
  static uint8_t lastOut = 0xFF;
  if (out != lastOut) {
    lastOut = out;
    refresh_orig();
  }
}

void ui_notify_activity() { g_lastActivityMs = millis(); }

// REGL : sous-titre « actif | X -50.00 Y +2.50 ».
static void refresh_laser_sub() {
  if (!g_laserSub) return;
  char b[64];
  if (g_laserEnabled)
    snprintf(b, sizeof(b), "#%06lX actif#  |  X %+.2f  Y %+.2f", (unsigned long)g_th->ok,
             g_laserOfs[0], g_laserOfs[1]);
  else
    snprintf(b, sizeof(b), "inactif  |  X %+.2f  Y %+.2f", g_laserOfs[0], g_laserOfs[1]);
  lv_label_set_text(g_laserSub, b);
}

static void cb_laser_switch(lv_event_t* e) {
  lv_obj_t* sw = lv_event_get_target(e);
  bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
  if (on == g_laserEnabled) return;
  g_laserEnabled  = on;
  g_laserFinalOff = !on;
  save_laser_prefs();
  refresh_laser_sub();
  laser_task();
}

// Curseur d'intensite (pas de 5 %) : la croix s'allume a la valeur choisie
// pendant le reglage (si le homing est fait), valeur enregistree au lacher.
static void cb_laser_power(lv_event_t* e) {
  lv_obj_t* s = lv_event_get_target(e);
  const uint8_t pct = (uint8_t)(lv_slider_get_value(s) * 5);
  g_laserPreviewUntil = millis() + LASER_PREVIEW_MS;
  if (pct != g_laserPct) {
    g_laserPct = pct;
    g_fluid->setLaserPower(pct);
    if (g_laserPctLbl) lv_label_set_text_fmt(g_laserPctLbl, "%u %%", (unsigned)pct);
  }
  if (lv_event_get_code(e) == LV_EVENT_RELEASED) {
    Preferences prefs;
    prefs.begin("ui", false);
    prefs.putUChar("laser_pct", g_laserPct);
    prefs.end();
  }
  laser_task();
}

// --- Mesure assistee du decalage ------------------------------------------- //
static void refresh_mesure_steps() {
  for (int i = 0; i < 3; ++i) {
    lv_obj_t* b = g_mesStepBtn[i];
    if (!b) continue;
    // Bordure et texte d'accent pour tous ; pas choisi : fond teinte et
    // bordure epaisse (comme l'onglet actif du rail).
    bool on = (i == g_mesStepIdx);
    lv_obj_set_style_bg_color(b, on ? C_ACC_BG : C_CARD2, 0);
    lv_obj_set_style_border_width(b, on ? 2 : 1, 0);
    lv_obj_set_style_border_color(b, C_ACC, 0);
    lv_obj_t* l = lv_obj_get_child(b, 0);
    if (l) lv_obj_set_style_text_color(l, C_ACC, 0);
  }
  if (g_mesStepLbl) lv_label_set_text(g_mesStepLbl, MES_LABELS[g_mesStepIdx]);
}

static void mes_badge(const MesCard& c, bool done, const char* num, lv_color_t bg, lv_color_t fg) {
  lv_obj_set_style_bg_color(c.badge, done ? C_OK : bg, 0);
  lv_obj_set_style_text_color(c.badgeLbl, done ? C_ACC_TX : fg, 0);
  lv_label_set_text(c.badgeLbl, done ? LV_SYMBOL_OK : num);
}

// Etat d'une carte d'etape : 0 = desactivee (grise), 1 = a faire (fond teinte,
// bordure epaisse), 2 = faite (touchable pour refaire). Hors desactivee, bordure
// et titre d'accent (convention des boutons).
static void mes_card_style(const MesCard& c, int state) {
  lv_color_t bg = state == 1 ? C_ACC_BG : (state == 2 ? C_CARD2 : C_RAIL);
  lv_obj_set_style_bg_color(c.card, bg, 0);
  lv_obj_set_style_bg_color(c.card, bg, LV_STATE_PRESSED);
  lv_obj_set_style_border_color(c.card, state ? C_ACC : C_BORDER, 0);
  lv_obj_set_style_border_width(c.card, state == 1 ? 2 : 1, 0);
  lv_obj_set_style_text_color(c.title, state ? C_ACC : C_MUTE, 0);
}

// Met a jour les deux cartes d'etapes (et la valeur en direct a l'etape 1).
static void refresh_mesure() {
  MesCard& c1 = g_mesCard[0];
  MesCard& c2 = g_mesCard[1];
  if (!c1.card || !c2.card || !g_fluid) return;
  char b[48];

  // Carte 1 : fraise sur le repere
  mes_card_style(c1, g_mesStep == 0 ? 1 : 2);
  mes_badge(c1, g_mesStep >= 1, "1", C_ACC, C_ACC_TX);
  if (g_mesStep == 0) {
    lv_label_set_text(c1.status, "Toucher pour enregistrer");
    lv_obj_set_style_text_color(c1.status, C_ACC, 0);
  } else {
    snprintf(b, sizeof(b), "Memorise X%.2f Y%.2f", g_mesMem[0], g_mesMem[1]);
    lv_label_set_text(c1.status, b);
    lv_obj_set_style_text_color(c1.status, C_OK, 0);
  }

  // Carte 2 : croix sur la marque (grisee tant que l'etape 1 n'est pas faite)
  mes_card_style(c2, g_mesStep);   // 0 desactivee, 1 a faire, 2 faite
  mes_badge(c2, g_mesStep == 2, "2",
            g_mesStep == 1 ? C_ACC : C_BORDER, g_mesStep == 1 ? C_ACC_TX : C_MUTE);
  lv_color_t tc = g_mesStep == 0 ? C_MUTE : C_TXT;
  lv_color_t dc = g_mesStep == 0 ? C_MUTE : C_SUB;
  lv_obj_set_style_text_color(c2.desc,  dc, 0);
  lv_obj_set_style_text_color(c2.cap,   dc, 0);
  lv_obj_set_style_text_color(c2.value, tc, 0);
  if (g_mesStep == 0) {
    lv_label_set_text(c2.value, "X --  Y --");
    lv_label_set_text(c2.status, "Faire d'abord l'etape 1");
    lv_obj_set_style_text_color(c2.status, C_MUTE, 0);
  } else if (g_mesStep == 1) {
    // Decalage en direct : memorise - actuel.
    const MachineStatus& st = g_fluid->status();
    snprintf(b, sizeof(b), "X %+.2f  Y %+.2f", g_mesMem[0] - st.mpos[0], g_mesMem[1] - st.mpos[1]);
    lv_label_set_text(c2.value, b);
    lv_label_set_text(c2.status, "Toucher pour enregistrer");
    lv_obj_set_style_text_color(c2.status, C_ACC, 0);
  } else {
    snprintf(b, sizeof(b), "X %+.2f  Y %+.2f", g_mesSaved[0], g_mesSaved[1]);
    lv_label_set_text(c2.value, b);
    if (g_mesWarnOrigin) {
      lv_label_set_text(c2.status, "Origine a redefinir (ORIG)");
      lv_obj_set_style_text_color(c2.status, C_WARN, 0);
    } else {
      snprintf(b, sizeof(b), "Enregistre X%+.2f Y%+.2f", g_mesSaved[0], g_mesSaved[1]);
      lv_label_set_text(c2.status, b);
      lv_obj_set_style_text_color(c2.status, C_OK, 0);
    }
  }
}

// Etape 1 : memorise la position machine de la broche (fraise sur la marque).
// Toucher de nouveau recommence la mesure.
static void cb_mes_tap1(lv_event_t*) {
  g_mesMem[0] = g_fluid->status().mpos[0];
  g_mesMem[1] = g_fluid->status().mpos[1];
  g_mesStep = 1;
  g_mesWarnOrigin = false;
  refresh_mesure();
}

// Etape 2 : croix sur la marque -> decalage = memorise - actuel, enregistre.
static void cb_mes_tap2(lv_event_t*) {
  if (g_mesStep != 1) return;
  const MachineStatus& st = g_fluid->status();
  g_laserOfs[0] = g_mesMem[0] - st.mpos[0];
  g_laserOfs[1] = g_mesMem[1] - st.mpos[1];
  g_mesSaved[0] = g_laserOfs[0];
  g_mesSaved[1] = g_laserOfs[1];
  // L'origine deja prise a la croix l'a ete avec l'ancien decalage.
  g_mesWarnOrigin = g_orgByLaser && g_fluid->isWorkZeroSet();
  save_laser_prefs();
  g_mesStep = 2;
  refresh_mesure();
  refresh_laser_sub();
}

static void cb_mes_step(lv_event_t* e) {
  g_mesStepIdx = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  refresh_mesure_steps();
}

static void cb_mes_back(lv_event_t*) { show_page(PG_SETTINGS); }

// REGL › « Regler > » : ouvre la mesure, etape 1 en surbrillance.
static void cb_laser_regler(lv_event_t*) {
  g_mesStep = 0;
  g_mesWarnOrigin = false;
  refresh_mesure();
  show_page(PG_MESURE);
}

// ========================================================================== //
//  Callbacks — Fichiers / detail
// ========================================================================== //
static void cb_file_row(lv_event_t* e) {
  const char* path = (const char*)lv_event_get_user_data(e);
  
  if (strcmp(path, "..") == 0) {
    char* lastSlash = strrchr(g_currentDir, '/');
    if (lastSlash != nullptr && lastSlash != g_currentDir) {
      *lastSlash = '\0';
    } else {
      strcpy(g_currentDir, "/");
    }
    rebuild_file_list();
    return;
  }
  
  File f = SD.open(path);
  if (!f) return;
  bool isDir = f.isDirectory();
  f.close();
  
  if (isDir) {
    snprintf(g_currentDir, sizeof(g_currentDir), "%s", path);
    
    // Générer les miniatures pour le nouveau dossier avant de rafraîchir
    if (gthumb::scanAndGenerate(g_currentDir) > 0) {
       // On pourrait forcer un log ici, mais pas indispensable
    }
    rebuild_file_list();
  } else {
    open_detail(path);
  }
}
static void cb_detail_back(lv_event_t*) { show_page(PG_FILES); }
// « Lancer l'usinage » : verifie d'abord que la piece tient dans la zone
// d'usinage (popup d'avertissement sinon), puis lance via do_launch().
static void cb_detail_go(lv_event_t*) { fit_launch_request(); }

static void do_launch() {
  if (!(g_fluid->isHomed() && g_fluid->isWorkZeroSet())) return;  // garde-fou

  // Si on n'est pas à l'origine en X ou Y, on y va (Z safe, puis Y, puis X)
  float wx = g_fluid->status().wpos[0];
  float wy = g_fluid->status().wpos[1];
  if (fabs(wx) > 0.01f || fabs(wy) > 0.01f) {
    g_fluid->sendLine("G53 G0 Z0");
    g_fluid->sendLine("G90");
    g_fluid->sendLine("G0 Y0");
    g_fluid->sendLine("G0 X0");
  }

  // Pointeur laser : l'extinction (M67 E0 Q0) part juste avant le fichier, la
  // croix reste eteinte pendant tout le job.
  const char* pre = g_laserEnabled ? FluidNC::laserOffCommand() : nullptr;
  if (g_job->start(g_selPath, pre)) {
    if (pre) g_fluid->noteLaserOff();
    lv_label_set_text(g_jobName, g_job->name());
    
    // Affiche le trace sur l'ecran d'usinage
    lv_obj_t* prev = (lv_obj_t*)lv_obj_get_user_data(g_pages[PG_JOB]);
    if (g_jobImg) { lv_obj_del(g_jobImg); g_jobImg = nullptr; }
    uint32_t estTimeSec = 0;
    g_jobImg = make_thumb(prev, g_selPath, 120, MAX_FILES + 1, &estTimeSec);
    if (g_jobImg) lv_obj_align(g_jobImg, LV_ALIGN_CENTER, 0, 8);

    g_jobEstTimeSec = estTimeSec;
    
    char el[8] = "00:00", re[8] = "--:--";
    if (estTimeSec > 0) {
      uint32_t s = estTimeSec;
      snprintf(re, sizeof(re), "%02lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    }
    char t[40]; snprintf(t, sizeof(t), "ecoule %s\nrestant %s", el, re);
    lv_label_set_text(g_jobTimes, t);

    show_page(PG_JOB);
  }
}

// ========================================================================== //
//  Construction du rail
// ========================================================================== //
static const char* RAIL_TXT[6] = {"PILOT", "ORIG", "PALP", "FICH", "USIN", "REGL"};
static const Page  RAIL_PG[6]  = {PG_PILOT, PG_ORIG, PG_PROBE, PG_FILES, PG_JOB, PG_SETTINGS};

static void build_rail(lv_obj_t* scr) {
  lv_obj_t* rail = panel(scr, 0, 0, 62, 320, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_width(rail, 0, 0);
  lv_obj_set_style_border_side(rail, LV_BORDER_SIDE_RIGHT, 0);
  lv_obj_set_style_border_width(rail, 1, 0);

  // Marque « CNC-32 »
  lv_obj_t* brand = panel(rail, 7, 8, 48, 22, 6, C_ACC_BG, C_ACC_BG);
  lv_obj_set_style_border_width(brand, 0, 0);
  lv_obj_t* bl = label(brand, "CNC-32", 0, 0, F12, C_ACC);
  lv_obj_center(bl);

  // 6 boutons compactes (pitch 46) pour tenir dans 320 px de haut.
  for (int i = 0; i < 6; ++i) {
    lv_obj_t* b = lv_btn_create(rail);
    lv_obj_set_pos(b, 3, 38 + i * 46);
    lv_obj_set_size(b, 56, 42);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_bg_color(b, C_RAIL, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, C_ACC, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb_nav, LV_EVENT_CLICKED, (void*)(intptr_t)RAIL_PG[i]);
    lv_obj_t* l = label(b, RAIL_TXT[i], 0, 0, F14, C_ACC);
    lv_obj_center(l);
    g_railBtn[i] = b;
  }
}

// ========================================================================== //
//  Ecran Pilotage
// ========================================================================== //
static void build_pilot(lv_obj_t* parent) {
  // --- Barre d'etat ---------------------------------------------------------
  // Voyant d'etat (pastille de couleur + texte) - NON cliquable (bord neutre).
  lv_obj_t* badge = panel(parent, 8, 6, 104, 28, 6, C_CARD, C_BORDER);
  g_dotState = lv_obj_create(badge);
  lv_obj_set_size(g_dotState, 9, 9);
  lv_obj_set_pos(g_dotState, 11, 9);
  lv_obj_set_style_radius(g_dotState, 5, 0);
  lv_obj_set_style_bg_color(g_dotState, C_ACC, 0);
  lv_obj_set_style_border_width(g_dotState, 0, 0);
  lv_obj_clear_flag(g_dotState, LV_OBJ_FLAG_SCROLLABLE);
  g_lblState = label(badge, "----", 28, 5, F14, C_TXT);

  // Legende M (machine) / P (piece)
  label(parent, "M",       190, 4,  F12, C_TXT);
  label(parent, "machine", 206, 4,  F12, C_MUTE);
  label(parent, "P",       190, 18, F12, C_ACC);
  label(parent, "piece",   206, 18, F12, C_MUTE);

  // Pastille LASER (masquee si l'option est coupee)
  g_laserPill[0] = laser_pill(parent);

  // --- DRO compact : X / Y / Z sur une seule ligne --------------------------
  // M = position machine (gros, blanc) ; P = position piece (petit, bleu).
  lv_obj_t* dro = panel(parent, 8, 40, 402, 74, 8, C_CARD, C_BORDER);
  const lv_color_t aco[3] = {C_X, C_Y, C_Z};
  const char* an[3] = {"X", "Y", "Z"};
  for (int i = 0; i < 3; ++i) {
    int cx = i * 134;
    if (i > 0) {                          // separateur de colonne
      lv_obj_t* sep = lv_obj_create(dro);
      lv_obj_set_size(sep, 1, 56);
      lv_obj_set_pos(sep, cx, 9);
      lv_obj_set_style_bg_color(sep, C_BORDER, 0);
      lv_obj_set_style_border_width(sep, 0, 0);
      lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_t* ab = panel(dro, cx + 6, 16, 26, 42, 6, C_CARD2, C_CARD2);
    lv_obj_set_style_border_width(ab, 0, 0);
    lv_obj_t* al = label(ab, an[i], 0, 0, F24, aco[i]); lv_obj_center(al);

    label(dro, "M", cx + 36, 14, F12, C_MUTE);
    g_lblMach[i] = lv_label_create(dro);
    lv_obj_set_size(g_lblMach[i], 78, 22);
    lv_obj_set_pos(g_lblMach[i], cx + 48, 12);
    lv_obj_set_style_text_font(g_lblMach[i], F18, 0);
    lv_obj_set_style_text_color(g_lblMach[i], C_TXT, 0);
    lv_obj_set_style_text_align(g_lblMach[i], LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(g_lblMach[i], "0.00");

    label(dro, "P", cx + 36, 40, F12, C_ACC);
    g_lblPiece[i] = lv_label_create(dro);
    lv_obj_set_size(g_lblPiece[i], 78, 18);
    lv_obj_set_pos(g_lblPiece[i], cx + 48, 40);
    lv_obj_set_style_text_font(g_lblPiece[i], F14, 0);
    lv_obj_set_style_text_color(g_lblPiece[i], C_SUB, 0);
    lv_obj_set_style_text_align(g_lblPiece[i], LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(g_lblPiece[i], "?.??");
  }

  // --- Croix de jog XY (cibles tactiles 60 px) ------------------------------
  jog_button(parent, "Y+",  72, 120, 60, 60, F28, &g_jog[2], C_CARD2, C_ACC);
  jog_button(parent, "X-",   6, 186, 60, 60, F28, &g_jog[1], C_CARD2, C_ACC);
  jog_button(parent, "X+", 138, 186, 60, 60, F28, &g_jog[0], C_CARD2, C_ACC);
  jog_button(parent, "Y-",  72, 252, 60, 60, F28, &g_jog[3], C_CARD2, C_ACC);

  // Centre : lecture du pas actif (NON cliquable)
  lv_obj_t* ctr = panel(parent, 72, 186, 60, 60, 8, C_RAIL, C_BORDER);
  g_jogStepLbl = label(ctr, STEP_LABELS[g_stepIndex], 0, 0, F24, C_ACC);
  lv_obj_align(g_jogStepLbl, LV_ALIGN_CENTER, 0, -6);
  lv_obj_t* mmL = label(ctr, "mm", 0, 0, F12, C_MUTE);
  lv_obj_align(mmL, LV_ALIGN_CENTER, 0, 12);

  // --- Jog Z (cibles hautes) ------------------------------------------------
  jog_button(parent, "Z+", 204, 120, 60, 93, F28, &g_jog[4], C_CARD2, C_ACC);
  jog_button(parent, "Z-", 204, 219, 60, 93, F28, &g_jog[5], C_CARD2, C_ACC);

  // --- Molette de pas (valeur active centree) - fleches cliquables ----------
  lv_obj_t* sc = panel(parent, 276, 120, 136, 70, 8, C_RAIL, C_LINE);
  label(sc, "PAS DE JOG (mm)", 8, 6, F12, C_MUTE);

  lv_obj_t* lz = lv_btn_create(sc);
  lv_obj_set_pos(lz, 8, 28); lv_obj_set_size(lz, 34, 34);
  lv_obj_set_style_radius(lz, 6, 0);
  lv_obj_set_style_bg_color(lz, C_CARD2, 0);
  lv_obj_set_style_bg_color(lz, C_ACC, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(lz, 1, 0);
  lv_obj_set_style_border_color(lz, C_ACC, 0);
  lv_obj_set_style_shadow_width(lz, 0, 0);
  lv_obj_add_event_cb(lz, cb_step_prev, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* lzl = label(lz, "<", 0, 0, F20, C_ACC); lv_obj_center(lzl);

  lv_obj_t* cz = panel(sc, 47, 28, 42, 34, 6, C_ACC, C_ACC);
  lv_obj_set_style_border_width(cz, 0, 0);
  g_stepCenter = label(cz, STEP_LABELS[g_stepIndex], 0, 0, F22, C_ACC_TX);
  lv_obj_center(g_stepCenter);

  lv_obj_t* rz = lv_btn_create(sc);
  lv_obj_set_pos(rz, 94, 28); lv_obj_set_size(rz, 34, 34);
  lv_obj_set_style_radius(rz, 6, 0);
  lv_obj_set_style_bg_color(rz, C_CARD2, 0);
  lv_obj_set_style_bg_color(rz, C_ACC, LV_STATE_PRESSED);
  lv_obj_set_style_border_width(rz, 1, 0);
  lv_obj_set_style_border_color(rz, C_ACC, 0);
  lv_obj_set_style_shadow_width(rz, 0, 0);
  lv_obj_add_event_cb(rz, cb_step_next, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* rzl = label(rz, ">", 0, 0, F20, C_ACC); lv_obj_center(rzl);

  // --- Actions machine (pleine largeur, tactiles) ---------------------------
  g_btnHoming = button(parent, "Homing", 276, 198, 136, 54, F22, cb_homing, nullptr, C_ACC_BG, C_ACC);
  if (g_btnHoming) {
    lv_obj_set_style_border_color(g_btnHoming, C_ACC, 0);
    lv_obj_t* l = lv_obj_get_child(g_btnHoming, 0);
    lv_label_set_recolor(l, true);
  }
  g_btnUnlock = button(parent, "Deverrouiller", 276, 260, 136, 52, F20, cb_unlock, nullptr, C_CARD2, C_ACC);
  lv_obj_set_style_border_color(g_btnUnlock, C_ACC, 0);
  lv_obj_add_state(g_btnUnlock, LV_STATE_DISABLED); // Grisé par défaut au démarrage

  update_step();   // initialise l'affichage de la molette
}

// ========================================================================== //
//  Ecran Origines & points
// ========================================================================== //
static void build_orig(lv_obj_t* parent) {
  // Barre de titre
  lv_obj_t* bar = panel(parent, 0, 0, 418, 40, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  label(bar, "Origines & points", 14, 11, F16, C_TXT);
  g_laserPill[1] = laser_pill(parent);

  // --- Carte A : origine piece ----------------------------------------------
  // Avec l'option laser, X et Y se prennent a la croix (decalage compense) ;
  // sinon a la broche comme avant. Z se prend toujours a la pointe de l'outil.
  lv_obj_t* ca = panel(parent, 8, 48, 200, 262, 10, C_CARD, C_BORDER);
  label(ca, "Origine piece", 14, 12, F16, C_TXT);

  lv_obj_t* sa = panel(ca, 14, 36, 172, 30, 7, C_RAIL, C_LINE);
  g_origDot = lv_obj_create(sa);
  lv_obj_set_size(g_origDot, 9, 9); lv_obj_set_pos(g_origDot, 10, 10);
  lv_obj_set_style_radius(g_origDot, 5, 0);
  lv_obj_set_style_bg_color(g_origDot, C_MUTE, 0);
  lv_obj_set_style_border_width(g_origDot, 0, 0);
  lv_obj_clear_flag(g_origDot, LV_OBJ_FLAG_SCROLLABLE);
  g_origStatusLbl = label(sa, "non definie", 26, 6, F14, C_SUB);

  // Definir origine (X, Y) puis X / Y / Z seuls : coche verte (session) ou
  // orange (valeur sauvegardee, pas revalidee).
  g_origBtnXY = button(ca, "Definir origine (X, Y)", 14, 74, 172, 38, F12, cb_zeroall, nullptr, C_CARD2, C_ACC);
  lv_label_set_recolor(lv_obj_get_child(g_origBtnXY, 0), true);
  static const char* AX[3] = {"X", "Y", "Z"};
  const int axx[3] = {14, 73, 132};
  for (int i = 0; i < 3; ++i) {
    g_origBtnAxis[i] = button(ca, AX[i], axx[i], 118, 54, 38, F18,
                              cb_zero_axis, (void*)(intptr_t)i, C_CARD2, C_ACC);
    lv_label_set_recolor(lv_obj_get_child(g_origBtnAxis[i], 0), true);
  }
  // Etat grise (croix hors de portee de la fraise) : fond et bord eteints.
  lv_obj_t* grisables[3] = {g_origBtnXY, g_origBtnAxis[0], g_origBtnAxis[1]};
  for (lv_obj_t* b : grisables) {
    lv_obj_set_style_bg_color(b, C_RAIL, LV_STATE_DISABLED);
    lv_obj_set_style_border_color(b, C_BORDER, LV_STATE_DISABLED);
  }

  // Deplacements : l'outil (inchange) ou la croix sur l'origine.
  button(ca, "Outil a l'origine (X, Y)", 14, 166, 172, 38, F12, cb_goto_origin, nullptr, C_CARD2, C_ACC);
  g_origBtnLaser = button(ca, "Pointeur a l'origine (X, Y)", 14, 210, 172, 38, F12, cb_laser_to_origin, nullptr, C_CARD2, C_ACC);

  // --- Carte B : changement d'outil -----------------------------------------
  lv_obj_t* cb = panel(parent, 216, 48, 194, 262, 10, C_CARD, C_BORDER);
  label(cb, "Changement outil", 14, 12, F16, C_TXT);
  label(cb, "coord. machine (NVS)", 14, 34, F12, C_MUTE);

  lv_obj_t* sb = panel(cb, 14, 56, 166, 36, 7, C_RAIL, C_LINE);
  g_tcpDot = lv_obj_create(sb);
  lv_obj_set_size(g_tcpDot, 9, 9); lv_obj_set_pos(g_tcpDot, 10, 13);
  lv_obj_set_style_radius(g_tcpDot, 5, 0);
  lv_obj_set_style_bg_color(g_tcpDot, C_MUTE, 0);
  lv_obj_set_style_border_width(g_tcpDot, 0, 0);
  lv_obj_clear_flag(g_tcpDot, LV_OBJ_FLAG_SCROLLABLE);
  g_tcpStatusLbl = label(sb, "non defini", 26, 9, F12, C_SUB);

  // Definir ici en haut (comme l'origine piece), puis Aller au chgt. outil.
  g_tcpBtnSet = button(cb, "Definir ici", 14, 100, 166, 38, F14, cb_tcp_set, nullptr, C_CARD2, C_ACC);
  lv_label_set_recolor(lv_obj_get_child(g_tcpBtnSet, 0), true);
  button(cb, "Aller au chgt. outil", 14, 166, 166, 38, F14, cb_tcp_goto, nullptr, C_CARD2, C_ACC);

  // Overlay de blocage si Homing non fait
  g_origOverlay = panel(parent, 0, 40, 418, 280, 0, lv_color_make(0, 0, 0), lv_color_make(0, 0, 0));
  if (g_origOverlay) {
    lv_obj_set_style_bg_opa(g_origOverlay, 200, 0); // Semi-transparent
    lv_obj_t* lbl = label(g_origOverlay, "Homing requis !", 0, 0, F20, C_WARN);
    if (lbl) lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -20);
    lv_obj_t* lbl2 = label(g_origOverlay, "Veuillez effectuer un Homing (onglet PILOT)\navant d'utiliser les origines.", 0, 0, F14, C_TXT);
    if (lbl2 && lbl) {
      lv_obj_align_to(lbl2, lbl, LV_ALIGN_OUT_BOTTOM_MID, 0, 10);
      lv_obj_set_style_text_align(lbl2, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_add_flag(g_origOverlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_origOverlay, LV_OBJ_FLAG_CLICKABLE); // Intercepte les clics
  }

  refresh_orig();
}

// ========================================================================== //
//  Ecran Fichiers (liste)
// ========================================================================== //
static void build_files(lv_obj_t* parent) {
  // Barre de titre
  lv_obj_t* bar = panel(parent, 0, 0, 418, 40, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  label(bar, "Carte SD", 12, 11, F16, C_TXT);

  // Conteneur defilant de la liste
  g_fileList = lv_obj_create(parent);
  lv_obj_set_pos(g_fileList, 0, 40);
  lv_obj_set_size(g_fileList, 418, 280);
  lv_obj_set_style_bg_color(g_fileList, C_BG, 0);
  lv_obj_set_style_border_width(g_fileList, 0, 0);
  lv_obj_set_style_pad_all(g_fileList, 8, 0);
  lv_obj_set_style_pad_row(g_fileList, 6, 0);
  lv_obj_set_flex_flow(g_fileList, LV_FLEX_FLOW_COLUMN);
}

// (Re)construit les lignes de fichiers depuis la SD.
struct FileEntry {
  char path[128];
  uint32_t size;
  time_t modTime;
  bool isDir;
};

enum ThumbState { THUMB_IDLE, THUMB_SCANNING };
static ThumbState g_thumbState = THUMB_IDLE;

static char g_filePaths[MAX_FILES][128];
static uint32_t g_fileSizes[MAX_FILES];
static bool g_fileIsDir[MAX_FILES];
static int g_fileCount = 0;

static void rebuild_file_list() {
  if (!g_fileList) return;
  lv_obj_clean(g_fileList);   // supprime les anciennes lignes
  free_thumbs();              // libere les tampons de miniatures
  g_thumbFailMask = 0;

  if (!storage_ready()) {
    label(g_fileList, "Carte SD absente", 0, 0, F16, C_MUTE);
    return;
  }

  errno = 0;
  File dir = SD.open(g_currentDir);
  if (!dir) {
    // Cause de l'echec sur le port serie (ENOMEM : memoire epuisee).
    const int e = errno;
    Serial.printf("SD : ouverture de %s impossible, errno %d (%s)\n", g_currentDir, e, strerror(e));
    mem_log("dossier");
    label(g_fileList, "Dossier introuvable", 0, 0, F16, C_MUTE);
    return;
  }

  FileEntry* entries = (FileEntry*)malloc(sizeof(FileEntry) * MAX_FILES);
  if (!entries) {
    label(g_fileList, "Erreur memoire", 0, 0, F16, C_MUTE);
    dir.close();
    return;
  }

  int count = 0;
  if (strcmp(g_currentDir, "/") != 0) {
    snprintf(entries[count].path, sizeof(entries[count].path), "..");
    entries[count].size = 0;
    entries[count].modTime = 0;
    entries[count].isDir = true;
    count++;
  }

  for (File f = dir.openNextFile(); f && count < MAX_FILES; f = dir.openNextFile()) {
    bool isD = f.isDirectory();
    if (isD) {
      const char* fn = f.name();
      const char* baseFn = strrchr(fn, '/');
      baseFn = baseFn ? baseFn + 1 : fn;
      if (strcasecmp(baseFn, "System Volume Information") == 0 ||
          strcasecmp(baseFn, "thumbs") == 0) {
        f.close();
        continue;
      }
    } else {
      if (!gthumb::isGcodeFile(f.name())) { f.close(); continue; }
    }

    snprintf(entries[count].path, sizeof(entries[count].path), "%s", f.path());
    entries[count].size = f.size();
    entries[count].modTime = f.getLastWrite();
    entries[count].isDir = isD;
    count++;
    f.close();
  }
  dir.close();

  // Sort files: ".." first, then folders (alphabetical), then files by modTime (descending)
  for (int i = 0; i < count - 1; i++) {
    for (int j = i + 1; j < count; j++) {
      if (strcmp(entries[i].path, "..") == 0) continue;
      
      bool swap_needed = false;
      if (strcmp(entries[j].path, "..") == 0) {
        swap_needed = true;
      } else if (entries[i].isDir && !entries[j].isDir) {
        swap_needed = false;
      } else if (!entries[i].isDir && entries[j].isDir) {
        swap_needed = true;
      } else if (entries[i].isDir && entries[j].isDir) {
        if (strcasecmp(entries[i].path, entries[j].path) > 0) swap_needed = true;
      } else {
        if (entries[i].modTime < entries[j].modTime) swap_needed = true;
      }

      if (swap_needed) {
        FileEntry temp = entries[i];
        entries[i] = entries[j];
        entries[j] = temp;
      }
    }
  }

  g_fileCount = count;

  for (int i = 0; i < count; i++) {
    snprintf(g_filePaths[i], sizeof(g_filePaths[i]), "%s", entries[i].path);
    uint32_t sz = entries[i].size;
    g_fileSizes[i] = sz;
    g_fileIsDir[i] = entries[i].isDir;

    lv_obj_t* row = lv_obj_create(g_fileList);
    if (!row) break; // OOM, stop creating rows
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, 60);
    // Ligne touchable : bordure et nom en accent (convention des boutons).
    lv_obj_set_style_bg_color(row, C_CARD2, 0);
    lv_obj_set_style_border_color(row, C_ACC, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_radius(row, 7, 0);
    lv_obj_set_style_pad_all(row, 5, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, cb_file_row, LV_EVENT_CLICKED, g_filePaths[i]);

    // 0: Placeholder
    lv_obj_t* th = panel(row, 0, 0, 48, 48, 4, C_CARD2, C_LINE);
    lv_obj_align(th, LV_ALIGN_LEFT_MID, 0, 0);

    // 1: Image (cachée par défaut)
    lv_obj_t* img = lv_img_create(row);
    lv_obj_align(img, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);

    // 2: Vide (remplace l'ancien label ERR pour garder le même nombre d'enfants)
    lv_obj_t* err = lv_obj_create(row);
    lv_obj_add_flag(err, LV_OBJ_FLAG_HIDDEN);

    // 3: Nom du fichier
    const char* base = strrchr(g_filePaths[i], '/');
    base = base ? base + 1 : g_filePaths[i];
    if (strcmp(g_filePaths[i], "..") == 0) base = "Retour";
    
    lv_obj_t* nm = label(row, base, 58, 8, F16, C_ACC);
    if (nm) {
      lv_obj_set_width(nm, 300);
      lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
    }

    // 4: Infos
    char info[64];
    if (entries[i].isDir) {
      snprintf(info, sizeof(info), "Dossier");
      label(row, info, 58, 32, F12, C_MUTE);
      
      if (strcmp(entries[i].path, "..") == 0) {
        lv_obj_t* dl = label(th, LV_SYMBOL_UP, 0, 0, F24, C_ACC);
        lv_obj_center(dl);
      } else {
        lv_obj_t* dl = label(th, LV_SYMBOL_DIRECTORY, 0, 0, F24, C_ACC);
        lv_obj_center(dl);
      }
    } else {
      snprintf(info, sizeof(info), "%lu Ko  |  ...", (unsigned long)(sz / 1024));
      label(row, info, 58, 32, F12, C_MUTE);
    }
  }

  free(entries);

  if (count == 0) label(g_fileList, "Aucun fichier G-code", 0, 0, F16, C_MUTE);
}

// ========================================================================== //
//  Ecran Detail (apercu + lancement conditionne)
// ========================================================================== //
// Etat affiche en texte precede d'un symbole, sans cadre ni fond : ce n'est
// pas un bouton. Symbole Montserrat dans une colonne de 16 px (le texte ne
// bouge pas d'un symbole a l'autre), texte 6 px apres. Retourne le symbole.
enum : uint8_t { ST_OK = 0, ST_WARN = 1, ST_ERR = 2 };
static lv_obj_t* status_text(lv_obj_t* parent, const char* txt, int x, int y) {
  lv_obj_t* ic = label(parent, LV_SYMBOL_CLOSE, x, y, F14, C_ERR);
  lv_obj_set_width(ic, 16);
  lv_obj_set_style_text_align(ic, LV_TEXT_ALIGN_CENTER, 0);
  label(parent, txt, x + 22, y, F14, C_TXT);
  return ic;
}

// Coche verte, triangle orange ou croix rouge.
static void set_status(lv_obj_t* ic, uint8_t st) {
  lv_label_set_text(ic, st == ST_ERR ? LV_SYMBOL_CLOSE
                      : st == ST_WARN ? LV_SYMBOL_WARNING : LV_SYMBOL_OK);
  lv_obj_set_style_text_color(ic, st == ST_ERR ? C_ERR : st == ST_WARN ? C_WARN : C_OK, 0);
}

static void build_detail(lv_obj_t* parent) {
  // En-tete avec bouton « Retour a la liste »
  lv_obj_t* bar = panel(parent, 0, 0, 418, 44, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  button(bar, "< Retour a la liste", 8, 6, 160, 32, F14, cb_detail_back, nullptr,
         C_CARD2, C_ACC);

  // Zone d'apercu (la miniature y est inseree a l'ouverture)
  lv_obj_t* prev = panel(parent, 12, 54, 394, 150, 8, C_WELL, C_BORDER);
  lv_obj_set_user_data(parent, prev);   // memorise le conteneur d'apercu
  label(prev, "parcours XY - vue de dessus", 8, 6, F12, C_MUTE);
  g_detailTime = label(prev, "Temps estim.: --", 186, 6, F12, C_SUB);
  lv_obj_set_width(g_detailTime, 200);
  lv_obj_set_style_text_align(g_detailTime, LV_TEXT_ALIGN_RIGHT, 0);

  // Capacite d'usinage : mini plan de la zone machine (a droite de la
  // miniature) et verdict sur deux lignes en dessous.
  g_fitPlan = lv_obj_create(prev);
  lv_obj_set_pos(g_fitPlan, FIT_PLAN_X, FIT_PLAN_Y);
  lv_obj_set_size(g_fitPlan, FIT_PLAN_W, FIT_PLAN_H);
  lv_obj_set_style_bg_opa(g_fitPlan, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(g_fitPlan, 0, 0);
  lv_obj_set_style_radius(g_fitPlan, 0, 0);
  lv_obj_set_style_pad_all(g_fitPlan, 0, 0);
  lv_obj_clear_flag(g_fitPlan, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(g_fitPlan, LV_OBJ_FLAG_CLICKABLE);
  g_fitLine1 = label(prev, "", FIT_PLAN_X, FIT_PLAN_Y + FIT_PLAN_H + 4, F12, C_SUB);
  g_fitLine2 = label(prev, "", FIT_PLAN_X, FIT_PLAN_Y + FIT_PLAN_H + 20, F12, C_SUB);
  lv_obj_t* fitLines[2] = {g_fitLine1, g_fitLine2};
  for (lv_obj_t* l : fitLines) {
    lv_obj_set_width(l, FIT_PLAN_W);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
  }

  g_detailName = label(parent, "-", 12, 210, F20, C_TXT);
  lv_obj_set_width(g_detailName, 394);
  lv_label_set_long_mode(g_detailName, LV_LABEL_LONG_DOT);

  // Etats homing, zero piece et capacite d'usinage (symbole + texte de 81, 99
  // et 121 px), separes de 38 px. Ligne de 26 px a y 242, texte centre.
  g_detailHomeIcon = status_text(parent, "Homing",       12, 247);
  g_detailZeroIcon = status_text(parent, "Zero piece",  131, 247);
  g_detailFitIcon  = status_text(parent, "Zone usinage", 268, 247);

  // Bouton de lancement (visible si conditions OK)
  g_detailBtnGo = button(parent, "Lancer l'usinage", 12, 276, 394, 38, F18,
                         cb_detail_go, nullptr, C_ACC_BG, C_ACC);

  // Message de blocage (visible sinon)
  g_detailMsg = panel(parent, 12, 274, 394, 40, 8, C_WARN_BG, C_WARN);
  lv_obj_t* m = label(g_detailMsg,
      "Faites le homing puis definissez le zero piece pour lancer.",
      8, 0, F14, C_WARN);
  lv_obj_set_width(m, 376);
  lv_obj_align(m, LV_ALIGN_LEFT_MID, 4, 0);
}

static uint32_t g_lastScrollTime = 0;
static lv_coord_t g_lastScrollY = -1;

// Fonction utilitaire pour décharger proprement une miniature SANS recréer d'objet
static void unload_thumbnail(lv_obj_t* row, int i) {
  if (lv_obj_get_child_cnt(row) < 5) return;
  lv_obj_t* th  = lv_obj_get_child(row, 0); // Placeholder
  lv_obj_t* img = lv_obj_get_child(row, 1); // Image
  lv_obj_t* lbl = lv_obj_get_child(row, 4); // Label infos

  lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(th, LV_OBJ_FLAG_HIDDEN); // Réaffiche le placeholder

  if (g_thumbs[i].data) {
    free_thumb_buffer(g_thumbs[i].data);
    g_thumbs[i].data = nullptr;
  }

  // Remet les infos à l'état de base
  if (lbl) {
    char info[64];
    if (g_fileIsDir[i]) {
        snprintf(info, sizeof(info), "Dossier");
    } else {
        snprintf(info, sizeof(info), "%lu Ko  |  ...", (unsigned long)(g_fileSizes[i] / 1024));
    }
    lv_label_set_text(lbl, info);
  }
}

// Décharge toutes les miniatures de la liste d'un coup (utile avant d'ouvrir une autre page)
static void unload_all_thumbnails() {
  if (!g_fileList) return;
  uint32_t cnt = lv_obj_get_child_cnt(g_fileList);
  for (uint32_t i = 0; i < cnt && i < (uint32_t)g_fileCount; i++) {
    lv_obj_t* row = lv_obj_get_child(g_fileList, i);
    if (row) unload_thumbnail(row, i);
  }
}

// Fonction appelée périodiquement pour charger/décharger les miniatures visibles
static void manage_thumbnails() {
  if (g_thumbState != THUMB_IDLE) return; // Attendre la fin du scan
  if (!g_fileList || lv_obj_get_child_cnt(g_fileList) == 0) return;
  if (!lv_obj_is_visible(g_fileList)) return; // Pas affiché à l'écran

  uint32_t cnt = lv_obj_get_child_cnt(g_fileList);
  
  lv_coord_t current_scroll_y = lv_obj_get_scroll_y(g_fileList);
  bool is_scrolling = (current_scroll_y != g_lastScrollY);

  if (is_scrolling) {
    g_lastScrollY = current_scroll_y;
    g_lastScrollTime = millis();
    g_thumbFailMask = 0;
    // Si on scroll, on libère TOUTES les miniatures pour fluidifier et économiser la RAM
    for (uint32_t i = 0; i < cnt && i < (uint32_t)g_fileCount; i++) {
      lv_obj_t* row = lv_obj_get_child(g_fileList, i);
      if (row) unload_thumbnail(row, i);
    }
    return;
  }

  uint32_t elapsed = millis() - g_lastScrollTime;
  if (elapsed < 500) return; // Attendre que le défilement se stabilise

  // --- Le scroll est arrêté ---
  lv_area_t list_area;
  lv_obj_get_coords(g_fileList, &list_area);
  // On remet le décalage demandé pour ignorer le premier élément s'il est à moitié coupé
  list_area.y1 += 40; 
  list_area.y2 -= 0;

  int loaded_count = 0;

  for (uint32_t i = 0; i < cnt && i < (uint32_t)g_fileCount; i++) {
    lv_obj_t* row = lv_obj_get_child(g_fileList, i);
    if (!row || lv_obj_get_child_cnt(row) < 5) continue;

    lv_area_t row_area;
    lv_obj_get_coords(row, &row_area);

    lv_area_t res;
    bool visible = _lv_area_intersect(&res, &list_area, &row_area);

    if (!visible) {
      unload_thumbnail(row, i);
      continue;
    }

    // Limite stricte à 4 miniatures simultanées dans la liste 
    // (Laisse 2 slots libres dans le pool pour la page Détail et Job)
    if (loaded_count >= 4) {
      unload_thumbnail(row, i);
      continue;
    }

    if (g_fileIsDir[i]) continue; // Skip directory thumbnails
    if (g_thumbFailMask & (1u << i)) continue;   // echec deja constate

    // --- Visible et sous la limite : on gère le chargement ---
    lv_obj_t* th  = lv_obj_get_child(row, 0);
    lv_obj_t* img = lv_obj_get_child(row, 1);
    lv_obj_t* lbl = lv_obj_get_child(row, 4);
    
    bool is_loaded = !lv_obj_has_flag(img, LV_OBJ_FLAG_HIDDEN);

    if (is_loaded) {
      loaded_count++;
      continue; // Déjà chargé
    }

    // Tente de charger
    uint32_t estTimeSec = 0;
    lv_obj_t* th_res = make_thumb(row, g_filePaths[i], 48, i, &estTimeSec, img);
    
    if (!th_res) g_thumbFailMask |= (1u << i);
    if (th_res) {
      lv_obj_add_flag(th, LV_OBJ_FLAG_HIDDEN); // Cache le gris
      lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN); // Affiche l'image
      loaded_count++;
      
      // Met à jour l'info (temps / poids)
      if (lbl) {
        char info[64];
        uint32_t sz = g_fileSizes[i];
        if (estTimeSec > 0) {
          int m = estTimeSec / 60;
          int h = m / 60; m %= 60;
          if (h > 0) snprintf(info, sizeof(info), "%lu Ko  |  ~%dh%02d", (unsigned long)(sz / 1024), h, m);
          else       snprintf(info, sizeof(info), "%lu Ko  |  ~%d min", (unsigned long)(sz / 1024), m);
        } else {
          snprintf(info, sizeof(info), "%lu Ko", (unsigned long)(sz / 1024));
        }
        lv_label_set_text(lbl, info);
      }
    }
  }
}

static void open_detail(const char* path) {
  // On libère la totalité du pool utilisé par la liste pour garantir que
  // la vue détaillée et l'écran d'usinage auront 100% de la RAM disponible.
  unload_all_thumbnails();

  snprintf(g_selPath, sizeof(g_selPath), "%s", path);
  const char* base = strrchr(g_selPath, '/');
  lv_label_set_text(g_detailName, base ? base + 1 : g_selPath);

  // Recharge l'apercu (grande miniature)
  lv_obj_t* prev = (lv_obj_t*)lv_obj_get_user_data(g_pages[PG_DETAIL]);
  if (g_detailImg) { lv_obj_del(g_detailImg); g_detailImg = nullptr; }
  // Cache absent ou perime (fichier ajoute pendant un usinage, scan rate...) :
  // analyse a la volee, miniature et encombrement. Jamais pendant un usinage,
  // la lecture SD ralentirait l'envoi du programme en cours.
  if (g_job && !g_job->isActive() && !gthumb::cacheValid(g_selPath)) {
    File f = SD.open(g_selPath, FILE_READ);
    if (f) {
      const uint32_t sz = f.size(), mt = f.getLastWrite();
      f.close();
      gthumb::generate(g_selPath, sz, mt);
    }
  }

  uint32_t estTimeSec = 0;
  g_detailImg = make_thumb(prev, g_selPath, 120, MAX_FILES, &estTimeSec);
  if (g_detailImg) lv_obj_align(g_detailImg, LV_ALIGN_LEFT_MID, 34, 8);

  char tb[32];
  if (estTimeSec > 0) {
      int m = estTimeSec / 60;
      int h = m / 60; m %= 60;
      if (h > 0) snprintf(tb, sizeof(tb), "Temps estim.: ~%dh%02d", h, m);
      else       snprintf(tb, sizeof(tb), "Temps estim.: ~%d min", m);
  } else {
      snprintf(tb, sizeof(tb), "Temps estim.: inconnu");
  }
  lv_label_set_text(g_detailTime, tb);

  // Conditions de lancement
  bool homed = g_fluid->isHomed();
  bool zero  = g_fluid->isWorkZeroSet();
  set_status(g_detailHomeIcon, homed ? ST_OK : ST_ERR);
  set_status(g_detailZeroIcon, zero  ? ST_OK : ST_ERR);
  fit_compute(g_selPath);
  fit_show_detail();
  bool ready = homed && zero;
  if (ready) { lv_obj_clear_flag(g_detailBtnGo, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(g_detailMsg, LV_OBJ_FLAG_HIDDEN); }
  else       { lv_obj_add_flag(g_detailBtnGo, LV_OBJ_FLAG_HIDDEN);   lv_obj_clear_flag(g_detailMsg, LV_OBJ_FLAG_HIDDEN); }

  show_page(PG_DETAIL);
}

// ========================================================================== //
//  Ecran Usinage
// ========================================================================== //
static void build_job(lv_obj_t* parent) {
  lv_obj_t* bar = panel(parent, 0, 0, 418, 40, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_t* st = panel(bar, 12, 7, 90, 26, 6, C_ACC_BG, C_ACC);
  lv_obj_t* sl = label(st, "USINAGE", 0, 0, F12, C_ACC); lv_obj_center(sl);
  g_jobName = label(bar, "-", 110, 11, F14, C_TXT);
  lv_obj_set_width(g_jobName, 200);
  lv_label_set_long_mode(g_jobName, LV_LABEL_LONG_DOT);

  // Apercu + position
  lv_obj_t* prev = panel(parent, 12, 50, 130, 130, 7, C_WELL, C_BORDER);
  lv_obj_set_user_data(parent, prev);
  g_jobPosLbl = label(parent, "X --  Y --  Z --", 12, 188, F12, C_SUB);

  // Pourcentage + temps
  g_jobPct   = label(parent, "0%", 158, 56, F28, C_ACC);
  g_jobTimes = label(parent, "ecoule --:--\nrestant --:--", 240, 60, F12, C_SUB);
  g_jobLine  = label(parent, "L0/0", 158, 96, F14, C_SUB);

  // Override d'avance
  lv_obj_t* fc = panel(parent, 158, 120, 248, 60, 7, C_CARD, C_BORDER);
  label(fc, "AVANCE (FEED)", 10, 8, F12, C_SUB);
  button(fc, "-",    8,  28, 70, 26, F20, cb_feed_minus, nullptr, C_CARD2, C_ACC);
  button(fc, "100%", 88, 28, 70, 26, F14, cb_feed_reset, nullptr, C_CARD2, C_ACC);
  button(fc, "+",    168, 28, 70, 26, F20, cb_feed_plus, nullptr, C_CARD2, C_ACC);

  // Barre de progression
  g_jobBar = lv_bar_create(parent);
  lv_obj_set_pos(g_jobBar, 12, 236);
  lv_obj_set_size(g_jobBar, 394, 8);
  lv_obj_set_style_bg_color(g_jobBar, C_CARD2, 0);
  lv_obj_set_style_bg_color(g_jobBar, C_ACC, LV_PART_INDICATOR);
  lv_obj_set_style_radius(g_jobBar, 4, 0);
  lv_obj_set_style_radius(g_jobBar, 4, LV_PART_INDICATOR);
  lv_bar_set_range(g_jobBar, 0, 100);
  lv_bar_set_value(g_jobBar, 0, LV_ANIM_OFF);

  // Pause / Stop
  g_jobBtnPause = button(parent, "Pause", 12, 254, 250, 40, F18, cb_job_pause,
                         nullptr, C_WARN_BG, C_WARN);
  button(parent, "Stop", 270, 254, 136, 40, F18, cb_job_stop, nullptr,
         C_ERR_BG, C_ERR);
}

// ========================================================================== //
//  Ecran Palpage
// ========================================================================== //
static void build_probe(lv_obj_t* parent) {
  lv_obj_t* bar = panel(parent, 0, 0, 418, 40, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  label(bar, "Palpage de l'outil - axe Z", 12, 11, F16, C_TXT);

  // Epaisseur du palpeur
  lv_obj_t* c1 = panel(parent, 12, 52, 394, 50, 7, C_CARD, C_BORDER);
  label(c1, "Epaisseur palpeur", 10, 7, F14, C_TXT);
  label(c1, "offset applique au Z", 10, 27, F12, C_MUTE);
  button(c1, "-", 250, 10, 30, 30, F20, cb_thk_minus, nullptr, C_CARD2, C_ACC);
  g_probeThkLbl = lv_label_create(c1);
  lv_obj_set_pos(g_probeThkLbl, 286, 14); lv_obj_set_width(g_probeThkLbl, 56);
  lv_obj_set_style_text_font(g_probeThkLbl, F18, 0);
  lv_obj_set_style_text_color(g_probeThkLbl, C_TXT, 0);
  lv_obj_set_style_text_align(g_probeThkLbl, LV_TEXT_ALIGN_CENTER, 0);
  char pt_b[16]; snprintf(pt_b, sizeof(pt_b), "%.2f", g_probeThk);
  lv_label_set_text(g_probeThkLbl, pt_b);
  button(c1, "+", 350, 10, 30, 30, F20, cb_thk_plus, nullptr, C_CARD2, C_ACC);

  // Dernier palpage (les vitesses de palpage sont fixes : 150 puis 30 mm/min)
  lv_obj_t* c3 = panel(parent, 12, 110, 394, 40, 7, C_OK_BG, C_OK);
  g_probeLastLbl = label(c3, "Dernier palpage : -", 10, 0, F14, C_OK);
  lv_obj_align(g_probeLastLbl, LV_ALIGN_LEFT_MID, 4, 0);

  // Palper Z
  button(parent, "Palper Z", 12, 270, 394, 44, F20, cb_probe, nullptr, C_ACC_BG, C_ACC);
}

// ========================================================================== //
//  Ecran Mesure du decalage laser (sous-page de REGL)
// ========================================================================== //
// Carte d'etape tactile (182 px de large) : pastille numero / coche, titre,
// consigne, statut. La carte 2 affiche en plus le decalage mesure.
static void build_mes_card(lv_obj_t* parent, MesCard& c, int y, int h, bool second,
                           const char* title, const char* desc, lv_event_cb_t cb) {
  c.card = lv_btn_create(parent);
  lv_obj_set_pos(c.card, 228, y);
  lv_obj_set_size(c.card, 182, h);
  lv_obj_set_style_radius(c.card, 8, 0);
  lv_obj_set_style_border_width(c.card, 1, 0);
  lv_obj_set_style_shadow_width(c.card, 0, 0);
  lv_obj_set_style_pad_all(c.card, 0, 0);
  lv_obj_add_event_cb(c.card, cb, LV_EVENT_CLICKED, nullptr);

  c.badge = lv_obj_create(c.card);
  lv_obj_set_pos(c.badge, 8, 8);
  lv_obj_set_size(c.badge, 16, 16);
  lv_obj_set_style_radius(c.badge, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(c.badge, 0, 0);
  lv_obj_set_style_pad_all(c.badge, 0, 0);
  lv_obj_clear_flag(c.badge, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(c.badge, LV_OBJ_FLAG_CLICKABLE);
  c.badgeLbl = label(c.badge, second ? "2" : "1", 0, 0, F12, C_ACC_TX);
  lv_obj_center(c.badgeLbl);

  c.title = label(c.card, title, 28, 8, F14, C_TXT);
  c.desc  = label(c.card, desc, 8, 30, F12, C_SUB);
  lv_label_set_long_mode(c.desc, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(c.desc, 166);
  if (second) {
    c.cap   = label(c.card, "Decalage mesure", 8, 68, F12, C_SUB);
    c.value = label(c.card, "X --  Y --", 8, 84, F16, C_TXT);
  } else {
    c.cap = c.value = nullptr;
  }
  c.status = label(c.card, "", 8, second ? 126 : 74, F12, C_ACC);
}

static void build_mesure(lv_obj_t* parent) {
  lv_obj_t* bar = panel(parent, 0, 0, 418, 44, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  button(bar, "< Retour", 8, 6, 92, 32, F14, cb_mes_back, nullptr, C_CARD2, C_ACC);
  label(bar, "Mesure du decalage", 110, 13, F16, C_TXT);
  g_laserPill[2] = laser_pill(parent);

  // Mini-croix de jog (pas propres a l'ecran : 0.1 / 1 / 10 mm)
  jog_button(parent, "Y+",  62,  52, 52, 52, F22, &g_jogMes[2], C_CARD2, C_ACC);
  jog_button(parent, "X-",   6, 108, 52, 52, F22, &g_jogMes[1], C_CARD2, C_ACC);
  jog_button(parent, "X+", 118, 108, 52, 52, F22, &g_jogMes[0], C_CARD2, C_ACC);
  jog_button(parent, "Y-",  62, 164, 52, 52, F22, &g_jogMes[3], C_CARD2, C_ACC);
  jog_button(parent, "Z+", 176,  52, 46, 80, F22, &g_jogMes[4], C_CARD2, C_ACC);
  jog_button(parent, "Z-", 176, 136, 46, 80, F22, &g_jogMes[5], C_CARD2, C_ACC);

  lv_obj_t* ctr = panel(parent, 62, 108, 52, 52, 8, C_RAIL, C_BORDER);
  g_mesStepLbl = label(ctr, MES_LABELS[g_mesStepIdx], 0, 0, F20, C_ACC);
  lv_obj_align(g_mesStepLbl, LV_ALIGN_CENTER, 0, -6);
  lv_obj_t* mm = label(ctr, "mm", 0, 0, F12, C_MUTE);
  lv_obj_align(mm, LV_ALIGN_CENTER, 0, 12);

  for (int i = 0; i < 3; ++i) {
    g_mesStepBtn[i] = button(parent, MES_LABELS[i], 6 + i * 72, 226, 68, 36, F16,
                             cb_mes_step, (void*)(intptr_t)i, C_CARD2, C_ACC);
  }
  refresh_mesure_steps();

  // Position machine de la broche
  lv_obj_t* pos = panel(parent, 6, 270, 216, 42, 7, C_RAIL, C_BORDER);
  label(pos, "broche (machine)", 8, 4, F12, C_MUTE);
  g_mesPosLbl = label(pos, "X 0.00    Y 0.00", 8, 20, F14, C_TXT);

  // Etapes tactiles
  build_mes_card(parent, g_mesCard[0], 52, 100, false, "Fraise sur le repere",
                 "Fraise placee sur une marque, enregistrer X, Y", cb_mes_tap1);
  build_mes_card(parent, g_mesCard[1], 158, 154, true, "Croix sur la marque",
                 "Laser place sur la marque,\nenregistrer decalage X, Y", cb_mes_tap2);
  refresh_mesure();
}

// ========================================================================== //
//  Ecran Reglages
// ========================================================================== //
static void settings_row(lv_obj_t* parent, int y, const char* title, const char* sub,
                         const char* value) {
  lv_obj_t* c = panel(parent, 12, y, 394, 48, 8, C_CARD, C_BORDER);
  label(c, title, 12, 8, F16, C_TXT);
  label(c, sub, 12, 28, F12, C_MUTE);
  if (value) {
    lv_obj_t* v = label(c, value, 220, 16, F14, C_SUB);
    lv_obj_set_width(v, 160);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
  }
}

// --- Dimensions d'usinage ---------------------------------------------------- //
static const char* const DIM_NVS[3] = {"work_x", "work_y", "work_z"};
static const char  DIM_AX[3] = {'X', 'Y', 'Z'};
static const float DIM_MAX = 5000.0f;      // garde-fou de saisie (mm)

// X et Y renseignes (Z est facultatif).
static bool dims_complete() { return g_workDim[0] > 0 && g_workDim[1] > 0; }

// Valeur courte : 300 -> "300", 300.5 -> "300.5", 300.25 -> "300.25".
static void fmt_dim(float v, char* out, size_t n) {
  snprintf(out, n, "%.2f", v);
  char* e = out + strlen(out) - 1;
  while (e > out && *e == '0') *e-- = '\0';
  if (*e == '.') *e = '\0';
}

static void save_dim(uint8_t axis) {
  Preferences prefs;
  prefs.begin("ui", false);
  prefs.putFloat(DIM_NVS[axis], g_workDim[axis]);
  prefs.end();
}

static void refresh_dims() {
  for (int i = 0; i < 3; ++i) {
    if (!g_dimBtn[i]) continue;
    char v[16], b[24];
    if (g_workDim[i] > 0) fmt_dim(g_workDim[i], v, sizeof(v));
    else                  snprintf(v, sizeof(v), "--");
    snprintf(b, sizeof(b), "%c  %s", DIM_AX[i], v);
    lv_label_set_text(lv_obj_get_child(g_dimBtn[i], 0), b);
  }
  if (!g_dimSub) return;
  if (!dims_complete())
    lv_label_set_text_fmt(g_dimSub, "depuis le 0 du homing, en mm  -  #%06lX a completer#",
                          (unsigned long)g_th->warn);
  else if (g_workDim[2] <= 0)
    lv_label_set_text(g_dimSub, "depuis le 0 du homing, en mm  -  Z non controle");
  else
    lv_label_set_text(g_dimSub, "depuis le 0 du homing, en mm");
}

// Voile modal plein ecran (couche du dessus) : bloque les appuis dessous.
static lv_obj_t* modal_backdrop() {
  lv_obj_t* m = lv_obj_create(lv_layer_top());
  lv_obj_set_pos(m, 0, 0);
  lv_obj_set_size(m, 480, 320);
  lv_obj_set_style_bg_color(m, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(m, g_th->veilOpa, 0);
  lv_obj_set_style_border_width(m, 0, 0);
  lv_obj_set_style_radius(m, 0, 0);
  lv_obj_set_style_pad_all(m, 0, 0);
  lv_obj_clear_flag(m, LV_OBJ_FLAG_SCROLLABLE);
  return m;
}

// --- Clavier numerique (popup) ----------------------------------------------- //
static lv_obj_t* g_kp;                     // voile du clavier (nullptr = ferme)
static lv_obj_t* g_kpVal;                  // valeur saisie
static lv_obj_t* g_kpMsg;                  // aide ou erreur
static char      g_kpBuf[10];
static bool      g_kpFresh = true;         // 1re touche : remplace la valeur affichee
static bool      g_kpChain = false;        // ouvert depuis le message de demarrage
static uint8_t   g_kpAxis  = 0;

static const char* KP_MAP[] = {"7", "8", "9", "\n",
                               "4", "5", "6", "\n",
                               "1", "2", "3", "\n",
                               ".", "0", LV_SYMBOL_BACKSPACE, ""};

static void kp_hint() {
  if (!g_kpMsg) return;
  char b[48];
  if (g_kpAxis == 2) {
    snprintf(b, sizeof(b), "vide = Z non controle");
  } else if (g_fluid && g_fluid->hasMaxTravel(g_kpAxis)) {
    char v[16]; fmt_dim(g_fluid->maxTravel(g_kpAxis), v, sizeof(v));
    snprintf(b, sizeof(b), "course FluidNC : %s mm", v);
  } else {
    b[0] = '\0';
  }
  lv_label_set_text(g_kpMsg, b);
  lv_obj_set_style_text_color(g_kpMsg, C_MUTE, 0);
}

static void kp_error(const char* msg) {
  lv_label_set_text(g_kpMsg, msg);
  lv_obj_set_style_text_color(g_kpMsg, C_ERR, 0);
}

static void kp_refresh() {
  if (!g_kpVal) return;
  if (g_kpBuf[0]) {
    lv_label_set_text(g_kpVal, g_kpBuf);
    // Valeur d'origine en gris tant qu'aucune touche n'a ete tapee.
    lv_obj_set_style_text_color(g_kpVal, g_kpFresh ? C_SUB : C_TXT, 0);
  } else {
    lv_label_set_text(g_kpVal, "-");
    lv_obj_set_style_text_color(g_kpVal, C_MUTE, 0);
  }
}

static void kp_close() {
  if (!g_kp) return;
  lv_obj_del_async(g_kp);                  // appele depuis un evenement du popup
  g_kp = g_kpVal = g_kpMsg = nullptr;
}

static void kp_open(uint8_t axis);         // fwd (enchainement X -> Y)

static void cb_kp_key(lv_event_t* e) {
  lv_obj_t* m = lv_event_get_target(e);
  uint16_t id = lv_btnmatrix_get_selected_btn(m);
  if (id == LV_BTNMATRIX_BTN_NONE) return;
  const char* t = lv_btnmatrix_get_btn_text(m, id);
  if (!t) return;
  size_t len = strlen(g_kpBuf);
  if (strcmp(t, LV_SYMBOL_BACKSPACE) == 0) {
    if (len > 0) g_kpBuf[len - 1] = '\0';
  } else {
    if (g_kpFresh) { g_kpBuf[0] = '\0'; len = 0; }
    const char* dot = strchr(g_kpBuf, '.');
    if (t[0] == '.') {
      if (dot) return;                                    // un seul point
      if (len == 0) { strcpy(g_kpBuf, "0"); len = 1; }
    } else if (dot && strlen(dot + 1) >= 2) {
      return;                                             // 2 decimales au plus
    }
    if (len + 1 >= 8) return;                             // 7 caracteres au plus
    g_kpBuf[len] = t[0];
    g_kpBuf[len + 1] = '\0';
  }
  g_kpFresh = false;
  kp_refresh();
  kp_hint();
}

static void cb_kp_ok(lv_event_t*) {
  const uint8_t a = g_kpAxis;
  float v = g_kpBuf[0] ? strtof(g_kpBuf, nullptr) : 0.0f;
  if (v <= 0.0f) {
    if (a != 2) { kp_error(a == 0 ? "Valeur requise pour X" : "Valeur requise pour Y"); return; }
    v = 0.0f;                                             // Z vide : non controle
  } else if (v < 1.0f || v > DIM_MAX) {
    kp_error("Doit etre entre 1 et 5000");
    return;
  }
  g_workDim[a] = v;
  save_dim(a);
  g_fluid->setWorkZone(g_workDim);                        // borne aussi les jogs
  refresh_dims();
  kp_close();
  // Depuis le message de demarrage : enchaine sur l'axe X/Y encore vide.
  if (g_kpChain) {
    for (uint8_t i = 0; i < 2; ++i) {
      if (g_workDim[i] <= 0) { kp_open(i); return; }
    }
    g_kpChain = false;
  }
}

static void cb_kp_cancel(lv_event_t*) {
  g_kpChain = false;
  kp_close();
}

static void cb_dim_edit(lv_event_t* e) {
  g_kpChain = false;
  kp_open((uint8_t)(intptr_t)lv_event_get_user_data(e));
}

static void kp_open(uint8_t axis) {
  if (g_kp || axis > 2) return;
  g_kpAxis  = axis;
  g_kpFresh = true;
  if (g_workDim[axis] > 0) fmt_dim(g_workDim[axis], g_kpBuf, sizeof(g_kpBuf));
  else                     g_kpBuf[0] = '\0';

  g_kp = modal_backdrop();
  lv_obj_t* p = panel(g_kp, 12, 10, 456, 300, 10, C_CARD, C_LINE);

  // Colonne gauche : titre, valeur, aide, Valider / Annuler.
  char t[24]; snprintf(t, sizeof(t), "Dimension %c", DIM_AX[axis]);
  label(p, t, 14, 12, F18, C_TXT);
  label(p, axis == 2 ? "sous le 0 du homing" : "depuis le 0 du homing", 14, 38, F12, C_MUTE);

  lv_obj_t* box = panel(p, 14, 60, 176, 52, 8, C_RAIL, C_ACC);
  lv_obj_set_style_border_width(box, 2, 0);
  label(box, "mm", 8, 18, F12, C_MUTE);
  g_kpVal = label(box, "", 0, 0, F28, C_TXT);
  lv_obj_set_width(g_kpVal, 132);
  lv_obj_set_style_text_align(g_kpVal, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_align(g_kpVal, LV_ALIGN_RIGHT_MID, -10, 0);

  g_kpMsg = label(p, "", 14, 120, F12, C_MUTE);
  lv_obj_set_width(g_kpMsg, 176);
  lv_label_set_long_mode(g_kpMsg, LV_LABEL_LONG_WRAP);

  button(p, "Valider", 14, 184, 176, 46, F18, cb_kp_ok, nullptr, C_ACC_BG, C_ACC);
  button(p, "Annuler", 14, 240, 176, 46, F16, cb_kp_cancel, nullptr, C_CARD2, C_ACC);

  // Colonne droite : pave 4 x 3, grandes touches (tactile resistif).
  lv_obj_t* kb = lv_btnmatrix_create(p);
  lv_btnmatrix_set_map(kb, KP_MAP);
  // Frappe au relacher, sans repetition : par defaut LVGL tape a l'appui et a
  // chaque passage du doigt sur une autre touche (doublons en tactile resistif).
  lv_btnmatrix_set_btn_ctrl_all(kb, (lv_btnmatrix_ctrl_t)(LV_BTNMATRIX_CTRL_NO_REPEAT |
                                                          LV_BTNMATRIX_CTRL_CLICK_TRIG));
  lv_obj_set_pos(kb, 204, 12);
  lv_obj_set_size(kb, 238, 276);
  lv_obj_set_style_bg_opa(kb, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(kb, 0, 0);
  lv_obj_set_style_pad_all(kb, 0, 0);
  lv_obj_set_style_pad_row(kb, 6, 0);
  lv_obj_set_style_pad_column(kb, 6, 0);
  lv_obj_set_style_bg_color(kb, C_CARD2, LV_PART_ITEMS);
  lv_obj_set_style_bg_color(kb, C_ACC_BG, (lv_style_selector_t)LV_PART_ITEMS | LV_STATE_PRESSED);
  lv_obj_set_style_border_color(kb, C_ACC, LV_PART_ITEMS);
  lv_obj_set_style_border_width(kb, 1, LV_PART_ITEMS);
  lv_obj_set_style_radius(kb, 7, LV_PART_ITEMS);
  lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
  lv_obj_set_style_text_color(kb, C_ACC, LV_PART_ITEMS);
  lv_obj_set_style_text_font(kb, F22, LV_PART_ITEMS);
  lv_obj_add_event_cb(kb, cb_kp_key, LV_EVENT_VALUE_CHANGED, nullptr);

  kp_refresh();
  kp_hint();
}

// --- Message de demarrage : dimensions absentes ou incompletes -------------- //
static lv_obj_t* g_dimAsk;

static void cb_dims_later(lv_event_t*) {
  if (g_dimAsk) { lv_obj_del_async(g_dimAsk); g_dimAsk = nullptr; }
}

static void cb_dims_fill(lv_event_t* e) {
  cb_dims_later(e);
  show_page(PG_SETTINGS);
  if (g_setList) lv_obj_scroll_to_y(g_setList, 0, LV_ANIM_OFF);
  // Ouvre directement le clavier sur le premier axe manquant, puis le suivant.
  for (uint8_t i = 0; i < 2; ++i) {
    if (g_workDim[i] <= 0) { g_kpChain = true; kp_open(i); return; }
  }
}

static void dims_prompt() {
  g_dimAsk = modal_backdrop();
  lv_obj_t* p = panel(g_dimAsk, 50, 56, 380, 208, 10, C_CARD, C_LINE);
  label(p, "Dimensions d'usinage", 16, 14, F18, C_TXT);
  lv_obj_t* t = label(p,
      "La zone utilisable de la machine n'est pas renseignee. Indiquez-la "
      "depuis le 0 du homing (X et Y, Z en option) : elle servira a verifier "
      "qu'une piece tient dans la machine.", 16, 46, F14, C_SUB);
  lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(t, 348);
  button(p, "Faire plus tard", 16, 148, 166, 44, F16, cb_dims_later, nullptr, C_CARD2, C_ACC);
  button(p, "Renseigner", 198, 148, 166, 44, F16, cb_dims_fill, nullptr, C_ACC_BG, C_ACC);
}

// ========================================================================== //
//  Capacite d'usinage : la piece tient-elle dans la zone de la machine ?
// ========================================================================== //
// Repere machine apres homing : X et Y >= 0, Z <= 0 (cf. FluidNC::jog). Zone
// utile : X [0, dimX], Y [0, dimY], Z [-dimZ, 0] ; le bas en Z n'est controle
// que si dimZ est renseigne, le haut (0 machine) toujours. Un point du
// programme est en machine a WCO + cote piece (WCO = MPos - WPos, rapporte par
// FluidNC). L'encombrement vient du cache des miniatures (gthumb::Extents) et
// compte tous les deplacements, rapides G0 compris.
enum : uint8_t { FIT_OK = ST_OK, FIT_WARN = ST_WARN, FIT_OVER = ST_ERR };
static const float FIT_TOL  = 0.05f;   // mm : arrondis des cotes et du WCO
static const int   FIT_NMSG = 6;

struct Fit {
  uint8_t state;                 // FIT_*
  bool    dims;                  // dimensions X/Y renseignees
  bool    analysed;              // encombrement lu dans le cache
  bool    placed;                // homing + zero piece : position machine connue
  gthumb::Extents ext;
  float   wco[3];
  float   mn[3], mx[3];          // encombrement en coordonnees machine (axes de `mask`)
  uint8_t mask;
  char    msg[FIT_NMSG][48];     // depassements d'abord, puis reserves
  uint8_t n, nOver;
};
static Fit g_fit;

static void fit_msg(bool over, const char* fmt, ...) {
  if (g_fit.n >= FIT_NMSG) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_fit.msg[g_fit.n++], sizeof g_fit.msg[0], fmt, ap);
  va_end(ap);
  if (over) ++g_fit.nOver;
}

static void fit_put(int i, float v) {
  const uint8_t b = (uint8_t)(1u << i);
  if (!(g_fit.mask & b)) { g_fit.mn[i] = g_fit.mx[i] = v; g_fit.mask |= b; return; }
  if (v < g_fit.mn[i]) g_fit.mn[i] = v;
  if (v > g_fit.mx[i]) g_fit.mx[i] = v;
}

static void fit_compute(const char* path) {
  Fit& f = g_fit;
  memset(&f, 0, sizeof f);
  f.dims     = dims_complete();
  f.analysed = gthumb::readExtents(path, &f.ext);
  if (!f.dims || !f.analysed) { f.state = FIT_WARN; return; }

  const gthumb::Extents& e = f.ext;
  const MachineStatus& st  = g_fluid->status();
  f.placed = g_fluid->isHomed() && g_fluid->isWorkZeroSet();
  for (int i = 0; i < 3; ++i) {
    f.wco[i] = st.mpos[i] - st.wpos[i];
    const uint8_t b = (uint8_t)(1u << i);
    if (f.placed && (e.wmask & b)) { fit_put(i, e.wmin[i] + f.wco[i]); fit_put(i, e.wmax[i] + f.wco[i]); }
    if (e.mmask & b)               { fit_put(i, e.mmin[i]);            fit_put(i, e.mmax[i]); }  // G53
  }

  // Depassements (coordonnees machine)
  const float dimZ = g_workDim[2];
  for (int i = 0; i < 2; ++i) {
    if (!(f.mask & (1u << i))) continue;
    if (f.mn[i] < -FIT_TOL)
      fit_msg(true, "%c- depasse de %.1f mm", DIM_AX[i], -f.mn[i]);
    if (f.mx[i] > g_workDim[i] + FIT_TOL)
      fit_msg(true, "%c+ depasse de %.1f mm", DIM_AX[i], f.mx[i] - g_workDim[i]);
  }
  if (f.mask & 0x04) {
    if (f.mx[2] > FIT_TOL)
      fit_msg(true, "Z trop haut de %.1f mm", f.mx[2]);
    if (dimZ > 0 && f.mn[2] < -dimZ - FIT_TOL)
      fit_msg(true, "Z trop profond de %.1f mm", -dimZ - f.mn[2]);
  }
  // Sans zero piece, la taille du programme doit au moins tenir dans la zone.
  if (!f.placed) {
    for (int i = 0; i < 3; ++i) {
      if (!(e.wmask & (1u << i)) || g_workDim[i] <= 0) continue;
      const float over = (e.wmax[i] - e.wmin[i]) - g_workDim[i];
      if (over > FIT_TOL) fit_msg(true, "%c trop grand de %.1f mm", DIM_AX[i], over);
    }
  }

  // Reserves : le resultat ne peut pas etre garanti
  if (!f.placed) fit_msg(false, "Zero piece non defini");
  char miss[8];
  int  nm = 0;
  for (int i = 0; i < 3; ++i)
    if (!(e.wmask & (1u << i))) { miss[nm++] = DIM_AX[i]; miss[nm++] = ' '; }
  if (nm) { miss[nm - 1] = 0; fit_msg(false, "Cotes %s non determinees", miss); }
  if (e.flags & gthumb::EXT_OFFSET) fit_msg(false, "G92/G10/G43.1 dans le fichier");
  const uint8_t otherWcs = e.wcsMask & (uint8_t)~(1u << st.wcs);
  for (int k = 0; k < 6; ++k) {
    if (otherWcs & (1u << k)) { fit_msg(false, "Repere G%d dans le fichier", 54 + k); break; }
  }

  f.state = f.nOver ? FIT_OVER : (f.n ? FIT_WARN : FIT_OK);
}

static lv_color_t fit_color(uint8_t state) {
  return state == FIT_OVER ? C_ERR : (state == FIT_WARN ? C_WARN : C_OK);
}

static void fit_rect(int x, int y, int w, int h, lv_color_t c, lv_opa_t opa, lv_color_t bd) {
  lv_obj_t* o = panel(g_fitPlan, x, y, w, h, 0, c, bd);
  lv_obj_set_style_bg_opa(o, opa, 0);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
}

// Mini plan, vue de dessus, Y vers le haut : zone machine (0,0 en bas a gauche),
// rectangle de la piece a sa place, croix sur le zero piece. Le cadre englobe la
// zone ET la piece, pour qu'un depassement reste visible.
static void fit_draw_plan(lv_color_t partColor) {
  lv_obj_clean(g_fitPlan);
  const Fit& f = g_fit;
  if (!f.dims) return;
  const float zx = g_workDim[0], zy = g_workDim[1];
  const bool  part = f.analysed && f.placed && (f.mask & 0x03) == 0x03;
  float x0 = 0, y0 = 0, x1 = zx, y1 = zy;
  if (part) {
    x0 = fminf(x0, f.mn[0]); x1 = fmaxf(x1, f.mx[0]);
    y0 = fminf(y0, f.mn[1]); y1 = fmaxf(y1, f.mx[1]);
  }
  const float W = FIT_PLAN_W - 2, H = FIT_PLAN_H - 2;
  const float s  = fminf(W / (x1 - x0), H / (y1 - y0));
  const float ox = 1 + (W - (x1 - x0) * s) * 0.5f;
  const float oy = 1 + (H - (y1 - y0) * s) * 0.5f;
  auto PX = [&](float x) { return (int)lroundf(ox + (x - x0) * s); };
  auto PY = [&](float y) { return (int)lroundf(oy + (y1 - y) * s); };

  fit_rect(PX(0), PY(zy), PX(zx) - PX(0), PY(0) - PY(zy), C_CARD2, LV_OPA_COVER, C_SUB);
  if (part) {
    int w = PX(f.mx[0]) - PX(f.mn[0]), h = PY(f.mn[1]) - PY(f.mx[1]);
    fit_rect(PX(f.mn[0]), PY(f.mx[1]), w < 2 ? 2 : w, h < 2 ? 2 : h, partColor, LV_OPA_40, partColor);
  }
  if (f.analysed && f.placed) {                         // zero piece
    const int cx = PX(f.wco[0]), cy = PY(f.wco[1]);
    fit_rect(cx - 5, cy, 11, 1, C_TXT, LV_OPA_COVER, C_TXT);
    fit_rect(cx, cy - 5, 1, 11, C_TXT, LV_OPA_COVER, C_TXT);
  }
}

// Etat « Zone usinage », mini plan et verdict de l'ecran DETAIL.
static void fit_show_detail() {
  if (!g_fitPlan) return;
  const Fit& f = g_fit;
  const gthumb::Extents& e = f.ext;
  const lv_color_t col = fit_color(f.state);

  set_status(g_detailFitIcon, f.state);

  fit_draw_plan(f.state == FIT_OK ? C_ACC : col);

  const char* l1;
  char l2[48] = "";
  if (!f.dims) {
    l1 = "Dimensions non renseignees";
    snprintf(l2, sizeof l2, "a renseigner dans REGL");
  } else if (!f.analysed) {
    l1 = "Fichier non analyse";
  } else {
    l1 = f.n ? f.msg[0] : "Tient dans la zone";
    const bool xy = (e.wmask & 0x03) == 0x03;
    if (f.nOver > 1) {
      const char* s = f.nOver > 2 ? "s" : "";
      snprintf(l2, sizeof l2, "+ %u autre%s depassement%s", (unsigned)(f.nOver - 1), s, s);
    } else if (!f.placed && !f.nOver && xy) {
      // Plage du zero piece (coordonnees machine) qui garde la piece dans la
      // zone ; le zero lui-meme doit y etre (lancement : G0 X0 Y0).
      float lo[2], hi[2];
      for (int i = 0; i < 2; ++i) {
        lo[i] = fmaxf(0.0f, -e.wmin[i]);
        hi[i] = fminf(g_workDim[i], g_workDim[i] - e.wmax[i]);
      }
      // Arrondi vers l'interieur, a la tolerance pres (un arc donne -1e-14, pas 0).
      if (lo[0] <= hi[0] && lo[1] <= hi[1])
        snprintf(l2, sizeof l2, "zero X %.0f..%.0f Y %.0f..%.0f",
                 ceilf(lo[0] - FIT_TOL), floorf(hi[0] + FIT_TOL),
                 ceilf(lo[1] - FIT_TOL), floorf(hi[1] + FIT_TOL));
    } else if (xy) {
      if (e.wmask & 0x04)
        snprintf(l2, sizeof l2, "taille %.0f x %.0f x %.0f mm", e.wmax[0] - e.wmin[0],
                 e.wmax[1] - e.wmin[1], e.wmax[2] - e.wmin[2]);
      else
        snprintf(l2, sizeof l2, "taille %.0f x %.0f mm", e.wmax[0] - e.wmin[0], e.wmax[1] - e.wmin[1]);
    }
  }
  lv_label_set_text(g_fitLine1, l1);
  lv_obj_set_style_text_color(g_fitLine1, col, 0);
  lv_label_set_text(g_fitLine2, l2);
}

// --- Avertissement au lancement : piece hors zone ---------------------------- //
// Le bouton qui force le lancement reste grise pendant un decompte de
// FIT_FORCE_DELAY secondes, affiche dans son libelle.
static lv_obj_t*     g_fitPop;           // voile du popup (nullptr = ferme)
static lv_obj_t*     g_fitPopGo;         // « Je sais ce que je fais... »
static lv_timer_t*   g_fitTimer;
static uint8_t       g_fitLeft;          // secondes restantes avant de pouvoir forcer
static const uint8_t FIT_FORCE_DELAY = 10;
static const char*   FIT_FORCE_TXT   = "Je sais ce que je fais, lancer quand meme !";

static void fit_pop_close() {
  if (g_fitTimer) { lv_timer_del(g_fitTimer); g_fitTimer = nullptr; }
  if (g_fitPop)   { lv_obj_del_async(g_fitPop); g_fitPop = nullptr; }
  g_fitPopGo = nullptr;
}

static void fit_force_label() {
  if (!g_fitPopGo) return;
  lv_obj_t* l = lv_obj_get_child(g_fitPopGo, 0);
  if (g_fitLeft) {
    char b[64];
    snprintf(b, sizeof b, "%s (%u)", FIT_FORCE_TXT, (unsigned)g_fitLeft);
    lv_label_set_text(l, b);
  } else {
    lv_label_set_text(l, FIT_FORCE_TXT);
  }
}

static void fit_tick(lv_timer_t*) {
  if (!g_fitPopGo) return;
  if (g_fitLeft) --g_fitLeft;
  fit_force_label();
  if (g_fitLeft == 0) {
    lv_obj_clear_state(g_fitPopGo, LV_STATE_DISABLED);
    lv_obj_set_style_text_color(lv_obj_get_child(g_fitPopGo, 0), C_ERR, 0);
    lv_timer_del(g_fitTimer);              // LVGL 8.3 : suppression depuis son rappel admise
    g_fitTimer = nullptr;
  }
}

static void cb_fit_cancel(lv_event_t*) { fit_pop_close(); }

static void cb_fit_force(lv_event_t*) {
  if (g_fitLeft) return;                   // decompte en cours
  fit_pop_close();
  do_launch();
}

static void fit_popup() {
  fit_pop_close();
  g_fitPop = modal_backdrop();
  lv_obj_t* p = panel(g_fitPop, 24, 20, 432, 280, 10, C_CARD, C_ERR);
  label(p, "Piece hors zone d'usinage", 16, 12, F18, C_ERR);

  // Depassements en couleur de texte, reserves en orange (recolor LVGL).
  char warnTag[10];
  snprintf(warnTag, sizeof warnTag, "#%06lX ", (unsigned long)g_th->warn);
  char txt[FIT_NMSG * 60];
  size_t o = 0;
  txt[0] = 0;
  for (uint8_t i = 0; i < g_fit.n && o < sizeof txt; ++i) {
    const bool over = i < g_fit.nOver;
    o += snprintf(txt + o, sizeof txt - o, "%s%s%s%s", i ? "\n" : "",
                  over ? "" : warnTag, g_fit.msg[i], over ? "" : "#");
  }
  lv_obj_t* t = label(p, txt, 16, 42, F14, C_TXT);
  lv_label_set_recolor(t, true);
  lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(t, 400);

  lv_obj_t* n = label(p, "La machine risque de buter en fin de course ou de declencher "
                         "une alarme de limites.", 16, 146, F12, C_SUB);
  lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(n, 400);

  button(p, "Annuler", 16, 182, 400, 42, F16, cb_fit_cancel, nullptr, C_ACC_BG, C_ACC);

  g_fitPopGo = button(p, "", 16, 232, 400, 36, F14, cb_fit_force, nullptr,
                      C_ERR_BG, C_ERR);
  lv_obj_set_style_bg_color(g_fitPopGo, C_ERR_PR, LV_STATE_PRESSED);
  lv_obj_set_style_bg_color(g_fitPopGo, C_RAIL, LV_STATE_DISABLED);       // grise = desactive
  lv_obj_set_style_border_color(g_fitPopGo, C_BORDER, LV_STATE_DISABLED);
  lv_obj_add_state(g_fitPopGo, LV_STATE_DISABLED);
  lv_obj_set_style_text_color(lv_obj_get_child(g_fitPopGo, 0), C_MUTE, 0);
  g_fitLeft = FIT_FORCE_DELAY;
  fit_force_label();
  g_fitTimer = lv_timer_create(fit_tick, 1000, nullptr);
}

// « Lancer l'usinage » : recalcule (le zero piece a pu changer depuis
// l'ouverture de l'ecran), puis lance ou avertit.
static void fit_launch_request() {
  if (!(g_fluid->isHomed() && g_fluid->isWorkZeroSet())) return;
  fit_compute(g_selPath);
  fit_show_detail();
  if (g_fit.state == FIT_OVER) fit_popup();
  else                         do_launch();
}

// --- Mode clair / sombre ---------------------------------------------------- //
// L'interrupteur de REGL ouvre une confirmation : le mode est enregistre puis
// l'ecran redemarre (les couleurs sont figees a la construction des pages).
// Impossible pendant un usinage. Annuler remet l'interrupteur en place.
static lv_obj_t* g_themeSw  = nullptr;
static lv_obj_t* g_themePop = nullptr;

static void theme_pop_close() {
  if (g_themePop) { lv_obj_del_async(g_themePop); g_themePop = nullptr; }
}

static void cb_theme_cancel(lv_event_t*) {
  theme_pop_close();
  if (!g_themeSw) return;
  if (g_lightMode) lv_obj_add_state(g_themeSw, LV_STATE_CHECKED);
  else             lv_obj_clear_state(g_themeSw, LV_STATE_CHECKED);
}

static void cb_theme_restart(lv_event_t*) {
  if (g_job && g_job->isActive()) return;
  Preferences prefs;
  prefs.begin("ui", false);
  prefs.putBool("light", !g_lightMode);
  prefs.end();
  delay(120);
  ESP.restart();
}

static void theme_popup(bool toLight) {
  theme_pop_close();
  const bool busy = g_job && g_job->isActive();
  g_themePop = modal_backdrop();
  lv_obj_t* p = panel(g_themePop, 50, 75, 380, 170, 10, C_CARD, C_LINE);
  label(p, toLight ? "Passer en mode clair ?" : "Passer en mode sombre ?", 16, 14, F18, C_TXT);
  lv_obj_t* t = label(p, busy ? "Usinage en cours : redemarrage impossible.\n"
                                "Reessayez a la fin de l'usinage."
                              : "L'ecran redemarre pour appliquer le mode.\n"
                                "Le homing sera a refaire.",
                      16, 46, F14, C_SUB);
  lv_obj_set_style_text_line_space(t, 4, 0);
  button(p, "Annuler", 16, 104, 166, 44, F16, cb_theme_cancel, nullptr, C_CARD2, C_ACC);
  lv_obj_t* go = button(p, "Redemarrer", 196, 104, 166, 44, F16, cb_theme_restart, nullptr,
                        C_ACC_BG, C_ACC);
  if (busy) {                                          // grise = desactive
    lv_obj_add_state(go, LV_STATE_DISABLED);
    lv_obj_set_style_bg_color(go, C_RAIL, LV_STATE_DISABLED);
    lv_obj_set_style_border_color(go, C_BORDER, LV_STATE_DISABLED);
    lv_obj_set_style_text_color(lv_obj_get_child(go, 0), C_MUTE, 0);
  }
}

static void cb_theme_switch(lv_event_t* e) {
  const bool want = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  if (want == g_lightMode) { theme_pop_close(); return; }
  theme_popup(want);
}

static void build_settings(lv_obj_t* parent) {
  lv_obj_t* bar = panel(parent, 0, 0, 418, 40, 0, C_RAIL, C_BORDER);
  lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
  label(bar, "Reglages", 12, 11, F16, C_TXT);

  // Liste defilante sous l'en-tete, ascenseur a droite. Les cartes s'empilent
  // en colonne (leurs positions x/y sont ignorees par la mise en page flex).
  lv_obj_t* list = lv_obj_create(parent);
  g_setList = list;
  lv_obj_set_pos(list, 0, 40);
  lv_obj_set_size(list, 418, 280);
  lv_obj_set_style_bg_color(list, C_BG, 0);
  lv_obj_set_style_border_width(list, 0, 0);
  lv_obj_set_style_radius(list, 0, 0);
  lv_obj_set_style_pad_top(list, 8, 0);
  lv_obj_set_style_pad_bottom(list, 8, 0);
  lv_obj_set_style_pad_left(list, 12, 0);
  lv_obj_set_style_pad_right(list, 12, 0);
  lv_obj_set_style_pad_row(list, 6, 0);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_scroll_dir(list, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ON);
  lv_obj_set_style_width(list, 6, LV_PART_SCROLLBAR);
  lv_obj_set_style_pad_right(list, 3, LV_PART_SCROLLBAR);
  lv_obj_set_style_pad_top(list, 8, LV_PART_SCROLLBAR);
  lv_obj_set_style_pad_bottom(list, 8, LV_PART_SCROLLBAR);
  lv_obj_set_style_radius(list, 3, LV_PART_SCROLLBAR);
  lv_obj_set_style_bg_color(list, C_ACC, LV_PART_SCROLLBAR);
  lv_obj_set_style_bg_opa(list, LV_OPA_COVER, LV_PART_SCROLLBAR);
  parent = list;   // les cartes ci-dessous sont creees dans la liste

  // Dimensions d'usinage (en tete : le message de demarrage y renvoie)
  lv_obj_t* cd = panel(parent, 12, 0, 394, 88, 8, C_CARD, C_BORDER);
  label(cd, "Dimensions d'usinage", 12, 6, F14, C_TXT);
  g_dimSub = label(cd, "", 12, 24, F12, C_MUTE);
  lv_label_set_recolor(g_dimSub, true);
  for (int i = 0; i < 3; ++i) {
    g_dimBtn[i] = button(cd, "", 12 + i * 126, 44, 118, 36, F16, cb_dim_edit,
                         (void*)(intptr_t)i, C_CARD2, C_ACC);
  }
  refresh_dims();

  // Calibration tactile
  lv_obj_t* c2 = panel(parent, 12, 106, 394, 40, 8, C_CARD, C_BORDER);
  label(c2, "Calibration tactile", 12, 6, F14, C_TXT);
  label(c2, "recaler le pointage resistif", 12, 24, F12, C_MUTE);
  button(c2, "Lancer", 290, 6, 90, 26, F14, cb_calibrate, nullptr, C_CARD2, C_ACC);

  // Sensibilite Nunchuk
  lv_obj_t* c4 = panel(parent, 12, 212, 394, 54, 8, C_CARD, C_BORDER);
  label(c4, "Sensibilite Nunchuk", 12, 6, F14, C_TXT);
  label(c4, "vitesse max. du deplacement manuel", 12, 22, F12, C_MUTE);

  lv_obj_t* sliderN = lv_slider_create(c4);
  lv_obj_set_size(sliderN, 370, 8);
  lv_obj_set_pos(sliderN, 12, 38);
  lv_slider_set_range(sliderN, 1, 100);
  lv_slider_set_value(sliderN, g_nunchukSensitivity, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(sliderN, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(sliderN, C_ACC,  LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(sliderN, C_ACC,  LV_PART_KNOB);
  
  auto cb_nunchuk_sens = [](lv_event_t* e) {
    lv_obj_t* s = lv_event_get_target(e);
    int v = lv_slider_get_value(s);
    g_nunchukSensitivity = v;
    
    if (e->code == LV_EVENT_RELEASED) {
      Preferences prefs;
      prefs.begin("ui", false);
      prefs.putInt("nunchuk_sens", v);
      prefs.end();
    }
  };
  lv_obj_add_event_cb(sliderN, cb_nunchuk_sens, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(sliderN, cb_nunchuk_sens, LV_EVENT_RELEASED, nullptr);

  // Pointeur laser : option (interrupteur), mesure assistee du decalage et
  // intensite de la croix (PWM).
  lv_obj_t* c6 = panel(parent, 12, 272, 394, 64, 8, C_CARD, C_BORDER);
  label(c6, "Pointeur laser", 12, 6, F14, C_TXT);
  g_laserSub = label(c6, "", 12, 24, F12, C_MUTE);
  lv_label_set_recolor(g_laserSub, true);
  refresh_laser_sub();
  lv_obj_t* sw = lv_switch_create(c6);
  lv_obj_set_pos(sw, 234, 9);
  lv_obj_set_size(sw, 44, 22);
  lv_obj_set_style_bg_color(sw, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(sw, C_ACC, (lv_style_selector_t)LV_PART_INDICATOR | LV_STATE_CHECKED);
  lv_obj_set_style_bg_color(sw, C_KNOB, LV_PART_KNOB);
  if (g_laserEnabled) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, cb_laser_switch, LV_EVENT_VALUE_CHANGED, nullptr);
  button(c6, "Regler >", 290, 7, 90, 26, F14, cb_laser_regler, nullptr, C_CARD2, C_ACC);
  label(c6, "Intensite", 12, 44, F12, C_SUB);
  lv_obj_t* slL = lv_slider_create(c6);
  lv_obj_set_size(slL, 248, 8);
  lv_obj_set_pos(slL, 78, 48);
  lv_slider_set_range(slL, 1, 20);              // 5 a 100 %, pas de 5 %
  lv_slider_set_value(slL, g_laserPct / 5, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(slL, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(slL, C_ACC,  LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slL, C_ACC,  LV_PART_KNOB);
  lv_obj_add_event_cb(slL, cb_laser_power, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slL, cb_laser_power, LV_EVENT_PRESSING, nullptr);
  lv_obj_add_event_cb(slL, cb_laser_power, LV_EVENT_RELEASED, nullptr);
  g_laserPctLbl = label(c6, "", 338, 44, F12, C_TXT);
  lv_obj_set_width(g_laserPctLbl, 44);
  lv_obj_set_style_text_align(g_laserPctLbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_label_set_text_fmt(g_laserPctLbl, "%u %%", (unsigned)g_laserPct);

  // Intensite LED
  lv_obj_t* c3 = panel(parent, 12, 152, 394, 54, 8, C_CARD, C_BORDER);
  label(c3, "Intensite LED (WS2812)", 12, 6, F14, C_TXT);
  label(c3, "luminosite de la LED d'etat", 12, 22, F12, C_MUTE);

  lv_obj_t* slider = lv_slider_create(c3);
  lv_obj_set_size(slider, 370, 8);
  lv_obj_set_pos(slider, 12, 38);
  lv_slider_set_range(slider, 0, 255);
  lv_slider_set_value(slider, g_ledBright, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(slider, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(slider, C_ACC,  LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(slider, C_ACC,  LV_PART_KNOB);
  
  auto cb_led_brightness = [](lv_event_t* e) {
    lv_obj_t* s = lv_event_get_target(e);
    int v = lv_slider_get_value(s);
    led_set_brightness((uint8_t)v);
    
    if (e->code == LV_EVENT_RELEASED) {
      Preferences prefs;
      prefs.begin("ui", false);
      prefs.putUChar("led_bright", (uint8_t)v);
      prefs.end();
    }
  };
  lv_obj_add_event_cb(slider, cb_led_brightness, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slider, cb_led_brightness, LV_EVENT_RELEASED, nullptr);

  // Mode clair (interrupteur) — applique apres redemarrage, sur confirmation.
  lv_obj_t* c7 = panel(parent, 12, 0, 394, 40, 8, C_CARD, C_BORDER);
  label(c7, "Mode clair", 12, 6, F14, C_TXT);
  label(c7, "fond clair, applique au redemarrage", 12, 24, F12, C_MUTE);
  g_themeSw = lv_switch_create(c7);
  lv_obj_set_pos(g_themeSw, 338, 9);
  lv_obj_set_size(g_themeSw, 44, 22);
  lv_obj_set_style_bg_color(g_themeSw, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(g_themeSw, C_ACC, (lv_style_selector_t)LV_PART_INDICATOR | LV_STATE_CHECKED);
  lv_obj_set_style_bg_color(g_themeSw, C_KNOB, LV_PART_KNOB);
  if (g_lightMode) lv_obj_add_state(g_themeSw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(g_themeSw, cb_theme_switch, LV_EVENT_VALUE_CHANGED, nullptr);

  // Couleur de reference (accent) — en fin de liste ; appliquee apres redemarrage.
  lv_obj_t* c5 = panel(parent, 12, 48, 394, 52, 8, C_CARD, C_BORDER);
  label(c5, "Couleur de reference", 12, 9, F16, C_TXT);
  label(c5, "accent de l'interface", 12, 30, F12, C_MUTE);

  // Liste d'options "Bleu\nCyan\n..." (statique : lv_dropdown garde le pointeur).
  static char accOpts[160];
  accOpts[0] = '\0';
  for (uint8_t i = 0; i < ACCENT_COUNT; ++i) {
    strcat(accOpts, g_accentPalette[i].name);
    if (i + 1 < ACCENT_COUNT) strcat(accOpts, "\n");
  }

  lv_obj_t* dd = lv_dropdown_create(c5);
  lv_obj_set_pos(dd, 232, 11);
  lv_obj_set_size(dd, 150, 30);
  lv_dropdown_set_options_static(dd, accOpts);
  lv_dropdown_set_selected(dd, g_accentIdx);
  // Liste deroulante traitee comme un bouton : bordure et texte d'accent.
  lv_obj_set_style_bg_color(dd, C_CARD2, 0);
  lv_obj_set_style_border_color(dd, C_ACC, 0);
  lv_obj_set_style_border_width(dd, 1, 0);
  lv_obj_set_style_radius(dd, 7, 0);
  lv_obj_set_style_text_color(dd, C_ACC, 0);
  lv_obj_set_style_text_font(dd, F14, 0);
  lv_obj_t* ddlist = lv_dropdown_get_list(dd);
  lv_obj_set_style_bg_color(ddlist, C_RAIL, 0);
  lv_obj_set_style_border_color(ddlist, C_LINE, 0);
  lv_obj_set_style_text_color(ddlist, C_TXT, 0);
  lv_obj_set_style_text_font(ddlist, F14, 0);

  // Selection : validation + sauvegarde immediate en NVS, puis redemarrage
  // (C_ACC etant fige a la construction des pages, le reboot applique la couleur).
  lv_obj_add_event_cb(dd, [](lv_event_t* e) {
    lv_obj_t* d = lv_event_get_target(e);
    uint8_t sel = (uint8_t)lv_dropdown_get_selected(d);
    if (sel == g_accentIdx) return;            // pas de changement -> rien a faire
    Preferences prefs;
    prefs.begin("ui", false);
    prefs.putUChar("accent_idx", sel);         // persiste la couleur de reference
    prefs.end();
    delay(120);
    ESP.restart();                             // reboot pour appliquer l'accent
  }, LV_EVENT_VALUE_CHANGED, nullptr);
}

// ========================================================================== //
//  Init + mises a jour
// ========================================================================== //
void ui_init(FluidNC* fluid, JobRunner* job) {
  g_fluid = fluid;
  g_job   = job;

  Preferences prefs;
  prefs.begin("ui", false);
  if (!prefs.isKey("probe_thk")) {
    prefs.putFloat("probe_thk", 20.0f);
  }
  g_probeThk = prefs.getFloat("probe_thk", 20.0f);
  
  if (!prefs.isKey("led_bright")) {
    prefs.putUChar("led_bright", 255);
  }
  g_ledBright = prefs.getUChar("led_bright", 255);
  led_set_brightness(g_ledBright);
  
  if (!prefs.isKey("nunchuk_sens")) {
    prefs.putInt("nunchuk_sens", 50);
  }
  g_nunchukSensitivity = prefs.getInt("nunchuk_sens", 50);

  // Mode clair / sombre puis couleur de reference (accent) : relus ici et
  // appliques AVANT toute construction d'UI, pour que rail/pages/boutons
  // prennent les bonnes couleurs (l'accent depend du mode).
  g_lightMode = prefs.getBool("light", false);
  g_th = g_lightMode ? &THEME_LIGHT : &THEME_DARK;
  if (!prefs.isKey("accent_idx")) {
    prefs.putUChar("accent_idx", ACCENT_DEFAULT);
  }
  apply_accent(prefs.getUChar("accent_idx", ACCENT_DEFAULT));

  // Pointeur laser : option coupee par defaut, decalage nul.
  g_laserEnabled = prefs.getBool("laser_en", false);
  g_laserOfs[0]  = prefs.getFloat("laser_dx", 0.0f);
  g_laserOfs[1]  = prefs.getFloat("laser_dy", 0.0f);
  g_orgByLaser   = prefs.getBool("org_laser", false);
  // Intensite de la croix : 5 a 100 % par pas de 5, pleine puissance par defaut.
  g_laserPct = prefs.getUChar("laser_pct", 100);
  if (g_laserPct < 5 || g_laserPct > 100) g_laserPct = 100;
  g_laserPct -= g_laserPct % 5;
  g_fluid->setLaserPower(g_laserPct);

  // Dimensions d'usinage : 0 = non renseigne.
  for (int i = 0; i < 3; ++i) {
    g_workDim[i] = prefs.getFloat(DIM_NVS[i], 0.0f);
    if (!(g_workDim[i] > 0.0f && g_workDim[i] <= DIM_MAX)) g_workDim[i] = 0.0f;
  }
  g_fluid->setWorkZone(g_workDim);    // zone des jogs apres homing

  prefs.end();

  // Theme LVGL neutralise : sans cela, le theme par defaut applique un BLEU fixe
  // aux sliders, scrollbars et surbrillances (independamment de nos #define).
  // Primaire = accent courant, secondaire = gris neutre, mode sombre ou clair.
  lv_disp_t* disp = lv_disp_get_default();
  lv_theme_t* th = lv_theme_default_init(disp, C_ACC,
                                         lv_palette_main(LV_PALETTE_GREY),
                                         g_th->dark, LV_FONT_DEFAULT);
  lv_disp_set_theme(disp, th);

  lv_obj_t* scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, C_BG, 0);
  lv_obj_set_style_pad_all(scr, 0, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  build_rail(scr);

  // Conteneur de contenu (a droite du rail)
  g_content = lv_obj_create(scr);
  lv_obj_set_pos(g_content, 62, 0);
  lv_obj_set_size(g_content, 418, 320);
  lv_obj_set_style_bg_color(g_content, C_BG, 0);
  lv_obj_set_style_border_width(g_content, 0, 0);
  lv_obj_set_style_pad_all(g_content, 0, 0);
  lv_obj_clear_flag(g_content, LV_OBJ_FLAG_SCROLLABLE);

  for (int i = 0; i < PG_COUNT; ++i) {
    g_pages[i] = lv_obj_create(g_content);
    lv_obj_set_pos(g_pages[i], 0, 0);
    lv_obj_set_size(g_pages[i], 418, 320);
    lv_obj_set_style_bg_color(g_pages[i], C_BG, 0);
    lv_obj_set_style_border_width(g_pages[i], 0, 0);
    lv_obj_set_style_pad_all(g_pages[i], 0, 0);
    lv_obj_clear_flag(g_pages[i], LV_OBJ_FLAG_SCROLLABLE);
  }

  build_pilot(g_pages[PG_PILOT]);
  build_orig(g_pages[PG_ORIG]);
  build_files(g_pages[PG_FILES]);
  build_detail(g_pages[PG_DETAIL]);
  build_job(g_pages[PG_JOB]);
  build_probe(g_pages[PG_PROBE]);
  build_settings(g_pages[PG_SETTINGS]);
  build_mesure(g_pages[PG_MESURE]);

  show_page(PG_PILOT);

  // Apres le splash : invite a renseigner la zone utilisable si X ou Y manque
  // (a chaque demarrage tant que ce n'est pas fait ; « Faire plus tard » ferme).
  if (!dims_complete()) dims_prompt();
}

static void fmt_mmss(uint32_t ms, char* out, size_t n) {
  uint32_t s = ms / 1000; snprintf(out, n, "%02lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

void ui_update(const MachineStatus& st) {
  bool zeroSet = g_fluid->isWorkZeroSet();
  for (int i = 0; i < 3; ++i) {
    char b[20];
    snprintf(b, sizeof(b), "%.2f", st.mpos[i]);
    lv_label_set_text(g_lblMach[i], b);
    if (zeroSet) { snprintf(b, sizeof(b), "%.2f", st.wpos[i]); lv_label_set_text(g_lblPiece[i], b); }
    else         { lv_label_set_text(g_lblPiece[i], "?.??"); }
  }

  const char* txt = "----"; lv_color_t col = C_MUTE;
  switch (st.state) {
    case MachineState::Idle:  txt = "PRET";  col = C_ACC; break;
    case MachineState::Run:   txt = "RUN";   col = C_ACC; break;
    case MachineState::Jog:   txt = "JOG";   col = C_ACC; break;
    case MachineState::Hold:  txt = "HOLD";  col = C_WARN; break;
    case MachineState::Alarm: txt = "ALARM"; col = C_ERR; break;
    case MachineState::Door:  txt = "DOOR";  col = C_WARN; break;
    case MachineState::Home:  txt = "HOME";  col = C_ACC; break;
    case MachineState::Sleep: txt = "SLEEP"; col = C_MUTE; break;
    case MachineState::Check: txt = "CHECK"; col = C_ACC; break;
    default: break;
  }
  if (g_lblState) lv_label_set_text(g_lblState, txt);
  lv_obj_set_style_text_color(g_lblState, C_TXT, 0);             // texte du voyant en blanc
  if (g_dotState) lv_obj_set_style_bg_color(g_dotState, col, 0); // couleur d'etat sur la pastille

  if (g_btnUnlock) {
    if (st.state == MachineState::Alarm) {
      lv_obj_clear_state(g_btnUnlock, LV_STATE_DISABLED);
    } else {
      lv_obj_add_state(g_btnUnlock, LV_STATE_DISABLED);
    }
  }

  // Mesure du decalage : position broche + decalage en direct (etape 1 faite).
  if (g_curPage == PG_MESURE) {
    char b[40];
    snprintf(b, sizeof(b), "X %.2f    Y %.2f", st.mpos[0], st.mpos[1]);
    if (g_mesPosLbl) lv_label_set_text(g_mesPosLbl, b);
    if (g_mesStep == 1) refresh_mesure();
  }

  // Position live sur l'ecran d'usinage
  if (g_jobPosLbl) {
    char b[40]; snprintf(b, sizeof(b), "X%.1f  Y%.1f  Z%.1f", st.wpos[0], st.wpos[1], st.wpos[2]);
    lv_label_set_text(g_jobPosLbl, b);
  }

  // Track state transitions for probing during M6
  if (g_fluid->probeJustFinished()) {
    g_fluid->clearProbeJustFinished();
    if (g_job->probeRunningForM6()) {
      g_job->setProbeRunningForM6(false);
      show_page(PG_JOB);
    }
  } else if (g_job->probeRunningForM6() && st.state == MachineState::Alarm) {
    g_job->setProbeRunningForM6(false);
  }

  // Update Pause button text
  if (g_jobBtnPause) {
    static bool lastPausedState = false;
    bool currentPausedState = false;
    
    if (g_job->isActive() && g_job->isPaused()) {
      if (g_job->m6State() == JobRunner::M6State::WaitToolChange) {
        // Wait 20 seconds before switching to 'Reprendre' to allow machine movement to finish
        if (millis() - g_job->pauseStartMs() >= 20000) {
          currentPausedState = true;
        } else {
          currentPausedState = false;
        }
      } else {
        currentPausedState = true;
      }
    }

    if (currentPausedState != lastPausedState) {
      lv_obj_t* l = lv_obj_get_child(g_jobBtnPause, 0);
      if (l) lv_label_set_text(l, currentPausedState ? "Reprendre" : "Pause");
      lastPausedState = currentPausedState;
    }
  }

  // Etat du Homing (coche verte sur bouton et voile de l'onglet ORIG)
  bool homed = g_fluid->isHomed();
  static bool lastHomed = false;
  static bool firstHomed = true;
  if (firstHomed || homed != lastHomed) {
    if (g_btnHoming) {
      lv_obj_t* l = lv_obj_get_child(g_btnHoming, 0);
      if (l) {
        if (homed) lv_label_set_text_fmt(l, "Homing  #%06lX " LV_SYMBOL_OK "#",
                                         (unsigned long)g_th->ok);
        else       lv_label_set_text(l, "Homing");
      }
    }
    if (g_origOverlay) {
      if (homed) lv_obj_add_flag(g_origOverlay, LV_OBJ_FLAG_HIDDEN);
      else       lv_obj_clear_flag(g_origOverlay, LV_OBJ_FLAG_HIDDEN);
    }
    firstHomed = false;
    lastHomed = homed;
  }
}

void ui_task() {
  manage_thumbnails();
  if (!g_job) return;

  laser_task();

  // Fin du message transitoire (refus) de l'ecran ORIG.
  if (g_origMsgUntil != 0 && (int32_t)(millis() - g_origMsgUntil) >= 0) {
    g_origMsgUntil = 0;
    refresh_orig();
  }

  // Bascule automatique : si le job se termine/erreur, mettre la barre a 100 %.
  if (g_job->isActive() || g_job->state() == JobRunner::State::Done) {
    uint8_t pct = g_job->progressPercent();
    lv_bar_set_value(g_jobBar, pct, LV_ANIM_OFF);

    char b[16]; snprintf(b, sizeof(b), "%u%%", pct);
    lv_label_set_text(g_jobPct, b);

    snprintf(b, sizeof(b), "L%lu/%lu", (unsigned long)g_job->lineNumber(),
             (unsigned long)g_job->totalLines());
    lv_label_set_text(g_jobLine, b);

    char el[8], re[8];
    uint32_t elapsed = g_job->elapsedMs();
    fmt_mmss(elapsed, el, sizeof(el));
    
    uint32_t remain = 0;
    if (g_jobEstTimeSec > 0) {
      uint32_t elapsedSec = elapsed / 1000;
      if (g_jobEstTimeSec > elapsedSec) remain = (g_jobEstTimeSec - elapsedSec) * 1000;
      else remain = 0;
    } else {
      remain = (pct > 0 && pct < 100)
                        ? (uint32_t)((uint64_t)elapsed * (100 - pct) / pct) : 0;
    }
    
    fmt_mmss(remain, re, sizeof(re));
    char t[40]; snprintf(t, sizeof(t), "ecoule %s\nrestant %s", el, re);
    lv_label_set_text(g_jobTimes, t);
  }

  // Basculer sur l'onglet Fichiers 30 secondes après la fin d'un usinage
  static JobRunner::State lastJobState = JobRunner::State::Idle;
  static uint32_t jobDoneTimeMs = 0;

  if (g_job->state() != lastJobState) {
    if (g_job->state() == JobRunner::State::Done) {
      jobDoneTimeMs = millis();
    }
    lastJobState = g_job->state();
  }

  if (g_job->state() == JobRunner::State::Done && jobDoneTimeMs != 0) {
    if (millis() - jobDoneTimeMs >= 30000) {
      jobDoneTimeMs = 0;
      show_page(PG_FILES);
    }
  }
}
