# CNC32-TFT

Firmware de l'écran tactile 4" de la **CNC32 / RS-CNC32 de
[maker.fr](https://www.makerfr.com)**. L'écran pilote la machine sans
ordinateur : déplacements, prise d'origine, palpage, choix d'un fichier sur la
carte SD et suivi de l'usinage.

![L'écran monté sur la machine](docs/img/photo-machine.jpg)

Il remplace le firmware d'origine
([mstrens/grbl_controller_esp32](https://github.com/mstrens/grbl_controller_esp32))
et dialogue avec la carte **FluidNC** de la machine (testé avec FluidNC 3.7.x).

## Installer ou mettre à jour le firmware

Tout se fait depuis le navigateur, sans rien installer :

👉 **[Ouvrir l'installateur web](https://christianaubry.github.io/CNC32-TFT/)**

1. Utilisez **Chrome, Edge ou Opera** sur un ordinateur (Firefox, Safari et les
   téléphones ne savent pas parler au port USB).
2. Branchez l'écran à l'ordinateur avec un câble USB **de données**.
3. Cliquez sur **Installer le firmware**, choisissez le port de l'écran
   (« CP210x » ou « USB Serial »), puis **Connecter**.
4. Confirmez l'installation. **Ne cochez pas l'effacement** de l'appareil :
   vos réglages (calibration, dimensions, origine…) sont conservés.
5. Attendez la fin (environ 1 minute) : l'écran redémarre tout seul.

> Si aucun port n'apparaît : essayez un autre câble (certains ne font que la
> charge), installez le pilote
> [CP210x](https://www.silabs.com/developer-tools/usb-to-uart-bridge-vcp-drivers)
> et fermez tout autre logiciel qui utilise le port (moniteur série…).

## Premier démarrage

1. **Calibration du tactile** : touchez successivement les coins indiqués.
   Elle se relance plus tard depuis **REGL → Calibration tactile**.
2. **Dimensions d'usinage** : un message demande la zone utile de la machine
   (X et Y obligatoires, Z facultatif, en mm depuis le 0 du homing). Touchez
   **Renseigner** et saisissez les valeurs. Elles servent à empêcher les
   déplacements de sortir de la machine et à vérifier qu'un fichier tient
   dans la zone.

## Usiner une pièce, pas à pas

Le rail de gauche donne accès aux six écrans : **PILOT**, **ORIG**, **PALP**,
**FICH**, **USIN** et **REGL**.

### 1. Faire le homing — PILOT

![Écran PILOT](docs/img/pilot.png)

- Touchez **Homing** : la machine cherche ses butées. Une coche verte confirme.
- Déplacez la broche avec les flèches X / Y / Z. Choisissez le pas avec
  **< >** (0,01 / 0,1 / 1 / 10 mm). Un **appui long** (1 s) déplace en continu
  jusqu'au relâchement.
- En haut : coordonnées **M** (machine) et **P** (pièce).
- **Deverrouiller** sert seulement après une alarme (butée touchée, arrêt
  d'urgence).

### 2. Placer l'origine de la pièce — ORIG

![Écran ORIG](docs/img/orig.png)

- Amenez la broche (ou la croix laser, si l'option est active) sur le coin de
  la pièce, puis touchez **Definir origine (X, Y)**.
- **X**, **Y**, **Z** règlent un seul axe à la fois.
- **Outil a l'origine (X, Y)** ramène la broche sur l'origine pour vérifier.
- Coche **verte** = réglé depuis l'allumage, **orange** = valeur mémorisée à
  revérifier.
- **Changement outil** : **Definir ici** mémorise l'endroit où changer de
  fraise, **Aller au chgt. outil** y emmène la broche.

L'écran reste voilé tant que le homing n'est pas fait.

### 3. Mesurer la hauteur de l'outil — PALP

![Écran PALP](docs/img/palp.png)

- Posez la sonde sur la pièce, sous la fraise, et branchez la pince.
- Réglez l'**épaisseur de la sonde** (mémorisée).
- Touchez **Palper Z** : la fraise descend deux fois (rapide puis lente), règle
  le Z de la pièce et remonte de 5 mm. Retirez la sonde.

### 4. Choisir le fichier — FICH

![Écran FICH](docs/img/fichiers.png)

Les fichiers G-code de la carte SD s'affichent avec un aperçu du parcours et le
temps estimé. Touchez un fichier pour ouvrir sa fiche :

![Fiche d'un fichier](docs/img/detail.png)

Trois voyants résument l'état :

| Voyant | Signification |
| --- | --- |
| **Homing** | le homing a été fait |
| **Zero piece** | l'origine de la pièce est définie |
| **Zone usinage** | vert : le parcours tient dans la machine ; orange : vérification incomplète ; rouge : dépassement |

Le bouton **Lancer l'usinage** apparaît une fois le homing fait et l'origine
définie. Le petit plan montre la zone de la machine, la pièce et son origine.
En cas de dépassement, un avertissement s'affiche au lancement : on peut
annuler ou, après 10 s, lancer quand même.

### 5. Suivre l'usinage — USIN

![Écran USIN](docs/img/usin.png)

- Progression, temps écoulé et restant, position et aperçu du parcours.
- **−10 % / 100 % / +10 %** : ajuste la vitesse d'avance en direct.
- **Pause** / **Reprendre**, et **Stop** pour tout arrêter.
- L'écran revient à FICH 30 s après la fin.

### Changement d'outil en cours d'usinage

Quand le fichier demande un autre outil (`M6`), la broche s'arrête, remonte et
va au point de changement d'outil, puis l'usinage se met en pause :

1. changez la fraise, puis touchez **Reprendre** ;
2. la broche se place au-dessus du dernier palpage et l'écran PALP s'ouvre :
   palpez la nouvelle fraise ;
3. de retour sur USIN, touchez **Reprendre** : la broche redémarre et
   l'usinage continue.

## Réglages — REGL

![Écran REGL](docs/img/regl.png)

- **Dimensions d'usinage** de la machine.
- **Calibration tactile** et **sensibilité du Nunchuk**.
- **Pointeur laser** (option, voir plus bas).
- **Intensité de la LED** d'état.
- **Mode clair** (l'écran redémarre ; le homing est à refaire).
- **Couleur de référence** de l'interface.

Le mode clair, plus lisible dans un atelier très éclairé :

![Écran PILOT en mode clair](docs/img/pilot-clair.png)

## Manette Nunchuk (facultatif)

Branchée sur le connecteur I2C de l'écran, elle déplace la machine :

- joystick : X et Y, vitesse selon l'inclinaison ;
- bouton **C** : monte Z, gâchette **Z** : descend Z (lentement).

## Pointeur laser en croix (facultatif)

Un laser en croix fixé à côté de la broche permet de viser l'origine sans
descendre l'outil.

1. Câblez le laser sur le **GPIO25 de la carte FluidNC** (via un transistor
   s'il est en 5 V) et ajoutez au `config.yaml` de FluidNC :

   ```yaml
   user_outputs:
     analog0_pin: gpio.25
     analog0_hz: 1000
   ```

2. Dans **REGL → Pointeur laser**, activez l'option, puis **Regler >** pour
   mesurer l'écart entre la fraise et la croix : placez la fraise sur une
   marque, touchez l'étape 1, centrez la croix sur la même marque, touchez
   l'étape 2.
3. Le curseur **Intensite** règle la luminosité de la croix.

La croix s'allume sur PILOT et ORIG, et s'éteint pendant l'usinage et après
3 minutes sans action. La pastille **LASER** en haut de l'écran l'allume ou
l'éteint à la main.

## En cas de souci

| Problème | Solution |
| --- | --- |
| ORIG est voilé, pas de bouton **Lancer** | faites le homing (PILOT) |
| La machine ne bouge plus, LED rouge | alarme : **Deverrouiller** sur PILOT, puis homing |
| Le toucher est décalé | REGL → **Calibration tactile** |
| « Carte SD absente » | réinsérez la carte (FAT32) et redémarrez l'écran |
| Un déplacement s'arrête avant la butée | il est limité aux **dimensions d'usinage** (REGL) |

## Pour aller plus loin

- [Documentation technique](docs/TECHNIQUE.md) : brochage, architecture,
  protocole FluidNC, détails de chaque fonction.
- Compiler soi-même avec [PlatformIO](https://platformio.org) :
  `pio run` puis `pio run --target upload`.

## Licence

Projet sous licence **MIT** : voir [LICENSE](LICENSE).
