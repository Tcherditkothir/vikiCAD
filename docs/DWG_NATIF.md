# Lecture DWG native — état des lieux et cible

**Carte** `t_0909009e` (DWG-C0) · **mesures** 2026-12-07 · **base** `origin/main` = `5590308`
**Statut** : note de cadrage. Aucun code de production n'est livré par cette carte ; les cartes
C1..C4 qui suivent s'engagent sur les critères de la section 5.

Le chantier (c) « lecture DWG maison » a été ouvert sur un constat : *LibreDWG 0.13.3 refuse nos
fichiers*. La mesure du corpus (section 2) corrige ce constat sur deux points, et c'est ce qui
redéfinit la cible :

1. **Ce n'est pas 0.13.3 qui est en cause pour l'essentiel du corpus** : sur les 448 DWG mesurables,
   445 sont convertis avec un `EOF` final, dont 435 à l'identique ; les 3 autres sont **2
   troncatures silencieuses** (rc=0, sortie incomplète) et **1 refus**. S'y ajoutent les 3 fichiers
   de plus de 100 Mo, tous refusés — dont deux plans de 496 et 545 Mo.
2. **Le corpus ne contient aucune des versions annoncées dans la carte** : il est à 96 % du
   R2013 (AC1027) et à 4 % du R2018 (AC1032). Aucun AC1015, AC1018, AC1021, AC1024.

Autrement dit, le problème n'est pas « un format exotique » mais : un lecteur **lié** partiel
(libdxfrw, R13→R2013, 4 143 lignes) qui **perd des entités en silence** (mesuré : 1 141 entités
manquantes sur un R2007, §2.7), et un lecteur **externe** (LibreDWG 0.13.3) qui bute sur les plans
volumineux et tronque deux fichiers en répondant `success`. Les deux sont à remplacer par une même
brique que nous contrôlons.

---

## 1. Ce que vikiCAD fait aujourd'hui

### 1.1 Le dispatch

Tout passe par `core/io/FileOpen.cpp` (`openFileAny`), qui route `.dxf` et `.dwg` vers
`importDxf` / `importDwg` (`FileOpen.cpp:101-108`) ; le CLI (`open`, `import`) et la GUI
(File > Open) partagent ce point unique.

### 1.2 Deux lecteurs DWG, l'un lié, l'autre externe

`importDwg` (`core/io/DxfImporter.cpp:975-988`) essaie **d'abord** le lecteur DWG de
**libdxfrw**, bibliothèque vendorée dans `third_party/libdxfrw` (GPL-2.0-or-later, six patchs
maison — tous côté DXF, aucun côté décodage DWG). La fabrique `dwgR::createReaderForVersion`
(`src/libdwgr.cpp:172-211`) choisit le décodeur par version :

| Version du fichier | Décodeur libdxfrw | État |
|---|---|---|
| AC1012/AC1014/AC1015 (R13, R14, 2000) | `dwgReader15` (198 l.) | lu |
| AC1018 (2004) | `dwgReader18` (602 l.) | lu |
| AC1021 (2007) | `dwgReader21` (485 l.) | lu |
| AC1024 (2010) | `dwgReader24` (43 l., sous-classe de `dwgReader18`) | lu |
| AC1027 (2013) | `dwgReader27` (44 l., sous-classe de `dwgReader21`) | lu |
| AC1032 (2018) | **absent de la fabrique** → `nullptr` | refusé |

L'ensemble des décodeurs DWG de libdxfrw fait **4 143 lignes** (`src/intern/dwgreader*.cpp`,
`dwgbuffer.cpp`, `dwgutil.cpp`). C'est un lecteur partiel : il ne connaît qu'une partie des
types d'objets DWG et **ne signale pas** ce qu'il ignore (voir §2.5 pour l'écart mesuré).

Quand libdxfrw échoue, `importDwgViaLibredwg` (`DxfImporter.cpp:923-971`) invoque le binaire
**externe** `dwg2dxf` (GNU LibreDWG), cherché dans le `PATH` puis `~/.local/bin`, avec un
**timeout de 120 s**, écrit un DXF dans un `QTemporaryDir`, et le fait relire par `importDxf`.
Le refus, s'il y en a un, est une phrase actionnable (`dwgUnreadableMessage`, l.890-908) qui
nomme le convertisseur **et sa version** (obtenue en exécutant `dwg2dxf --version`).

**LibreDWG n'est lié par rien** : aucune occurrence de `libredwg`/`redwg` dans les
`CMakeLists.txt` du dépôt. C'est un processus invoqué à l'exécution.

### 1.3 Versions installées sur BigB

| Binaire | Chemin | Version | sha256 |
|---|---|---|---|
| système | `/home/lex/.local/bin/dwg2dxf` | 0.13.3 | `3d37392e…` |
| dédié DWG-B1 | `/home/lex/vikicad-deps/install-0.15/bin/dwg2dxf` | 0.15 (tag `a8f182c48`) | `93c6eece…` |

Le CLI ne connaît que le premier (recherche `PATH` puis `~/.local/bin`). Le plugin Obsidian du
coffre vivant, lui, a son propre réglage `dwg2dxfPath` et pointe depuis DWG-B1 sur le 0.15.

### 1.4 Le chemin d'écriture

`core/io/DwgExporter.cpp` : `exportDxf(doc, tmp.dxf, "2000")` puis **`dxf2dwg -y --as r2000`**
(externe, timeout 120 s), le fichier produit — jamais le code de retour — servant de verdict.
Le DXF de sortie est donc du R2000, la seule version que LibreDWG écrive correctement
(patchs 0003/0005/0006 côté libdxfrw pour que ce DXF soit digérable).

**Conséquence pour la cible** : le format que vikiCAD *écrit* est AC1015. Un lecteur maison qui
commence par R2000 ferme la boucle `export → import` dès le premier palier, sans dépendre d'un
fichier client.

### 1.5 Ce qui est déjà natif

Le **DXF** est natif (libdxfrw + 6 patchs, R12→2018 en lecture). Le mapping DXF → modèle couvre
**36 types** d'entités (`DxfImporter.cpp` : `addLine`, `addLWPolyline`, `addText`, `addMText`,
`addArc`, `addCircle`, `addEllipse`, `addHatch`, `addSpline`, `addInsert`, `addDim*`, …). C'est
cette surface de mapping qu'un lecteur natif devra alimenter : elle existe et elle est testée.

### 1.6 Une référence de documentation morte

Six emplacements de `core/io/DxfImporter.{h,cpp}`, `core/io/FileOpen.h` et `cli/main.cpp`
renvoient à `docs/DWG.md`, **qui n'existe pas** (`origin/main` ne porte que `AGENT.md`, `DEVLOG.md`,
`FUSION_GAP.md`, `GABARIT-carte-prealable.md`, `KEYMAP.md`, `LESSONS.md`, `PCB_CAM.md`,
`REPRISE.md`, `SPEC-ergonomie-schema.md`, `manques-altium-vs-kicad9-2026-11-29.md`). La présente
note prend ce rôle : les renvois devront pointer `docs/DWG_NATIF.md` (carte C1, une ligne de
code, pas un changement de comportement).

---

## 2. Corpus réel

### 2.1 Inventaire

`/mnt/ssd120/ConceptsVariables` (coffre de Lex) : **451 DWG**, **2,54 Go**, médiane 1,6 Mo,
maximum 622 Mo ; **896 DXF** hors cache du plugin (2,24 Go, médiane 1,9 Mo) — les deux fichiers
DXF de 35 et 29 Mo restants sont le cache du plugin Obsidian, pas des données.

Répartition par en-tête (6 premiers octets), mesurée fichier par fichier :

| Version | Fichiers | Poids |
|---|---|---|
| **AC1027** (R2013) | **435** | 751 Mo |
| **AC1032** (R2018) | **16** | 1 847 Mo |
| AC1015 / AC1018 / AC1021 / AC1024 | **0** | — |

Deux corrections à la prémisse de la carte, et elles changent la cible :

1. **Aucun fichier AC1015, AC1018, AC1021 ni AC1024.** Le « cas de nos trois fichiers » que la
   carte situe en R2004 est en réalité **un AC1027 de 75,5 Mo et deux AC1032 de 496 et 545 Mo**
   (les messages de LibreDWG parlent de « R2004 Section Page Map » parce que c'est le *mécanisme
   de sections* de tous les formats 2004+, pas la version du fichier).
2. **Les quatre plus gros fichiers portent tout le risque** : 75,5 Mo (AC1027), 496,3 Mo (AC1032),
   545,4 Mo (AC1032), 593,6 Mo (AC1032, `A-15 et A-20.dwg`) — les trois derniers n'avaient jamais
   été mesurés avant cette carte.

Les 896 DXF ne sont **pas** un recours pour ces plans : aucun ne porte le même nom qu'un DWG
(0 sur 896 ; 431 partagent seulement un préfixe). Le « réexporte en DXF » du message de refus est
donc un travail que l'utilisateur doit faire dans AutoCAD, pas une ressource déjà dans le coffre.

### 2.2 Ce que 0.13.3 (le binaire système) fait du corpus

Scan complet, 448 fichiers mesurables (les 3 de plus de 100 Mo sont traités en 2.4) :

