# FRO Trainer

Trainer (mod menu) pour le mode histoire de GTA VI.

Il vise un seul build du jeu : l'exe Xbox Series `game_scarlett_master.exe` 1.0.2.1 (horodatage 1794606036),
lancé sur PC par une couche de compatibilité basée sur VIctory. Sur un autre build, ScriptHook désactive ce
qu'il ne reconnaît pas.

## Installation

Jeu fermé, dans le dossier `shvi\` à côté de `game_scarlett_master.exe` :

| Fichier | Rôle |
|---|---|
| `shvi\shvi_core.dll` | ScriptHook VI |
| `shvi\plugins\trainer.asi` | le trainer |
| `shvi\natives\1794606036.json` | la table des fonctions du jeu : copier `nativedb\db\1794606036\native_table_full.json` |

La couche VIctory doit charger le cœur : `VICTORY_LOAD_DLLS=<jeu>\shvi\shvi_core.dll`
(patch [`hosts/victory/load_host_dlls.patch`](hosts/victory/load_host_dlls.patch)).

**Mise à jour :** la ligne « FRO Trainer update » du menu télécharge la dernière version publiée ici
(`trainer.asi` et `shvi_core.dll`, SHA-256 vérifiés). Elle prend effet au lancement suivant.
`FRO_NO_UPDATE_CHECK=1` évite la vérification au démarrage.

## Commandes

| Action | Clavier | Manette |
|---|---|---|
| Ouvrir, fermer | F4 | RB + croix gauche |
| Se déplacer | flèches, ou pavé 8 / 2 | croix |
| Changer une valeur | gauche / droite, ou pavé 4 / 6 | croix gauche / droite |
| Valider | Entrée, ou pavé 5 | A |
| Revenir | Retour arrière, ou pavé 0 | B |
| Console des natives | la touche à gauche de 1 (`²` en AZERTY, `` ` `` en QWERTY) | |

Dans les listes de véhicules, taper des lettres ou des chiffres lance la recherche, et **flèche droite**
ajoute le véhicule aux favoris ou l'en retire.

## Le menu

- **Vehicles** : tout le catalogue du jeu (voitures, motos, vélos, quads, hélicoptères, avions, bateaux,
  trains), rangé par type puis par marque. Le véhicule apparaît à côté de toi par la triche véhicule du jeu.
  - **Favorites** en tête de page (cœur rose), gardés dans `shvi\trainer_favorites.txt`.
  - Options : monter au volant, garder le véhicule précédent.
  - Au moins 3 s entre deux apparitions. Si tu es déjà dans un véhicule, tu y restes et le nouveau apparaît
    à côté.
- **Player** : santé, recherche de la police, capacités, déplacements, apparence, personnages de l'histoire.
  - **Money > Cash** : le liquide de Jason ou de Lucia monte à 20 000 $, le plafond du jeu. À 0 $, le jeu
    supprime l'argent du personnage : retire d'abord un peu au distributeur.
  - **Money > Cash: add through the game** : ajoute du liquide par une vraie transaction du jeu, sans dépasser
    20 000 $.
  - **Money > Bank** : choisis ton plafond BuckMe (15 000, 100 000, 500 000 ou 2 000 000 $, le plus bas par
    défaut), puis remplis le compte courant jusqu'à lui. Le niveau se lit dans l'appli BuckMe. Au-dessus du
    plafond, le jeu refuse de payer avec le compte, achats comme retraits.
  - **Progress** : rangs des quatre compétences, niveau du casier judiciaire, points de relation. Ces réglages
    restent dans la sauvegarde.
  - **Abilities** : multiplicateurs d'usure et de recharge de l'endurance.
  - **Health > God mode (drops damage to you)** : le jeu ne t'applique plus aucun dégât (la voiture où tu
    es peut encore en prendre).
- **Weapons** : munitions, collections d'armes, arme en main, balles explosives, tuer en un coup, armes
  autorisées là où le jeu les bloque. La recherche de collection trouve celle qui donne l'arme choisie, ou la
  plus grande.
  - **Ammo** : munitions qui ne baissent plus (chargeur et réserve), et **Jam everyone else's guns** qui vide
    les armes de tous les autres, alliés de mission compris.
- **Vehicle** (celui où tu es assis) : état, conduite, lumières et portes.
  - **Condition** : plein de carburant ou de charge, en une fois ou gardé plein, pneus increvables (ils le
    restent quand tu descends, jusqu'à ce que tu montes dans un autre véhicule).
  - **Driving** : kit nitro gardé plein, puissance du moteur x1 à x50.
  - **Paint** : couleur principale et secondaire.
  - **Tracker** : liste des pièces de la voiture dans le journal, et **Remove tracker** (appuyer deux fois)
    pour retirer le traceur, rouge compris. Sauvegarde avant : la voiture reste sans traceur.
  - **Personal vehicle > Replace Jason's personal vehicle** : la voiture où Jason est assis devient sa voiture
    personnelle. Elle remplace la précédente, qui peut quitter le garage. Attends la confirmation avant de
    sauvegarder.
- **Spawn** : personnages de l'histoire, modèles, nettoyage des alentours.
- **Teleport** : point de passage (par la téléportation du jeu), positions enregistrées, coordonnées, no-clip.
- **Time** et **Weather** : heure, préréglages, vitesse du jeu ; météo, pluie, vent.
- **World** : circulation, piétons, actions autour de toi, carte, gravité.
- **Misc** : écran et son, radio, journal, **Console** (la console des natives du cœur, voir
  [`docs/CONSOLE.md`](docs/CONSOLE.md)). La vue à la première personne est bloquée : elle arrêtait le jeu.
- **Settings** : taille du menu (gardée dans `shvi\trainer_settings.txt`), intervalle de réapplication,
  ligne d'état.
- **Scripts** : les scripts Lua 5.4 posés dans `shvi\scripts\` (créé vide au premier lancement), leurs pages,
  ceux qui se sont arrêtés avec leur erreur, et **Reload scripts**. API et exemples :
  [`docs/LUA.md`](docs/LUA.md) et [`samples/trainer/scripts`](samples/trainer/scripts).

Le badge `EXP` marque une fonction expérimentale. Une fonction bloquée affiche pourquoi.
Chaque action écrit ce qu'elle a fait dans `shvi\shvi.log`.

Le plugin à part `klbf_radio.asi` ([`samples/klbf_radio`](samples/klbf_radio)) transmet la station de radio
écoutée à KLBF (`Local\KlbfRadioState`).

## Compiler

Visual Studio 2022 (MSVC, MASM) et CMake 3.24 ou plus. MinHook, Dear ImGui, Zydis et Lua 5.4.8 sont
téléchargés à la configuration.

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Sorties : `build\Release\shvi_core.dll` et `build\shvi\plugins\trainer.asi`. Les tests du trainer seuls :
`build\Release\shvi_trainer_tests.exe`. Le trainer est dans [`samples/trainer`](samples/trainer).

## Publier une version

1. Monter `fro::kVersion` dans `samples/trainer/fro_update.hpp`, compiler, lancer les tests.
2. Pousser, puis publier les deux fichiers sous ces noms exacts :
   `gh release create v0.2.0 build/shvi/plugins/trainer.asi build/Release/shvi_core.dll --title "FRO Trainer 0.2.0"`.

Le menu propose la mise à jour dès que le tag de la dernière version est plus récent que la sienne.

## Licence

Voir [LICENSE](LICENSE) et [NOTICE](NOTICE). Il n'y a aucun fichier du jeu dans ce dépôt.
