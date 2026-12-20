// FluidNC.cpp — implémentation du dialogue GRBL/FluidNC sur UART (v2).
#include "FluidNC.h"
#include "board_config.h"

#include <Preferences.h>

namespace {
const char AXIS_LETTER[3] = {'X', 'Y', 'Z'};

// Octets temps réel GRBL pour les overrides d'avance.
constexpr uint8_t RT_FEED_RESET   = 0x90;  // 100 %
constexpr uint8_t RT_FEED_PLUS10  = 0x91;
constexpr uint8_t RT_FEED_MINUS10 = 0x92;
constexpr uint8_t RT_FEED_PLUS1   = 0x93;
constexpr uint8_t RT_FEED_MINUS1  = 0x94;

// Sortie FluidNC du pointeur laser (config.yaml : user_outputs: analog0_pin),
// pilotée en PWM par M67 E0 Q<rapport cyclique en %>.
constexpr int LASER_OUTPUT = 0;

MachineState parseState(const String& s) {
  // s = premier champ du rapport, ex "Idle", "Run", "Jog", "Alarm", "Hold:0"...
  if (s.startsWith("Idle"))  return MachineState::Idle;
  if (s.startsWith("Run"))   return MachineState::Run;
  if (s.startsWith("Jog"))   return MachineState::Jog;
  if (s.startsWith("Hold"))  return MachineState::Hold;
  if (s.startsWith("Alarm")) return MachineState::Alarm;
  if (s.startsWith("Door"))  return MachineState::Door;
  if (s.startsWith("Check")) return MachineState::Check;
  if (s.startsWith("Home"))  return MachineState::Home;
  if (s.startsWith("Sleep")) return MachineState::Sleep;
  return MachineState::Unknown;
}

// Remplit jusqu'à 3 flottants depuis "a,b,c". Retourne le nombre extrait.
int parseVec3(const String& csv, float* out) {
  int n = 0, start = 0;
  while (n < 3 && start <= csv.length()) {
    int comma = csv.indexOf(',', start);
    String tok = (comma < 0) ? csv.substring(start) : csv.substring(start, comma);
    out[n++] = tok.toFloat();
    if (comma < 0) break;
    start = comma + 1;
  }
  return n;
}

Preferences s_prefs;  // espace de noms NVS "cnc32"
}  // namespace

void FluidNC::begin(HardwareSerial& serial) {
  _serial = &serial;
  _serial->begin(FLUIDNC_BAUD, SERIAL_8N1, PIN_FLUIDNC_RX, PIN_FLUIDNC_TX);
  _rx.reserve(128);
  loadToolChangePos();   // position de changement d'outil persistée
  loadWorkZero();        // masque d'origine pièce persisté
}

void FluidNC::update() {
  if (!_serial) return;
  while (_serial->available()) {
    char c = (char)_serial->read();
    if (c == '\n' || c == '\r') {
      if (_rx.length()) { parseLine(_rx); _rx = ""; }
    } else {
      _rx += c;
      if (_rx.length() > 200) _rx = "";  // garde-fou anti-débordement
    }
  }
}

void FluidNC::parseLine(const String& line) {
  if (line.length() == 0) return;

  if (line[0] == '<' && line.endsWith(">")) {
    parseStatusReport(line.substring(1, line.length() - 1));
    return;
  }

  // Course machine : réponse à "$/axes/x/max_travel_mm" (ou réglage GRBL
  // historique $130 / $131 si la carte le renvoie).
  if (line.startsWith("$")) {
    int eq = line.indexOf('=');
    if (eq > 1) {
      String key = line.substring(0, eq);
      key.toLowerCase();
      float v = line.substring(eq + 1).toFloat();
      int axis = -1;
      if (key == "$/axes/x/max_travel_mm" || key == "$130") axis = 0;
      else if (key == "$/axes/y/max_travel_mm" || key == "$131") axis = 1;
      if (axis >= 0 && v > 0.0f) {
        _maxTravel[axis] = v;
        _maxTravelKnown[axis] = true;
      }
    }
    return;
  }

  // Accusés du streaming de jobs.
  if (line == "ok") {
    if (_ackCount < 255) _ackCount++;
    _ackError   = false;
    return;
  }
  if (line.startsWith("error:")) {
    Serial.printf("FluidNC RX: %s\n", line.c_str());
    if (_ackCount < 255) _ackCount++;
    _ackError   = true;
    noteMotion();      // un jog refusé : la cible prévue n'est plus la bonne
    return;
  }
  // 'ALARM:x' : la machine bascule en Alarm ; les flags seront invalidés au
  // prochain rapport d'état. '[MSG:...]' : ignoré.
  if (line.startsWith("ALARM")) {
    _homed = false;
    _laserOut = -1;    // sorties coupées au reset : état à renvoyer
    _newStatus = true; // Force l'UI à se mettre à jour immédiatement
  }
  if (line.startsWith("[PRB:")) {
    // [PRB:x,y,z:1] : position machine du contact, ":1" = palpage réussi.
    int flag = line.indexOf(':', 5);
    if (flag > 5 && line.charAt(flag + 1) == '1') {
      float p[3] = {0, 0, 0};
      if (parseVec3(line.substring(5, flag), p) >= 2) {
        _probeXY[0] = p[0];
        _probeXY[1] = p[1];
        _probeXYValid = true;
      }
    }
    if (_expectedProbes > 0) {
      _probesDone++;
      if (_probesDone >= _expectedProbes) {
        _probeJustFinished = true;
        _expectedProbes = 0;
      }
    } else {
      _probeJustFinished = true;
    }
  }
}

