// FluidNC.h — couche de communication avec une carte FluidNC (GRBL) en UART.
//
// Protocole : commandes G-code/GRBL terminées par '\n', commandes temps réel
// d'un seul octet (status '?', jog cancel 0x85, overrides 0x90..0x9F), rapports
// d'état encadrés par '<' '>' poussés par FluidNC
// (ex: <Idle|MPos:0.000,0.000,0.000|FS:0,0|...>).
//
// v2 : ajoute le suivi d'état de session (homing fait / zéro pièce défini), la
// mémorisation persistante (NVS) de la position de changement d'outil, le
// palpage Z, les overrides d'avance temps réel et le suivi des accusés
// 'ok'/'error' nécessaires au streaming de jobs (voir job/JobRunner).
#pragma once

#include <Arduino.h>

enum class MachineState : uint8_t {
  Unknown, Idle, Run, Hold, Jog, Alarm, Door, Check, Home, Sleep
};

struct MachineStatus {
  MachineState state = MachineState::Unknown;
  float wpos[3] = {0, 0, 0};   // position pièce (Work) X Y Z
  float mpos[3] = {0, 0, 0};   // position machine X Y Z
  float feed    = 0;
  float spindle = 0;
  uint8_t wcs   = 0;           // 0 = G54, 1 = G55, ... (peut rester 0 si non rapporté)
};

class FluidNC {
 public:
  // Démarre la liaison série (configure RX/TX et baud depuis board_config.h) et
  // recharge la position de changement d'outil persistée en NVS.
  void begin(HardwareSerial& serial);

  // À appeler très souvent : consomme les octets reçus et met à jour l'état.
  void update();

  // Demande un rapport d'état immédiat (octet temps réel '?').
  void requestStatus();

  // --- Mouvement -----------------------------------------------------------
  // Jog d'un axe (0=X,1=Y,2=Z) de `dist` mm au feed `feedMmMin`.
  // Sans homing : jog relatif libre (G91), comme pour dégager une butée.
  // Après homing : jog vers une cible absolue en coordonnées machine (G53),
  // bornée à la zone d'usinage (setWorkZone). La cible part de celle du jog
  // précédent (les rapports d'état, à 5 Hz, sont en retard sur la file) ;
  // sans jog en cours, de la MPos d'un rapport reçu à l'arrêt après le dernier
  // mouvement. Hors zone, on peut toujours revenir vers la zone, jamais s'en
  // éloigner. Retourne false si rien n'est envoyé (en butée de zone, ou
  // position pas encore sûre : réessayer au rapport suivant).
  bool jog(uint8_t axis, float dist, float feedMmMin);
  // Annule le jog en cours (octet temps réel 0x85).
  void jogCancel();
  // Zone d'usinage en coordonnées machine après homing : X dans [0, dim X],
  // Y dans [0, dim Y], Z dans [-dim Z, 0]. Une cote à 0 = non renseignée :
  // X/Y prennent alors la course lue dans FluidNC si elle est connue, Z n'est
  // borné qu'en haut (0 machine).
  void setWorkZone(const float dim[3]);

  // --- Origines / zéro -----------------------------------------------------
  // Donne la valeur `value` à la position courante de l'axe dans le WCS actif
  // (0 = origine sous la broche ; -décalage = origine sous la croix laser).
  void zeroAxis(uint8_t axis, float value = 0.0f);
  // Origine X/Y : la position courante prend les valeurs (x, y).
  void zeroAll(float x = 0.0f, float y = 0.0f);
  void selectWCS(uint8_t wcs);   // 0..5 -> G54..G59

  // --- Cycles --------------------------------------------------------------
  void home();                   // $H
  void unlock();                 // $X (sort de l'alarme)
  void reset();                  // soft-reset (Ctrl-X, 0x18) — réinitialise les flags de session
  void feedHold();               // '!'
  void cycleStart();             // '~'

  // --- Palpage Z -----------------------------------------------------------
  // Descend en G38.2 jusqu'au contact (rapide), remonte légèrement, puis
  // redescend (lent), fixe le Z pièce à `plateThickness`
  // (épaisseur du palpeur), puis remonte de 5 mm. `maxDepth` borne la descente.
  void probeZ(float plateThickness, float fastFeed, float slowFeed, float maxDepth = 50.0f);

  // --- Position de changement d'outil (coord. machine, persistante NVS) -----
  bool         hasToolChangePos() const { return _tcpValid; }
  const float* toolChangePos()    const { return _tcp; }     // 3 floats machine
  void setToolChangePos();        // capture la MPos courante + persiste en NVS
  void gotoToolChangePos(float feedMmMin);  // déplacement G53 (Z d'abord)

  // --- Coches de l'écran ORIG ----------------------------------------------
  // 0 = jamais défini, 1 = valeur sauvegardée (NVS) non revalidée depuis la
  // mise sous tension, 2 = réglé pendant cette session.
  uint8_t axisCheck(uint8_t axis) const;
  uint8_t toolChangeCheck() const { return _tcpSession ? 2 : (_tcpValid ? 1 : 0); }

  // --- Dernier palpage Z (coord. machine X/Y, RAM) -------------------------
  // Sert au repositionnement après un changement d'outil (M6).
  bool         hasProbeXY() const { return _probeXYValid; }
  const float* probeXY()    const { return _probeXY; }

  // --- Course machine X/Y (lue dans FluidNC : $/axes/x|y/max_travel_mm) -----
  // La broche se déplace de 0 à maxTravel en coordonnées machine. Tant que la
  // valeur n'a pas été lue, seul le bas de course (0) est connu.
  bool  hasMaxTravel(uint8_t axis) const { return axis < 2 && _maxTravelKnown[axis]; }
  float maxTravel(uint8_t axis)    const { return axis < 2 ? _maxTravel[axis] : 0.0f; }