| Verdict de 0.13.3 | Fichiers | Détail |
|---|---|---|
| converti **à l'identique** (comptes égaux à la référence 0.15) | **435** | 432 des 435 AC1027 + 3 des 13 AC1032 mesurés |
| converti **partiel** (−1 à −3 entités, `EOF` présent) | 10 | tous AC1032 : 15 391/15 393, 723/725, 5 850/5 853, 2 692/2 695, 765/766, 16 288/16 290, 16 485/16 487, 16 534/16 536, 21 080/21 082, 766/767 |
| **tronqué** (rc=0, pas d'`EOF`) | 2 | `TEMPLATE COMPLET YVES REV.6.dwg` (10 Mo, `ERROR: Invalid boundary_handles … for HATCH`), `papineau -marie-anne.dwg` (8,5 Mo, `ERROR: Skip section AcDb:Preview with max decompression size`) |
| **refusé** (rc≠0) | 1 | `Fond de plan montreal.dwg` (75,5 Mo, AC1027, `ERROR: read_R2004_section_info out of range`) |

Les trois fichiers de plus de 100 Mo : refusés par 0.13.3 (`ERROR: Invalid lit_length 4 > 3 bytes
left` pour les deux Natacha, échec immédiat sur `A-15 et A-20.dwg`).

**Verdict** : 0.13.3 lit 445 des 448 fichiers mesurables et 435 sans aucune perte. Ce n'est donc
pas « LibreDWG refuse nos fichiers » : c'est **deux fichiers AC1027 tronqués en silence** (rc=0)
et **les quatre plus gros plans**. La différence est de nature, pas de degré : le défaut grave
n'est pas le refus, c'est le **succès incomplet**.

### 2.3 Ce que 0.15 fait du même corpus

| Verdict de 0.15 | Fichiers |
|---|---|
| converti avec `EOF` | **448 / 448** |
| partiel | 0 |
| tronqué | 0 |
| refusé | 0 |

Les 10 fichiers où 0.13.3 perdait 1 à 3 entités sont complets avec 0.15. **Quel type exactement
manquait n'est pas attribuable en l'état** : les deux exporteurs n'ont pas le même vocabulaire de
sortie (sur `2021AMC21082P1`, 0.13.3 écrit 45 `POLYLINE`, 8 `REGION`, 2 `VIEWPORT`, 29 `ARC`,
14 `DIMENSION` que 0.15 convertit ou n'écrit pas, et 9 `ATTRIB` de moins) — l'attribution
type par type est un travail de C1. En revanche **0.15 ne régresse sur aucun fichier du corpus**
(les 435 comptes identiques de 0.13.3 le restent) : c'est la mesure qui a fondé la carte DWG-B1,
étendue ici à 448 fichiers au lieu de 6.

### 2.4 Les quatre plus gros fichiers (mesure 0.15, un à la fois)

| Fichier | Version | Taille | 0.13.3 | 0.15 (rc, `EOF`, entités) | RSS 0.15 | DXF produit |
|---|---|---|---|---|---|---|
| `Fond de plan montreal.dwg` | AC1027 | 75,5 Mo | refus (`read_R2004_section_info out of range`) | rc=0, `EOF`, 1 655 379 + 11 891 blocs (10,3 s) | 1 568 Mo | 420,8 Mo |
| `Fond de plan montreal Natacha.dwg` | AC1032 | 496,3 Mo | refus (`lit_length`) | rc=0, `EOF`, 1 701 + 8 392 758 blocs (69,1 s) | 9 990 Mo | 2 407,7 Mo |
| `… Natacha - Update 1.dwg` | AC1032 | 545,4 Mo | refus (`lit_length`) | rc=0, `EOF`, 828 + 8 733 450 blocs (68,2 s) | 10 278 Mo | 2 672,7 Mo |
| `A-15 et A-20.dwg` | AC1032 | 593,6 Mo | refus (`comp_bytes 8 > 4`) | rc=0, `EOF`, 334 287 + 8 733 450 blocs (69,3 s) | 10 659 Mo | 2 936,4 Mo |

Deux faits à retenir pour la cible : (1) le contenu de ces plans est **massivement dans les blocs**
(8,4 et 8,7 M d'entités de blocs contre 828 à 1 701 inserts) ; (2) `A-15 et A-20.dwg` et
`Natacha - Update 1` portent la **même bibliothèque de blocs au même compte** (8 733 450 entités,
mêmes types, mêmes totaux) — deux fichiers issus du même gabarit, à confirmer en C2 mais cohérent
avec un usage de modèles AutoCAD.

### 2.5 Ce que vikiCAD lit aujourd'hui (CLI de `origin/main`, 448 fichiers)

| Verdict du produit | Fichiers | Détail |
|---|---|---|
| ouvert, **aucune perte** vs la référence 0.15 | **441** | 433 par libdxfrw (natif), 8 par `dwg2dxf` |
| ouvert, **en sous-compte** | 5 | toutes AC1032, donc toutes par `dwg2dxf` — voir ci-dessous |
| **tué** (mémoire) | 1 | `TEMPLATE COMPLET YVES REV.6.dwg` : 11 Go de RSS à 91 s, tué à la main |
| **refusé** | 1 | `Fond de plan montreal.dwg` (libdxfrw échoue, 0.13.3 refuse) |

Le chemin **natif** (libdxfrw) n'échoue donc que sur **2 des 435 AC1027** — `montreal` (refusé) et
`TEMPLATE COMPLET YVES` (tué) ; les **13 AC1032** mesurés passent tous par le convertisseur externe.

Les cinq imports en sous-compte sont le vrai défaut du produit, parce qu'ils répondent `ok:true` :

| Fichier | vikiCAD | référence 0.15 | Cause |
|---|---|---|---|
| `COMMANDE DE PANNEAUX.dwg` (34,6 Mo) | **0 entité** (53 sautées) | 2 695 entités + 312 091 dans les blocs | DXF 0.13.3 dont les objets sont tous d'un type non mappé |
| `CARTOUCHE AMC-20-001-NBS-NBS.dwg` | 1 entité | 62 | 61 `HATCH` vides sautés |
| `CARTOUCHE AMC-20002-NBS.dwg` | 1 entité | 62 | idem |
| `CARTOUCHE Natacha Belval Soucy.dwg` | 1 entité | 62 | idem |
| `TEMPLATES DÉCARIE.dwg` (40,4 Mo) | 21 006 entités (+40 sautées) | 21 082 | 36 entités non mappées |

**Le compte total n'est pas une unité de comparaison entre les deux chemins** : sur les fichiers
lus par `dwg2dxf`, vikiCAD compte davantage que l'export DXF (jusqu'à +1 126 sur `2021AMC21082P1` et
+1 108 sur `R116`) parce que libdxfrw présente les sommets de `POLYLINE` et les `ATTRIB` comme des
objets séparés. C'est pourquoi la seule comparaison valable est **type par type** (§5), et non le
total — un total qui monte peut cacher un type qui manque.

Et deux cas que le produit accepte alors que la sortie du convertisseur était déjà cassée :
`Fond de plan A-40 Berthierville.dwg` (0.13.3 tronqué, sans `EOF`, 5 232 entités écrites → vikiCAD
en importe **917** et répond `ok:true`) et `TEMPLATE COMPLET YVES` (11 Go de RSS). **Aucun des deux
n'est signalé.**

### 2.6 Types d'entités à décoder (périmètre du lecteur)

Histogramme des entités lues par 0.15 sur les 448 fichiers — **7 173 706 entités** au total
(5 321 855 dans `ENTITIES`, 1 851 851 dans `BLOCKS`), `E:` = section `ENTITIES`, `B:` = dans un
bloc :

| Type | Entités | Part | Cumul |
|---|---|---|---|
| `LINE` | 2 375 649 | 33,1 % | 33,1 % |
| `LWPOLYLINE` | 1 964 390 | 27,4 % | 60,5 % |
| `LINE` (bloc) | 808 243 | 11,3 % | 71,8 % |
| `LWPOLYLINE` (bloc) | 506 258 | 7,1 % | 78,9 % |
| `MTEXT` | 412 331 | 5,8 % | 84,6 % |
| `TEXT` | 216 523 | 3,0 % | 87,6 % |
| `CIRCLE` | 212 137 | 3,0 % | 90,6 % |
| `TEXT` (bloc) | 188 088 | 2,6 % | 93,2 % |
| `ARC` (bloc) | 111 017 | 1,5 % | 94,8 % |
| `ARC` | 76 526 | 1,1 % | 95,8 % |

**41 types DXF distincts** au total, **7 types = 90,6 %** des entités, **24 types ≈ 99,8 %**,
30 types ≈ 100 %. C'est le périmètre utile d'un lecteur maison : le format en déclare 1 151, le
corpus en utilise une trentaine.


### 2.7 Le banc par version (un fichier réel réécrit dans chaque format)

Un plan réel du corpus (`31H05-010-3436_2017-2019.dwg`, 2,1 Mo, AC1027, 9 882 entités) réécrit par
`dwgrewrite --as rNNNN` (LibreDWG 0.15), puis lu par les trois chemins :

| Format produit | En-tête | 0.13.3 | 0.15 | vikiCAD (chemin) |
|---|---|---|---|---|
| original | AC1027 | rc=0, `EOF`, 9 882 | 9 882 | 9 882 (libdxfrw) |
| `--as r2000` | AC1015 | 9 882 | 9 882 | 9 882 (libdxfrw) |
| `--as r2004` | AC1018 | **refus** (`r2004_file_header decryption error`, fichier de 8 192 o) | **refus** | refusé |
| `--as r2007` | AC1021 | rc=0 **sans `EOF`**, 8 741 | `EOF`, 9 882 | **8 741 (libdxfrw)** |
| `--as r2010` | AC1024 | 9 882 | 9 882 | 9 882 (libdxfrw) |
| `--as r2013` | AC1027 | 9 882 | 9 882 | 9 882 (libdxfrw) |
| `--as r2018` | AC1032 | 9 882 | 9 882 | 9 882 (`dwg2dxf`) |

Deux enseignements que le corpus seul ne donnait pas :

1. **libdxfrw perd 1 141 entités (11,5 %) sur un R2007, en silence** — `ok`, pas d'avertissement,
   aucun type nommé. C'est la démonstration du défaut de fond du lecteur lié : il ne sait pas dire
   ce qu'il ignore.
2. le **banc AC1018 ne se fabrique pas** avec `dwgrewrite` (sortie de 8 192 octets illisible) : le
   palier R2004 devra se juger sur de vrais fichiers AC1018, ou être couvert par le même code que
   R2007-R2013 (même conteneur) testé sur ces derniers.



## 3. Trois voies comparées

Les chiffres de cette section viennent de trois scans de la même machine (BigB, 12 cœurs, 31 Go),
d'un même corpus (451 DWG, §2), avec le même instrument rejouable (`scripts/dwg-corpus-measure.py`
pour les colonnes rc/EOF/temps/RSS ; les scans complets de cette note ajoutent les comptes par
type et sont décrits en annexe A).

### (i) Vendorer / lier une version plus récente de LibreDWG

Deux variantes, et elles ne coûtent pas la même chose.

**(i-a) Binaire externe épinglé** — c'est l'état actuel depuis la carte DWG-B1 : LibreDWG 0.15
(tag `a8f182c48`, GPLv3) construit dans un préfixe dédié, appelé par chemin absolu.
*Effort* : nul côté code (déjà fait) ; ~0,5 j de packaging pour que le binaire soit fourni avec
vikiCAD au lieu d'être un réglage par machine (aujourd'hui le CLI cherche `dwg2dxf` dans le `PATH`
puis `~/.local/bin`, et le plugin Obsidian a son propre chemin : trois endroits à accorder).
*Ce que ça règle* : le contenu — 0.15 lit **448/448** fichiers mesurables et les 3 gros plans
(§2.3, §2.4), là où 0.13.3 tronque 2 fichiers, en refuse 1 et refuse les 3 de plus de 100 Mo.
*Ce que ça ne règle pas* : on dépend d'un binaire système ; le DXF intermédiaire reste (2,4 Go pour
les plus gros plans) ; le RSS de la conversion reste ~10 Go sur 520/571 Mo ; les blocs ne sont
toujours pas expansés ; la version ne voyage pas avec le produit.