void FluidNC::parseStatusReport(const String& body) {
  // body = "State|Field:val|Field:val|..."
  bool haveWpos = false;
  int start = 0;
  bool first = true;
  MachineState prevState = _status.state;

  while (start <= body.length()) {
    int bar = body.indexOf('|', start);
    String field = (bar < 0) ? body.substring(start) : body.substring(start, bar);

    if (first) {
      _status.state = parseState(field);
      first = false;
    } else {
      int colon = field.indexOf(':');
      if (colon > 0) {
        String key = field.substring(0, colon);
        String val = field.substring(colon + 1);
        if (key == "MPos") {
          parseVec3(val, _status.mpos);
        } else if (key == "WPos") {
          parseVec3(val, _status.wpos);
          haveWpos = true;
        } else if (key == "WCO") {
          float new_wco[3];
          parseVec3(val, new_wco);
          if (!_workZeroRestored) {
            _workZeroRestored = true;
            if (_wzMask > 0) {
              char buf[64];
              snprintf(buf, sizeof(buf), "G10 L2 P1 X%.3f Y%.3f Z%.3f", _wco[0], _wco[1], _wco[2]);
              sendLine(buf);
            } else {
              _wco[0] = new_wco[0]; _wco[1] = new_wco[1]; _wco[2] = new_wco[2];
            }
          } else {
            if (fabs(_wco[0] - new_wco[0]) > 0.001f || fabs(_wco[1] - new_wco[1]) > 0.001f || fabs(_wco[2] - new_wco[2]) > 0.001f) {
              _wco[0] = new_wco[0]; _wco[1] = new_wco[1]; _wco[2] = new_wco[2];
              saveWorkZero();
            }
          }
        } else if (key == "FS") {       // feed,spindle
          float fs[3] = {0, 0, 0};
          parseVec3(val, fs);
          _status.feed = fs[0];
          _status.spindle = fs[1];
        } else if (key == "F") {        // certains rapports n'ont que le feed
          _status.feed = val.toFloat();
        }
      }
    }
    if (bar < 0) break;
    start = bar + 1;
  }

  // Si seule la MPos est rapportée, déduire la WPos via le dernier WCO connu.
  if (!haveWpos) {
    for (int i = 0; i < 3; ++i) _status.wpos[i] = _status.mpos[i] - _wco[i];
  } else {
    for (int i = 0; i < 3; ++i) _status.mpos[i] = _status.wpos[i] + _wco[i];
  }

  // Validation du homing : $H envoyé puis retour à Idle sans alarme.
  if (_homePending && _status.state == MachineState::Idle &&
      prevState != MachineState::Idle) {
    _homed = true;
    _homePending = false;
  }
  if (_status.state == MachineState::Alarm) {
    _homePending = false;
    _homed = false;
    _laserOut = -1;
  }
  // Jog borné : hors repos et jog (cycle, palpage, homing, alarme...), la
  // cible prévue est caduque. Au repos un moment après le dernier jog, tout
  // est exécuté : on repart de la MPos de ce rapport, à jour.
  _statusSeq++;
  if (_status.state != MachineState::Idle && _status.state != MachineState::Jog) {
    _jogPlanValid = false;
  } else if (_status.state == MachineState::Idle && _jogPlanValid &&
             millis() - _jogLastMs > 500) {
    _jogPlanValid = false;
  }
  // Fin de jog : une commande laser partie pendant le jog a pu être refusée ;
  // l'état voulu sera renvoyé au repos.
  if (prevState == MachineState::Jog && _status.state == MachineState::Idle) {
    _laserOut = -1;
  }

  // Course X/Y : demandée à FluidNC au repos ou en alarme (jamais pendant un
  // mouvement), toutes les 3 s, 10 essais au plus.
  if ((!_maxTravelKnown[0] || !_maxTravelKnown[1]) && _travelTries < 10 &&
      (_status.state == MachineState::Idle || _status.state == MachineState::Alarm) &&
      (_travelTries == 0 || millis() - _travelReqMs >= 3000)) {
    _travelReqMs = millis();
    _travelTries++;
    if (!_maxTravelKnown[0]) sendLine("$/axes/x/max_travel_mm");
    if (!_maxTravelKnown[1]) sendLine("$/axes/y/max_travel_mm");
  }

  _newStatus = true;
}

