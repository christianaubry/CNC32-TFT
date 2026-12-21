# CNC32-TFT — documentation technique

> Mode d'emploi : voir le [README](../README.md). Ce document décrit le
> fonctionnement interne du firmware, pour qui veut le modifier.

Réécriture moderne du firmware de l'écran tactile de la **CNC32 / RS-CNC32 de
[maker.fr](https://www.makerfr.com)**. L'écran ESP32 sert d'interface autonome
(DRO + pilotage + usinage) pour une carte **FluidNC** (firmware GRBL pour ESP32),
avec laquelle il dialogue en **UART**.

Remplace le firmware d'origine
[mstrens/grbl_controller_esp32](https://github.com/mstrens/grbl_controller_esp32)
en modernisant l'interface (LVGL).

## Matériel ciblé

Écran TFT maker.fr **Version 2 / HSPI (4")** :

| Élément | Détail |
|---|---|
| MCU | ESP32 classique |
| Écran | ST7796 480×320, bus HSPI (27 MHz) |
| Tactile | XPT2046 résistif, bus VSPI séparé |
| Rétroéclairage | GPIO25 (PWM) |
| Carte SD | CS = GPIO5 (bus VSPI partagé avec le tactile) |
| Liaison FluidNC | `Serial2` — RX = GPIO16, TX = GPIO17, 115200 bauds |
| Nunchuk (Wii) | I2C — SDA = GPIO21, SCL = GPIO22 (jog analogique) |
| LED d'état | WS2812 (FastLED), couleur selon l'état machine |

> ⚠️ L'ESP32 classique ne possède pas d'USB-OTG : la liaison avec FluidNC se
> fait obligatoirement en **UART** (connecteur uart0 de la carte GRBL 32 bits),
> pas en USB Host.

Le brochage complet est figé dans [`include/board_config.h`](../include/board_config.h).

> ℹ️ **FluidNC** : L'application a été testée et validée pour les versions **3.7.x** de FluidNC (à vérifier si vous utilisez une version plus récente).

## Installation Web Rapide (Recommandé)

Vous pouvez installer ou mettre à jour ce firmware directement depuis votre navigateur (Chrome, Edge, Opera) grâce à la technologie Web Serial, sans avoir à installer PlatformIO :

👉 **[Flasher le firmware depuis le Web](https://christianaubry.github.io/CNC32-TFT/)**

1. Branchez votre écran/ESP32 en USB.
2. Cliquez sur **Connect** sur la page web.
3. Sélectionnez le port COM de l'ESP32 et cliquez sur **Install**.

## Stack logicielle

- **Framework** : Arduino / PlatformIO (partition `huge_app`, pas d'OTA)
- **Graphique** : [LVGL](https://lvgl.io) 8.3 (tas système, `LV_MEM_CUSTOM`)
- **Pilote écran/tactile** : [LovyanGFX](https://github.com/lovyan03/LovyanGFX)
- **LED** : [FastLED](https://fastled.io)
- **Persistance** : NVS (`Preferences`) — position de changement d'outil, zéro
  pièce (WCO + masque d'axes), épaisseur palpeur, calibration tactile,
  luminosité LED, sensibilité Nunchuk, couleur d'accent, mode clair, option,
  décalage et intensité du pointeur laser, dimensions d'usinage
- **Watchdog** : task WDT 5 s (panic + `esp32_exception_decoder` au moniteur)
- **Mémoire** : LVGL alloue ses objets dans le tas système (`LV_MEM_CUSTOM`),
  comme la carte SD et les miniatures. Le décodeur PNG de LovyanGFX est libéré
  après le splash (~47 Ko, sinon gardé à vie), la SD est montée avec 3 fichiers
  ouverts au plus (4 Ko chacun avec les secteurs de 4 Ko du core), et une
  miniature n'est chargée que s'il reste 16 Ko libres. Le port série affiche la
  mémoire libre au démarrage (`MEM demarrage`, ~97 Ko), mesurée en
  `MALLOC_CAP_8BIT` : `ESP.getFreeHeap()` compte aussi l'IRAM, que `malloc`
  ne peut pas utiliser.

## Architecture

```
src/
  main.cpp              Boucle : LVGL + UART + streaming de job + état 5 Hz
                        + LED + Nunchuk (coopératif, mono-tâche)
  display/Display.*     LovyanGFX (ST7796 + XPT2046) ⇆ LVGL, splash PNG,
                        calibration tactile persistée en NVS
  fluidnc/FluidNC.*     Protocole GRBL/FluidNC (état, jog, zéro, homing, probe
                        2 passes, overrides, position outil + zéro pièce NVS,
                        accusés ok/error, sortie pointeur laser M67 (PWM),
                        course X/Y lue dans FluidNC, XY du dernier palpage)
  job/JobRunner.*       Streaming G-code SD → FluidNC à comptage de caractères
                        (fenêtre 120 o / 16 lignes en vol), macro M6,
                        commande d'en-tête optionnelle (extinction du laser)
  storage/Storage.*     Montage de la carte SD (VSPI partagé, 4 MHz)
  gcode/GcodeThumb.*    Détection des G-code, miniatures 60×60 8 bpp du parcours
                        (cache SD /thumbs, invalidation taille+mtime+troncature),
                        estimation du temps d'usinage, encombrement du
                        programme (capacité d'usinage)
  ui/ui.*               UI v3 : rail 6 boutons + 8 pages (PILOT, ORIG, FICH,
                        DETAIL, USIN, PROBE, REGL, MESURE), pool de
                        miniatures (alloué à la demande, 16 Ko laissés
                        libres), chargement paresseux au scroll,
                        logique du pointeur laser
  led/LedControl.*      LED WS2812 d'état (vert/cyan/jaune/rouge pulsé…)
  nunchuk/NunchukCtrl.* Jog analogique Nunchuk (I2C, 20 Hz, contrôle de flux)
include/
  board_config.h        Brochage figé
  lv_conf.h             Configuration LVGL 8.3
```

Séparation nette : `FluidNC` ne connaît rien de l'UI, `ui` ne connaît rien du
transport série, `JobRunner` n'orchestre que le flux SD→FluidNC. Le `main` relie
le tout.

## Interface (UI v3)

Rail de navigation à gauche (62 px), **6 onglets** : PILOT, ORIG, PALP, FICH,
USIN, REGL. Direction visuelle « instrument pro » : fond quasi-noir, **couleur
d'accent configurable** (Bleu/Cyan/Vert/Ambre/Orange/Violet, persistée en NVS,
appliquée après reboot), cibles tactiles généreuses (tactile résistif).

**Mode clair** (option de REGL, appliquée après redémarrage) : fonds gris très
clair, cartes blanches, texte presque noir. Chaque couleur d'accent a une
variante plus sombre pour ce mode, et les couleurs d'axes et d'états sont
assombries, pour garder un contraste d'au moins 4,5:1 sur le blanc ; le texte
posé sur un aplat d'accent passe en blanc. Les deux palettes sont décrites par
la structure `Theme` de `ui.cpp` (`THEME_DARK`, `THEME_LIGHT`) ; le splash et
la calibration tactile du démarrage restent noirs.

**Convention des boutons** : tout bouton a la **bordure et le texte colorés**
de la même couleur (l'accent ; ambre pour Pause, rouge pour Stop). Un bouton
gris est un bouton **désactivé**. La règle vaut aussi pour les onglets du rail,
la pastille LASER, les cartes d'étapes de la mesure et les lignes de la liste
FICH. L'élément choisi ou actif (onglet courant, pas de jog sélectionné, étape
à faire) a un fond teinté et une bordure plus épaisse, jamais un fond plein.

### PILOT — Pilotage

- **DRO compact** X/Y/Z double lecture : **M** (machine) et **P** (pièce,
  `?.??` tant que le zéro pièce n'est pas défini).
- **Croix de jog XY + colonne Z** (cibles 60 px). Appui court = pas incrémental
  (0.01 / 0.1 / 1 / 10 mm) ; **appui long ≥ 1 s = jog continu**, annulé au
  relâchement (`0x85`). Après le homing, les jogs sont **bornés à la zone
  d'usinage** (voir [Jog borné](#jog-borné-à-la-zone-dusinage)) ; sans homing,
  ils restent libres (dégager une butée en alarme).
- **Homing** (`$H`, coche verte une fois validé) et **Déverrouiller** (actif
  seulement en alarme : jog-cancel + soft-reset + `$X`).
- **Pastille LASER** en haut à droite (si l'option pointeur laser est active) :
  état de la croix et bascule manuelle (voir
  [Pointeur laser en croix](#pointeur-laser-en-croix-option)).

### ORIG — Origines & points

- **Origine pièce** :
  - **Definir origine (X, Y)** : origine X/Y à l'endroit visé — sous la
    **croix laser** si l'option est active (décalage compensé), sinon sous la
    broche (`G10 L20 P0`).
  - **X**, **Y**, **Z** : un seul axe à la fois (X et Y à la croix ou à la
    broche, Z toujours à la pointe de l'outil).
  - **Outil a l'origine (X, Y)** : Z machine à 0 d'abord, puis Y, puis X.
  - **Pointeur a l'origine (X, Y)** : amène la croix laser sur l'origine pour
    la vérifier (absent si l'option est coupée).
  - L'encadré d'état indique si l'origine a été prise au laser ou à la broche.
- **Coches** sur « Definir origine (X, Y) », X, Y, Z et « Definir ici » :
  **verte** = réglé depuis la mise sous tension (un palpage Z dans PALP compte),
  **orange** = valeur sauvegardée, utilisable mais pas revalidée depuis le
  redémarrage, **aucune** = jamais défini. « Definir origine (X, Y) » prend la
  couleur la plus faible de X et Y.
- **Changement outil** (coord. machine, persistant NVS) : **Definir ici**, puis
  **Aller au chgt. outil** (`G53`, Z d'abord, broche stoppée).
- Écran **voilé tant que le homing n'a pas été fait** (overlay bloquant).
- Le zéro pièce est **persisté en NVS** et restauré vers GRBL au boot
  (`G10 L2 P1`).

### FICH — Fichiers (carte SD) + DETAIL

- Liste des G-code et dossiers (navigation, tri : dossiers puis fichiers par
  date), **miniature du parcours** + taille + **temps d'usinage estimé**.
- Miniatures **chargées paresseusement** quand le défilement s'arrête (max 4
  simultanées, pool statique), déchargées pendant le scroll.
- Sélection → **vue détaillée** (grande miniature, temps estimé) avec
  **lancement conditionné** : homing + zéro pièce requis (états **Homing** et
  **Zero piece** : simple texte précédé d'une coche verte ou d'une croix rouge).
  Au lancement, retour automatique à l'origine pièce si on n'y est pas.
- **Capacité d'usinage** (vue détaillée) : troisième état **Zone usinage**
  (simple texte, rien à toucher) précédé d'une **coche verte**, d'un
  **triangle orange** ou d'une **croix rouge** selon le verdict,
  et, à droite de la miniature, un **mini plan** vue de dessus : la zone
  machine (0 du homing en bas à gauche), le rectangle de la pièce à sa place et
  une croix sur le zéro pièce ; le cadre englobe zone et pièce pour qu'un
  dépassement reste visible. Deux lignes de verdict en dessous.
  - Contrôle, en coordonnées machine (WCO + cote du programme, WCO lu dans
    FluidNC) : X dans [0, dimX], Y dans [0, dimY], Z jamais au-dessus du 0
    machine et, si Z est renseigné, jamais sous −dimZ. Tous les déplacements
    comptent, **rapides G0 compris**, ainsi que les mouvements `G53` (déjà en
    coordonnées machine). Tolérance 0,05 mm.
  - **Vert** : tient dans la zone (2e ligne : taille du parcours).
    **Rouge** : dépassement (ex. « X+ depasse de 12.5 mm », « Z trop profond
    de 2.0 mm »). **Orange** : vérification incomplète — dimensions non
    renseignées, fichier non analysé, zéro pièce non défini (seule la taille
    est vérifiée, et la 2e ligne donne la plage où placer le zéro pièce, en
    coordonnées machine), cotes non déterminées (programme tout en `G91`),
    `G92`/`G10`/`G43.1` dans le fichier, autre repère (`G55`…`G59`) que celui
    actif.
  - En cas de **dépassement**, *Lancer l'usinage* ouvre un **avertissement**
    qui liste les dépassements : **Annuler** (mis en avant) ou **Je sais ce
    que je fais, lancer quand meme !**, grisé avec un **décompte de 10 s**
    affiché dans le bouton avant de devenir cliquable. Le contrôle est refait
    au moment du lancement (le zéro a pu changer).

### USIN — Usinage (job en cours)

- Progression (barre + %, offset d'octets lus), ligne `L…/…`, temps écoulé /
  restant (basé sur l'estimation de la miniature, sinon extrapolé), position
  live, aperçu du parcours.
- **Override d'avance** temps réel −10 % / 100 % / +10 % (octets GRBL 0x90…).
- **Pause / Reprendre** (`!` / `~`) et **Stop** (soft-reset, vide le planner).
- Retour automatique à FICH 30 s après la fin du job.

### PALP — Palpage Z

- Épaisseur du palpeur réglable ±0,1 mm (persistée NVS). **Palper Z** lance un
  cycle **2 passes** (`G38.2` rapide 150 mm/min → retrait 2 mm → lente
  30 mm/min), fixe le Z pièce à l'épaisseur puis remonte de 5 mm.

### REGL — Réglages

Liste défilante (ascenseur à droite), dans cet ordre :

- **Dimensions d'usinage** : zone utilisable de la machine, mesurée depuis le
  0 du homing (X de 0 à +X, Y de 0 à +Y, Z de 0 à −Z). X et Y sont
  obligatoires, Z est facultatif (vide = Z non contrôlé). Toucher X, Y ou Z
  ouvre un **clavier numérique** (valeur en mm, 1 à 5000, deux décimales au
  plus) ; la course lue dans FluidNC est rappelée en aide. Valeurs persistées
  en NVS (`work_x`, `work_y`, `work_z`, namespace `ui`). Elles servent aussi à
  borner les jogs après le homing (voir
  [Jog borné](#jog-borné-à-la-zone-dusinage)).
- Calibration tactile, sensibilité Nunchuk.
- **Pointeur laser** : interrupteur de l'option, décalage mesuré affiché,
  **Regler >** qui ouvre l'écran **Mesure du decalage**, et curseur
  **Intensite** de la croix (5 à 100 %, pas de 5 %, NVS `laser_pct`). Pendant
  le réglage, la croix s'allume à la valeur choisie (si le homing est fait),
  jusqu'à 3 s après avoir lâché le curseur.
- Intensité LED WS2812.
- **Mode clair** : interrupteur. Le basculer ouvre une confirmation :
  **Redemarrer** enregistre le choix (NVS `light`, namespace `ui`) et redémarre
  l'écran, **Annuler** remet l'interrupteur en place. Le homing est à refaire
  après le redémarrage. Impossible pendant un usinage (bouton grisé).
- Couleur de référence (accent).

Au démarrage, tant que X ou Y n'est pas renseigné, un message invite à le faire
après le splash : **Renseigner** ouvre REGL et le clavier sur l'axe manquant
(puis le suivant), **Faire plus tard** ferme le message jusqu'au prochain
démarrage.

## Pointeur laser en croix (option)

Un module laser en croix fixé à côté de la broche sert à **viser l'origine
pièce** sans descendre l'outil. L'option est **coupée par défaut** (REGL).

### Côté FluidNC et montage

- Déclarer la sortie dans le `config.yaml` de FluidNC :

  ```yaml
  user_outputs:
    analog0_pin: gpio.25   # GPIO25 de la carte FluidNC
    analog0_hz: 1000       # fréquence PWM
  ```

  Le laser est câblé sur le **GPIO25 de la carte FluidNC** (à ne pas confondre
  avec le GPIO25 de l'écran, qui commande son rétroéclairage). La sortie est en
  **PWM** pour régler l'intensité : le TFT envoie `M67 E0 Q<intensité en %>`
  pour allumer et `M67 E0 Q0` pour éteindre ; la sortie `analog0` est fixée
  dans le code. Test en console FluidNC : `M67 E0 Q50` puis `M67 E0 Q0`.
- Un GPIO de l'ESP32 sort 3,3 V et quelques mA : pour un module laser 5 V,
  passer par un transistor / MOSFET ou une sortie déjà amplifiée. Le même
  montage fait passer la PWM.
- Un module en croix a souvent un petit régulateur intégré : la luminosité peut
  ne pas suivre le pourcentage de façon linéaire, ou s'éteindre sous un seuil.
  S'il clignote ou s'éteint trop tôt, baisser `analog0_hz` (500 Hz par exemple).
- Le laser doit être **bien vertical** : s'il penche, le décalage varie avec la
  hauteur Z.

### Quand la croix s'allume

Le TFT décide seul ; règles de la plus forte à la plus faible :

| Situation | Croix |
|---|---|
| Option désactivée | jamais (une seule extinction à la désactivation) |
| Homing pas fait, alarme, porte, homing en cours | éteinte |
| Usinage, pause, changement d'outil M6 | éteinte (`M67 E0 Q0` envoyé juste avant le fichier) |
| Réglage de l'intensité dans REGL | allumée pendant le réglage et 3 s après |
| Écran autre que PILOT, ORIG ou Mesure | éteinte |
| Aucune action depuis 3 min | éteinte (un toucher, un jog ou le Nunchuk la rallume) |
| Coupée à la main avec la pastille LASER | éteinte tant qu'on reste sur ces écrans |
| Sinon | allumée |

Les commandes `M67` ne partent qu'au repos (`Idle`, FluidNC refuse le G-code en
alarme et pendant un jog), seulement quand l'état ou l'intensité doit changer,
et au plus une toutes les 100 ms ; l'état voulu est renvoyé après une alarme,
un reset ou un jog.

La **pastille LASER** (PILOT, ORIG, Mesure) a quatre états : allumée (rouge),
éteinte (accent, toucher pour rallumer), indisponible (grisée) et clignotante
(croix hors de portée de la fraise, voir plus bas).

### Mesure du décalage (REGL › Regler >)

1. **Fraise sur le repère** : placer la fraise sur une marque (pointe de V,
   petit trou…), toucher la carte 1 : la position de la broche est mémorisée.
2. **Croix sur la marque** : remonter Z, centrer la croix sur la même marque
   (mini-croix de jog 0.1 / 1 / 10 mm ou Nunchuk). Le décalage s'affiche en
   direct (mémorisé − actuel) ; toucher la carte 2 l'enregistre en NVS.

Toucher à nouveau l'étape 1 recommence la mesure. Si l'origine en cours avait
été prise à la croix avec l'ancien décalage, un message propose de la
redéfinir (l'origine enregistrée ne bouge pas toute seule).

### Prise d'origine à la croix

« Definir origine (X, Y) » envoie `G10 L20 P0 X{-dX} Y{-dY}` : la compensation
est faite une seule fois, à la définition. « Outil a l'origine », le palpage et
le G-code restent inchangés.

**Zone hors de portée de la fraise** : la croix peut viser un point que la
broche ne peut pas atteindre (bande le long des bords de course). Dans ce cas,
sur PILOT et ORIG, la croix et la pastille **clignotent**, l'encadré d'ORIG
affiche « croix hors course » et les boutons de prise d'origine concernés sont
**grisés** (X, Y, et « Definir origine (X, Y) » si l'un des deux l'est ; Z
n'est pas concerné). La course est supposée aller de 0 à `max_travel_mm`,
valeur lue dans FluidNC au démarrage (`$/axes/x/max_travel_mm`,
`$/axes/y/max_travel_mm`) ; si elle n'est pas lue, seul le bas de course est
contrôlé.

## Changement d'outil (M6)

Quand le job rencontre un `M6`, `JobRunner` injecte une macro : `G53 G0 Z0` →
`M5` → pause 2 s → déplacement au point de changement d'outil (ou X0 Y0
machine) → **pause** (état `WaitToolChange`). Après changement physique,
« Reprendre » remonte Z et ramène la broche **au-dessus du dernier palpage Z**
(position machine X/Y du contact, lue dans `[PRB:…]`), ou à l'origine pièce
X0 Y0 si aucun palpage n'a été fait, puis bascule sur l'écran PALP
(état `WaitProbe`). Une fois le palpage terminé (`[PRB:…]` détecté), retour à
l'écran USIN ; « Reprendre » relance la broche (`M3` + 3 s) et le flux.

## Jog Nunchuk

Polling I2C à 20 Hz. Jog sur l'axe dominant uniquement (pas de diagonale),
vitesse proportionnelle à la déflexion × sensibilité, petites commandes de
0,1 s de trajet pour garder le planner alimenté (arrêt quasi instantané au
relâchement). Contrôle de flux : max 3 commandes non acquittées. Ré-init
automatique du Nunchuk en cas d'erreur I2C.

**Z aux boutons avant** :

- **C** (petit bouton du haut) monte Z, **Z** (gâchette du bas) le descend.
  Les deux ensemble : rien.
- Un bouton appuyé est prioritaire sur le joystick.
- Vitesse volontairement lente, la course Z étant faible : 200 mm/min ×
  sensibilité, soit 100 mm/min à la sensibilité par défaut de 50 % (contre
  1000 mm/min pour X/Y).
- La première demi-seconde à 20 % de cette vitesse, pour approcher par petites
  touches.

Après le homing, X, Y et Z sont bornés à la zone d'usinage, comme le jog
tactile (voir [Jog borné](#jog-borné-à-la-zone-dusinage)) : en butée, plus
rien n'est envoyé tant que l'on pousse vers l'extérieur.

## Jog borné à la zone d'usinage

Commun à l'écran et au Nunchuk (`FluidNC::jog`), actif dès que le homing est
fait. Zone en coordonnées machine :

| Axe | Bas | Haut |
|---|---|---|
| X | 0 | dimension X de REGL (à défaut, course lue dans FluidNC) |
| Y | 0 | dimension Y de REGL (à défaut, course lue dans FluidNC) |
| Z | −dimension Z de REGL (non borné si Z est vide) | 0 machine |

- Chaque jog part vers une **cible absolue en coordonnées machine**
  (`$J=G53 G21 X… F…`) ramenée dans la zone : même avec des appuis rapides ou
  le Nunchuk qui enchaîne ses commandes, la machine ne peut pas viser plus loin
  que la limite.
- La cible part de celle du jog précédent, pas de la position affichée (les
  rapports à 5 Hz sont en retard sur les commandes en file). Sans jog en
  cours, elle part de la position d'un rapport reçu à l'arrêt après le dernier
  mouvement : juste après l'arrêt d'un jog continu, un appui peut donc être
  ignoré le temps du rapport suivant (≤ 0,2 s).
- Hors de la zone (dimensions réduites après coup), on peut toujours revenir
  vers elle, jamais s'en éloigner.
- Sans homing (démarrage, alarme), le jog reste relatif et libre
  (`$J=G91 …`).

## Couche FluidNC (protocole)

- **État** : rapports `?` à 5 Hz, parsing `MPos`/`WPos`/`WCO`/`FS`, déduction
  WPos↔MPos via le WCO.
- **Flags de session** : `isHomed()` (validé au retour `Idle` après `$H`,
  invalidé par alarme / soft-reset) et `isWorkZeroSet()` (X et Y mis à zéro ;
  Z optionnel, via masque d'axes persisté).
- **Palpage** : `probeZ(épaisseur, feedRapide, feedLent, profondeurMax)` +
  détection de fin (`[PRB:…]`), position X/Y du contact mémorisée (retour M6).
- **Coches de session** : `axisCheck(axe)` / `toolChangeCheck()` → 0 jamais
  défini, 1 sauvegardé (NVS), 2 réglé depuis la mise sous tension.
- **Pointeur laser** : `setLaserOutput(on)` (`M67 E0 Q<intensité>` /
  `M67 E0 Q0`) et `setLaserPower(%)`, avec suivi de l'état et de l'intensité
  envoyés (état inconnu après alarme, reset ou jog) ; course X/Y lue au
  démarrage (`hasMaxTravel` / `maxTravel`).
- **Accusés** : `takeAck(&error)` expose les `ok`/`error:` (streaming +
  contrôle de flux Nunchuk).
- **Jog** : `jog(axe, distance, feed)` relatif libre sans homing, cible
  absolue `G53` bornée par `setWorkZone(dims)` après homing (voir
  [Jog borné](#jog-borné-à-la-zone-dusinage)) ; `jogCancel()` (`0x85`).

## Streaming de jobs (JobRunner)

Streaming **à comptage de caractères** : jusqu'à 16 lignes / 120 octets en vol
(< 128 o du buffer RX GRBL), dépilées au fil des accusés `ok`. Les commentaires
(`;…`, `( … )`) et lignes vides sont retirés. Une erreur GRBL déclenche un
*feed hold* et arrête le job. La progression est estimée sur l'offset d'octets ;
le total de lignes est compté à l'ouverture.

## Miniatures G-code (aperçu du parcours)

Deux passes en streaming sur le fichier (jamais chargé en RAM) : boîte
englobante des coupes puis rastérisation **60×60, 8 bpp** (intensité cumulée par
passage). Seules les avances de coupe (`G1/G2/G3` avec Z ≤ 0) sont tracées.
Cache sous `/thumbs/<chemin-aplati>.thb` avec en-tête (magic, dimensions,
taille et mtime du source, temps estimé) ; invalidation sur incohérence ou
troncature ;
nettoyage des caches orphelins. Le temps d'usinage est estimé pendant la passe 1
(distance / feed, G0 à 2000 mm/min).

La passe 1 relève aussi l'**encombrement** du programme (`gthumb::Extents`,
stocké dans l'en-tête du cache, magic `CNTH`) pour la capacité d'usinage :

- min/max par axe de **tous** les points atteints, G0 compris ; les arcs
  comptent leurs extrêmes exacts (angles 0/90/180/270° du balayage), dans les
  trois plans : `G17` (XY, `I`/`J`), `G18` (ZX, `I`/`K`) et `G19` (YZ,
  `J`/`K`), axes ordonnés comme dans GRBL et FluidNC ;
- un axe n'est connu qu'à partir de la première cote **absolue** qui le cite
  (la position de départ de la machine n'est pas dans le fichier) ;
- `G20` converti en mm ; mots d'une ligne interprétés quel que soit leur ordre ;
- `G53` relevé à part (coordonnées machine) ; `G28`/`G30` : point
  intermédiaire relevé, cotes inconnues ensuite ; `G38.x` : cible de palpage
  ignorée, cote inconnue ensuite ;
- `G92`, `G10`, `G43.1` (décalage modifié) et repères `G54`…`G59` utilisés
  sont signalés.

Les caches des anciens formats (`CNTF` sans encombrement, `CNTG` avec arcs
`G18`/`G19` approchés par leur corde) sont régénérés au premier passage dans
FICH après la mise à jour ; un fichier sans cache valide
est aussi analysé à l'ouverture de sa vue détaillée (hors usinage en cours).

> ⚠️ Ce n'est **pas** un rendu de la matière enlevée mais le parcours d'outil
> projeté (vue de dessus).

## Compilation / flash

```bash
pio run                      # compiler
pio run --target upload      # flasher l'ESP32 de l'écran
pio device monitor           # console série (115200, décodeur d'exceptions)
```

### Captures d'écran (port série USB)

Le firmware écoute deux commandes de maintenance sur le port USB (`Serial`,
indépendant de la liaison FluidNC) :

- `SHOT` : force un rendu complet de l'écran et envoie chaque zone LVGL
  (`SHOT x1 y1 x2 y2`, puis pixels RGB565 compressés en plages
  longueur + couleur), terminé par `SHOT END` ;
- `TAP x y` : appui simulé de 120 ms au point (x, y), pour naviguer.

[`tools/screenshot.py`](../tools/screenshot.py) enchaîne appuis et captures et
écrit des PNG 480×320 (pyserial, fourni par PlatformIO ; fermer le moniteur
série avant) :

```bash
~/.platformio/penv/Scripts/python tools/screenshot.py COM6 \
    tap:31,59 wait:1 shot:docs/img/pilot.png
```

Onglets du rail : x = 31, y = 59 (PILOT), 105 (ORIG), 151 (PALP), 197 (FICH),
243 (USIN), 289 (REGL). Une capture prend 5 à 20 s selon l'écran ; l'interface
est figée pendant l'envoi.

## Calibration du tactile

Au premier démarrage (pas de calibration en NVS), la calibration se lance
automatiquement. Relançable depuis **REGL → Calibration tactile** ; le résultat
est persisté en NVS (namespace `display`).

> ℹ️ Les libellés de l'UI sont en français sans accents (les polices Montserrat
> intégrées de LVGL couvrent l'ASCII ; voir note dans `include/lv_conf.h` pour
> compiler une police Latin-1).

---

## Licence

Ce projet est sous licence **MIT**. Voir le fichier [LICENSE](../LICENSE) pour plus de détails. Vous êtes libre de l'utiliser, le modifier et le distribuer.