**(i-b) Bibliothèque liée** — `third_party/libredwg` statique, appelée in-process
(`dwg_read_file` puis parcours du `dwg_model`, ou `dwg_write_dxf` vers un tampon mémoire).
*Licence* : GPLv3, compatible avec la GPLv3 de vikiCAD (déjà le cas de libdxfrw, GPLv2+).
*Effort* : 3 à 5 j pour l'intégration CMake + le chemin « DWG → DXF en mémoire → `importDxf` »
(le mapping existant est réutilisé tel quel) ; 15 à 20 j de plus pour alimenter directement les
36 `addXxx` de `DxfImporter` depuis le modèle LibreDWG et supprimer le DXF intermédiaire.
*Ce que ça règle* : le contenu, la version épinglée dans l'arbre, la disparition du processus
externe et du fichier temporaire ; à terme la mémoire (le modèle en RAM une fois, pas le DXF en
plus).
*Ce que ça ne règle pas* : le plafond mémoire de la conversion mesuré à ~10 Go sur les deux plans de
520/571 Mo ; le temps (68–72 s) ; l'expansion des 8,4/8,7 M entités de blocs.
*Risque* : moyen. Le risque n'est pas la licence mais (1) la taille du pavé (132 297 lignes de C
hors tables de codepages) qu'on embarque et qu'on ne saura pas déboguer finement, (2) la dépendance
à un projet à releases espacées, (3) le RSS sur une machine plus petite que BigB.

### (ii) Lecteur natif incrémental, par version de format

*Base d'effort mesurée, pas devinée* : l'implémentation libre de référence (LibreDWG 0.15) fait
**132 297 lignes de C** hors tables de codepages + 9 000 lignes d'en-têtes + ~90 fichiers `.spec`
(les tables de champs par objet) et déclare **1 151 types d'objets**. Notre corpus, lui, n'utilise
que **41 types DXF** (donc ~24 objets DWG), dont **7 types font 90,6 %** des 7,17 M entités et
**24 types en font 99,8 %** (§2.6) : le périmètre utile est donc borné par le corpus, pas par le
format.
*Découpage réaliste* : R2000 (en-tête + section locator + object map + objets bit-packés + CRC16)
≈ 5 j ; conteneur R2004 étendu (Section Page Map, Section Info, pages compressées, CRC32) ≈ 15-20 j ;
conteneur R2007 (pages Reed-Solomon) ≈ 5 j ; décodage des ~24 objets et de leurs deltas de version
(2010, 2013, 2018) ≈ 15 j. Soit **40 à 45 j** pour lire le corpus, et il restera 1 127 types
d'objets non décodés (ils devront être *nommés* refusés, pas silencieusement ignorés).
*Ce que ça règle* : la mémoire (lecture en flux, blocs à la demande), le temps, la disparition de
tout processus externe, et surtout le **silence** — un type inconnu devient un avertissement nommé
au lieu d'une entité manquante (c'est exactement le défaut de libdxfrw, §2.7).
*Ce que ça ne règle pas* : la couverture complète (un DWG client avec un type exotique sera refusé
partiellement), et le format n'a **pas de spécification publique** : la seule documentation est la
rétro-ingénierie de LibreDWG, qu'il faudra lire de toute façon.
*Risque* : élevé — 15 ans de rétro-ingénierie ne se refont pas en un trimestre ; le risque de
« lire à moitié sans le dire » est le plus coûteux, et il se couvre par des critères de comptage
(§5), pas par la bonne volonté.

### (iii) Un autre lecteur libre existant

*Constat, et c'est un cul-de-sac* : il n'existe que **deux** implémentations libres de lecture DWG —
LibreDWG (GPLv3) et libdxfrw (GPLv2+, déjà vendoré, qui s'arrête à AC1027, cf. §1.2). Toutes les
autres options sont propriétaires : ODA Drawings SDK (adhésion payante), Aspose.CAD (payant),
Teigha File Converter (binaire gratuit mais closed-source et sous EULA), DWG TrueView (Windows,
gratuit mais non redistribuable). Aucune n'est liable dans un binaire GPLv3 ; elles ne pourraient
être, au mieux, qu'un second processus externe — c'est-à-dire la voie (i-a) avec une licence en
plus et un coût en plus.
*Effort* : nul. *Ce que ça règle* : rien. *Risque* : contractuel, si on s'engageait.

**Verdict pour la cible** : (iii) est écartée sur constat ; (i-a) est le filet de sécurité déjà en
place ; (i-b) est le progrès à court terme (le contenu complet sans processus externe) ; (ii) est
la cible de fond, mais **palier par palier**, en commençant par le format que nous écrivons.


## 4. Cible proposée

L'ordre n'est pas celui de la carte (« R2000 puis R2004 puis R2007/R2010/R2018 ») : la mesure et la
seule cartographie disponible — le dispatcher de LibreDWG, `src/decode.c:262-283` — donnent ceci :

| Version | Décodeur LibreDWG | Conteneur |
|---|---|---|
| R13 → R2000 (AC1012-AC1015) | `decode_R13_R2000` | localisateurs de section, non compressé |
| R2004 (AC1018) | `decode_R2004` | Section Page Map + pages compressées + CRC32 |
| R2007 (AC1021) | `decode_R2007` | pages **Reed-Solomon** (255,239)/(255,251) |
| **R2010 → R2018 (AC1024, AC1027, AC1032)** | **`decode_R2004`** | le conteneur R2004, avec les deltas d'objets |

Autrement dit : **les 451 fichiers du corpus (AC1027 et AC1032) sont dans la famille du conteneur
R2004** — c'est cohérent avec les messages de LibreDWG (« Failed to read R2004 Section Page Map »
sur nos AC1032) —, et le conteneur **R2007/AC1021 est un cas à part** qu'aucun fichier du corpus
n'utilise, mais qui est justement celui où le banc §2.7 montre une perte silencieuse de libdxfrw.
D'où trois paliers :

