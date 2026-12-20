// GcodeThumb.cpp — génération de miniatures G-code (option A).
//
// Pipeline en deux passes sur le fichier (jamais chargé en RAM) :
//   1. boîte englobante des coupes (G1/G2/G3) -> échelle/centrage,
//   2. rastérisation des segments dans un tampon 1 bit/px.
// Le parsing est factorisé : streamFile() émet des segments via un callback
// (EmitFn) ; deux visiteurs s'y branchent (boîte englobante puis raster).
// La passe 1 relève en plus l'encombrement (Extents) stocké dans l'en-tête du
// cache, pour la vérification de la capacité d'usinage.
#include "GcodeThumb.h"

#include <SD.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <esp_task_wdt.h>

namespace gthumb {
namespace {

constexpr int   PAD           = 3;       // marge en pixels autour du tracé
constexpr float ARC_STEP_DEG  = 5.0f;    // pas d'interpolation des arcs
constexpr int   ARC_STEPS_MAX = 180;     // garde-fou sur les grands arcs
constexpr float DEG2RAD       = 0.01745329252f;
constexpr float kTwoPi        = 6.28318530718f;  // TWO_PI est déjà un macro d'Arduino.h
const char*     THUMB_DIR     = "/thumbs";
// Signature du format de cache. "CNTF" (sans encombrement) et "CNTG" (arcs
// G18/G19 approchés par leur corde) sont périmés : ces caches échouent à
// cacheValid() et sont régénérés au prochain scan.
const char      MAGIC[5]      = "CNTH";

// En-tête du fichier de cache (.thb). Compact, sans rembourrage.
struct __attribute__((packed)) ThumbHeader {
  char     magic[4];   // MAGIC
  uint16_t w, h;
  uint8_t  bpp;        // 8
  uint8_t  reserved;
  uint32_t srcSize;    // taille du G-code source (invalidation principale)
  uint32_t srcMtime;   // date de modif FAT (indice secondaire)
  uint32_t estTimeSec; // Temps d'usinage estimé
  Extents  ext;        // encombrement (capacité d'usinage)
};

// État modal du parseur G-code (persiste entre les lignes). Tout est en mm.
struct GState {
  float    x = 0, y = 0, z = 0;  // position pièce (départ supposé en 0,0,0 pour le tracé)
  bool     absolute = true;      // G90 (vs G91 relatif)
  bool     inch     = false;     // G20 (vs G21)
  int      motion   = 0;         // mode modal : 0..3, 38 = palpage G38.x, -1 = G80
  int      plane    = 17;        // G17 / G18 / G19
  float    feed     = 1000.0f;   // mm/min
  uint8_t  known    = 0;         // axes dont la position pièce est vraiment connue (bit 0 = X)
  Extents* ext      = nullptr;   // relevé de l'encombrement (passe 1 seulement)
};

// --- Encombrement -------------------------------------------------------------
inline void extPut(float* mn, float* mx, uint8_t& mask, int i, float v) {
  const uint8_t b = (uint8_t)(1u << i);
  if (!(mask & b)) { mn[i] = mx[i] = v; mask |= b; return; }
  if (v < mn[i]) mn[i] = v;
  if (v > mx[i]) mx[i] = v;
}

// Point atteint en coordonnées pièce ; seuls les axes de `mask` sont retenus.
inline void extWork(const GState& st, const float p[3], uint8_t mask) {
  if (!st.ext) return;
  for (int i = 0; i < 3; ++i)
    if (mask & (1u << i)) extPut(st.ext->wmin, st.ext->wmax, st.ext->wmask, i, p[i]);
}

// Callback recevant un segment en coordonnées « monde » (unités du fichier).
typedef void (*EmitFn)(void* ctx, float x0, float y0, float z0, float x1, float y1, float z1, int motion, float feed);

// --- Interpolation d'un arc G2/G3 en petits segments -----------------------
// Axes du plan de l'arc (premier, second) et axe linéaire (hélice) :
// G17 = X Y (Z), G18 = Z X (Y), G19 = Y Z (X). Dans cet ordre, G2 tourne en
// sens horaire vu depuis le côté positif de l'axe linéaire, comme en G17.
struct PlaneAxes { uint8_t a, b, l; };
inline PlaneAxes planeAxes(int plane) {
  if (plane == 18) return {2, 0, 1};
  if (plane == 19) return {1, 2, 0};
  return {0, 1, 2};
}

// `t` : arrivée (mm, pièce). `off` : I, J, K (centre = départ + offset, sur
// les deux axes du plan) ; `hasOff` : au moins l'un des deux est donné.
// `known` : axes connus au départ et à l'arrivée ; si les deux axes du plan
// le sont, l'arc compte dans l'encombrement (ses extrémités sont relevées par
// processLine()).
void emitArc(const GState& st, const float t[3], int dir, const float off[3],
             bool hasOff, bool hasR, float R, EmitFn emit, void* ctx, uint8_t known) {
  const PlaneAxes pa = planeAxes(st.plane);
  const float s[3] = {st.x, st.y, st.z};
  const float sa = s[pa.a], sb = s[pa.b];
  const float ea = t[pa.a], eb = t[pa.b];
  float ca, cb;
  if (hasOff) {                         // centre = départ + offset, toujours incrémental
    ca = sa + off[pa.a]; cb = sb + off[pa.b];
  } else if (hasR) {                    // arc défini par rayon
    const float da = ea - sa, db = eb - sb;
    const float d  = sqrtf(da * da + db * db);
    if (d < 1e-6f) return;              // dégénéré : R sans déplacement
    float hsq = R * R - d * d * 0.25f;
    if (hsq < 0) hsq = 0;
    const float h = sqrtf(hsq);
    const float ua = -db / d, ub = da / d;
    const float sign = (dir == 2 ? -1.0f : 1.0f) * (R < 0 ? -1.0f : 1.0f);
    ca = (sa + ea) * 0.5f + sign * h * ua;
    cb = (sb + eb) * 0.5f + sign * h * ub;
  } else {                              // ni offset ni R : on dégrade en ligne
    emit(ctx, st.x, st.y, st.z, t[0], t[1], t[2], st.motion, st.feed);
    return;
  }

  const float r = sqrtf((sa - ca) * (sa - ca) + (sb - cb) * (sb - cb));
  if (r < 1e-6f) { emit(ctx, st.x, st.y, st.z, t[0], t[1], t[2], st.motion, st.feed); return; }

  float a0 = atan2f(sb - cb, sa - ca);
  float a1 = atan2f(eb - cb, ea - ca);
  const bool fullCircle = hasOff && fabsf(ea - sa) < 1e-4f && fabsf(eb - sb) < 1e-4f;
  if (dir == 2) {                       // G2 horaire : balayage négatif
    if (a1 >= a0) a1 -= kTwoPi;
    if (fullCircle) a1 = a0 - kTwoPi;
  } else {                              // G3 antihoraire : balayage positif
    if (a1 <= a0) a1 += kTwoPi;
    if (fullCircle) a1 = a0 + kTwoPi;
  }

  const float sweep = a1 - a0;

  // Encombrement : un arc peut sortir du rectangle de ses extrémités. Ses points
  // extrêmes sont aux angles 0, 90, 180 et 270 degrés compris dans le balayage.
  const uint8_t planeMask = (uint8_t)((1u << pa.a) | (1u << pa.b));
  if (st.ext && (known & planeMask) == planeMask) {
    for (int k = 0; k < 4; ++k) {
      const float th = k * (kTwoPi * 0.25f);
      float d = sweep >= 0 ? th - a0 : a0 - th;     // avance dans le sens de l'arc
      d = fmodf(d, kTwoPi);
      if (d < 0) d += kTwoPi;
      if (d <= fabsf(sweep) + 1e-6f) {
        float p[3] = {0.0f, 0.0f, 0.0f};
        p[pa.a] = ca + r * cosf(th);
        p[pa.b] = cb + r * sinf(th);
        extWork(st, p, planeMask);
      }
    }
  }

  int steps = (int)ceilf(fabsf(sweep) / (ARC_STEP_DEG * DEG2RAD));
  if (steps < 2) steps = 2;
  if (steps > ARC_STEPS_MAX) steps = ARC_STEPS_MAX;

  float prev[3] = {s[0], s[1], s[2]};
  for (int i = 1; i <= steps; ++i) {
    const float a = a0 + sweep * i / steps;
    float p[3];
    p[pa.a] = ca + r * cosf(a);
    p[pa.b] = cb + r * sinf(a);
    p[pa.l] = s[pa.l] + (t[pa.l] - s[pa.l]) * i / steps;
    emit(ctx, prev[0], prev[1], prev[2], p[0], p[1], p[2], st.motion, st.feed);
    prev[0] = p[0]; prev[1] = p[1]; prev[2] = p[2];
  }
}

static bool parseFloat(char** pptr, float* outVal) {
  char* p = *pptr;
  while (*p == ' ' || *p == '\t') ++p;
  bool neg = false;
  if (*p == '-') { neg = true; ++p; }
  else if (*p == '+') { ++p; }
  float v = 0.0f;
  bool hasDig = false;
  while (*p >= '0' && *p <= '9') {
    v = v * 10.0f + (*p - '0');
    ++p; hasDig = true;
  }
  if (*p == '.' || *p == ',') {
    ++p;
    float frac = 1.0f;
    while (*p >= '0' && *p <= '9') {
      frac *= 0.1f;
      v += (*p - '0') * frac;
      ++p; hasDig = true;
    }
  }
  if (!hasDig) return false; // signale qu'aucun nombre n'a été lu
  *pptr = p;
  *outVal = neg ? -v : v;
  return true;
}

// Une ligne de G-code. Les mots sont d'abord tous relevés puis interprétés :
// en G-code leur ordre ne compte pas (« X10 G91 » est un déplacement relatif).
void processLine(char* s, GState& st, EmitFn emit, void* ctx) {
  float ax[3]  = {0, 0, 0};
  bool  has[3] = {false, false, false};
  float off[3]    = {0, 0, 0};                       // I, J, K (centre d'arc)
  bool  hasOff[3] = {false, false, false};
  float R = 0, F = 0;
  bool  hasR = false, hasF = false;
  int   gc[8];                                       // codes G x10 (G38.2 -> 382)
  int   ng = 0;
  bool  inParen = false;

  // 1) Relevé des mots
  for (char* p = s; *p;) {
    char c = *p;
    if (inParen) { if (c == ')') inParen = false; ++p; continue; }
    if (c == '(') { inParen = true; ++p; continue; }
    if (c == ';') break;                               // commentaire fin de ligne
    if (c >= 'a' && c <= 'z') c -= 32;                 // majuscule
    if (c < 'A' || c > 'Z') { ++p; continue; }

    const char letter = c;
    ++p;
    float val = 0.0f;
    if (!parseFloat(&p, &val)) continue;               // lettre sans nombre (M, T…)

    switch (letter) {
      case 'G': if (ng < 8) gc[ng++] = (int)lroundf(val * 10.0f); break;
      case 'X': ax[0] = val; has[0] = true; break;
      case 'Y': ax[1] = val; has[1] = true; break;
      case 'Z': ax[2] = val; has[2] = true; break;
      case 'I': off[0] = val; hasOff[0] = true; break;
      case 'J': off[1] = val; hasOff[1] = true; break;
      case 'K': off[2] = val; hasOff[2] = true; break;
      case 'R': R = val; hasR = true; break;
      case 'F': F = val; hasF = true; break;
      default: break;                                  // S, M, N, T, P, L… ignorés
    }
  }

  // 2) Codes G : modes de la ligne, puis commande non modale éventuelle
  int  motion   = st.motion;
  bool g53      = false;
  int  nonModal = 0;       // commande qui consomme les mots d'axes sans être un déplacement
  for (int k = 0; k < ng; ++k) {
    const int g = gc[k];
    switch (g) {
      case 0: case 10: case 20: case 30: motion = g / 10; break;
      case 382: case 383: case 384: case 385: motion = 38; break;
      case 800: motion = -1; break;
      case 900: st.absolute = true;  break;
      case 910: st.absolute = false; break;
      case 200: st.inch = true;  break;
      case 210: st.inch = false; break;
      case 170: case 180: case 190: st.plane = g / 10; break;
      case 530: g53 = true; break;
      case 540: case 550: case 560: case 570: case 580: case 590:
        if (st.ext) st.ext->wcsMask |= (uint8_t)(1u << (g / 10 - 54));
        break;
      case 100: case 280: case 281: case 300: case 301: case 920: case 921: case 431:
        nonModal = g;
        break;
      default: break;      // G4, G40, G49, G94… sans effet sur la position
    }
  }
  st.motion = motion;

  // 3) Unités : tout est ramené en mm
  const float k = st.inch ? 25.4f : 1.0f;
  for (int i = 0; i < 3; ++i) ax[i] *= k;
  for (int i = 0; i < 3; ++i) off[i] *= k;
  R *= k;
  if (hasF) st.feed = F * k;

  const bool anyAxis = has[0] || has[1] || has[2];
  float cur[3] = {st.x, st.y, st.z};

  // Cible en coordonnées pièce. Un axe devient connu sur une cote absolue (G90) ;
  // en relatif (G91), il reste connu s'il l'était.
  float   t[3];
  uint8_t knownAfter = st.known;
  for (int i = 0; i < 3; ++i) {
    t[i] = cur[i];
    if (!has[i]) continue;
    if (st.absolute) { t[i] = ax[i]; knownAfter |= (uint8_t)(1u << i); }
    else             { t[i] = cur[i] + ax[i]; }
  }

  if (nonModal) {
    switch (nonModal) {
      case 920:                                        // G92 : la position prend ces cotes
        for (int i = 0; i < 3; ++i)
          if (has[i]) { cur[i] = ax[i]; st.known |= (uint8_t)(1u << i); }
        if (anyAxis && st.ext) st.ext->flags |= EXT_OFFSET;
        break;
      case 921:                                        // G92.1 : décalage G92 annulé
        if (st.ext) st.ext->flags |= EXT_OFFSET;
        st.known = 0;
        break;
      case 100:                                        // G10 : origine modifiée
        if (st.ext) st.ext->flags |= EXT_OFFSET;
        for (int i = 0; i < 3; ++i) if (has[i]) st.known &= (uint8_t)~(1u << i);
        break;
      case 431:                                        // G43.1 : correction de longueur d'outil
        if (st.ext) st.ext->flags |= EXT_OFFSET;
        st.known &= (uint8_t)~0x04u;
        break;
      case 280: case 300:                              // G28 / G30 : point intermédiaire,
        if (anyAxis) {                                 // puis position mémorisée (machine)
          emit(ctx, st.x, st.y, st.z, t[0], t[1], t[2], 0, st.feed);
          extWork(st, t, knownAfter);
          for (int i = 0; i < 3; ++i) cur[i] = t[i];
        }
        st.known = 0;
        break;
      default: break;                                  // G28.1 / G30.1 : mémorisation seule
    }
    st.x = cur[0]; st.y = cur[1]; st.z = cur[2];
    return;
  }

  if (g53) {                                           // G53 : cotes machine, cette ligne seulement
    for (int i = 0; i < 3; ++i) {
      if (!has[i]) continue;
      if (st.ext) extPut(st.ext->mmin, st.ext->mmax, st.ext->mmask, i, ax[i]);
      st.known &= (uint8_t)~(1u << i);                 // cote pièce inconnue ensuite
    }
    return;
  }

  if (motion < 0) return;                              // G80 : pas de déplacement

  if (motion == 38) {                                  // palpage : arrêt au contact, cote finale inconnue
    for (int i = 0; i < 3; ++i) if (has[i]) knownAfter &= (uint8_t)~(1u << i);
    st.known = knownAfter;
    st.x = t[0]; st.y = t[1]; st.z = t[2];
    return;
  }

  const bool    isArc     = (motion == 2 || motion == 3);
  const bool    xyChanged = (t[0] != st.x) || (t[1] != st.y);
  const bool    zChanged  = (t[2] != st.z);
  const uint8_t knownBoth = st.known & knownAfter;

  if (isArc) {
    // Arc dans le plan G17, G18 ou G19. Les deux offsets du plan (I/J, I/K
    // ou J/K) sont optionnels indépendamment (l'absent vaut 0).
    const PlaneAxes pa = planeAxes(st.plane);
    const bool planeOff = hasOff[pa.a] || hasOff[pa.b];
    if (t[pa.a] != cur[pa.a] || t[pa.b] != cur[pa.b] || planeOff)
      emitArc(st, t, motion, off, planeOff, hasR, R, emit, ctx, knownBoth);
  } else if (xyChanged || zChanged) {
    emit(ctx, st.x, st.y, st.z, t[0], t[1], t[2], motion, st.feed);
  }
  // Point d'arrivée (ceux d'une droite sont entre le départ, déjà relevé, et l'arrivée)
  if (anyAxis) extWork(st, t, knownAfter);
  st.known = knownAfter;
  st.x = t[0]; st.y = t[1]; st.z = t[2];
}

// --- Lecture tamponnée du fichier, ligne par ligne -------------------------
void streamFile(File& f, EmitFn emit, void* ctx, int* lineCount = nullptr,
                Extents* ext = nullptr) {
  GState st;
  st.ext = ext;
  char    line[200];
  int     len = 0;
  uint8_t buf[512];

  while (f.available()) {
    esp_task_wdt_reset();
    const int n = f.read(buf, sizeof buf);
    if (n <= 0) break;
    for (int i = 0; i < n; ++i) {
      const char c = (char)buf[i];
      if (c == '\n' || c == '\r') {
        if (len > 0) {
          line[len] = '\0';
          processLine(line, st, emit, ctx);
          if (lineCount) (*lineCount)++;
          len = 0;
        }
      } else if (len < 199) {
        line[len++] = c;
      }
    }
  }
  if (len > 0) { line[len] = 0; processLine(line, st, emit, ctx); if (lineCount) (*lineCount)++; }
}

// --- Visiteur 1 : boîte englobante des coupes ------------------------------
struct BBox { float minx, miny, maxx, maxy; bool any; float timeSec; };

void bboxEmit(void* ctx, float x0, float y0, float z0, float x1, float y1, float z1, int motion, float feed) {
  BBox* b = (BBox*)ctx;
  
  float dx = x1 - x0;
  float dy = y1 - y0;
  float dz = z1 - z0;
  float dist = sqrtf(dx*dx + dy*dy + dz*dz);
  
  float f = (motion == 0) ? 2000.0f : feed;
  if (f <= 0) f = 1000.0f;
  b->timeSec += (dist / f) * 60.0f;

  bool cutting = (motion > 0) && (z0 <= 0.0f || z1 <= 0.0f);
  if (!cutting) return;
  
  const float xs[2] = {x0, x1}, ys[2] = {y0, y1};
  for (int k = 0; k < 2; ++k) {
    if (!b->any) { b->minx = b->maxx = xs[k]; b->miny = b->maxy = ys[k]; b->any = true; }
    else {
      if (xs[k] < b->minx) b->minx = xs[k];
      if (xs[k] > b->maxx) b->maxx = xs[k];
      if (ys[k] < b->miny) b->miny = ys[k];
      if (ys[k] > b->maxy) b->maxy = ys[k];
    }
  }
}

// --- Visiteur 2 : rastérisation 1 bit/px -----------------------------------
struct Raster {
  uint8_t* bits;
  int      w, h;
  float    minx, maxy;     // origine monde (coin haut-gauche)
  float    scale;          // pixels par unité
  float    offx, offy;     // décalage de centrage en pixels
};

inline void rasterPx(Raster* r, int x, int y, bool cutting) {
  if (!cutting) return; // Laisser neutre pour G0
  if (x < 0 || y < 0 || x >= r->w || y >= r->h) return;
  const int idx = y * r->w + x;
  int v = r->bits[idx] + 64; // Ajoute de l'intensité à chaque passage (blanc)
  r->bits[idx] = v > 255 ? 255 : v;
}

void rasterLine(Raster* r, int x0, int y0, int x1, int y1, bool cutting) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    rasterPx(r, x0, y0, cutting);
    if (x0 == x1 && y0 == y1) break;
    const int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void rasterEmit(void* ctx, float wx0, float wy0, float wz0, float wx1, float wy1, float wz1, int motion, float feed) {
  bool cutting = (motion > 0) && (wz0 <= 0.0f || wz1 <= 0.0f);
  if (!cutting) return;
  Raster* r = (Raster*)ctx;
  const int x0 = (int)lroundf((wx0 - r->minx) * r->scale + r->offx);
  const int y0 = (int)lroundf((r->maxy - wy0) * r->scale + r->offy);  // Y vers le haut
  const int x1 = (int)lroundf((wx1 - r->minx) * r->scale + r->offx);
  const int y1 = (int)lroundf((r->maxy - wy1) * r->scale + r->offy);
  rasterLine(r, x0, y0, x1, y1, true);
}

// --- Cache SD ---------------------------------------------------------------
bool readSrcMeta(const char* path, uint32_t* size, uint32_t* mtime) {
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  *size  = (uint32_t)f.size();
  *mtime = (uint32_t)f.getLastWrite();
  f.close();
  return true;
}

bool writeCache(const char* path, const uint8_t* bits, size_t n,
                uint32_t srcSize, uint32_t srcMtime, uint32_t estTimeSec,
                const Extents& ext) {
  if (!SD.exists(THUMB_DIR)) SD.mkdir(THUMB_DIR);
  const String cp = cachePath(path);
  File c = SD.open(cp.c_str(), FILE_WRITE);            // "w" : crée/tronque
  if (!c) return false;

  ThumbHeader h;
  memcpy(h.magic, MAGIC, 4);
  h.w = THUMB_W; h.h = THUMB_H; h.bpp = 8; h.reserved = 0;
  h.srcSize = srcSize; h.srcMtime = srcMtime;
  h.estTimeSec = estTimeSec;
  h.ext = ext;

  bool ok = c.write((const uint8_t*)&h, sizeof h) == sizeof h;
  ok = ok && (c.write(bits, n) == n);
  c.close();
  return ok;
}

}  // namespace

// ===========================================================================
// API publique
// ===========================================================================

bool isGcodeFile(const char* name) {
  const char* dot = strrchr(name, '.');
  if (!dot) return false;
  char ext[8]; int j = 0;
  for (const char* p = dot + 1; *p && j < 7; ++p) {
    char c = *p;
    if (c >= 'A' && c <= 'Z') c += 32;
    ext[j++] = c;
  }
  ext[j] = 0;
  static const char* exts[] = {"nc", "gc", "gco", "gcode", "ngc", "tap", "cnc"};
  for (const char* e : exts) if (strcmp(ext, e) == 0) return true;
  return false;
}

String cachePath(const char* gcodePath) {
  String s = gcodePath;
  if (s.startsWith("/")) s = s.substring(1);
  s.replace('/', '~');                                 // aplatit l'arborescence
  return String(THUMB_DIR) + "/" + s + ".thb";
}

bool cacheValid(const char* gcodePath, uint32_t srcSize, uint32_t srcMtime) {
  File c = SD.open(cachePath(gcodePath).c_str(), FILE_READ);
  if (!c) return false;
  
  uint32_t fileSize = c.size(); // Vérifie la taille totale du cache
  
  ThumbHeader h;
  if (c.read((uint8_t*)&h, sizeof h) != (int)sizeof h) { c.close(); return false; }
  c.close();
  
  if (memcmp(h.magic, MAGIC, 4) != 0) return false;
  if (h.w != THUMB_W || h.h != THUMB_H) return false;
  if (h.srcSize != srcSize) return false;
  if (h.srcMtime != 0 && srcMtime != 0 && h.srcMtime != srcMtime) return false;
  
  // Vérifie que le fichier de cache n'a pas été tronqué lors d'un plantage précédent
  if (fileSize != sizeof(ThumbHeader) + (h.w * h.h)) return false;
  
  return true;
}

bool cacheValid(const char* gcodePath) {
  uint32_t srcSize, srcMtime;
  if (!readSrcMeta(gcodePath, &srcSize, &srcMtime)) return false;
  return cacheValid(gcodePath, srcSize, srcMtime);
}

bool generate(const char* gcodePath, uint32_t srcSize, uint32_t srcMtime) {
  File f = SD.open(gcodePath, FILE_READ);
  if (!f) return false;
  
  BBox bb{0, 0, 0, 0, false, 0};
  Extents ext;
  memset(&ext, 0, sizeof ext);
  streamFile(f, bboxEmit, &bb, nullptr, &ext);
  f.close();

  // Tampon miniature (648 o sur la pile).
  uint8_t bits[THUMB_BYTES];
  memset(bits, 0, sizeof bits);

  // Passe 2 : rastérisation (sautée si aucune coupe -> miniature vierge).
  if (bb.any) {
    const float PAD = 4.0f; // Marge interne de 4 pixels
    const float availW = (float)(THUMB_W) - 2.0f * PAD;
    const float availH = (float)(THUMB_H) - 2.0f * PAD;
    const float rangeX = bb.maxx - bb.minx;
    const float rangeY = bb.maxy - bb.miny;

    const float sX = rangeX > 1e-6f ? availW / rangeX : availW;
    const float sY = rangeY > 1e-6f ? availH / rangeY : availH;
    
    Raster r;
    r.scale = sX < sY ? sX : sY;
    Serial.printf("GCODE_DEBUG: rangeX=%.1f, rangeY=%.1f, scale=%.3f\n", rangeX, rangeY, r.scale);
    r.bits  = bits; r.w = THUMB_W; r.h = THUMB_H;
    r.minx  = bb.minx; r.maxy = bb.maxy;
    r.offx  = PAD + (availW - rangeX * r.scale) * 0.5f;
    r.offy  = PAD + (availH - rangeY * r.scale) * 0.5f;

    File f2 = SD.open(gcodePath, FILE_READ);
    if (f2) {
      streamFile(f2, rasterEmit, &r, nullptr); 
      f2.close();
    }
  }

  return writeCache(gcodePath, bits, sizeof bits, srcSize, srcMtime,
                    (uint32_t)bb.timeSec + 30, ext);
}

#include <vector>

static void scanDirRecurse(const char* dir, bool recursive, std::vector<String>& validPaths, int& count) {
  File d = SD.open(dir);
  if (!d || !d.isDirectory()) return;

  for (File e = d.openNextFile(); e; e = d.openNextFile()) {
    esp_task_wdt_reset();
    const String full = e.path();                      // chemin complet (arduino-esp32 v2+)
    if (e.isDirectory()) {
      if (recursive && full != THUMB_DIR) {
        scanDirRecurse(full.c_str(), true, validPaths, count);
      }
      e.close();
    } else if (isGcodeFile(e.name())) {
      const uint32_t sz = e.size();
      const time_t   mt = e.getLastWrite();
      e.close();

      validPaths.push_back(cachePath(full.c_str()));

      if (cacheValid(full.c_str(), sz, mt)) continue;

      if (generate(full.c_str(), sz, mt)) {++count;}
    } else {
      e.close();
    }
  }
  d.close();
}

int scanAndGenerate(const char* dir, bool recursive) {
  std::vector<String> validPaths;
  int count = 0;
  scanDirRecurse(dir, recursive, validPaths, count);

  // Nettoyage des miniatures obsolètes (fichiers G-code supprimés)
  File td = SD.open(THUMB_DIR);
  if (td && td.isDirectory()) {
    for (File e = td.openNextFile(); e; e = td.openNextFile()) {
      if (!e.isDirectory()) {
        String p = e.path();
        e.close();
        bool found = false;
        for (const String& vp : validPaths) {
          if (p == vp) { found = true; break; }
        }
        if (!found) {
          SD.remove(p.c_str());
          Serial.printf("GCODE_DEBUG: Suppression cache orphelin %s\n", p.c_str());
        }
      } else {
        e.close();
      }
    }
    td.close();
  }
  return count;
}

bool load(const char* gcodePath, uint8_t* outBits, size_t outCap,
          uint16_t* w, uint16_t* h, uint32_t* estTimeSec) {
  File c = SD.open(cachePath(gcodePath).c_str(), FILE_READ);
  if (!c) {
    Serial.printf("load: SD.open failed for %s\n", cachePath(gcodePath).c_str());
    return false;
  }
  ThumbHeader hd;
  if (c.read((uint8_t*)&hd, sizeof hd) != (int)sizeof hd) {
    Serial.printf("load: failed to read ThumbHeader for %s\n", gcodePath);
    c.close(); return false;
  }
  if (memcmp(hd.magic, MAGIC, 4) != 0) {
    Serial.printf("load: bad magic for %s\n", gcodePath);
    c.close(); return false;
  }

  const size_t need = (size_t)hd.w * hd.h;
  if (need > outCap) {
    Serial.printf("load: need > outCap (%u > %u) for %s\n", need, outCap, gcodePath);
    c.close(); return false;
  }
  const size_t rd = c.read(outBits, need);
  c.close();
  if (rd != need) {
    Serial.printf("load: read mismatch (rd=%u, need=%u) for %s\n", rd, need, gcodePath);
    return false;
  }

  if (w) *w = hd.w;
  if (h) *h = hd.h;
  if (estTimeSec) *estTimeSec = hd.estTimeSec;
  return true;
}

bool readExtents(const char* gcodePath, Extents* out) {
  uint32_t srcSize, srcMtime;
  if (!readSrcMeta(gcodePath, &srcSize, &srcMtime)) return false;
  File c = SD.open(cachePath(gcodePath).c_str(), FILE_READ);
  if (!c) return false;
  ThumbHeader h;
  const bool rd = c.read((uint8_t*)&h, sizeof h) == (int)sizeof h;
  c.close();
  if (!rd || memcmp(h.magic, MAGIC, 4) != 0) return false;
  if (h.srcSize != srcSize) return false;              // G-code modifié depuis l'analyse
  if (h.srcMtime != 0 && srcMtime != 0 && h.srcMtime != srcMtime) return false;
  if (out) *out = h.ext;
  return true;
}

}  // namespace gthumb