bool FluidNC::hasNewStatus() {
  if (_newStatus) { _newStatus = false; return true; }
  return false;
}

bool FluidNC::takeAck(bool* isError) {
  if (_ackCount == 0) return false;
  _ackCount--;
  if (isError) *isError = _ackError;
  return true;
}

void FluidNC::requestStatus() {
  if (_serial) _serial->write('?');
}

void FluidNC::setWorkZone(const float dim[3]) {
  for (int i = 0; i < 3; ++i) _zoneDim[i] = dim[i] > 0.0f ? dim[i] : 0.0f;
}

void FluidNC::jogLimits(uint8_t axis, float* lo, float* hi) const {
  if (axis < 2) {
    *lo = 0.0f;
    if (_zoneDim[axis] > 0.0f)      *hi = _zoneDim[axis];
    else if (_maxTravelKnown[axis]) *hi = _maxTravel[axis];
    else                            *hi = INFINITY;
  } else {
    *lo = _zoneDim[2] > 0.0f ? -_zoneDim[2] : -INFINITY;
    *hi = 0.0f;
  }
}

void FluidNC::noteMotion() {
  _jogPlanValid = false;
  _motionMark   = _statusSeq;
}

bool FluidNC::jog(uint8_t axis, float dist, float feedMmMin) {
  if (axis > 2) return false;
  char buf[48];
  if (!_homed) {
    // Pas de repère machine : jog relatif libre (G91, millimètres).
    snprintf(buf, sizeof(buf), "$J=G91 G21 %c%.3f F%.0f",
             AXIS_LETTER[axis], dist, feedMmMin);
    sendLine(buf);
    noteMotion();
    return true;
  }
  if (!_jogPlanValid) {
    // Pas de jog en cours : partir de la MPos, à condition qu'elle vienne
    // d'un rapport à l'arrêt reçu après le dernier mouvement commandé (après
    // un jog-cancel, la machine décélère encore un moment).
    if (_status.state != MachineState::Idle || _statusSeq == _motionMark) {
      requestStatus();
      return false;
    }
    for (int i = 0; i < 3; ++i) _jogPlan[i] = _status.mpos[i];
    _jogPlanValid = true;
  }
  float lo, hi;
  jogLimits(axis, &lo, &hi);
  const float from = _jogPlan[axis];
  float to = from + dist;
  if (dist > 0.0f && to > hi) to = fmaxf(from, hi);   // ne pas s'éloigner de la zone
  if (dist < 0.0f && to < lo) to = fminf(from, lo);   // revenir vers elle reste permis
  if (fabsf(to - from) < 0.0005f) return false;       // en butée de zone
  // $J=G53 G21 <axis><cible> F<feed>  (cible absolue en coordonnées machine)
  snprintf(buf, sizeof(buf), "$J=G53 G21 %c%.3f F%.0f",
           AXIS_LETTER[axis], to, feedMmMin);
  sendLine(buf);
  _jogPlan[axis] = to;
  _jogLastMs     = millis();
  _motionMark    = _statusSeq;
  return true;
}

void FluidNC::jogCancel() {
  if (_serial) _serial->write((uint8_t)0x85);
  noteMotion();
}

