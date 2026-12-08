# DWG dans vikiCAD — chaîne, refus, limites mesurées

Ce document dit comment vikiCAD lit un `.dwg`, ce qu'il refuse, et pourquoi. Les
chiffres viennent de mesures des 2026-12-07 et 2026-12-08 sur les DWG réels du
coffre de Lex (`Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base
de donnee`). La note de conception du lecteur natif est `docs/DWG_NATIF.md` ;
celle-ci décrit la chaîne telle qu'elle est **livrée**.

## La chaîne

Depuis DWG-C4 (2026-12-08), **un seul point décide** quel lecteur prend un DWG :
`dwgRoute()` (`core/io/DwgRoute.cpp`), qui lit les six octets de signature. Le
CLI (`vikicad-cli dwg-route`), la GUI (`File > Open`) et le plugin Obsidian
(qui appelle le verbe) lisent tous cette décision — il n'y a pas de seconde
table des versions.

1. **Lecteur natif** (`core/io/DwgNativeReader.cpp`) pour R2000 (AC1015), R2007
   (AC1021-AC1023), R2010-R2018 (AC1024/AC1027/AC1032) : aucun processus, aucun
   DXF intermédiaire, un refus nommé par page corrompue, et une **lecture bornée
   par un budget mémoire** (70 % de la RAM par défaut, `VIKICAD_DWG_MAX_MB` pour
   fixer une valeur absolue) — jamais par une taille de fichier arbitraire.
   Le budget d'**affichage** du plugin Obsidian (`vikicad-obsidian`, plafond de
   DXF préparé) est une politique séparée : il protège le renderer d'Obsidian,
   pas le lecteur DWG de vikiCAD, et les deux ne se règlent pas au même endroit.
2. **Chaîne historique** pour les autres générations (AC1018, R13/R14) et pour
   tout fichier que le lecteur natif refuse sans que le refus soit final :
   **libdxfrw** (lecteur DWG de LibreCAD, dans `third_party/`, R14 → 2015) puis
   **GNU LibreDWG** par son convertisseur `dwg2dxf` (0.13.3 dans l'image
   système ; le plugin Obsidian pointe une 0.15 construite dans
   `~/vikicad-deps/install-0.15`). Le DXF produit repasse par le lecteur DXF de
   vikiCAD, seul juge de sa lisibilité.

Un DWG que le lecteur natif et la chaîne refusent est **refusé**, avec une phrase
actionnable : génération lue dans la signature (`AC1027 (2013)`), cause tirée du
journal, puis les remèdes — un réexport DXF depuis AutoCAD d'abord (le `.dxf`
voisin est nommé quand il existe), un LibreDWG plus récent ensuite (décision
DWG-C4 du 2026-12-08, elle remplace l'ordre inverse du 2026-12-07). Le journal
brut (des milliers de lignes) n'est jamais la phrase : il est publié à part, en
`error.detail` dans le JSON du CLI, et sur le journal du processus côté GUI.

Un **succès** nomme ce qui a lu le fichier : « Imported 68 671 entities from
`papineau -marie-anne.dwg` — AC1027 (2013) read by the native reader in 0.78 s ».
La même phrase sort du CLI, de la barre de commandes de la GUI et de la réponse
IPC. Un DWG dont aucun objet n'a été mappé est un **refus** (les types sont
nommés), jamais un `ok:true` avec un document vide.

## Le garde-fou des comptes corrompus

Un DWG abîmé peut annoncer un compte absurde (50 millions de sommets) dans un
enregistrement de quelques dizaines d'octets ; libdxfrw poussait alors au-delà du
tampon pendant des minutes. `DRW::plausibleCount()` (`drw_reserve.h`) refuse tout
compte supérieur aux **bits restants** du tampon.

La borne est volontairement la plus faible vraie — **un bit par élément** — parce
que DWG 2010+ écrit les coordonnées en bits compactés : une borne à 8 octets par
sommet refusait un plan sain (`papineau -marie-anne.dwg`, 68 671 entités). Un
garde-fou qui ferme un gel en refusant un bon dessin n'est pas un correctif, et
les tests épinglent les deux côtés (le refus borné ET le plan sain).

Mesuré : `TEMPLATE COMPLET YVES REV.6.dwg` (10,5 Mo) faisait tourner le binaire
d'origine à 100 % de CPU sans jamais rendre la main (> 120 s, RSS plat) ; il est
refusé en 2,6 s.

## Le banc de non-régression

Depuis DWG-C5 (2026-12-08), cette chaîne est **gardée** : `tests/dwg/corpus.json` fige les compteurs
d'un DWG par génération lue (R2000, R2004, R2007, R2010, R2013, R2018) et des quatre plans réels du
coffre, et `tests/test_dwg_corpus.cpp` les asserts dans la suite standard — import, `--save-as`,
`query --describe` sur le `.vkd` relu, provenance et `unknownObjects` compris. Environ six secondes.
Le mode d'emploi, la politique du coffre (référencé par chemin + taille + sha256, jamais copié) et
la façon de re-figer un chiffre sont dans `tests/dwg/README.md` ; les écarts connus avec le juge
externe (le DXF de GNU LibreDWG 0.15) et **ce qui reste hors de portée** sont dans
`docs/DWG_NATIF.md` §6.

## Ce qui reste impossible, et pourquoi

`dwg2dxf` **0.13.3** ne sait pas lire certains plans 2004+ : `read_R2004_section_info
out of range` (`Fond de plan montreal.dwg`, 75 Mo), `CRC mismatch` + `Failed to read
R2004 Section Page Map` (les deux plans de 520 et 571 Mo). Ce n'est pas une
lenteur : le refus arrive en moins d'une seconde. Un LibreDWG plus récent les
lit ; la 0.15 convertit le plan de 75 Mo en 9,8 s, mais le DXF produit fait
**420 Mo**, au-delà de ce qu'un lecteur de fenêtre peut préparer.

Deux autres faits utiles mesurés le même jour, qui expliquent des messages
surprenants :

- `dwg2dxf` n'écrit pas toujours le groupe terminal `0/EOF` : `papineau` finit
  sur `0/ENDSEC`, `info_index_carto_1000-1` sur `0/EOF`. Un refus fondé sur ce
  marqueur refusait un fichier pourtant décodé.
- Pour certains DWG 2004+, `dwg2dxf` range le contenu dans `BLOCKS` sans section
  `ENTITIES` (mesuré sur `papineau` : 4 863 entités dans `BLOCKS`, 0 dans
  `ENTITIES`). Le lecteur DXF de vikiCAD n'en importe rien ; le refus le dit.
