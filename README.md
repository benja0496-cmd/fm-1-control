# FM-1 Control, for the Baud Girl FM-1+VA firmware

**Compatible with Baud Girl.** For an M-VAVE FM-1 that runs the [Baud Girl FM-1+VA](https://baudgirl.com/work/FM-1+VA/manual) firmware only. It is not made for M-VAVE's original firmware: the controls would not match.

An MPC plugin that controls the FM-1 over USB and brings its USB audio onto the MPC track. Source: GPL-3.0-or-later. The screen is in French or English: it starts in French, tap **EN** on the SETUP page. The choice is saved with the project.

*[Version française plus bas](#français)*

![FM ENV page](docs/screenshots/fm1-en-fm-env.png)

## What it does

- **Pages:** VA, FM ENV, FX 1, FX 2, PANEL (the FM-1's 19 buttons, preset, KNOB 1-4), DX7, SETUP.
- **DX7 patches:** the DX7 page finds the DX7 banks already on the MPC and its drives (`.syx` files, wherever they are, and the presets of Dexed Plus). Browse by folder, bank or kind of sound, type a name, keep favourites, or touch RANDOM. The FM-1 plays the patch in place of its current preset, unsaved. Hold SAVE on the FM-1 to keep it; change preset to drop it.
- **USB audio** of the FM-1 on the plugin's track, with clock drift correction.
- **Both ways:** controls on the MPC move the FM-1, and the FM-1's controls move the MPC's screen.
- Notes from the MPC track play the FM-1.

## Requirements

- FM-1 with the Baud Girl FM-1+VA firmware. Made for and tested with **version 102**. Version 103 lists the same CC numbers; not tested with it.
- MPC OS 3.10.1 or later. **Version 0.2.3 was tested on one MPC Live III, MPC OS 3.11;** 0.3.0 added the language switch and 0.4.0 the DX7 page, redone in 0.5.0. The 32-bit build (MPC Live, Live II, One, X, Force...) compiles but has never been tried on a machine.

## Settings on the FM-1

In GLO > MIDI > MIDI Out: **Send CC = On** and **Send Prog Chg = On** (both are Off at first). MIDI Channel = All and FX Channel = 2 are the firmware's defaults: keep them.

## Install

Use the Plugin Manager of Open MPC once the plugin is in the catalog. By hand: download the zip for your MPC from [Releases](../../releases) (`aarch64`: Live III, XL; `armv7`: the others), copy the folder found in `portable` into `VST2 Plugins` on the MPC's drive, then restart the MPC.

## DX7 page

![DX7 page](docs/screenshots/fm1-en-dx7.png)

- Read: 32-voice banks, single voices, files holding several of either, headerless 4096-byte banks, and `dexed+.db`. Nothing is ever written to your files.
- A patch goes out as its 155 DX7 parameter changes, which the firmware keeps as an unsaved edit. A complete voice dump would overwrite the stored preset at once.
- **FOLDERS / BANKS / SOUNDS:** a folder opens on its banks of 32. SOUNDS holds ready-made searches (basses, pads, drones...). FAVOURITES and ALL PATCHES are at the top of FOLDERS. ALL and the searches show a patch once, however many copies there are.
- **RANDOM** picks a patch in the list on the right: the open bank, a kind of sound, a search, or everything.
- **KEYBOARD:** the list follows every key. AND, OR and NOT combine words.
- **FAVOURITE:** kept as `fm1-favorites.syx`, a standard DX7 file, in the plugin's folder. When you update by hand, copy over the old folder instead of deleting it first.
- The two first Q-Links turn through the left list and the patches.
- The drives are searched a few seconds after the plugin opens. After adding files or a drive, touch DRIVES.
- Changes are heard from the next note. SEND ALL sends the selected patch too.

## Good to know

- Loading a project sends nothing to the FM-1. SEND ALL sends the preset, then the settings that differ from the defaults.
- The firmware does not send a preset's values, so the knobs on screen do not follow a preset change.
- Only one program can open the FM-1's audio at a time: do not also select it as the MPC's audio interface.
- If notes sound twice, turn NOTES off on the SETUP page.
- No CC in the firmware, so not in the plugin: the six FM operators in detail, the 8-Bit engine in detail, SAVE. The PANEL page's buttons and the FM-1's own screen reach them.

## Build

`python tools/build.py "plugins/FM-1 Control"` (Python 3; it downloads the Zig compiler). Tests, on Linux: `sh "plugins/FM-1 Control/tests/run_tests.sh"`.

Credits and licences: [NOTICE.md](NOTICE.md). The colours are a nod to Baud Girl's; no logo or artwork of theirs is used. Independent project, not affiliated with M-VAVE, Baud Girl, NOXED or inMusic.

---

## Français

**Compatible Baud Girl.** Uniquement pour un M-VAVE FM-1 équipé du firmware [Baud Girl FM-1+VA](https://baudgirl.com/work/FM-1+VA/manual). Il n'est pas fait pour le firmware d'origine de M-VAVE : les contrôles ne correspondraient pas.

Plugin MPC qui pilote le FM-1 par USB et amène son audio USB sur la piste de la MPC.

- **Réglages du FM-1 :** GLO > MIDI > MIDI Out, Send CC = On et Send Prog Chg = On (Off d'origine).
- **Testé** (0.2.3) avec la version 102 du firmware, sur une MPC Live III en 3.11 ; la 0.3.0 ajoute le choix de la langue et la 0.4.0 la page DX7.
- **Page DX7 :** retrouve toutes les banques DX7 présentes sur la MPC (fichiers `.syx` et presets de Dexed Plus). Par dossier, banque ou type de son, avec clavier, favoris et RANDOM (dans la liste affichée). Toucher un patch le joue sur le FM-1 à la place du preset en cours, sans l'enregistrer ; laisser le doigt sur SAVE, sur le FM-1, pour le garder.
- **Installation à la main :** copier le dossier qui se trouve dans `portable` vers `VST2 Plugins` sur le disque de la MPC, puis redémarrer.
- **Langue :** français au départ ; bouton FR / EN sur la page SETUP, choix gardé avec le projet.
- Détails : [README du plugin](plugins/FM-1%20Control/README.md).