void FluidNC::zeroAxis(uint8_t axis, float value) {
  if (axis > 2) return;
  char buf[40];
  snprintf(buf, sizeof(buf), "G10 L20 P0 %c%.3f", AXIS_LETTER[axis], value);
  sendLine(buf);
  _wzMask   |= (1u << axis);
  _sessMask |= (1u << axis);
  saveWorkZero();
}

void FluidNC::zeroAll(float x, float y) {
  char buf[48];
  snprintf(buf, sizeof(buf), "G10 L20 P0 X%.3f Y%.3f", x, y);
  sendLine(buf);
  _wzMask   |= 0x03; // Ajoute X et Y au masque (sans écraser Z si déjà palpé)
  _sessMask |= 0x03;
  saveWorkZero();
}

uint8_t FluidNC::axisCheck(uint8_t axis) const {
  if (axis > 2) return 0;
  if (_sessMask & (1u << axis)) return 2;
  if (_wzMask   & (1u << axis)) return 1;
  return 0;
}

const char* FluidNC::laserOffCommand() {
  static char cmd[16];
  snprintf(cmd, sizeof(cmd), "M67 E%d Q0", LASER_OUTPUT);
  return cmd;
}

void FluidNC::setLaserPower(uint8_t pct) {
  _laserPct = pct < 1 ? 1 : (pct > 100 ? 100 : pct);
}

void FluidNC::setLaserOutput(bool on) {
  char buf[16];
  const uint8_t q = on ? _laserPct : 0;
  snprintf(buf, sizeof(buf), "M67 E%d Q%u", LASER_OUTPUT, (unsigned)q);
  sendLine(buf);
  _laserOut = on ? 1 : 0;
  _laserSentPct = q;
}

void FluidNC::selectWCS(uint8_t wcs) {
  if (wcs > 5) return;
  char buf[8];
  snprintf(buf, sizeof(buf), "G%d", 54 + wcs);
  sendLine(buf);
  _status.wcs = wcs;
}

void FluidNC::home()        { sendLine("$H"); _homePending = true; }
void FluidNC::unlock() {
  if (_serial) {
    _serial->write((uint8_t)0x85); // Jog Cancel (débloque l'état Jog fantôme)
    delay(50);
    _serial->write((uint8_t)0x18); // Soft Reset 1
    delay(500); // Wait for GRBL to reboot
    sendLine("$X");
    delay(500);
    _serial->write((uint8_t)0x18); // Soft Reset 2 (demandé par l'utilisateur)
  }
  _homed = false; // Invalide le homing
  _laserOut = -1; // FluidNC coupe ses sorties au reset
  noteMotion();
}

void FluidNC::reset() {
  if (_serial) _serial->write((uint8_t)0x18);
  // Le soft-reset invalide la référence machine. L'origine pièce est mémorisée.
  _homed = false;
  _homePending = false;
  _laserOut = -1;
  noteMotion();
}

void FluidNC::feedHold()    { if (_serial) _serial->write('!'); noteMotion(); }
void FluidNC::cycleStart()  { if (_serial) _serial->write('~'); noteMotion(); }

void FluidNC::probeZ(float plateThickness, float fastFeed, float slowFeed, float maxDepth) {
  _expectedProbes = 2;
  _probesDone = 0;
  _probeJustFinished = false;

  // Le palpage ne bouge pas en X/Y : on retient l'endroit pour le retour après
  // M6 (affiné ensuite par la position du contact rapportée dans [PRB:...]).
  _probeXY[0] = _status.mpos[0];
  _probeXY[1] = _status.mpos[1];
  _probeXYValid = true;

  char buf[48];
  sendLine("G91");                                   // relatif
  
  // Phase 1 : Descente rapide
  snprintf(buf, sizeof(buf), "G38.2 Z-%.3f F%.0f", maxDepth, fastFeed);
  sendLine(buf);                                     // descente jusqu'au contact
  
  // Petit retrait
  sendLine("G0 Z2.0");
  
  // Phase 2 : Descente lente
  snprintf(buf, sizeof(buf), "G38.2 Z-3.0 F%.0f", slowFeed);
  sendLine(buf);                                     // redescente lente
  
  sendLine("G90");                                   // absolu
  snprintf(buf, sizeof(buf), "G10 L20 P0 Z%.3f", plateThickness);
  sendLine(buf);                                     // Z pièce = épaisseur palpeur
  _wzMask   |= (1u << 2);                            // l'axe Z est désormais référencé
  _sessMask |= (1u << 2);                            // coche verte sur Z (ORIG)
  saveWorkZero();
  sendLine("G91");                                   // remontée de sécurité
  sendLine("G0 Z5");
  sendLine("G90");
}