  // --- Pointeur laser (sortie PWM FluidNC, M67 E0 Q<pourcentage>) ----------
  // Allume (à la puissance réglée) ou éteint la sortie et mémorise l'envoi.
  void   setLaserOutput(bool on);
  // Puissance de la croix allumée, 1 à 100 % (rapport cyclique PWM). Prise en
  // compte au prochain allumage ; laserOutputIs(true) devient faux si elle
  // diffère de la puissance envoyée, pour que l'écran la renvoie.
  void    setLaserPower(uint8_t pct);
  uint8_t laserPower() const { return _laserPct; }
  // État envoyé : -1 inconnu (démarrage, reset, alarme), 0 éteint, 1 allumé.
  int8_t laserOutput() const { return _laserOut; }
  // Vrai si la sortie est déjà dans l'état voulu (allumée : à la puissance réglée).
  bool   laserOutputIs(bool on) const {
    return on ? (_laserOut == 1 && _laserSentPct == _laserPct) : _laserOut == 0;
  }
  // À appeler quand l'extinction part par un autre chemin (début de fichier).
  void   noteLaserOff() { _laserOut = 0; }
  static const char* laserOffCommand();   // "M67 E0 Q0"

  // --- Overrides d'avance (temps réel) -------------------------------------
  // delta = +10 / -10 / +1 / -1 (autres valeurs ignorées). Voir bytes GRBL.
  void feedOverrideAdd(int delta);
  void feedOverrideReset();       // retour à 100 % (0x90)

  // --- Broche (utilisée par les macros / lignes de job) --------------------
  void spindleStop();             // M5

  // --- Envoi brut ----------------------------------------------------------
  // Envoie une ligne G-code/commande brute (un '\n' est ajouté).
  void sendLine(const String& line);

  // --- État / session ------------------------------------------------------
  const MachineStatus& status() const { return _status; }
  // true une fois si un nouveau rapport d'état a été reçu depuis le dernier appel.
  bool hasNewStatus();

  // Vrai si un homing a été réalisé depuis le dernier boot/soft-reset.
  bool isHomed() const { return _homed; }
  // Vrai si l'origine pièce (X,Y) a été définie depuis le dernier boot/reset. (Z n'est pas obligatoire pour aller à l'origine XY)
  bool isWorkZeroSet() const { return (_wzMask & 0x03) == 0x03; }

  // Indique si un palpage G38 vient de se terminer avec succès
  bool probeJustFinished() const { return _probeJustFinished; }
  void clearProbeJustFinished() { _probeJustFinished = false; }

  // --- Gestion du streaming ------------------------------------------------

  // Renvoie true une seule fois lorsqu'un 'ok' ou 'error:' a été reçu ;
  // *isError indique s'il s'agissait d'une erreur. Consommé par JobRunner.
  bool takeAck(bool* isError = nullptr);

 private:
  void parseLine(const String& line);
  void parseStatusReport(const String& body);  // contenu entre '<' et '>'
  void loadToolChangePos();
  void saveToolChangePos();
  void loadWorkZero();
  void saveWorkZero();

  void noteMotion();             // un mouvement a pu commencer : plan de jog caduc
  void jogLimits(uint8_t axis, float* lo, float* hi) const;

  HardwareSerial* _serial = nullptr;
  String   _rx;
  MachineStatus _status;
  uint32_t _statusSeq = 0;        // nombre de rapports d'état reçus

  // Jog borné (après homing) : cible machine des jogs déjà envoyés.
  float    _zoneDim[3]  = {0, 0, 0};
  float    _jogPlan[3]  = {0, 0, 0};
  bool     _jogPlanValid = false;
  uint32_t _jogLastMs   = 0;      // dernier jog envoyé
  uint32_t _motionMark  = 0;      // _statusSeq au dernier mouvement commandé
  float    _wco[3] = {0, 0, 0};   // dernier Work Coordinate Offset rapporté

  bool     _newStatus = false;

  // Flags de session
  bool     _homed      = false;   // homing validé
  bool     _homePending = false;  // $H envoyé, en attente de retour Idle
  uint8_t  _wzMask     = 0;       // bits 0..2 : axes X/Y/Z mis à zéro (persisté)
  uint8_t  _sessMask   = 0;       // bits 0..2 : axes réglés depuis la mise sous tension
  bool     _workZeroRestored = false; // indique si le WCO a été restauré vers GRBL

  // Position de changement d'outil (machine), persistée
  float    _tcp[3]   = {0, 0, 0};
  bool     _tcpValid = false;
  bool     _tcpSession = false;   // définie depuis la mise sous tension

  // Dernier palpage Z : position machine X/Y au lancement du palpage
  float    _probeXY[2]   = {0, 0};
  bool     _probeXYValid = false;

  // Sortie du pointeur laser : -1 inconnu, 0 éteint, 1 allumé ; puissance
  // réglée et puissance envoyée au dernier allumage (en %).
  int8_t   _laserOut = -1;
  uint8_t  _laserPct = 100;
  uint8_t  _laserSentPct = 0;

  // Course machine X/Y lue dans la configuration FluidNC
  float    _maxTravel[2]      = {0, 0};
  bool     _maxTravelKnown[2] = {false, false};
  uint32_t _travelReqMs = 0;
  uint8_t  _travelTries = 0;

  // Accusés ok/error
  uint8_t  _ackCount   = 0;
  bool     _ackError   = false;

  bool     _probeJustFinished = false;
  uint8_t  _expectedProbes    = 0;
  uint8_t  _probesDone        = 0;
};
