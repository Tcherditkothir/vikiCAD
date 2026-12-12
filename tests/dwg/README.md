# `tests/dwg` — le banc de non-régression DWG

Le banc de la carte **DWG-C5** : il empêche la régression du chantier « lecture
DWG maison » (cartes C1 → C5). Il tient en deux fichiers —

- `corpus.json` : les valeurs **figées**, mesurées une fois par le produit ;
- `../test_dwg_corpus.cpp` : les assertions, dans la suite standard.

Doc de fond : `docs/DWG_NATIF.md` (§5 les critères, §6 le banc et ce qui reste
hors de portée).

## Ce que le banc fait, par fichier

`import` (le vrai point d'entrée, `importDwg` → `core/io/DwgRoute`) puis
`--save-as`, puis `query --describe` sur le `.vkd` **relu** : c'est ce que la
carte exige, et c'est le seul chemin qui prouve que le conteneur garde ce que
l'import a lu. Sont assertés :

1. **identité** — taille et `sha256` du fichier : le corpus est versionné, un
   fichier qui change n'est plus le corpus ;
2. **route** — `dwgReaderName(route)` et `route.label()`, c'est-à-dire la seule
   table des versions (`core/io/DwgRoute`), pas une opinion du manifeste ;
3. **compteurs d'import** — entités placées, objets nommés (types exacts),
   comptes par type, nombre de calques et **noms** de calques ;
4. **provenance** — `container` et `format` du rapport d'import, conservés dans
   le `.vkd` (un import ne perd pas sa trace au premier `save`) ;
5. **ce qui a été laissé de côté** — `unknownObjects` de `query --describe`,
   type par type avec sa population ;
6. **bornes** — `extents()` en millimètres, à la tolérance du manifeste ;
7. **identité du document** — `contentDigest`, donc deux conteneurs du même
   dessin se comparent.

Un cas séparé vérifie la **parité des conteneurs** : les quatre générations que
le lecteur natif décode et le même DXF source doivent produire *un seul*
document (même digest).

## Les fichiers

### Fixtures versionnées (`tests/golden/dwg/`, quelques dizaines de Ko)

Toutes dérivées du **même DXF écrit à la main**, `native-eed.dxf` (un `HATCH`
derrière deux blocs d'EED, un `ATTDEF` avec valeur par défaut), réécrit par
GNU LibreDWG 0.15 `dxf2dwg --as rNNNN` :

| Fichier | Génération | Lecteur attendu | Entités | Nommés |
|---|---|---|---|---|
| `native-eed.dwg` | AC1015 (R2000) | natif | 2 | 0 |
| `versions-r2004.dwg` | AC1018 (R2004) | **libdxfrw** (chaîne) | 1 | 0 |
| `native-r2007.dwg` | AC1021 (R2007) | natif | 2 | 0 |
| `versions-r2010.dwg` | AC1024 (R2010) | natif | 2 | 0 |
| `versions-r2013.dwg` | AC1027 (R2013) | natif | 2 | 0 |
| `versions-r2018.dwg` | AC1032 (R2018) | natif | 1 | 1 (`ATTDEF_UNDECODED`) |
| `native-blocks.dwg` | AC1027 (R2013) | natif | 3 (+2 entités de bloc) | 0 |

`native-blocks.dwg` (7 529 o) vient de `native-eed.dxf` augmenté d'un `BLOCK_RECORD` et d'un bloc `CADRAGE` (2 LINE) référencé par un INSERT, réécrit par LibreDWG 0.15 `--as r2013`. Il échouait avant l'arbitrage B du 2026-12-12 (0 entité de bloc) et prouve depuis que l'INSERT dessine les deux segments de sa définition. Le plafond d'instanciation se teste avec `VIKICAD_DWG_BLOCK_MAX=1` (refus nommé, aucun rendu partiel).

Deux écarts **connus et figés**, expliqués dans `docs/DWG_NATIF.md` §6 :

- **AC1018** n'est pas décodé par le lecteur de l'arbre (en-tête d'objet R2004
  absent) : la route le nomme et le passe à la chaîne, dont le lecteur partiel
  ne mappe pas `ATTDEF` (1 entité sur 2) ;
- **AC1032** : l'`ATTDEF` multiligne de 2018 range son texte dans un
  sous-objet MTEXT que le décodeur ne lit pas encore — l'objet est **nommé**
  (`ATTDEF_UNDECODED`), jamais perdu en silence.

`tests/golden/dwg/native-mini.dwg` (AC1015, 8 entités, 3 calques) reste le
témoin géométrique de `test_dwg_native.cpp`.

### Corpus de référence (le coffre de Lex, **jamais copié**)

Les plans réels qui ont motivé le chantier, référencés par **chemin relatif +
taille + sha256** dans `corpus.json` (`vaultRoot`, surchargeable par
`VIKICAD_DWG_VAULT`). Le coffre est privé et plein à 97 % : le dépôt public ne
le copie pas.

| Fichier | Taille | Génération | Entités | Nommés | Calques |
|---|---|---|---|---|---|
| `info_index_carto_1000-1.dwg` | 1,4 Mo | AC1027 | 1 792 | 0 | 64 |
| `papineau -marie-anne.dwg` | 8,5 Mo | AC1027 | 68 671 | 0 | 36 |
| `TEMPLATE COMPLET YVES REV.6.dwg` | 10 Mo | AC1027 | 15 295 | 887 | 40 |
| `COMMANDE DE PANNEAUX.dwg` | 34,6 Mo | AC1032 | 2 586 | 78 | 90 |

Cas **sauté** si le chemin manque (autre machine). Cas sauté **en nommant les
deux `sha256`** si le fichier a changé : un fichier différent n'est pas jugeable
contre des compteurs figés — on re-fige en connaissance de cause.

Les quatre gros plans (75, 496, 545 et 594 Mo) sont dans `big`, exécutés
**sur demande** seulement — le tag `[.big]` les cache de la suite standard, et
la variable d'environnement les garde hors d'un run filtré par `--tags` (Catch2
inclut un cas caché quand un tag le sélectionne) :

```bash
VIKICAD_DWG_BIG=1 ./build/debug/tests/vikicad-tests "[.big]"
```

## Budget

Le banc standard reste sous les 30 s demandés par la carte : **5,3 s** mesurés le
2026-12-08 sur BigB (binaire debug) pour les six fixtures et les quatre plans du
coffre — import + `save` + relecture + `describe` + bornes + digest. `[corpus]`
seul : 4 cas verts, 1 sauté, **397 assertions**.

## Re-figer (et pourquoi c'est un acte explicite)

Un compteur qui bouge n'est pas une corvée : c'est **la** raison d'être du banc.
Quand un changement est voulu (un type nouvellement décodé, un objet qui cesse
d'être nommé), on re-mesure, on met à jour `corpus.json`, et on écrit dans le
DEVLOG **pourquoi** le chiffre a bougé. On ne relâche jamais une assertion pour
faire passer un correctif : on corrige la cause, ou on documente l'écart.

Le manifeste se régénère à partir des sorties du produit — `import` puis
`query --describe`, jamais d'un compteur maison : c'est la règle de l'annexe A
de `docs/DWG_NATIF.md` (un compteur d'instrument se valide contre le produit).

## Ce que le banc ne couvre pas

- les générations que le produit ne lit pas (R13/R14 via libdxfrw seulement,
  R11/R12) — voir `docs/DWG_NATIF.md` §6 ;
- les objets nommés listés dans le manifeste sont **figés comme perdus** : le
  jour où l'un est décodé, le banc doit être mis à jour, et c'est visible ;
- l'écriture DWG (elle reste sur `dxf2dwg` r2000, hors champ de cette carte).