void FluidNC::feedOverrideAdd(int delta) {
  if (!_serial) return;
  switch (delta) {
    case  10: _serial->write(RT_FEED_PLUS10);  break;
    case -10: _serial->write(RT_FEED_MINUS10); break;
    case   1: _serial->write(RT_FEED_PLUS1);   break;
    case  -1: _serial->write(RT_FEED_MINUS1);  break;
    default: break;  // valeur non supportée
  }
}

void FluidNC::feedOverrideReset() {
  if (_serial) _serial->write(RT_FEED_RESET);
}

void FluidNC::spindleStop() { sendLine("M5"); }

// --- Position de changement d'outil ----------------------------------------
void FluidNC::setToolChangePos() {
  for (int i = 0; i < 3; ++i) _tcp[i] = _status.mpos[i];
  _tcpValid = true;
  _tcpSession = true;
  saveToolChangePos();
}

void FluidNC::gotoToolChangePos(float feedMmMin) {
  if (!_tcpValid) return;
  char buf[48];
  
  float target_z = _tcp[2];
  float target_x = _tcp[0];
  float target_y = _tcp[1];

  if (_homed) {
    if (target_z > 0.0f) target_z = 0.0f;
    if (target_x < 0.0f) target_x = 0.0f;
    if (target_y < 0.0f) target_y = 0.0f;
  }

  // Coordonnées machine (G53). On lève Z à 0 en premier pour éviter toute collision.
  sendLine("G53 G0 Z0");
  sendLine("M5");        // Arrête la rotation de la fraise
  sendLine("G4 P2.0");   // Attend 2 secondes
  snprintf(buf, sizeof(buf), "G53 G0 X%.3f", target_x);
  sendLine(buf);
  snprintf(buf, sizeof(buf), "G53 G0 Y%.3f", target_y);
  sendLine(buf);
  (void)feedMmMin;  // déplacement rapide G0 ; feed conservé pour API symétrique
}

void FluidNC::loadToolChangePos() {
  s_prefs.begin("cnc32", true /*readOnly*/);
  _tcpValid = s_prefs.getBool("tcpValid", false);
  if (_tcpValid) {
    _tcp[0] = s_prefs.getFloat("tcpX", 0);
    _tcp[1] = s_prefs.getFloat("tcpY", 0);
    _tcp[2] = s_prefs.getFloat("tcpZ", 0);
  }
  s_prefs.end();
}

void FluidNC::saveToolChangePos() {
  s_prefs.begin("cnc32", false /*readWrite*/);
  s_prefs.putBool("tcpValid", _tcpValid);
  s_prefs.putFloat("tcpX", _tcp[0]);
  s_prefs.putFloat("tcpY", _tcp[1]);
  s_prefs.putFloat("tcpZ", _tcp[2]);
  s_prefs.end();
}

void FluidNC::loadWorkZero() {
  s_prefs.begin("cnc32", true /*readOnly*/);
  _wzMask = s_prefs.getUChar("wzMask", 0);
  _wco[0] = s_prefs.getFloat("wcoX", 0.0f);
  _wco[1] = s_prefs.getFloat("wcoY", 0.0f);
  _wco[2] = s_prefs.getFloat("wcoZ", 0.0f);
  s_prefs.end();
}

void FluidNC::saveWorkZero() {
  s_prefs.begin("cnc32", false /*readWrite*/);
  s_prefs.putUChar("wzMask", _wzMask);
  s_prefs.putFloat("wcoX", _wco[0]);
  s_prefs.putFloat("wcoY", _wco[1]);
  s_prefs.putFloat("wcoZ", _wco[2]);
  s_prefs.end();
}

void FluidNC::sendLine(const String& line) {
  if (!_serial) return;
  _serial->print(line);
  _serial->write('\n');
  // Toute ligne peut déplacer la machine (G0, palpage, homing, job...), sauf
  // les jogs (suivis par jog()), les sorties (laser M67, M64/M65) et les
  // lectures de réglages.
  if (!line.startsWith("$J=") && !line.startsWith("M64") && !line.startsWith("M65") &&
      !line.startsWith("M67") && !line.startsWith("$/")) {
    noteMotion();
  }
}
