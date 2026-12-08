# DWG dans vikiCAD — chaîne, refus, limites mesurées

Ce document dit comment vikiCAD lit un `.dwg`, ce qu'il refuse, et pourquoi. Les
chiffres viennent de mesures du 2026-12-07 sur les DWG réels du coffre de Lex
(`Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base de donnee`).

## La chaîne

1. **libdxfrw** (lecteur DWG de LibreCAD, dans `third_party/`) essaie le fichier
   en premier : il couvre R14 → 2015 et rend les entités directement.
2. Si libdxfrw échoue (format 2018+, fichier abîmé), **GNU LibreDWG** entre en
   jeu par son convertisseur `dwg2dxf` (0.13.3 dans l'image système ; le plugin
   Obsidian utilise une 0.15 construite dans `~/vikicad-deps/install-0.15`).
3. Le DXF produit repasse par le lecteur DXF de vikiCAD (`importDxf`), qui est
   le seul juge de sa lisibilité.

Un DWG que les deux voies refusent est **refusé**, avec une phrase actionnable :
génération lue dans la signature (`AC1027 (2013)`), convertisseur nommé avec sa
version, cause tirée du journal, puis les remèdes — un LibreDWG plus récent
d'abord (décision du 2026-12-07 : c'est la solution temporaire), un réexport DXF
depuis AutoCAD ensuite. Le journal brut (des milliers de lignes) n'est jamais la
phrase : il est publié à part, en `error.detail` dans le JSON du CLI, et sur le
journal du processus côté GUI.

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
