# FM-1 Control 0.5.0, compatible Baud Girl

Panneau de contrôle MPC pour le **M-VAVE FM-1** avec le firmware **Baud Girl FM-1+VA version 102** (pas pour le firmware d'origine), avec son audio USB sur la piste MPC.
Adapté de « MPC USB Bridge » de NOXED (https://github.com/molgino/noxend-mpc-plugins). Licence GPL-3.0-or-later.
Projet indépendant, sans lien avec M-VAVE ni Baud Girl. Les numéros de CC viennent du manuel du firmware
(https://baudgirl.com/work/FM-1+VA/manual, sections 11.8 et 11.9).

## Pages
VA, FM ENV, FX 1, FX 2, PANEL (19 boutons du FM-1, preset, 4 knobs), DX7, SETUP (connexion, langue).

## Langue
Français au départ ; bouton FR / EN en haut de la page SETUP. Le choix est enregistré avec le projet (nouveau en 0.3.0).

## Page DX7
Retrouve les banques DX7 de la MPC et de ses disques : fichiers `.syx` (32 patchs, patch seul, plusieurs à la suite) et base `dexed+.db` de Dexed Plus.
Lecture seule. Toucher un patch : le FM-1 le joue à la place du preset en cours, sans l'enregistrer (155 changements de paramètres DX7 ; un envoi
complet écraserait le preset enregistré). Pour le garder : laisser le doigt sur SAVE, sur le FM-1. Changer de preset l'annule.
- DOSSIERS, BANQUES, SONS (familles toutes prêtes) ; FAVORIS et TOUS LES PATCHS en haut des dossiers.
- RANDOM : un patch au hasard dans la liste affichée à droite. CLAVIER : recherche par nom, avec ET, OU, SAUF.
- Favoris : `fm1-favorites.syx`, dans le dossier du plugin. Mise à jour à la main : copier par-dessus, sans supprimer l'ancien dossier.
- Fichiers ou disque ajoutés : toucher DISQUES.

## Réglages du FM-1
GLO : Send CC = On, Send Prog Chg = On (Off d'origine). MIDI Channel = All et FX Channel = 2 (d'origine).

## Audio USB
Le son du FM-1 arrive par l'USB dans la piste du plugin (44,1 ou 48 kHz, 16 ou 24 bits ; la dérive d'horloge est corrigée).
Un seul programme à la fois peut ouvrir cet audio : retirer les autres plugins qui reçoivent le FM-1, et ne pas le choisir
comme interface audio de la MPC. Niveau et état : page SETUP.

## Comportement
- Charger un projet n'envoie rien. SEND ALL envoie le preset, puis les réglages différents des valeurs par défaut du plugin.
- Le firmware n'envoie pas les valeurs d'un preset : les boutons affichés ne suivent pas un changement de preset.
- La banque de knobs « MIDI CC » du FM-1 envoie les CC 74, 71, 73 et 72 sans changer son propre son : le plugin bouge alors seul.
- Si la MPC reçoit aussi le clavier du FM-1 sur cette piste, les notes peuvent être doublées : couper NOTES, ou Local Control sur le FM-1.

- Macros FM : BRIGHT (CC 74), FDBK (CC 71), ATK (KNOB 3, CC 87) et REL (KNOB 4, CC 88). ATK et REL règlent l'enveloppe des
  porteuses FM ; ATTACK et RELEASE (CC 73, 72) règlent l'enveloppe du preset. ATK et REL ne valent que sur la banque de
  knobs « Preset » du FM-1 avec ses quatre macros d'origine ; SEND ALL ne les renvoie pas.

## Pas accessible par CC dans le firmware
Réglage détaillé des 6 opérateurs FM, moteur 8-Bit (sauf enveloppe et LFO), pas du séquenceur, arpégiateur, SAVE.
On y accède par les boutons de la page PANEL et l'écran du FM-1. Bitcrush : par sa banque de knobs (KNOB 1 à 4).

## Tests
`sh tests/run_tests.sh` (ordinateur, sans matériel). La 0.2.3 a été essayée sur une MPC Live III (MPC 3.11) avec un FM-1 en firmware 102.