| Palier | Versions | Fichiers du corpus couverts |
|---|---|---|
| **P1** | R2000 (AC1015) | 0 (mais c'est le format que nous écrivons) |
| **P2** | R2004 (AC1018) + R2010→R2018 (AC1024, **AC1027**, **AC1032**) | **451 / 451** |
| **P3** | R2007 (AC1021-AC1023) | 0 (le banc §2.7 en tient lieu) — **livré le 2026-12-08** |

### Palier P1 — R2000, AC1015 : le format que nous écrivons

Pourquoi d'abord : c'est le conteneur le plus simple (aucune compression, aucun chiffrement), c'est
la version que `exportDwg` produit, et il se teste donc **sans fichier client** — un aller-retour
`export → import` suffit à juger. Il fournit aussi le socle de décodage d'objets (bit-packés, CRC16)
que les paliers suivants réutilisent.

Sections DWG à décoder :
1. en-tête `0x00`–`0x100` : version, codepage, **table des localisateurs de section** (6 entrées) ;
2. `HEADER VARIABLES` : au minimum `INSUNITS`, `EXTMIN`/`EXTMAX`, `LTSCALE`, `CLAYER` ;
3. `CLASSES` : les classes d'objets déclarées (nécessaire pour nommer les objets inconnus) ;
4. `OBJECT MAP` : la table **handle → offset** (u32 + handle) et la carte d'espace libre ;
5. `ACDS` : les objets eux-mêmes — `MSIZE` (short modular), champs bit-packés, **CRC16 par objet**.

Objets à décoder pour ce palier : `BLOCK_HEADER`/`ENDBLK`, `LINE`, `LWPOLYLINE`, `TEXT`, `MTEXT`,
`ARC`, `CIRCLE`, `ELLIPSE`, `INSERT`, `POINT`, `SOLID`, `ATTRIB`/`ATTDEF`, `HATCH` (lecture), plus
les tables `LAYER`, `LTYPE`, `STYLE`. Un objet non décodé est **nommé** (type + handle), jamais
silencieux.

#### État au 2026-12-07 — P1 livré (carte `t_db0b02ca`, `docs/DEVLOG.md`)

`core/io/DwgNativeReader.{h,cpp}` décode l'AC1015 dans l'arbre et remplit le `Document` directement ;
`importDwg` l'appelle en premier et retombe sur libdxfrw puis `dwg2dxf` pour tout le reste. Mesuré sur
les bandes du banc C0 (`dwgrewrite --as r2000`, 1,1 à 674 Mo) : bandes 1,1 et 2,3 Mo en **parité exacte**
avec la chaîne DXF (3 005/3 005 et 10 362/10 362 entités modèle, calques, blocs, bornes identiques) ;
bandes 10,7 et 28,1 Mo à 5 217/5 760 et 14 948/15 324 entités modèle avec calques et blocs complets ;
bande 98,8 Mo à 1 666 852 entités en 28,5 s / 450 Mo. **Au-delà de 128 Mo le lecteur refuse par un
message nommé** (le fichier et la carte d'objets tiennent en mémoire : 618,5 Mo coûtait 8,2 Go) — la
lecture en flux est le travail de P2. Restent hors P1, nommés et comptés : `SPLINE`, `POLYLINE_3D`,
`SOLID`, `WIPEOUT`, `IMAGE`, `REGION`, `VIEWPORT`, `DIMENSION` (P2 par la note C0), plus l'absence de
`$INSUNITS` (millimètres par défaut, comme le chemin DXF). Les deux défauts mesurés en C1 sur `HATCH` et
`ATTDEF` (987/1 130 et 662/662 perdus sur les bandes 10,7 et 28,1 Mo) sont **corrigés** en C1b : l'`EED`
est une liste de blocs dont le payload est un courant de bits (et non un bloc unique aligné sur l'octet),
et l'`ATTDEF` porte un `default_value` que le décodeur sautait. Mesure après correction sur ces deux
bandes : 1 130/1 130 `HATCH` et 662/662 `ATTDEF` (10,7 Mo), 1 207/1 207 et 602/602 (28,1 Mo), aucun
`*_UNDECODED`.


#### État au 2026-12-07 — P2 livré (carte `t_1f178994`, `docs/DEVLOG.md`)

**La prémisse du corps de carte était fausse sur un point, et la mesure l'a tranché.** Le
conteneur Reed-Solomon décrit en P3 n'est **pas** celui du corpus : LibreDWG route
`SINCE (R_2010b)` vers `decode_R2004` (`src/decode.c:275-282`), et les octets le confirment —
l'en-tête à `0x80` des fichiers AC1027/AC1032 déchiffre en `AcFssFcAJMB`, suivi d'une Section Page
Map `0x41630e3b`. **Les 451 fichiers du corpus passent donc par le conteneur R2004**, celui que le
corps de carte décrivait ; le Reed-Solomon (AC1021-AC1023) reste sans fichier client et reste
refusé par nom. P3 ne disparaît pas : il reste vide de client, comme la note C0 l'avait pronostiqué.

**Livré** (`core/io/DwgNativeReader.cpp`) :
1. **conteneur** — en-tête `0x80` déchiffré (XOR du flux `rand()` MSVC), Section Page Map
   (checksum Adler-32 vérifié), Section Info (idem), puis les pages **lues une à une depuis le
   fichier** : le côté compressé n'est jamais tenu en RAM, chaque section est décompressée une fois
   dans un tampon de sa taille déclarée. Chaque page de données vérifie son **CRC Adler-32** : un
   désaccord est un refus nommé (« la page est corrompue »), pas un demi-décodage.
2. **objets** — carte `AcDb:Handles` (deltas UMC/MC **relatifs par page**, règle de resynchronisation
   de LibreDWG), en-tête 2010+ (`MS size`, `UMC handlestream_size`, type `BOT`), flux de chaînes
   UTF-16 séparé en queue d'objet (`[données][RS longueur][B has_strings]`), données communes
   d'entité R2013 (couleur **ENC**, matériau, ombre, styles visuels, `has_ds_data`), et les deltas
   de types : `LWPOLYLINE` (vertex ids 2010b), `VERTEX_2D` (id), `POLYLINE_2D/3D` (`num_owned`),
   `INSERT` (`num_owned` + vecteur d'attributs), `MTEXT` (hauteur de rectangle R2007, fond R2004,
   bloc annotatif **R2018**), `SPLINE` (nœuds + points de contrôle, les deux branches).
3. **politique de blocs de P2, appliquée et comptée (arbitrage Lex du 2026-12-12, option B)** : les entités possédées par un `BLOCK_HEADER` dont **un `INSERT` référence la définition** sont instanciées dans ce `BlockDef` (le dessin de YVES vit dans ses blocs : **13 831** entités rendues dans 404 définitions). Le plafond est **1 000 000 d'entités de blocs** (`VIKICAD_DWG_BLOCK_MAX` peut seulement l'abaisser) ; au-delà le lecteur **refuse nommément** (`fatal`, aucun rendu partiel, aucun repli vers LibreDWG). Les entités des blocs non référencés restent comptées par type et non instanciées ; l'espace objet **et** l'espace papier sont placés (le chemin DXF montre les deux). Les grandes lignes du corpus (8,4-8,7 M d'entités de blocs) restent donc refusées/ inchangées au lieu de finir en OOM. Le contenu de bloc n'est pas compté dans `imported` (le lecteur DXF suit la même règle) mais dans `blockEntitiesInstantiated` du rapport.
4. **plafonds** : section ≤ 900 Mo (`kMaxSectionBytes`), carte d'objets ≤ 64 M d'entrées, refus
   nommés. Aucun fichier du corpus n'approche : le plus gros demande 715 Mo de section d'objets.

**Mesures (binaire debug, corpus du coffre, un fichier à la fois — `scripts/dwg-r2004-bench.sh`)** :

| Fichier | Version | Taille | Temps | RSS | Entités placées | Nommées |
|---|---|---|---|---|---|---|
| `Fond de plan montreal.dwg` | AC1027 | 75,5 Mo | **25,2 s** | **464 Mo** | 1 654 971 | 56 |
| `Fond de plan montreal Natacha.dwg` | AC1032 | 496,3 Mo | **19,7 s** | **841 Mo** | 1 464 | 237 |
| `… Natacha - Update 1.dwg` | AC1032 | 545,4 Mo | **19,9 s** | **908 Mo** | 819 | 9 |
| `papineau -marie-anne.dwg` | AC1027 | 8,5 Mo | **1,3 s** | **80 Mo** | 68 671 | 0 |
| `info_index_carto_1000-1.dwg` | AC1027 | 1,4 Mo | **0,2 s** | **64 Mo** | 1 792 | 0 |
| `TEMPLATE COMPLET YVES REV.6.dwg` | AC1027 | 10,5 Mo | **0,4 s** | **71 Mo** | 14 881 | 1 419 |

Le fichier qui tuait les deux chaînes (`TEMPLATE COMPLET YVES` : 11 Go de RSS, tué à 91 s) est lu en
**0,4 s / 71 Mo**. `papineau` et `info_index` rendent **exactement** leurs compteurs d'avant (68 671
et 1 792). Sur `A-30 ET RTE 116.dwg` (AC1032), la comparaison **type par type** avec le DXF de
`dwg2dxf` 0.15 est exacte pour tous les types mappés — `LINE` 2 972, `LWPOLYLINE` 1 571, `ARC` 30,
`CIRCLE` 2, `SPLINE` 323, `TEXT` 113, `MTEXT` 29 — et les 40 objets d'écart sont nommés
(19 `HATCH`, 10 `INSERT_WITHOUT_BLOCK`, 9 `DIMENSION`, 2 `VIEWPORT`).

**Ce qui reste nommé, jamais silencieux.** `HATCH` (carte `t_5b790a79`), `DIMENSION`, `LEADER`,
`SOLID`, `REGION`, `VIEWPORT`, `OLE2FRAME` sortent en types nommés et comptés ; sur le fichier
`YVES`, 159 `ATTRIB` et 41 `VERTEX_2D` ne referment pas et sortent en `*_UNDECODED` ; sur
`Natacha`, 237 `INSERT` nomment un bloc absent de la carte (`INSERT_WITHOUT_BLOCK`) — leurs 1 701
entités d'espace objet sont toutes comptées (1 464 placées + 237 nommées). `AC1018`/`AC1021` sont
**refusés par nom** : même conteneur, en-tête d'objet différent, aucun fichier de test (§5).


#### État au 2026-12-08 — P3 livré (carte `t_c3acd69a`, `docs/DEVLOG.md`)

**Le conteneur R2007 se lit dans l'arbre, parité prouvée.** Le jeu d'acceptation est **dérivé**,
comme cette note l'avait pronostiqué (aucun AC1021 dans le corpus) : quatre plans réels réécrits en
R2007 par `dwgrewrite --as r2007` (LibreDWG 0.15), relus par le lecteur natif et comparés **type par
type avec le même plan lu dans son propre conteneur** — même dessin, deux conteneurs. Banc rejouable :
`scripts/dwg-r2007-bench.sh`.

**Livré** (`core/io/DwgNativeReader.cpp`) :
1. **conteneur** — en-tête de fichier en trois mots (255,239) à `0x80` (32 octets de cadrage + un
   en-tête de 272 octets décompressé), page map et section map en pages système (255,239), puis
   chaque section nommée page par page en (255,251) : dé-interlacement, **correction par la parité**
   (décodeur écrit dans l'arbre : syndromes, Berlekamp-Massey, Chien, Forney), décompression LZ77 et
   **publication des réparations**. Un témoin dans l'arbre
   (`tests/golden/dwg/native-r2007.dwg`) prouve la réparation : un octet retourné dans une page de
   données rend le même document et « 1 bytes repaired ».
2. **compresseur R2007** — même famille LZ77 que R2004 sauf deux points : un flux peut s'ouvrir sur
   une référence arrière (`0x20..0x2f`) et les **runs littéraux sont stockés permutés** (spec 5.0
   p.30).
3. **en-tête d'objet R2007** — `MS size`, type `BS`, `bitsize` (RL) en tête de la partie données,
   handle propre, EED à avance **en octets** (décalage sous-octet conservé), flux de chaînes UTF-16
   en queue, pas de `handlestream_size`. Deltas de version : aperçu en `RL`, pas de styles visuels,
   pas d'ids de sommets (`LWPOLYLINE`/`VERTEX_2D`), `SPLINE` sans les champs de 2013.
4. **section `CLASSES` de R2007** — pas de `handle size`, flux de chaînes à `bitsize + 159`.
5. **les enregistrements de table de toute la famille sectionnée**, corrigés : préfixe commun d'objet
   (`num_reactors`/`is_xdic_missing`/`has_ds_data` + owner/xdic/reactors), puis
   `COMMON_TABLE_FLAGS` (`is_xref_resolved` en `BS`, handle xref), puis les cinq bits de
   `BLOCK_HEADER`, `num_owned` et le point de base. Les blocs se nomment (`INSERT_WITHOUT_BLOCK`
   10 → **0** sur `A-30`, 237 → **0** sur `Natacha`, 1 181 → **0** sur `A-15`), l'espace papier se
   reclasse (508 sur `A-30`, 578 sur `YVES`).
6. **le rapport `unknownObjects`** — `DwgNativeResult::report` → `.vkd` (clé `import_report`) →
   `queryjson::describeJson` (`unknownObjects` + `import`) → ligne `DESCRIBE`. La comptabilité est
   **exacte** : placés + nommés + possédés par un bloc + sans géométrie + enregistrements de table +
   fusionnés = taille de la carte d'objets (vérifié à 0 près sur `YVES`, `A-30`, `papineau` et le
   banc R2007).

**Mesures (binaire debug, `scripts/dwg-r2007-bench.sh`)** :

| Plan (source) | Taille | AC1021 : entités | nommées | temps | RSS | parité vs source |
|---|---|---|---|---|---|---|
| `31H05-010-3436_2017-2019.dwg` (AC1027) | 2,1 Mo | 9 882 | 0 | 0,39 s | 66 Mo | IDENTICAL |
| `papineau -marie-anne.dwg` (AC1027) | 8,5 Mo | 68 671 | 0 | 1,42 s | 79 Mo | IDENTICAL |
| `TEMPLATE COMPLET YVES REV.6.dwg` (AC1027) | 10,5 Mo | 15 297 | 900 | 0,60 s | 70 Mo | IDENTICAL |
| `COMMANDE DE PANNEAUX.dwg` (AC1027) | 34,6 Mo | 2 586 | 94 | 1,45 s | 102 Mo | IDENTICAL |

Le banc de la note §2.7 rend donc **9 882 entités, type par type identiques au DXF de `dwg2dxf`
0.15** (LWPOLYLINE 5 817, LINE 2 801, MTEXT 895, CIRCLE 331, INSERT 32, POINT 6), là où libdxfrw en
rendait 8 741 sans un mot. `AC1018` (R2004) reste **refusé par nom** : même conteneur, ni l'en-tête
d'objet R2007 ni celui de 2010, aucun fichier de test.

#### État au 2026-12-08 — P4 (intégration) livré (carte `t_d9cd5e9e`, `docs/DEVLOG.md`)

**Le lecteur entre dans le produit par un seul point.** `core/io/DwgRoute.{h,cpp}`
tient la seule table des versions et la seule décision : `natif` (AC1015,
AC1021-AC1023, AC1024, AC1027, AC1032), `convertisseur` (AC1018 et les
générations plus anciennes, avec la raison mesurée du refus natif) ou `refus`
(pas de signature DWG). `importDwg` la consulte, le lecteur natif ne garde plus
sa propre liste, `dwgFormatLabel` délègue, et le CLI expose la décision par un
verbe dédié — `vikicad-cli dwg-route FILE.dwg`, six octets lus, aucun import :

```json
{"ok":true,"result":{"version":"AC1027","generation":"2013","label":"AC1027 (2013)",
 "reader":"native","native":true,"line":"AC1027 (2013) -> native reader",
 "reason":"decoded by the in-tree reader: no DXF is written and no converter process is started"}}
```

C'est ce que lit le plugin Obsidian (`src/dwgRoute.ts`) : il ne tient aucune
table des versions, il ne décide ni la lisibilité ni le refus. `refused` arrête
tout, sans lancer un convertisseur.

**Messages.** Une seule phrase de succès (`dxfImportSummary`, `DxfImporter.cpp`)
sert le CLI (`open`, `import`), la barre de commandes de la GUI et la réponse IPC
`open` : « Imported 1 654 971 entities from `…/Fond de plan montreal.dwg` —
AC1027 (2013) read by the native reader in 15.13 s ». Le rapport d'import publie
`dwgVersion`, `reader`, `elapsedMs` et les mêmes champs arrivent en JSON. Un DWG
dont tous les objets sont d'un type non mappé est un **refus** nommant les types ;
un dessin réellement vide le dit au lieu de se taire. Le refus, lui, garde la
cause nommée et réordonne les remèdes : **réexport DXF depuis AutoCAD d'abord**
(le `.dxf` voisin est nommé quand il existe, mesuré 0/896 dans le corpus), un
LibreDWG plus récent ensuite. Cet ordre remplace celui du 2026-12-07 (C1), parce
que la voie primaire n'est plus le convertisseur.

**Perf — budget mémoire et temps publiés.** Le garde-fou n'est plus une taille de
fichier mais un **budget mémoire** (décision de Lex, 2026-12-08 : « on a des plus
gros fichiers que cela ») : 70 % de la RAM de la machine par défaut, comparé au
coût estimé par le modèle mesuré **1,8 × la taille du fichier** (496 Mo → 821 Mo
RSS, 594 Mo → 1 087 Mo). Sur cette machine (31,2 Go de RAM → budget 21,8 Go) un
DWG de 12 Go est admis ; un fichier dont le coût estimé dépasse le budget est
refusé **par nom, avant de lire une page**, avec sa taille, le besoin estimé, le
budget et la variable `VIKICAD_DWG_MAX_MB` (qui fixe un budget absolu en Mo). Le
refus est **final** (`DwgNativeResult::fatal`), la chaîne convertisseurs n'est pas
retentée (elle coûterait 10 Go de plus, pas moins). Une section décompressée est
bornée à la moitié du budget (plafond dur 4 GiB) et la table d'objets au quart du
budget, donc les deux suivent la machine au lieu d'un 900 Mo figé. Le temps de
lecture est publié dans le rapport (`elapsedMs`) et sur la dernière ligne des
messages. Le budget d'**affichage** du plugin Obsidian est une politique distincte
(voir `docs/DWG.md`) : elle ne bouge pas.

Banc rejouable `scripts/dwg-c4-bench.sh` (binaire **debug**, un fichier à la fois,
`/usr/bin/time -f '%e %M'`, chiffres du 2026-12-08) :

| Fichier | Taille | Version | Lecteur | Entités | Nommées | Import | Mur | RSS |
|---|---|---|---|---|---|---|---|---|
| `info_index_carto_1000-1.dwg` | 1,3 Mo | AC1027 | natif | 1 792 | 0 | 0,09 s | 0,19 s | 62 Mo |
| `papineau -marie-anne.dwg` | 8,5 Mo | AC1027 | natif | 68 671 | 0 | 0,77 s | 1,30 s | 77 Mo |
| `TEMPLATE COMPLET YVES REV.6.dwg` | 10,0 Mo | AC1027 | natif | 15 295 | 887 | 0,28 s | 0,44 s | 69 Mo |
| `COMMANDE DE PANNEAUX.dwg` | 34,6 Mo | AC1032 | natif | 2 586 | 78 | 0,76 s | 0,82 s | 99 Mo |
| `Fond de plan montreal.dwg` | 72,0 Mo | AC1027 | natif | **1 654 971** | 56 | 15,13 s | 25,37 s | 452 Mo |
| `Fond de plan montreal Natacha.dwg` | 496,3 Mo | AC1032 | natif | 1 701 | 0 | 20,36 s | 20,43 s | 821 Mo |
| `… Natacha - Update 1.dwg` | 545,4 Mo | AC1032 | natif | 828 | 0 | 19,67 s | 19,74 s | 887 Mo |
| `A-15 et A-20.dwg` | 593,6 Mo | AC1032 | natif | **334 287** | 0 | 25,31 s | 29,29 s | 1 087 Mo |

Les trois fichiers du coffre de Lex (`montreal`, `Natacha`, `Natacha - Update 1`)
s'ouvrent donc **nativement**, sans convertisseur, dans la limite du budget §5
(≤ 2 Go) ; `A-15 et A-20`, le plus gros du corpus, rend ses 334 287 entités
(référence 0.15) en 25,3 s / 1 087 Mo. Le temps de `montreal` reste au-dessus du
budget par taille de §5 (≤ 30 s jusqu'à 100 Mo) : 25,4 s le tient depuis le 2026-12-08, l'ancien
seuil fixe de 15 s ayant été remplacé.

**Preuve GUI** (`scripts/dwg-gui-open.sh`, fenêtre réelle pilotée par IPC sur un
socket d'instance, `xvfb-run`, binaire debug) : `montreal` **19 s** /
1 654 971 entités, `Natacha` **41 s** / 1 701, `Natacha - Update 1` **33 s** / 828,
`papineau` **2 s** / 68 671 — chaque ouverture répond avec sa génération, son
lecteur et sa phrase de succès.

### Palier P2 — conteneur R2004 étendu (AC1018 → AC1032) : les 451 fichiers du corpus

Sections DWG à décoder :
1. en-tête chiffré (`0x00`–`0x80`) et **Section Page Map** à `0x80` (`read_R2004_section_map`,
   `src/decode.c:1520`) ;
2. **Section Map / Section Info** (liste des sections et de leurs pages) ;
3. pages de taille fixe avec **CRC32**, sections **compressées** — `decompress_R2004_section`
   (`src/decode.c:1265`), décompression vérifiée par le CRC de page et de section ;
4. sections nommées : `AcDb:Header`, `AcDb:AuxHeader`, `AcDb:Classes`, `AcDb:Handles`,
   `AcDb:ObjFreeSpace`, `AcDb:Template`, `AcDb:AcDbObjects`. Les sections inutiles à la géométrie
   (`AcDb:Preview`, `AcDb:SummaryInfo`, `AcDb:AppInfo`, `AcDb:VBAProject`, `AcDb:Signature`,
   `AcDb:FileDepList`) sont **sautées en le disant** ;
5. objets : les mêmes qu'en P1, plus les **deltas de version** (`SINCE (R_2010)`, `SINCE (R_2013)`,
   `SINCE (R_2018)` dans LibreDWG) et les objets présents dans le corpus mais pas en P1 (`SPLINE`,
   `DIMENSION`, `LEADER`, `IMAGE`, `WIPEOUT`, `REGION`, `POLYLINE` 2D + `VERTEX`/`SEQEND`,
   `VIEWPORT`).

Référence d'implémentation à lire : `src/decode.c` (`decode_R2004`, `read_R2004_section_map`,
`decompress_R2004_section`, décodage des objets) dans LibreDWG 0.15.

### Palier P3 — R2007, AC1021 : conteneur Reed-Solomon, aucun fichier client

Le conteneur 2007 : pages **Reed-Solomon** `(255, 239)` pour les pages système et `(255, 251)`
pour les pages de données, avec ou sans compression (`src/decode_r2007.c:550-560` et
`src/reedsolomon.c`). Aucun fichier du corpus ne l'utilise ; le jeu d'acceptation est donc le banc
§2.7 (`dwgrewrite --as r2007` d'un plan réel, 9 882 entités attendues là où libdxfrw en rend 8 741).
Tant qu'il n'est pas livré, un AC1021 doit être **refusé en le nommant**, jamais lu à moitié.

### Hors périmètre initial, nommé pour ne pas être oublié

- **R13/R14 (AC1012/AC1014)** : lus aujourd'hui par libdxfrw, **absents du corpus**. Ils restent sur
  le chemin historique jusqu'à ce que le lecteur maison les couvre ; à rouvrir si un client en
  fournit.
- **R11/R12 (AC1009) et antérieurs** : hors sujet (DXF R12 est déjà natif).
- **Écriture DWG** : reste sur `dxf2dwg` r2000. Un lecteur maison n'écrit rien dans cette carte.
- **Expansion des blocs** : le corpus porte 1,85 M entités dans `BLOCKS` sur les 448 fichiers
  mesurables, et les deux plans de 496/545 Mo en portent 8,39/8,73 M à eux seuls. La politique
  (instancier, référencer, ou expanser à la demande) est une décision de conception qui revient à
  Lex — la carte C2 doit la poser en options chiffrées, pas la trancher.


## 5. Critères de réussite mesurables

Chaque palier se juge sur **le corpus, avec l'instrument**, pas sur un fichier témoin. Les colonnes
sont celles des scans de cette note : verdict (complet / partiel / refusé nommé), **comptes par
type**, temps et RSS. La référence de comparaison est LibreDWG 0.15 (§2.3) — et pour les paliers
P2/P3 la référence de comptes doit être le **modèle DWG** (les comptes par type du DXF exporté
suffisent pour comparer les types entre eux, pas pour un total exact : vikiCAD compte +1 126 objets
sur `2021AMC21082P1` là où l'export 0.15 en écrit 15 393).

### P1 — R2000 (AC1015)

*Jeu d'acceptation* : 8 DWG r2000 produits par `dwgrewrite --as r2000` depuis 8 fichiers du corpus
(un par tranche de taille : 1 Mo, 2 Mo, 10 Mo, 25 Mo, 75 Mo, 496 Mo, 545 Mo, 593 Mo) **et** tout DWG
écrit par `exportDwg`. Mesuré : `--as r2000` réussit sur un plan réel de 2,1 Mo (à la différence de
`--as r2004`, cf. annexe A) ; les 8 conversions du jeu d'acceptation sont à produire en C1.

| Critère | Seuil | Mesure |
|---|---|---|
| Fichiers ouverts | 8/8 + 100 % des exports vikiCAD | compteur du scan |
| Comptes par type | égaux à la référence, type par type | `query --describe` |
| Aller-retour `export → import` | mêmes comptes par type, bbox à 1e-6 mm | `query --digest` |
| Type non décodé | **listé** (type + handle), jamais silencieux | messages du CLI |
| Temps | ≤ 5 s pour un fichier de 2,5 Mo | horloge du scan |
| RSS | ≤ 400 Mo sur ces fichiers | `/usr/bin/time -f RSSKB` |

### P2 — conteneur R2004 étendu (AC1018 → AC1032) : **les 451 fichiers du corpus**

*Jeu d'acceptation* : les 435 AC1027 **et** les 16 AC1032, dont `Fond de plan montreal.dwg`
(75,5 Mo), `Natacha` (496,3 Mo), `Natacha - Update 1` (545,4 Mo) et `A-15 et A-20.dwg`
(593,6 Mo).

| Critère | Seuil | Aujourd'hui (mesuré) |
|---|---|---|
| Fichiers ouverts | **451/451** | 446 ok (441 sans perte, 5 en sous-compte), 1 tué, 1 refusé, 3 refusés par le convertisseur |
| `TEMPLATE COMPLET YVES REV.6.dwg` (10 Mo) | ≤ 5 s et ≤ 500 Mo | **0,4 s / 71 Mo** (avant : 11 Go de RSS, tué à 91 s) |
| `Fond de plan montreal.dwg` (75,5 Mo) | ≤ 30 s et ≤ 1,8 Go (budget par taille, voir ci-dessous) | **25,2 s / 464 Mo** — dans le budget, RSS tenu (0.15 : 10,3 s / 1,53 Go pour un DXF de 421 Mo) |
| `Fond de plan montreal Natacha.dwg` (496 Mo) | ≤ 2 Go, pas de gel | **19,7 s / 841 Mo**, 1 464 entités + 237 nommées |
| `… Natacha - Update 1.dwg` (545 Mo) | ≤ 2 Go, pas de gel | **19,9 s / 908 Mo**, 819 + 9 |
| `A-15 et A-20.dwg` (622 Mo) | ≤ 2 Go, pas de gel | **29,3 s / 1 113 Mo**, 333 106 + 1 181 (référence 334 287 : l'écart est exactement les nommés) |
| `papineau -marie-anne.dwg` (8,5 Mo) | complet (0.15 : 68 671 entités) | **68 671**, identique |
| `COMMANDE DE PANNEAUX.dwg` (34,6 Mo) | 2 695 entités + 312 091 dans les blocs | **2 405 + 259 nommées**, 312 102 blocs comptés (avant : **0 entité, `ok:true`**) |
| Comptes par type | égaux à la référence, type par type | exact sur `A-30 ET RTE 116` pour les 7 types mappés ; totaux exacts sur `papineau` et `info_index` |
| Succès incomplet | **aucun** `ok:true` avec 0 entité, sur un DXF tronqué, ou avec des types sautés non listés | tenu : chaque import publie ses types nommés **avec leur population**, la politique de blocs et le conteneur lu |
| Temps | ≤ 1,5 s/Mo (113 s au pire pour 75 Mo ; 840 s pour 594 Mo) | 0,33 s/Mo sur le 75 Mo, 0,05 s/Mo sur 622 Mo (0,4 s/Mo sur les petits, ∞ sur le cas tué) |
| RSS | ≤ 1,8 Go jusqu'à 75 Mo, **≤ 2 Go** sur les 496-594 Mo (lecture en flux) | 464 Mo à 75 Mo, 841-1 113 Mo sur 496-622 Mo ; le fichier compressé n'est jamais chargé (0.15 : 9,8-10,7 Go) |
| Blocs | politique de C2 appliquée et **comptée** (8,39/8,73 M entités de blocs sur les deux plus gros) | **comptés par type, non instanciés** : 8 392 753 sur `Natacha`, 8 733 445 sur `A-15`, publiés dans le détail |

**Re-mesure du 2026-12-08 (carte C3, après la correction des enregistrements de table).** Les
colonnes ci-dessus sont l'instantané du 2026-12-07 ; la correction des tables (préfixe commun d'objet,
`is_xref_resolved`, `num_owned`) fait **nommer tous les blocs**, donc se résoudre les `INSERT` et se
classer l'espace papier : `A-15 et A-20.dwg` rend **334 287 entités, 0 nommée** (la référence 0.15)
en 29,3 s / 1 113 Mo ; `Natacha` **1 701, 0 nommée**, 19,9 s / 841 Mo ; `TEMPLATE COMPLET YVES`
**15 295 + 887 nommées**, 0,6 s / 70 Mo (les 159 `ATTRIB` et 41 `VERTEX_2D` de la colonne
`*_UNDECODED` rentrent) ; `A-30 ET RTE 116` **5 738 + 30**, `INSERT_WITHOUT_BLOCK` **0**. `papineau`
(68 671), `info_index` (1 792) et `montreal` (1 654 971 + 56 `POLYLINE_3D`) sont inchangés.

**Rejoué intégralement à la clôture** (§6.2, carte `t_10e37acc`) : les **451 fichiers** passent par
`scripts/dwg-corpus-replay.py` — 451/451 lus **nativement**, 5 653 089 entités, 0 refus, 0 `ok:true`
avec 0 entité, 4 014 objets nommés avec leur population (13 fichiers). Les chiffres ci-dessus, mesurés
un par un en C2/C3, sont confirmés par le rejeu.

**AC1018 (R2004)** appartient au même conteneur mais n'a **aucun fichier de test** : le banc
`dwgrewrite --as r2004` produit une coquille de 8 192 octets illisible (annexe A). Le code de P2 le
couvrira donc sans preuve directe, et le critère est le premier fichier AC1018 réel qu'un client
fournira — en attendant, s'il en arrive un, il doit être **refusé en le nommant** plutôt que lu par
`dwgReader18` sans garantie.

### P3 — R2007 (AC1021) : conteneur Reed-Solomon, aucun fichier client

*Jeu d'acceptation* : le banc §2.7 (`dwgrewrite --as r2007` du plan de 2,1 Mo), qui doit rendre
**9 882 entités** au lieu des 8 741 de libdxfrw, plus le refus **nommé** en attendant.

| Critère | Seuil | Mesuré le 2026-12-08 (P3 livré) |
|---|---|---|
| Banc r2007 | 9 882 entités, aucune perte | **9 882, 0 nommée** (avant : 8 741 par libdxfrw, sans un mot) |
| Dérivation du banc | un fichier de chaque version présent dans le corpus, sinon dérivé et documenté | **dérivé** : 4 plans réécrits par `dwgrewrite --as r2007`, parité type par type avec le plan source |
| Parité | mêmes comptes par type que le même plan dans son conteneur | **IDENTICAL** sur les 4 plans |
| Parité Reed-Solomon | un octet corrompu est réparé, jamais lu de travers | réparé et **annoncé** (« 1 bytes repaired ») ; témoin dans la suite |
| Fichier tronqué | refus **nommé**, jamais une lecture partielle | refus nommé (AC1021), aucun document rendu |
| Objets inconnus | listés avec leur population, jamais silencieux | `unknownObjects` publié par `query --describe` et par `DESCRIBE` |

### Critère transverse — le silence n'est plus un verdict

Les cinq cas de §2.5 et les deux succès sur DXF tronqué sont le vrai défaut : le produit répond
`ok:true` sur un document incomplet. La cible doit rendre impossible ce quadruplet :

1. `ok:true` avec **0 entité** importée ;
2. `ok:true` sur un DXF sans `EOF` (ou dont le convertisseur a signalé `ERROR:`) ;
3. `ok:true` avec des entités **sautées** sans que la liste des types soit publiée ;
4. une consommation mémoire **non bornée** (aucun import ne doit dépasser le plafond de son palier
   sans produire un refus nommé).

Ce critère-là ne dépend d'aucun palier : il peut être livré **avant** eux, sur le chemin actuel
(libdxfrw + `dwg2dxf`), et il est le seul qui protège Lex dès demain matin.

### 5.1 Preuve en grandeur réelle — tentative du 2026-12-08 (carte `t_2fdef30b`)

Lex a demandé une preuve sur un DWG de plusieurs GiB **réellement rempli**, les fichiers
creux de 4/5 GiB de la carte `t_c6917a30` ne jugeant que le garde-fou. **Aucun tel fichier
n'existe sur les disques montés** : le plus gros DWG de la machine est `A-15 et A-20.dwg`
(593,6 Mo, déjà au banc). La voie synthétique a donc été tentée sur ZMedia avec
LibreDWG 0.15 (`dxf2dwg --as r2018` — **pas** r2000 : le lecteur natif R2000 garde tout le
fichier en mémoire, plafond interne 128 Mo, alors que R2018 est le conteneur sectionné lu
en flux et classé `native` par `vikicad-cli dwg-route`).

**Le goulet est le convertisseur, pas vikiCAD.** Le coût suit le nombre de **sommets**
avec une croissance superlinéaire, et le ratio DXF→DWG s'effondre à mesure que le fichier
grandit (les pages sont de plus en plus compressibles) :

| Sommets | DXF | DWG R2018 | `dxf2dwg` | RSS convertisseur | Ratio DWG/DXF |
|---|---|---|---|---|---|
| 200 000 (LINE uniques) | 12,4 Mo | 4,1 Mo | 333 s | 223 Mo | 0,32 |
| 10 000 000 (100 × LWPOLYLINE) | 234 Mo | 98 Mo | 79,5 s | 510 Mo | 0,42 |
| 25 000 000 | 610 Mo | 219 Mo | 547 s | 1 283 Mo | 0,36 |
| 36 000 000 | 886 Mo | 306 Mo | 1 123 s | 1 880 Mo | 0,35 |
| 56 000 000 | 1,35 GiB | **aucun artefact** | > 1 200 s (arrêt) | 1,9 Go | — |
| 512 000 000 (`giant-poly.dxf`, 11 GiB) | 11 GiB | **aucun artefact** | > 3 645 s (arrêt) | 3,0 Go | — |

La recherche de géométries en doublon est un piège supplémentaire : 94 M LINE de
coordonnées identiques (`giant.dxf`, 5 GiB) n'ont toujours rien écrit après 23 min.

**Ce qui est prouvé malgré tout.** Le DWG réellement rempli de 219 Mo (`step-poly.dwg`,
250 000 LWPOLYLINE) s'ouvre **nativement** : `dwg-route` → `native` / `AC1032 (2018)` ;
`import` → rc=0, **250 000 entités**, `elapsedMs=17 476` (17,48 s dans le message), RSS
**917 Mo** (`/usr/bin/time`), section objets de **241 737 014 octets décompressés en 8 141
pages**, 0 entité sautée, 0 conversion. C'est la première preuve CLI sur un DWG synthétique
rempli, et elle montre que le lecteur tient une section de 242 Mo sans la charger d'un bloc.

**Le modèle 1,8 × taille est corrigé pour ce type de fichier.** Ici le RSS mesuré est
**4,18 × la taille du fichier** (917 Mo / 219 Mo) — la table d'objets de 250 003 handles et
la section décompressée coûtent plus que le fichier compressé. Le budget de 21,8 Go
n'admettrait donc qu'un DWG d'environ **5,2 Go** de cette nature, pas 12 Go comme annoncé
au §5. Le budget lui-même reste juste (le refus est chiffré), c'est le **coefficient** qui
doit être réévalué sur un vrai plan dense : 1,8× venait des plans du coffre (peu d'entités,
grosse géométrie), 4,2× vient d'un plan à 250 000 objets. Les deux bornages (section ≤ 4 GiB,
table d'objets ≤ budget/4) restent les garde-fous qui font le vrai travail ; le coefficient
n'est qu'une estimation préalable.

**Conclusion de la carte.** La preuve > 4 GiB en grandeur réelle n'a **pas** pu être livrée :
fabriquer un tel DWG avec LibreDWG 0.15 demanderait plusieurs heures de conversion pour un
fichier final compressé à ~0,3× du DXF. Elle reste conditionnée à un vrai fichier de Lex ;
le chemin exact d'un tel DWG suffit, et il passera avant toute fabrication. Le banc `tests/dwg`
et le garde-fou mémoire ne sont pas affaiblis : la preuve livrée ici est le DWG rempli de 219 Mo
et la mesure du coefficient réel.

---

## 6. Le banc de non-régression et la clôture du chantier (2026-12-08, carte `t_10e37acc`)

Le chantier (c) ne se ferme pas sur une note : il se ferme sur un **banc** qui rend une régression
visible dans la suite standard, et sur l'inventaire de ce qu'il ne sait toujours pas faire. Le banc
existe en trois pièces — `tests/dwg/corpus.json` (les valeurs figées), `tests/test_dwg_corpus.cpp`
(les assertions) et `tests/dwg/README.md` (le mode d'emploi) — plus deux instruments de mesure
rejouables (`scripts/dwg-c5-judge.sh`, `scripts/dwg-corpus-replay.py`).

### 6.1 Ce que le banc garde, et son coût

Chaque fichier est jugé par le **produit** : `importDwg` (donc la route de `core/io/DwgRoute`), puis
`--save-as`, puis `query --describe` sur le `.vkd` **relu**. Sept familles d'assertions : identité du
fichier (taille + `sha256`), route (lecteur + libellé), compteurs d'import (entités, objets nommés
avec leurs types, comptes par type, calques), provenance (`container`, `format`), `unknownObjects`,
bornes en millimètres, et `contentDigest` du document.

**Coût mesuré : 5,3 s, 397 assertions** (binaire debug, 2026-12-08) — six fixtures de quelques
kilo-octets et quatre plans réels de 1,4 à 35 Mo, très en dessous des 30 s demandés. Suite complète :
**974 cas · 970 verts · 4 sautés · 28 917 assertions · 0 échec** (les 4 sautés sont les kits absents,
comme avant).

**Les fixtures versionnées** (`tests/golden/dwg/`, ~56 Ko au total) sont le **même** DXF écrit à la
main (`native-eed.dxf` : un `HATCH` derrière deux blocs d'EED, un `ATTDEF` avec valeur par défaut)
réécrit par GNU LibreDWG 0.15 `dxf2dwg --as rNNNN` :

| Fichier | Génération | Route | Lecteur | Entités | Nommés | Calques | Bornes (mm) |
|---|---|---|---|---|---|---|---|
| `native-eed.dwg` | AC1015 (2000) | natif | natif | 2 | 0 | 4 | 0,0 → 5000,2000 |
| `versions-r2004.dwg` | AC1018 (2004) | convertisseur | libdxfrw | 1 | 0 | 4 | 0,0 → 4000,1000 |
| `native-r2007.dwg` | AC1021 (2007) | natif | natif | 2 | 0 | 4 | 0,0 → 5000,2000 |
| `versions-r2010.dwg` | AC1024 (2010) | natif | natif | 2 | 0 | 4 | 0,0 → 5000,2000 |
| `versions-r2013.dwg` | AC1027 (2013) | natif | natif | 2 | 0 | 4 | 0,0 → 5000,2000 |
| `versions-r2018.dwg` | AC1032 (2018) | natif | natif | 1 | 1 (`ATTDEF_UNDECODED`) | 4 | 0,0 → 5000,2000 |

Un cas de **parité** vérifie que les quatre générations que le lecteur natif décode produisent *un
seul* document : même `contentDigest` (`7a4870e8…`), donc mêmes entités, mêmes calques, même
géométrie, quel que soit le conteneur. Un cas de **refus** vérifie qu'AC1018 est refusé par nom
(`native.unsupported`, `error` nommant `AC1018`) et que la route le passe à la chaîne avec sa raison
mesurée (en-tête d'objet R2004) — jamais lu à moitié.

**Le corpus de référence** (le coffre de Lex, **jamais copié** : privé, et `/mnt/ssd120` est à 97 %)
est référencé par chemin relatif + taille + `sha256` dans le manifeste :

| Fichier | Taille | Génération | Entités | Nommés | Calques | Bornes (mm) |
|---|---|---|---|---|---|---|
| `info_index_carto_1000-1.dwg` | 1,4 Mo | AC1027 | 1 792 | 0 | 64 | 266 647…307 720 × 5 028 978…5 064 319 |
| `papineau -marie-anne.dwg` | 8,5 Mo | AC1027 | 68 671 | 0 | 36 | 297 964…299 923 × 5 042 787…5 044 182 |
| `TEMPLATE COMPLET YVES REV.6.dwg` | 10 Mo | AC1027 | 15 295 | 887 | 40 | −5 262 950…6 249 459 × −6 417 847…1 604 064 |
| `COMMANDE DE PANNEAUX.dwg` | 34,6 Mo | AC1032 | 2 586 | 78 | 90 | −4 858 251…688 602 × −40 069…5 328 663 |

Le cas vault est **sauté** si le chemin manque (autre machine, `VIKICAD_DWG_VAULT` pour pointer une
autre copie) et sauté **en nommant les deux `sha256`** si le fichier a changé : un fichier différent
n'est pas jugeable contre des compteurs figés. Les quatre gros plans (75/496/545/594 Mo) sont dans
`big`, mesurés **sur demande seulement** (`VIKICAD_DWG_BIG=1 ./build/debug/tests/vikicad-tests
"[.big]"`) : le tag `[.big]` les cache de la suite, et la variable d'environnement les garde hors d'un
run filtré par `--tags` (Catch2 inclut un cas caché quand un tag le sélectionne — mesuré).

### 6.2 Le corpus complet rejoué : le critère d'ouverture du chantier, tenu

Le critère transverse de §5 (« le silence n'est plus un verdict ») se juge sur les 451 DWG du coffre,
pas sur des témoins. `scripts/dwg-corpus-replay.py` les passe tous, un processus à la fois, sans
écrire de `.vkd` (un document de 1,6 M d'entités n'est pas un artefact) :

| Mesure | Résultat (2026-12-08, debug) |
|---|---|
| Fichiers | **451/451** |
| Lecteur | **natif pour les 451** (aucun convertisseur lancé) |
| Versions | 435 AC1027 (2013) · 16 AC1032 (2018) |
| Entités | **5 653 089** |
| `ok:true` avec 0 entité | **0** |
| Refus / échec | **0** |
| Fichiers nommant au moins un objet | 13 |
| Objets nommés (nommés, comptés, jamais silencieux) | **4 014** |
| Plus lents | `A-15 et A-20` 28,5 s · `montreal` 21,1 s · `Natacha` 19,8 s · `Update 1` 19,8 s |

Les 4 014 objets nommés, par type : `DIMENSION_LINEAR` 1 409, `LEADER` 1 370, `HATCH_UNDECODED` 724,
`DIMENSION_ALIGNED` 167, `SOLID` 151, `REGION` 104, `POLYLINE_3D` 56, `VIEWPORT` 29,
`DIMENSION_ANG2LN` 3, `OLE2FRAME` 1. Ils sont publiés avec leur population par `query --describe`
(`unknownObjects`) et par `DESCRIBE`, et **figés** dans le banc sur les quatre plans de référence : le
jour où l'un cesse d'être nommé, une assertion rougit et il faut le dire.

### 6.3 Trois défauts que le banc a trouvés (corrigés ici, parce que le banc ne pouvait pas les figer)

1. **Un nom DWG peut compter son NUL terminal.** `DwgReader::readTU` lisait la longueur comme le
   nombre d'unités UTF-16 et gardait le terminateur : sur un AC1024/AC1027/AC1032 écrit par LibreDWG
   (`dxf2dwg`), chaque calque sortait `"HACHURE\0"`, était rejeté par la garde de `decodeLayer`, et
   **quatre tables de calques plus les deux `BLOCK_HEADER` disparaissaient en silence** (`0 named
   blocks`, entités rabattues sur le calque `0`). AutoCAD n'inclut pas le terminateur dans la
   longueur : les fichiers réels ne montraient donc rien. Corrigé dans `readTU` (un NUL n'est jamais
   du contenu), et c'est ce qui rend les six fixtures comparables.
2. **Idem côté libdxfrw, et cette fois le fichier ne se sauvegardait plus.** Son lecteur DWG rendait
   `"HACHURE\0"` (`get8bitStr`, longueur « T » qui compte le terminateur) ; le document portait donc
   `0` **et** `0\0`, que SQLite compare comme la même valeur : `import` répondait `ok`, puis le
   `--save-as` échouait en `E_SAVE: UNIQUE constraint failed: layers.name`. C'est le seul chemin qui
   lit encore AC1018 — donc le seul endroit où le défaut pouvait apparaître. Patch **0007** de
   `third_party/libdxfrw/patches/` (documenté, comme les six autres).
3. **Le rapport d'import mourait au premier `save` par le CLI.** `FileOpen` (File > Open) attachait
   bien `importReport` au document, `vikicad-cli import --save-as` non : un `.vkd` produit en headless
   ne répondait plus `unknownObjects` ni `import` dans `query --describe`, c'est-à-dire que les pertes
   nommées d'un import disparaissaient au premier enregistrement. Le rapport est maintenant attaché
   **là où il est produit** (`importDwg`), une seule fois, et les deux appelants ne le recopient plus.

### 6.4 Les juges externes, et les écarts connus

**Le DXF d'AutoCAD n'existe pas dans le coffre.** Mesuré sur l'arbre entier : **451 DWG, 896 DXF,
0 paire de même racine** ; 431 DWG ne partagent qu'un *préfixe* avec un DXF (`31H05-010-…`). Il n'y a
donc rien à comparer à un export AutoCAD — et le remède « réexporte en DXF » du message de refus
reste un travail que l'utilisateur fait dans AutoCAD, comme §2.1 le disait déjà.

Le juge disponible est **GNU LibreDWG 0.15** : son `dwg2dxf` écrit un DXF, que notre **propre**
lecteur DXF (une implémentation indépendante du lecteur DWG) relit ; `scripts/dwg-native-parity.py`
compare alors ce que l'utilisateur voit — entités, calques avec leurs comptes par type, blocs, bornes,
unités. `scripts/dwg-c5-judge.sh` rejoue les six fixtures et les quatre plans de référence (40 s) :

| Fichier | Produit | Juge 0.15 | Verdict |
|---|---|---|---|
| les six fixtures (AC1015→AC1032) | 2/2/1/2/2/1 entités | 1 chacune | 3 écarts (sauf AC1018 : parité) |
| `info_index_carto_1000-1.dwg` | 1 792 | 1 792 | 1 écart |
| `papineau -marie-anne.dwg` | 68 671 | 68 671 | 5 écarts |
| `TEMPLATE COMPLET YVES REV.6.dwg` | 15 295 | 16 004 | 450 écarts |
| `COMMANDE DE PANNEAUX.dwg` | 2 586 | 2 633 | 505 écarts |

Ces écarts ne sont pas des régressions : ils sont **classés**, et ce sont eux que la note doit au
lecteur. Le script ne les traite pas comme un échec (le garde-fou, c'est `corpus.json`) ; il nomme le
nombre d'écarts et laisse le pourquoi ici.

| Classe | Ce que le juge montre | Pourquoi |
|---|---|---|
| Objets nommés vs matérialisés | `YVES` +709 entités, `COMMANDE` +47 ; calques `TEXTE` 502 vs 789, `GW COTE` 67 vs 450 | le chemin DXF mappe `DIMENSION` (383) et `LEADER` (342) comme entités ; le lecteur natif les **nomme** (§6.5). Ce n'est pas une perte de données, c'est un décodeur qui manque |
| Politique de blocs | `BlockDef` vides côté natif : `TerminatorOpen_0.5` 0 vs 3 ; `A$C6A395E45` 0 vs 18 093 | palier P2 : les entités possédées par un `BLOCK_HEADER` sont **comptées, non instanciées** (8,4-8,7 M sur les gros plans) — décision de Lex encore ouverte (annexe C.1) |
| Unités | `papineau`, `COMMANDE` : `mm` vs `in` | `$INSUNITS` n'est pas décodé par le lecteur natif (mm par défaut) ; le chemin DXF, lui, suit l'en-tête — et ces deux sources déclarent le pouce |
| Bord de `HATCH` | bornes x 5000 (natif) vs 4000 (juge) sur les fixtures ; 1 écart sur AC2018 | le lecteur natif **parcourt l'arc** du contour, le chemin DXF s'arrête aux quatre lignes — la fixture écrite à la main porte l'arc, le natif est du côté juste |
| `ATTDEF` | les six fixtures : juge 1 entité sur 2 | notre **lecteur DXF** ne mappe aucun `ATTDEF` (aucun `addAttdef` dans `DxfImporter`) — écart côté DXF, nommé ici pour ne pas être découvert en production |

### 6.5 Ce qui reste hors de portée — à lire avant de promettre une ouverture

- **Objets jamais décodés** (population mesurée sur les 451 fichiers, §6.2) : `DIMENSION_LINEAR`
  1 409, `LEADER` 1 370, `HATCH_UNDECODED` 724, `DIMENSION_ALIGNED` 167, `SOLID` 151, `REGION` 104,
  `POLYLINE_3D` 56, `VIEWPORT` 29, `DIMENSION_ANG2LN` 3, `OLE2FRAME` 1 — **4 014 objets nommés**.
  Le juge prouve qu'ils *existent* dans les fichiers (il les matérialise) : c'est du décodage à
  écrire, pas une limite du format. `HATCH_UNDECODED` (724) est le plus rentable : le C1b n'a corrigé
  que l'alignement de l'EED, pas les autres causes d'échec du `HATCH`.
- **`ATTDEF` multiligne de R2018** : l'`ATTDEF` d'un AC1032 range son texte dans un sous-objet MTEXT
  (`AcDbMTextObjectEmbedded`, delta 2018) que le décodeur ne lit pas ; l'objet sort en
  `ATTDEF_UNDECODED` — **nommé**, et figé comme tel dans la fixture AC1032 du banc.
- **AC1018 (R2004)** : refus **nommé** du lecteur natif (en-tête d'objet R2004 non décodé), et la
  chaîne libdxfrw n'en rend qu'une partie (1 entité sur 2 sur la fixture, aucun compte par type, aucun
  rapport d'import). Aucun fichier AC1018 réel dans le corpus : le premier client qui en fournit est
  le juge qui manque.
- **Blocs non instanciés** : politique P2 (comptés par type, non matérialisés), décision de Lex
  ouverte (annexe C.1) — c'est la moitié des écarts du juge.
- **`$INSUNITS` non décodé** : mm par défaut côté natif, alors que le chemin DXF suit l'en-tête. Sur
  `papineau` et `COMMANDE`, la source déclare le pouce ; un consommateur qui suppose les mm peut se
  tromper d'un facteur 25,4. À décoder avant de promettre un import « métrique garanti ».
- **Générations** : R13/R14 (AC1012/AC1014) n'ont **aucun** lecteur natif (chaîne seulement) et aucun
  fichier du corpus ; R11/R12 (AC1009) et antérieurs sont hors sujet (le DXF R12 est natif).
- **Écriture DWG** : toujours `dxf2dwg --as r2000` (processus externe). Le lecteur natif n'écrit rien.
- **Temps** : `Fond de plan montreal.dwg` reste à 21,1 s (rejoué aujourd'hui) contre le **budget par
  taille** de §5 (≤ 30 s jusqu'à 100 Mo) : il est désormais **tenu**, l'ancien seuil fixe de 15 s
  ayant été remplacé le 2026-12-08 (décision de Lex, carte `t_c6917a30`).
- **Côté DXF** (hors chantier, trouvé par le juge) : `ATTDEF` n'est pas mappé par notre lecteur DXF.

### 6.6 Rejouer

```bash
cmake --build build/debug -j12
./build/debug/tests/vikicad-tests "[corpus]"                    # 5,3 s, 397 assertions
VIKICAD_DWG_BIG=1 ./build/debug/tests/vikicad-tests "[.big]"    # les 4 gros plans, ~90 s
./scripts/dwg-c5-judge.sh                                       # la table des écarts, 40 s
python3 scripts/dwg-corpus-replay.py                            # les 451 fichiers, ~3 min
```

Un compteur qui bouge est une **information**, pas une corvée : on re-mesure, on met à jour
`corpus.json` et on écrit dans `docs/DEVLOG.md` pourquoi le chiffre a changé. On ne relâche jamais
une assertion pour faire passer un correctif.

---

## Annexe A — instruments et rejouabilité

Tout ce qui précède se rejoue. Les commandes, et les pièges d'instrument qui ont failli fausser
les chiffres.

### A.1 Dans le dépôt

- `scripts/dwg-corpus-measure.py` (livré par DWG-B1) : pour un binaire `dwg2dxf` donné, une ligne
  JSON par fichier — `rc`, secondes, RSS, taille du DXF, présence du `0/EOF`, entités `ENTITIES`
  et `BLOCKS`, première erreur. C'est la référence pour toute comparaison de convertisseurs.

### A.2 Les scans de cette carte (hors dépôt, à replier en C1)

- scan des convertisseurs :
  `python3 scan-corpus.py --binary <dwg2dxf> --outdir <dir> --timeout 300 --max-bytes 100000000 --types`
  — mêmes colonnes que ci-dessus, plus l'**histogramme des types** (`E:`/`B:`), et le DXF produit
  est supprimé après mesure (un corpus de plans pèse des Go).
- scan du produit :
  `python3 scan-vikicad.py --cli build/debug/cli/vikicad-cli --timeout 420`
  — `vikicad-cli open F --exec DESCRIBE`, verdict lu dans `ok`, `entityCount`, `skipped` et
  **`skippedTypes`**. Piège : le champ `skippedTypes` porte `via-dwg2dxf` quand le chemin externe a
  servi, mais la première ligne de `messages` ne le porte que s'il y a des types sautés — lire
  `messages` seul fait passer 4 fichiers AC1032 pour des lectures natives alors qu'ils sont passés
  par le convertisseur.
- banc par version : `dwgrewrite -y --as rNNNN -o out.dwg in.dwg` (LibreDWG 0.15). Mesuré sur un
  plan de 2,1 Mo : `r2000`, `r2007`, `r2010`, `r2013`, `r2018` réussissent (AC1015/1021/1024/1027/
  1032), **`r2004` produit 8 192 octets illisibles** (`ERROR: r2004_file_header decryption error`
  des deux lecteurs) — le palier AC1018 ne peut donc pas se fabriquer ainsi, il faudra un vrai
  fichier AC1018.

### A.3 Le piège d'instrument qui a failli tout fausser

`dwg2dxf` **coupe les valeurs de chaîne longues à 254 octets** en insérant un CR/LF brut au milieu
de la valeur (c'est l'objet du patch libdxfrw 0004). Un compteur DXF naïf — « ligne de code puis
ligne de valeur » — se décale alors d'une paire et attribue les entités à la mauvaise section. Sur
ce corpus, un compteur naïf a déclaré **7 fichiers « convertis avec succès mais 0 entité »** (dont
`TEMPLATE COMPLET NATACHA.dwg`, qui en contient 16 288) : il aurait fait écrire dans la note que
0.13.3 vide 7 fichiers, ce qui est faux. Le compteur correct saute toute ligne qui n'est pas un
entier quand il attend un code de groupe.

Leçon de méthode : un compteur d'instrument se **valide contre un consommateur** (ici le CLI du
produit et l'export 0.15, qui concordent sur 432 fichiers) avant de fonder une conclusion — et les
deux scans ont été rejoués après correction (mêmes verdicts pour 0.15 à l'entité près, verdicts
corrigés pour 0.13.3).

## Annexe B — données par fichier

`docs/dwg-corpus-2026-12-07.csv` : 451 lignes, une par DWG — version (en-tête), taille, verdict de
0.13.3, de 0.15 et du CLI vikiCAD, avec les comptes. C'est le jeu d'acceptation que les cartes
C1..C4 doivent rejouer : un fichier qui passe de `sous_compte` ou `tue` à `sans_perte` est une
preuve, un fichier qui passe de `sans_perte` à autre chose est une régression.

## Annexe C — ce que cette note ne tranche pas

La note fixe la cible et les seuils ; trois choix engagent Lex et sont donc posés ici comme
options, pas comme décisions :

1. **Blocs** — les plans volumineux portent 8,4 à 8,7 M d'entités dans leurs blocs. (a) les
   **instancier** à l'import (Contenu complet, mémoire proportionnelle : plusieurs Go) ; (b) les
   **référencer** comme blocs vikiCAD et les expanser à l'affichage (mémoire faible, mais tout
   consommateur — DRC, mesures, exports — doit apprendre à traverser une référence) ; (c) les
   **expanser à la demande** par fenêtre visible (le plus rapide, le plus complexe). Aujourd'hui
   l'import crée des `BlockDef` et ne les expanse pas : la question est de savoir si c'est la
   politique finale ou un provisoire.
2. **Plafond mémoire** — les seuils de §5 (400 Mo / 1,8 Go / 2 Go) sont proposés pour un poste de
   travail ; ils supposent qu'un dépassement produit un **refus nommé**, pas un OOM. Si Lex veut
   ouvrir les plans de 496/545/594 Mo sur le portable, le seuil de P2 doit descendre et le streaming
   (blocs à la demande) devient obligatoire dès P2, pas seulement souhaitable.
3. **Ordre d'investissement** — (i-b) « lier LibreDWG 0.15 » donne le contenu complet en 3 à 5 j et
   supprime le processus externe, mais n'apprend rien sur le format ; (ii) « lecteur maison »
   commence à P1 (R2000, ~5 j) et ne rend service sur le corpus qu'à la fin de P2 (~30-35 j). La
   question n'est pas « laquelle des deux voies » (la cible reste ii) mais **si C1 fait d'abord le
   pont (i-b) ou attaque directement P1**, sachant que le pont (i-b) ne se jette pas : il devient
   le chemin de secours pour les fichiers hors périmètre.
