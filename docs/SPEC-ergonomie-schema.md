# Spécification d'ergonomie du schéma — S3.0 (contrat de mesure)

Statut : **contrat de S3**, arrêté le 2026-11-29. Il ne décrit pas ce que fera l'éditeur, il
décrit **ce qui sera compté** et **ce qui doit être vrai à la fin** pour que S3 puisse être
jugé. Référence à battre : `eeschema` 9.0.8 (ce que l'option C aurait livré). Cible de goût :
Altium (§7 de `REPRISE-schemas-electroniques.md`, décision A de Lex).

Outils : `scripts/sch-ergo-bench.sh` (harnais) et `scripts/fixtures/make-ergo-sb.py`
(fixture SB/SC, engendrée pour que ses blocs `lib_symbols` soient copiés verbatim de
`/usr/share/kicad/symbols/Device.kicad_sym`).

---

## 1. Ce qu'est un geste (définitions opposables)

Le harnais écrit chaque geste dans `work/actions.log` : `horodatage EPOCHREALTIME`, type,
multiplicité, détail. Types et comptage :

| Type | Définition | Compté |
|---|---|---|
| frappe | un appui clavier ; une combinaison (`ctrl+s`, `ctrl+a`) compte **1** | `1` |
| frappe | saisie de texte | `len(texte)` (poser `220n` = 4 frappes) |
| clic | un appui + relâchement de bouton | `1` |
| double-clic | un geste de fin (c'est ce qu'eeschema exige pour terminer un fil) | `1` |
| dialogue modal | une fenêtre modale **ouverte** (comptée à l'ouverture, pas à la fermeture) | 1 par ouverture |
| seconde | temps mural du premier geste au dernier, **hors** lancement de l'éditeur | mesuré |

Ne sont **pas** comptés, mais sont consignés dans le journal : les dialogues d'installation
de KiCad au premier lancement (`Configure KiCad Settings Path`, table de bibliothèques,
`Welcome to KiCad`), qui ne dépendent pas de l'éditeur mais d'un profil neuf.

Ce qui est compté comme "obligatoire" pour la souris : un déplacement de souris n'est compté
que s'il est nécessaire à l'accomplissement du scénario. Un scénario sans déplacement
obligatoire veut dire qu'il existe une suite de frappes qui va au bout.

## 2. Environnement de mesure (reproductible)

- `Xvfb $DISPLAY -screen 0 1280x720x24`, display privé (jamais l'écran de Lex).
- `VIKICAD_SOCKET` exporté vers un socket privé du bac à sable (aucune instance de Lex
  n'est pilotée, même quand la cible sera vikiCAD).
- `KICAD_CONFIG_HOME=$HOME/.cache/sch-ergo-bench/kicad-conf` : profil persistant, donc les
  dialogues d'installation ne sortent qu'une fois et sont traités hors mesure.
- **Géométrie** : feuille A4 du fixture, `Home` (zoom to fit), fenêtre 1280×720, grille
  50 mils. Les 5 condensateurs sont sur une rangée (x = 545…672 px, y = 255 px). Toute
  modification du fixture ou de la taille de fenêtre **invalide les coordonnées** du
  harnais : c'est la seule fragilité assumée, et la vérification d'état final la détecte.

## 3. Scénario SB — valeur de 5 condensateurs sélectionnés ensemble

**Action** : la feuille `ergo-sb.kicad_sch` (5 `Device:C` à 100n + 5 `Device:R` à 10k,
nets VCC/GND par labels, netlist `kicad-cli` : 2 nets de 5 nœuds) est ouverte ; on sélectionne
les 5 condensateurs, on passe leur `Value` de `100n` à `220n`, on enregistre.

**Gestes attendus de la référence** : sélection (1 clic + 4 `shift`+clics), tentative
d'édition en place, puis, à défaut, un cycle par composant.

**État final VÉRIFIABLE** (le harnais le vérifie, il ne le suppose pas) :
- `grep -c '(property "Value" "220n"'` = **5** ;
- la connectivité ne bouge pas : netlist `kicad-cli sch export netlist` identique à celle
  d'avant, aux valeurs près (les valeurs n'apparaissent pas dans la netlist : VCC = 5 nœuds,
  GND = 5 nœuds, 10 broches non connectées).

**Barre à atteindre pour S3** : **0 dialogue modal**, édition en place sur la sélection
multiple (un seul geste de valeur pour les 5).

## 4. Scénario SC — 10 annulations consécutives

**Action** : partant d'un `.vkd` (ici `.kicad_sch`) dont on a figé le hash, on applique une
modification **composite** (les 5 valeurs du scénario SB), on enregistre, puis on fait
**10 `ctrl+z` consécutifs**, on enregistre à nouveau.

**Protocole de hash (important)** : notre fixture est écrite par un script ; eeschema la
réécrit dans sa forme canonique au premier enregistrement. Le hash de référence est donc
pris **après une passe de canonicalisation** (petite modification → enregistrement →
annulation → enregistrement), sans quoi la comparaison de bytes ne mesurerait que la mise
en forme.

**État final VÉRIFIABLE** :
- `sha256` du fichier après les 10 annulations = **hash d'avant** (10/10 exactes) ;
- aucune action composite à moitié défaite : ni valeur `220n` résiduelle, ni `100n`/`10k`
  perdus (5 + 5 valeurs d'origine rétablies) ;
- netlist identique à celle d'avant (`cmp` sur la netlist débarrassée du chemin et de la date).

**Barre à atteindre pour S3** : 10/10 exactes sur le `.vkd`, sans résidu — l'undo
transactionnel de vikiCAD est réutilisé tel quel.

## 5. Scénario SA — feuille vierge : 20 composants + 30 fils + 4 labels

**Action** : feuille vide (`vide.kicad_sch`), au clavier autant que possible : 10 `Device:C`
+ 10 `Device:R`, 30 fils courts, 4 labels (`VCC`, `GND`, `VCC`, `GND`), enregistrement.

**Gestes de la référence (eeschema)** :
- composant : `a` (1 frappe) → dialogue `Choose Symbol` (1 modal) → nom du symbole
  (`Device:C` = 8 frappes) → `Entrée` (1) → clic de pose (1) = **11 gestes + 1 modal** ;
- fil : `w` (1) → clic de départ (1) → double-clic de fin (1) → `Échap` (1) ;
- label : `l` (1) → clic (1) → texte (`VCC` = 3 frappes) → `Entrée` (1) → clic de pose (1).

**État final VÉRIFIABLE** : `(lib_id` = 20, `(wire` = 30, `(label "` = 4 dans le fichier
enregistré (comptage des objets, indépendant de la façon dont ils ont été posés).

**Barre à atteindre pour S3** : **≤ 60 % des gestes d'eeschema** sur SA, et **aucun
déplacement de souris obligatoire** (pose au clavier, symbole attaché à la frappe).

## 6. Résultats mesurés sur la référence — 2026-11-29, BigB

Rapports bruts : `docs/bench/2026-11-29/sb-eeschema.json` et
`docs/bench/2026-11-29/sc-sa-eeschema.json` (produits par le harnais, non retouchés).

| Scénario | Gestes | dont frappes / clics | Dialogues modaux | Durée | État final |
|---|---|---|---|---|---|
| SB | **53** | 33 / 20 | **5** (`Symbol Properties`, un par condensateur) | 22,1 s | vérifié : 5/5 valeurs `220n` |
| SC (10 `ctrl+z`) | 10 | 10 / 0 | 0 | 4 s | hash identique à l'avant, netlist identique, 0 résidu |
| SA | voir ci-dessous | — | 20 (`Choose Symbol`) | 119 s | **partiel** : 20/20 composants, 4/4 labels, **8/30 fils** |

Faits mesurés qui comptent pour S3 :

1. **eeschema n'a aucune édition groupée en place** : avec 5 condensateurs sélectionnés,
   `e` n'ouvre rien (constaté : aucune fenêtre, aucune modification). Il faut 5 dialogues
   `Symbol Properties` — un par composant — soit **5 modaux** et 53 gestes. La barre de S3
   (0 modal) n'est donc pas une coquetterie : c'est l'écart réel avec Altium.
2. **eeschema exige un double-clic pour terminer un fil** : `w` + clic + clic + `Entrée`
   ne crée **aucun** fil (vérifié : 0 objet `wire`) ; `w` + clic + double-clic crée des
   objets. Conséquence pour le harnais : le scénario SA n'a produit que **8 objets `wire`
   pour 30 tentatives**, et le compte des gestes SA reste valable alors que le compte
   d'objets ne l'est pas. **SA n'est donc pas convergé et n'est pas cité comme barre
   chiffrée** — conformément à la consigne « ne pas inventer de chiffres ».
3. **Latence** : médiane 483 ms et p90 1 684 ms entre deux gestes sur SB (dont 5 ouvertures
   de dialogue et 5 clics de validation). C'est le coût du modal, pas celui du dessin : la
   barre S3 (« pose < 50 ms perçue ») devra être mesurée autrement (voir §8).
4. Premier lancement sur un profil neuf : 3 dialogues d'installation (`Configure KiCad
   Settings Path`, table de bibliothèques de symboles, table d'empreintes) — hors mesure,
   mais ils expliquent pourquoi un harnais naïf mesure 0 geste et croit avoir réussi.

## 7. Limites connues du harnais (à corriger en S3, pas cachées)

- `--scenario all` **remet le journal à zéro au début de SC** : le rapport agrégé couvre
  donc SC + SA, pas SB. Pour un chiffre par scénario, lancer `--scenario sb`, puis `sc`,
  puis `sa` séparément (c'est ainsi que les chiffres du §6 ont été obtenus).
- Les coordonnées de clic dépendent du fixture et du zoom-to-fit (§2) : un fixture modifié
  fait échouer la vérification d'état final, jamais silencieusement.
- `--target vikicad` **refuse de mesurer** aujourd'hui : vikiCAD n'a pas d'éditeur de
  schéma avant S3 ; le harnais sort en code 3 avec un rapport `not_measurable` plutôt que
  de produire des zéros trompeurs.
- La latence perçue (< 50 ms à la pose) n'est pas mesurable par des gestes synthétiques :
  elle demande une sonde interne (horodatage dans le `CommandProcessor`), à faire en S3.

## 8. Rejouer

```sh
# SB seul (référence : 53 gestes, 5 modaux, 22 s)
scripts/sch-ergo-bench.sh --scenario sb --out /tmp/bench-sb

# SC seul (référence : 10/10, hash identique)
scripts/sch-ergo-bench.sh --scenario sc --out /tmp/bench-sc

# SA seul (référence : partiel, 20/20 composants, 4/4 labels, fils non convergés)
scripts/sch-ergo-bench.sh --scenario sa --out /tmp/bench-sa

# après S3 : la même chose sur notre éditeur, avec un socket privé
scripts/sch-ergo-bench.sh --target vikicad --scenario sb --out /tmp/bench-nous
```

Le rapport (`report.json`) contient : gestes par type, dialogues observés, fenêtres
nommées au pic, latence médiane/p90/max entre gestes, durée du scénario, hash avant/après
(SC), comptages d'objets (SA/SB) et le journal complet du harnais.
