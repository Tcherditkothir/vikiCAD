# VikiCAD — DEVLOG

Journal de développement. Une entrée par session de travail significative ; une entrée obligatoire à chaque clôture de jalon.

---

## 2026-11-30 — PCB-A2b : le `.PcbDoc` gagne les records qu'on lui ajoute et qu'on lui retire ✅

**Périmètre.** Carte `t_4d31b0e8`, suite de PCB-A2. L'écrivain de A2 appariait les records et les entités
**par l'ordre du fichier** : un record par objet, dans l'ordre d'import. Dès que les comptes divergeaient, il
**refusait** au lieu d'écrire un board amputé — honnête, mais cela fermait les gestes les plus courants :
`PCBROUTE` (records ajoutés), `PCBTRACKDEL` (records retirés), `PCBGLOSS` (les deux). Il refusait aussi de
réécrire l'origine `Components6` d'une part déplacée, qu'il nommait comme écart.

**Livré.** `core/io/PcbDocWriter.{h,cpp}` — appariement record↔objet **par ce que l'objet décrit** (couche,
extrémités, largeur, diamètre, couches de via : une clé d'entiers d'unités Altium comparée telle quelle),
création d'un record neuf **cloné** d'un record du même stream et patché sur les seuls champs documentés par
`PcbDocIo.h`, suppression d'un record dont l'objet a disparu, `Header` de storage réécrit avec le compte,
origine/rotation `Components6` écrites, et **renommage de net** déduit des objets déjà appariés ·
`queryjson::contentDigest()` + `vikicad-cli query FILE --content-digest` — le contenu trié, sans les `id`
d'entités (un record ajouté décale légitimement l'`id` de tout ce qui suit au réimport) ·
`Document::setPcbComponents` **journalisé** (`Change::Kind::Design`, slot `pcb_components`) et
`placeAll()` qui décale l'origine avec les pastilles : un seul undo remet la géométrie *et* l'origine ·
`tests/test_pcbdoc_write.cpp` (14 cas, 1 163 assertions sur ce fichier) · `scripts/pcbdoc-write-proof.sh`
(trois étages de plus) · `docs/AGENT.md` §7g.

**Comment un record et un objet se retrouvent.** Le même emplacement d'abord (un board non touché reste
octet pour octet), puis la même signification ailleurs dans le fichier, puis, pour les types dont les champs
sont inversibles (piste, via), les restes appariés **dans un même net, dans l'ordre** — c'est ce qui fait
qu'un déplacement reste une réécriture et pas un delete+create (le digest d'entités du board édité survit),
et qu'un gloss (beaucoup de records supprimés *et* quelques-uns réécrits) ne mélange pas deux nets. Ce qui
reste : records supprimés, objets créés. Un record que le **lecteur** n'a jamais dessiné (sous-record trop
court, arc de rayon nul — `addArc` sort avant de créer une entité) n'a pas de clé : il est **porté**, jamais
supprimé, parce que « pas d'objet » n'est pas une preuve de suppression. Un arc n'est jamais patché (un arc
édité est refusé) mais un arc supprimé suit son net ; un fill se crée par clonage, un fill **édité** est
refusé (le lecteur n'a que le rectangle, la rotation ne vit que dans le record). Une pastille ou un texte
ajouté/supprimé reste un refus nommé : une empreinte n'est pas une route.

**Preuve 1 — les boards non touchés n'ont pas bougé.** 107/107 streams identiques à l'extraction 7-Zip sur
`S5M0PCBA1`, 109/109 sur `S5M0PCBB1`, digests de document `6d3805503dca1e58…` et `6f0512e4…` inchangés,
gerbers identiques (8 et 11 couches), `gerber-ref-diff.sh` **32 couches PASS, 0 FAIL**.

**Preuve 2 — créer.** `PCBROUTE NET +5V_reg LAYER 1` (3 segments, 30 mil dans un couloir libre choisi par le
harnais en mesurant l'air autour des autres nets) : l'export annonce `created 3 record(s) · deleted 0`,
`PCBDRC` reste à **0 violation** (largeur et clearance), le board réimporté tient **1 522 entités** — les
mêmes, à la résolution du fichier — et `7z` relit le conteneur avec `Tracks6 793 record(s), Header says 793`
(`Vias6 113/113`, `Arcs6 23/23`).

**Preuve 3 — supprimer.** `PCBTRACKDEL NET NetD10_1` : 2 records retirés, le réimport a le **même content
digest** (`2dc3930886764469…`), et le net revient dans `PCBRATSNEST` avec **la même arête** des deux côtés
(`objects=2 islands=2 edges=1`).

**Preuve 4 — l'origine suit.** `REPOSITION` de `R104` d'un mil : dans le **fichier**, le `X` de `Components6`
passe de `5173.2284mil` à `5174.2284mil` (exactement 1,0000 mil), `Y` ne bouge pas (`1519.6852mil`), et le
board réimporté tient ses **1 519 entités** (pastilles et textes) à la grille du format. Côté document, la
table suit dans la même transaction : `UNDO` la remet exactement (`test_pcbdoc_write.cpp`).

**Preuve 5 — les deux à la fois.** `PCBGLOSS WHERE IsTrack` sur tout le board : **85 records réécrits et 126
supprimés** dans un seul export, et le board réimporté tient ses **1 393 entités** à la grille. C'est ce cas
qui a cassé la **première** version de l'appariement : avec 126 suppressions et 85 réécritures, les restes
des deux côtés ne sont pas le même ensemble, et les apparier dans l'ordre du fichier réécrivait un record du
net 13 avec le cuivre du net 15 (refus nommé, aucun fichier écrit). Les restes se marient désormais **dans
un même net** ; le cas est un test de régression (`test_pcbdoc_write.cpp`) et un étage du harnais.

**Compteurs.** Suite complète **690 cas · 681 verts · 9 sautés · 14 155 assertions · 0 échec** (debug et
release ; avant : 682/673/9/13 120). `scripts/pcbdoc-write-proof.sh` : **34 PASS, ALL GREEN** (+ 32 couches
refdiff). `build/release` reconstruit. Fusion sur `main` sans conflit.

**Piège.** Un objet **créé** doit être posé sur la grille du format pour qu'un digest soit comparable : le
`0,3 mm` d'un test n'est pas un entier de 1/10 000 mil, et le réimport rend `0,2999994`. Un `PCBROUTE` prend
sa largeur dans la règle (0,2 mm) : le board est identique cuivre pour cuivre, mais pas à l'octet près dans
les doubles. D'où deux instruments : `--digest` (état, place par place) pour un round trip fidèle,
`--content-digest` pour un ajout/suppression, et, quand le geste n'est pas sur la grille, une comparaison
d'entités **snappées à l'unité** — c'est ce que fait le harnais, et il le dit.

---

## 2026-11-30 — PCB-A2 : écrire un `.PcbDoc`, ou le board qui ressort de l'éditeur ✅

**Périmètre.** Carte `t_2d0bb60f`. `core/io/PcbDocIo.h` n'exposait que `looksLikePcbDoc()` et
`importPcbDoc()` : **aucune écriture**. Tout ce que l'éditeur ajoutait sortait en `.vkd` et nulle part
ailleurs — on ne pouvait ni rendre le fichier à Altium, ni le faire relire par KiCad/gerbv, ni prouver qu'un
geste d'édition survivait au disque. Jusque-là, le board était jetable.

**Livré.** `core/io/altium/CfbWriter.{h,cpp}` — conteneur **MS-CFB v3** (FAT, DIFAT, arbre d'annuaire
équilibré, mini stream, mini FAT), la contrepartie du lecteur `Cfb` qui existait depuis S5 ·
`core/io/PcbDocWriter.{h,cpp}` — réécrit **le fichier**, pas le modèle (le lecteur est lossy par
construction : un arc devient une polyligne à 16 segments, une pastille son contour ; re-synthétiser un
board depuis les entités produirait un *autre* board) · `core/cmd/CommandsPcbExport.cpp` —
`EXPORTPCBDOC <out.PcbDoc> [FROM <board.PcbDoc>]` · `Document::pcbSource` + méta `pcb_source` dans le `.vkd`
(l'importateur note le conteneur dont le board vient ; ce n'est jamais la cible d'un `--save`) ·
`tests/test_pcbdoc_write.cpp` (7 cas, 143 assertions) · `scripts/pcbdoc-write-proof.sh` · `docs/AGENT.md`
§7g.

**Le contrat, en deux étages.** (1) *Round trip à l'identique* : tout stream dont aucun record n'a changé est
réémis **à l'octet près** dans un conteneur neuf ; réimporté, le board rend le **même digest de document** et
les **mêmes gerbers**. (2) *Les modifications sortent* : piste (couche/net/extrémités/largeur), via
(net/position/diamètre/couches), pastille (position — ce que déplace un `REPOSITION`), texte
(position/hauteur/rotation/chaîne) et **règle** (champs + paramètres) sont réécrits dans leur record, en
place, l'ordre des clés et tout ce que le modèle ne nomme pas (`UNIQUEID`, table de largeurs par couche)
restant intacts.

**Ce qui n'est pas porté est nommé, ce qui ne peut pas l'être est refusé.** Chaque export publie ses
**écarts nommés** (`Components6` origine d'une part déplacée, `Classes6`, `Nets6`, `Polygons6`,
`Arcs6`/`Fills6`/`Regions6` — un arc n'est pas reconstruit depuis la polyligne du lecteur). Et il
**refuse** au lieu de perdre : objet ajouté ou supprimé depuis l'import (comptes de records et d'entités
divergents), redimensionnement de pastille, chaîne hors Latin-1, paramètre de règle absent du record,
`FileHeaderSix` autre que la trame mesurée « PCB 6.0 Binary File ». Un export refusé n'écrit **aucun**
fichier ; la source est ouverte en lecture seule et un export sur sa propre source est refusé (aucun `.bak`).

**Preuve 1 — le conteneur, jugé par 7-Zip (pas par notre lecteur).** `7z x` des deux fichiers puis
`diff -r` : **107/107 streams identiques** sur `S5M0PCBA1` et **109/109** sur `S5M0PCBB1` ; `7z l` liste les
mêmes 107 fichiers / 45 dossiers et les mêmes octets alloués (2 590 848). Digests de document après
réimport : `S5M0PCBA1` `6d3805503dca1e58a47c96d52379e01e0fad7065a5d3529e8d37ca52e640b8c3` (identique à
l'original), `S5M0PCBB1` `6f0512e404ab4d2c…` ; `pcb_design` et `pcb_components` égaux aussi. Le fichier
écrit pour PCBA1 : 2 634 240 octets, `sha256:27f47192…`, et **deux exports du même board donnent le même
sha256** (voir le piège 2). La source est intacte (sha256 avant == après). Gerbers : **8 couches** (PCBA1) et
**11 couches** (PCBB1) exportées depuis le board réécrit, **identiques octet pour octet** à celles du board
d'origine. `gerber-ref-diff.sh` rejoué : **ALL GREEN, 32 couches, 0 FAIL**.

**Preuve 2 — un geste survit au disque.** `PCBTRACKMOVE` sur une extrémité de piste **alignée sur la grille
du format** (`NetPIC24F_15`, 151,304412 → 151,305428 mm, soit +1 mil = 400 unités), 2 segments entraînés :
le fichier exporté réimporté rend **exactement le digest du document édité**
(`fa1ccfa5bb2439ba7035187699ac0597109fd5aad849e204b77805c261acd608`), et le board non édité garde le sien.
La résolution est **nommée** : 1/10 000 mil = 2,54e-6 mm ; une position hors grille est écrite à l'unité la
plus proche (1,0 mm → 1,000000254 mm), et un cas de test le fixe. Éditer une règle de conception
(`Clearance`/`Width`) revient de même : `PCBDESIGN` → export → réimport, le paramètre relu est le nouveau.

**Deux pièges trouvés par les juges, tous deux dus au format.**
1. **7-Zip refusait le conteneur** (« Cannot open the file as archive ») alors que les 107 streams étaient
   intacts : une entrée de *storage* doit porter `start = 0`, pas `ENDOFCHAIN`. Mesuré sur les deux boards
   Altium, corrigé, et c'est ce qui fait passer `7z x … && diff -r` de « rien » à 107/107.
2. **La sortie n'était pas déterministe** : la queue du dernier mini-secteur de 64 octets était `resize()`ée
   et laissée **non initialisée** — le mini stream emportait du tas non initialisé, donc deux exports du
   même board différaient octet pour octet *pendant que tous les streams s'extrayaient identiquement*.
   Corrigé (padding explicite), et le test de round trip compare maintenant le digest de deux exports.

**Suite et builds.** `debug` et `release` reconstruits (rc=0) : **682 cas · 673 verts · 9 sautés · 13 120
assertions · 0 échec** (avant : 675/666/9/12 977 — les 7 cas et 143 assertions sont les nouveaux) ;
`gui-smoke.sh` vert ; les 9 sautés sont les kits PCB absents/les cas qui ne s'appliquent pas à cette
machine, comme avant.

**Preuve rejouable.** `scripts/pcbdoc-write-proof.sh` refait tout : les deux boards, 7-Zip stream par stream,
les digests, les gerbers, le geste `PCBTRACKMOVE` aligné, les deux refus, puis `gerber-ref-diff.sh`.

**Ce qui reste ouvert, et c'est nommé.** Créer/supprimer des records (un routage qui ajoute de la piste, un
`PCBTRACKDEL`) n'est pas porté : l'export **refuse** par son compte au lieu d'écrire un board amputé — c'est
la carte suivante. Idem l'origine `Components6`, les classes de net et les tables de nets/polygones.

## 2026-11-30 — PCB-A1 : le ratsnest, ou le board cesse d'être à l'aveugle ✅

**Périmètre.** Carte `t_a903b35b`. `grep -ri ratsnest` ne rendait qu'une occurrence (un commentaire dans
`EagleImporter.cpp`) : la connectivité du board était calculée depuis S5 (nets ↔ pastilles ↔ cuivre,
`PCBINSPECT NET` répond 8 pastilles + 13 cuivre sur `V_batt`) mais **rien ne dessinait les connexions
manquantes**. On pouvait inspecter un board, pas le router guidé. Livré : le calcul, la commande headless, le
rendu, la preuve sur la carte réelle.

**Livré.** `core/pcb/Ratsnest.{h,cpp}` (calcul pur : union-find du cuivre déjà joint par net, puis arbre
couvrant minimal sur les îlots ; sortie triée par une clé canonique — rôle, libellé, coordonnées, jamais l'id
d'entité — et digest sha256 des arêtes à six décimales) · `core/cmd/CommandsPcbRatsnest.cpp` (`PCBRATSNEST
[NET <nom>] [FILE <board.PcbDoc>]`) · rendu dans `gui/canvas/CanvasWidget` (traits cosmétiques d'un pixel,
une couleur par net hachée FNV-1a du nom, halo sombre dessous, extinction des autres nets quand un net est
surligné par E5) · `tests/test_pcb_ratsnest.cpp` (10 cas, 99 assertions) · `docs/AGENT.md` (grammaire).

**La règle de connexion, nommée.** Même quantum que le DRC (2,54e-5 mm, un 1/10 000 de mil), mais la
géométrie est traitée **comme une surface quand le lecteur a dessiné une surface** : une pastille
rectangulaire ou un fill ou un pour est un polygone PLEIN, donc une piste qui s'arrête à l'intérieur d'une
pastille est connectée. Une distance contour-à-contour, celle que le DRC utilise et dont il nomme la
limitation pour la clearance, aurait déclaré ce cas non connecté — le ratsnest n'hérite pas de cette
limitation. Un via et une pastille multicouche (couche 74) occupent toutes les couches cuivre du board ;
deux îlots qui ne partagent **aucune** couche sont quand même reliés (c'est le via qui manque), `layer 0` =
traversant.

**L'approximation des pours, comptée.** Un polygone vaut son contourage. Ses trous sont dessinés comme des
anneaux séparés, mais une liaison thermique fait partie de la géométrie du pour dans Altium et non d'une
piste : honorer les trous déclarerait non routées les 47 pastilles de `S5M0PCBA1` (resp. 45 de `PCBB1`) qui
ne tiennent au GND que par le pour. Les trous ne sont donc pas des exclusions, `padsThroughPour` les compte
et la sortie porte l'avertissement. C'est une approximation **nommée**, pas un silence.

**Preuve 1 — le calcul, sur des boards construits pour échouer.** Deux pastilles d'un même net sans cuivre
entre elles → 1 arête de 10,000 mm (centre à centre) ; une piste les joint → 0 ; trois îlots → 2 arêtes et
la somme vaut 20,000 mm (3 + 17, jamais 3 + 20) ; deux nets distincts dont les cuivres se recouvrent → 0
arête ; une piste qui se termine au centre d'une pastille → 0 arête ; deux pastilles sur des couches
différentes → 1 arête, l'ajout d'un via + d'une piste sur la seconde couche → 0 ; **même digest** sur trois
demandes successives et sur le même board reconstruit dans l'ordre inverse des entités.

**Preuve 2 — le clic n'est pas volé.** Au milieu d'une arête, `hittest::pickTopmost` rend
`kInvalidEntityId` et `PCBPICK 5.0,0.0` ne sélectionne rien ; une piste réelle posée dessous est prise à sa
place et l'arête reste. Le ratsnest n'est pas une entité : la règle de clic unique n'a pas eu besoin d'un
cas particulier.

**Preuve 3 — la carte réelle, avant/après routage (GUI vivante, IPC).**
`S5M0PCBA1.PcbDoc` tel qu'Altium l'a routé : **32 nets · 0 incomplet · 32 îlots · 0 arête**
`digest sha256:e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`. On retire le cuivre de
`NetD10_1` (`PCBTRACKDEL NET NetD10_1`) : le net entre dans le ratsnest avec **1 arête**
`pad D10.1 (137.794997,56.199987) → pad R114.1 (137.300002,52.150007)  4.080117 mm  layer 1` (digest
`sha256:7f86128b…23b5`). On le route avec `PCBROUTE NET NetD10_1 LAYER 1` (3 segments, 1 corner, 0.2000 mm
venant de `PREFEREDWIDTH`) : `NET NetD10_1 objects=5 islands=1 edges=0 (complete)`, le board revient à
**0 incomplete / 0 edge** et le digest **revient exactement au digest d'origine** — la preuve du round trip.
`PCBDRC` reste à **0 violation**. La preuve est rejouable : **`scripts/pcb-ratsnest-proof.sh`** (GUI vivante
pilotée en IPC, unité systemd et socket propres à l'exécution) refait ces trois états, capture
`1-before-routing.png` / `2-after-routing.png` (zoom sur le net, `ZOOM W`) : 2346 px changent (45 bp),
l'arête verte a disparu, la piste rouge est là. Il prouve aussi l'extinction E5 par les pixels : deux nets
incomplets, on en surligne un (`XNET`), sa couleur reste (43 px) et celle de l'autre passe de 33 à 0 px.

**Second board, pour ne pas ne prouver que sur un seul.** `S5M0PCBB1.PcbDoc` : **39 nets · 1 incomplet · 41
îlots · 2 arêtes**, toutes deux sur GND et entre deux **régions** (îlots de pour non reliés, 0.648 mm et
0.713 mm, couche 32) — un vrai défaut de la carte, pas un artefact du calcul : `digest
sha256:0e6521098f3141f352fdbc68adfe7c9416c65a36d54cb8dce26231bbfa8e71cf`.

**Compteurs.** Suite complète, mesurée dans ce worktree (`origin/main` a7c80e9, kits PCB présents) :
**665 cas · 656 verts · 9 sautés · 12 876 assertions · 0 échec** avant → **675 cas · 666 verts · 9 sautés ·
12 975 assertions · 0 échec** après (+10 cas, +99 assertions, aucun cas vert devenu rouge). Coût du calcul :
0.13 s pour importer + calculer les deux boards confondus (le board PCBB1 complet, import inclus).

**Piège.** `qHash(QString)` est randomisé par processus : une couleur dérivée de `qHash` change à chaque
lancement. La couleur par net est un FNV-1a sur les octets UTF-8 du nom, et le test le vérifie.

---

## 2026-11-30 — Réattribution de l'historique : 104 commits créditaient un tiers (spirosbax)

**Le défaut.** La configuration git de la machine signait avec
`18212456+Tcherditkothir@users.noreply.github.com`. Or GitHub n'attribue pas un commit d'après le nom porté dans
l'adresse mais d'après **l'identifiant numérique** qui la précède : `18212456` est le compte **spirosbax**, un tiers
sans rapport avec le projet. Résultat, l'API GitHub comptait **104 contributions sur 313** au nom de spirosbax, sur
un dépôt public. Le compte réellement authentifié est `Tcherditkothir`, identifiant `17938622`.

**Preuve, à la source.** `gh api repos/Tcherditkothir/vikiCAD/contributors` → `Tcherditkothir 193`,
`spirosbax 104`. Et le détail par commit : `github_author=spirosbax` avec l'adresse fautive, y compris sur le merge
de clôture. Ce n'était donc pas une déduction sur les fichiers, mais la réponse de GitHub.

**Décision de Lex** (2026-11-30, en direct) : laisser spirosbax sur la page publique du projet n'était pas
acceptable. La réattribution exige de réécrire l'historique — aucune autre voie n'existe, l'auteur fait partie de
l'empreinte d'un commit.

**Ce qui a été fait.** Sauvegarde complète d'abord : `git bundle --all` →
`/home/lex/vikicad-backup-20261130-053638.bundle` (3,0 Mo, tout l'historique d'avant). Puis un clone miroir,
`git filter-repo --email-callback` remplaçant `18212456+Tcherditkothir` par `17938622+Tcherditkothir` dans les
auteurs **et** les committers, et push forcé sur `main` : `e7a676b → e7a676b`.

**Vérifications.** `0` commit porte encore l'adresse fautive, `104` portent la bonne, `313` au total. Côté GitHub,
les commits récents répondent `author=Tcherditkothir`. Et surtout : l'arbre du nouveau HEAD est **le même objet
git** que celui de l'ancien (`284e540c66ad57d30c928edab8fa849c3b13b6ac` avant et après). Le contenu du dépôt est donc
rigoureusement identique — seules les métadonnées d'auteur ont changé. Rien n'a été perdu : tout a été réétiqueté.

**Conséquence à connaître.** Les **313 empreintes ont changé**, pas seulement les 104. Les shas cités dans les
entrées de ce journal, dans les comptes rendus de cartes et dans les rapports antérieurs au 2026-11-30 sont donc des
références mortes. Pour les traduire, la sauvegarde
`/home/lex/vikicad-backup-20261130-053638.bundle` contient l'ancienne histoire intacte.

**Pour l'autre clone (Vivi).** Un `git fetch` puis `git reset --hard origin/main` est obligatoire avant tout
nouveau commit ; dans le cas contraire, son prochain push réintroduit l'ancien historique et l'attribution fautive
avec lui. Son travail local non poussé, s'il en existe, doit être exporté en patch avant le reset.

---

## 2026-11-30 (nuit, 3) — INT : l'arbre joint du chantier PCB, inventorié et vérifié ✅

**Mandat.** Carte `t_19433652`. Le dispatcher a *claim* **quatre cartes du même profil à la même seconde**
(23:35:23 : E2 `t_3c40ab23`, E3 `t_950e8f51`, E4 `t_23169433`, E5 `t_24d19b60`) sur **le même checkout**
`/home/lex/projects/vikiCAD`, pendant qu'E6 `t_e940d551` démarrait à 00:04 et que B2 se terminait à 23:48. Les
`parents=[...]` qui devaient les sérialiser ont été posés **une minute après** le claim et n'ont rien empêché.
Cette carte devait rendre l'arbre cohérent, une branche à la fois, avec build + suite après chaque fusion.

**Constat : l'intégration était déjà faite — par les cartes elles-mêmes.** C'est le seul point qui a sauvé le
travail : chacune a tenu sa branche, poussé tôt, et fusionné dans `main` quand son build était vert. À 01:43,
`git fetch` puis inventaire : **les douze branches `bigb/pcb-*` et `bigb/refdiff-pcbb1` sont des ancêtres de
`main`** (`git rev-list --count main..origin/<branche>` = 0 pour chacune) et **aucune branche, locale ou
distante, ne porte de commit hors de `main`**. Re-fusionner aurait produit douze merges vides ou des conflits
artificiels : les branches fusionnées sont donc *archivées* (leur contenu est dans l'histoire de `main`, leur
tip est nommé ci-dessous), pas re-fusionnées.

| Branche | tip | entrée dans `main` |
|---|---|---|
| `bigb/pcb-canvas` (E1) | `416f5e3` | merge `3d5bf44` |
| `bigb/pcb-clearance-matrix` (M5b) | `817883d` | merge `7dea55a` |
| `bigb/pcb-gloss` | `4e9aeb5` | avance directe de `main` |
| `bigb/pcb-query` (M4) | `0d62662` | merge `fdc1d9a` |
| `bigb/pcb-rulesets` (M5a) | `8746306` | merge `34c7897` |
| `bigb/pcb-netclass-rules` (S6) | `a9423d7` | merge `4bb4285` |
| `bigb/pcb-silk-alignment` | `4057a39` | merge `01351ed` |
| `bigb/pcb-routing` (E3) | `fa229cd` | merge `9edeb10` (via `bigb/pcb-rules-ui`) |
| `bigb/pcb-rules-ui` (E4) | `19fe3dd` | merge `c06ec91` |
| `bigb/pcb-keymap` (E6) | `7e4b0f4` | merge `ff5ac2e` |
| `bigb/pcb-select-inspect` (E2) | `41bcc99` | avance directe de `main` (puis `13c5417`) |
| `bigb/refdiff-pcbb1` | `63166f2` | merge `e907fd3` |

`origin/main` = `13c5417` (E2), arbre propre, `HEAD` = `origin/main`.

**Preuves sur l'arbre joint** — c'est là que se joue la cohérence, pas dans l'ordre des merges :

- `cmake --build build/debug -j12` → 199 cibles, 1 min 05, rc=0 ;
- `xvfb-run -a env QT_QPA_PLATFORM=xcb ./build/debug/tests/vikicad-tests` → **665 cas · 661 verts · 4 sautés ·
  13 156 assertions · 0 échec** ; les 4 sautés sont les échantillons du vault absents de cette machine, pas
  des régressions ;
- `xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/gui-smoke.sh` (socket `vikicad-smoke-$$`, unité
  `vikicad-gui-$$`) → **ALL GREEN, 537 vérifications**, dont `link:` (E5) 25 lignes, `e2:` (E2) 49,
  `e4:` (E4) 34, `e6:`/`KEYS` (E6), `refdiff: 32/32` et `expdiff: 31/31` contre gerbv ;
- `build/release` **reconstruit** (le lanceur du bureau exécute release, pas debug) : `gui/vikicad`
  sha256 `4fc2476dfc22a998…` (7 744 104 o), `cli/vikicad-cli` `feba6e9970553b8e…`, et le binaire répond
  `{"ok":true,"occt":"7.9.2","occtSmoke":true,"version":"0.1.0"}`. Le release **sert les chiffres du
  chantier**, pas seulement `--version` : sur `S5M0PCBA1.PcbDoc`, `PCBRULES` → 37 règles / 15 classes /
  1 jeu appliqué, `PCBDRC` → 0 violation (largeur 400 objets, clearance 709 objets / 131 075 paires),
  `PCBINSPECT NET V_batt` → 8 pastilles + 13 objets cuivre, 21 objets sur le net — identiques aux preuves
  d'E4 et d'E2, mesurées en debug.

**Ce que le parallélisme a réellement coûté** (mesuré, pas supposé) :

1. **Un nom d'unité systemd partagé** : deux `gui-smoke.sh` simultanés arrêtaient la fenêtre de l'autre →
   **349 lignes FAIL fantômes `E_CONNECT`** ; un des runs d'E6 a rendu 31/417 pour cette raison et le même
   binaire a rendu 483/483 seul. Corrigé à la racine dans le harnais : unité `vikicad-gui-$$` et
   `VIKICAD_SOCKET=vikicad-smoke-$$`, et les cartes E2/E4/E6 l'ont chacune documenté de leur côté.
2. **`build/release` périmé** dans le checkout partagé : le lanceur du bureau a continué d'exécuter le
   binaire d'avant E3 pendant deux heures. Reconstruit ici.
3. **Deux workers dans les mêmes fichiers** (`render/HitTest.*`, remplissage des pads) : le défaut « un pad
   n'est pas cliquable en son milieu » a été trouvé **deux fois indépendamment** (`2b78dac` par E5, puis par
   E2) et réconcilié à la main dans `f41d3bc`. Aucune assertion affaiblie, mais deux fois le travail.
4. **Une résolution de merge bâclée a été *committée*** : `c3dd81c` (le merge `origin/main` d'E2) a laissé
   **deux blocs de marqueurs de conflit** dans `CHANGELOG.md` (lignes 5/23/50 et 114/117), dont un bloc aux
   deux côtés vides. La suite ne lit pas le CHANGELOG, donc rien ne l'a signalé : un `git grep` de l'arbre
   joint l'a trouvé. Corrigé ici en gardant **les deux intentions** (l'entrée E2 et l'entrée E6, l'ordre
   antéchronologique du fichier respecté) — c'est la résolution que la fusion aurait dû produire.

**Leçon d'ordonnancement, à appliquer pour le prochain chantier parallèle.**

1. **Un profil, une carte à la fois.** Chaîner **à la création** avec `parents=[...]` — un bloc
   `kanban_block(kind="dependency")` posé après le claim ne retient rien : le claim a déjà eu lieu.
2. **Une carte qui écrit du code a son worktree.** `git worktree add /home/lex/wt/<carte>` ; le checkout
   partagé `/home/lex/projects/vikiCAD` sert à l'intégration et au `build/release` du lanceur, pas aux
   cartes qui compilent. (`/home/lex/wt/e2` et `/home/lex/wt/pcb-keymap` en sont la trace.)
3. **Tout harnais GUI est instance-scopé** : unité systemd et socket nommés par PID, jamais
   `vikicad-gui`/`vikicad` en dur.
4. **`build/release` est reconstruit avant de fermer une carte GUI**, pas « au prochain rebuild ».
5. **La fusion appartient à la carte, en séquence** : `pull --ff-only`, `merge --no-ff`, build + suite,
   puis la suivante. C'est ce que les cartes ont fait ; l'incident n'a pas produit de corruption, il a produit
   du travail refait et deux heures de binaire périmé.

**Décision laissée à Lex (une seule).** Les douze branches fusionnées sont toujours sur `origin`. Les
**supprimer** (`git push origin --delete …`) allège l'inventaire de chaque session, mais touche des refs
partagées avec l'autre clone et rend le tip inaccessible par nom (le sha reste dans `main` et dans le tableau
ci-dessus). Je ne l'ai pas fait : aucune carte ne le nomme. Recommandation : supprimer les douze, une fois
`refdiff-pcbb1` et `pcb-select-inspect` confirmés par une session de l'autre clone.

**Livré.** `CHANGELOG.md` (les marqueurs de conflit retirés, les deux entrées conservées) et `docs/DEVLOG.md`
(cette entrée). Aucun code modifié : le code des cinq cartes est déjà dans `main` et l'arbre joint est vert.

---

## 2026-11-30 (nuit, 2) — E2 : sélection, inspection et filtre dans l'éditeur PCB ✅

**Mandat.** Carte `t_3c40ab23`, deuxième carte du chantier « éditeur PCB », après E1. Rendre la carte
**sélectionnable et inspectable** comme un outil CAM : clic sur un objet, sélection multiple, objet sous le
curseur nommé dans la barre d'état, dock Propriétés alimenté par le modèle S5, et le langage de requête M4
utilisé comme **filtre** dans l'interface — plus une règle de **priorité de sélection** documentée plutôt que
laissée au hasard du parcours.

**Le choix qui n'était pas laissé au hasard.** Un clic prend l'objet que le rendu peint **en dernier** :

1. **rang de couche décroissant** (drill/contour 95‑96, overlay 40, mask 35, paste 30, cuivre haut 20,
   cuivre bas 10) ;
2. **pastille d'abord** à rang égal (le terminal qu'on vise — règle mesurée par E5, « cliquer un pad pour
   allumer son net » : son centre était pris par une piste sans net) ;
3. **trait avant surface** à rang égal (une piste à 0,01 mm est une preuve plus précise que « quelque part
   dans ce plan de masse ») ;
4. **distance**, puis 5. **ordre de dessin**.

La règle vit une seule fois (`render/HitTest.h`) : canevas, `PCBPICK` et `query pick` ne peuvent pas diverger.
**La pile n'existe que sur une carte** : un schéma a lui aussi des couches rangées (fils au‑dessus des
symboles) et ranger par elles faisait gagner un fil à 1,3 mm contre la broche sous le curseur — sur tout
document sans tag `pcb.*`, les rangs sont forcés égaux et l'ordre retombe sur la distance. `pick()` garde son
contrat « au plus proche » (cibles de TRIM/ERASE) ; `pickTopmost()` est la règle du clic.

**Trois défauts trouvés en écrivant la preuve, corrigés à la racine.**

1. **Un pad n'était pas cliquable en son milieu** — trouvé deux fois, indépendamment : le commit `2b78dac`
   (E5, autre clone) et cette carte. Fusionnés en **une** règle : un pad, un fill, une région sont des
   surfaces pleines (test pair‑impair sur le contour fermé, y compris la polyligne fermée qui pose
   `closed=false` parce que sa fermeture est ajoutée explicitement).
2. **Un plan de masse avalait tous les clics de sa couche** : une fois les régions « pleines », le GND de
   S5M0PCBA1 (14 contours couvrant la carte) était à distance 0 partout. D'où le cran « trait avant
   surface » : mesuré au point de la piste 681, `region` (0,000 mm) → `track` (0,0098 mm).
3. **Un schéma n'est pas une pile** : cf. ci‑dessus ; mesuré sur S5M0PCBA1.SchDoc (fil « Fils » rang 20 à
   1,27 mm gagnant contre la broche à 0).

**Livré.**

- `core/pcb/Inspect.{h,cpp}` — inspection d'un objet (rôle, couche + numéro Altium + rang, net, composant,
  pastille, texte, bornes, tags bruts), d'un **net** (pastilles triées, compteurs cuivre, objets *sur* le net
  au sens d'`InNet`, et le nombre d'entités porteuses du tag — les anneaux de perçage et la soie en sont
  exclus) et d'un **composant** (empreinte, couche, origine, rotation, pastilles, nets). Une implémentation,
  trois lecteurs : barre d'état, dock Propriétés, commande.
- **La table des composants entre dans le document** : le `.PcbDoc` dit l'empreinte (`PATTERN`) dans
  `Components6` et **aucun tag d'entité ne la porte**. L'importeur écrit `pcb_components` (nouvelle méta du
  document, persistée dans le `.vkd`) ; un document plus ancien répond « inconnue » au lieu de deviner une
  empreinte à partir des pastilles. Vérifié : `PCBINSPECT COMPONENT C101` → `R_0603`, `PCB_Cu_Top`, 2 pads.
- `PCBPICK [ADD|TOGGLE] <point>` et `PCBINSPECT [SELECTED|OBJECT|NET|COMPONENT]` — le pendant headless exact
  du clic et du dock ; `PCBPICK` publie la **pile entière** (rang, distance, masqué/verrouillé par candidat),
  donc « pourquoi cet objet » est une sortie.
- **`QUERY FILTER <expr>`** — le geste Altium (F12) posé sur M4 **sans rien changer à M4** : `QUERY MASK`
  continue d'atténuer **le résultat** (contrat de `tests/test_query.cpp`, et la phrase d'`AGENT.md` qui
  disait « le reste » est corrigée), `FILTER` masque le **complément** et sélectionne les trouvés ;
  `QUERY UNMASK` rend le **même** digest de visibilité.
- **Interface** : barre d'état qui nomme et surligne l'objet sous le curseur (`pad 1 · PCB_Multi · net GND ·
  C101.1`) ; dock Propriétés avec `pcb rôle`, `pcb couche`, `pcb net`, `pcb pastille`, `pcb composant`, plus
  le cumul du net (`net membres`, `net pastilles`) et du composant (`composant empreinte`, `composant
  couche`, `composant pastilles`) ; entrée de filtre au‑dessus du canevas (Entrée = filtrer, Ctrl+Entrée =
  sélectionner, Échap/bouton = lever). `query ui` publie `selection`, `hover`, `filter`, `mask` (compte +
  digest), `focusWidget`, `windowActive`, et les rectangles de l'entrée et du bouton ; `query pick X Y
  [companion]` rend la pile du canevas en JSON.
- `docs/AGENT.md` §7f (grammaire, règle, conséquence pratique du zoom) ; le `query pick` d'E5 répond
  désormais avec la **règle du clic** et non « au plus proche ».

**Preuves (sorties brutes, base fusionnée `origin/main` = `ff5ac2e`, E4+E5+E6 dedans).**

- Suite complète : **665 cas · 661 verts · 4 sautés · 13 156 assertions · 0 échec** (baseline avant la
  carte : 621 · 612 · 9 · 11 998). Les 7 nouveaux cas (`tests/test_pcb_inspect.cpp`) couvrent inspection
  objet/net/composant, priorité (rang qui bat la distance, stabilité sous permutation de l'ordre de dessin),
  pad plein vs dessin, et le filtre avec son aller‑retour de digest.
- `gui-smoke.sh` sous Xvfb, socket **et unité** privés : **537 vérifications, 0 échec, 0 sauté**
  (`gui-smoke: ALL GREEN (537 checks)`, base `ff5ac2e`, E6 compris), **refdiff compris** : 32/32
  couches sous le seuil (dhash + delta d'encre) et 31/31 en `expdiff` — les 2 à 3 lignes hors seuil vues
  sur des runs antérieurs (`S5M0PCBB1.GBL`/`GTL`, défaut d'E1 suivi par `t_d8d506b1`) ne se reproduisent pas
  ici : elles étaient sensibles à la charge (plusieurs GUI concurrentes sur la même machine). Le bloc `pcb2:` (49 vérifications) : trois clics réels sur trois
  objets nommés de `S5M0PCBA1` — pad 99 (`V_batt`, `VREG_5V`), texte 2 (designator `C106`), piste 681
  (`NetPIC24F_15`, cliquée avec la famille `texts` masquée) —, survol nommé, dock (`pcb rôle`,
  `composant empreinte` = `SAMTEC_DW-03-08-T-S-225`), point de priorité (134.0934, 47.6043 : soie rang 40 à
  0,186 mm choisie devant une région de cuivre à 0,000 mm, réponse stable sur trois demandes), filtre tapé
  au clavier dans l'entrée (47 pads GND sélectionnés, 1472 objets atténués, digest `524508e4…` →
  `90aa9e8c…` puis **retour identique**), captures conservées dans `/home/lex/computer/captures/e2-pcb-select/` —
  `e2_board.png` (état initial), `e2_pad.png` (pad 99 sélectionné, dock Propriétés), `e2_priority.png`
  (point de priorité, soie sélectionnée), `e2_filter.png` (filtre appliqué : 47 pads GND en surbrillance,
  reste atténué), `e2_unmasked.png` (masque levé ; dhash **0** avec `e2_board.png`).
- La phase E5 (lien schéma↔PCB, carte déjà close) **reste verte** : son clic de pad se fait désormais avec
  les deux couches d'overlay éteintes et le point **choisi** (un pad dont le clic prend bien le pad), au lieu
  d'un point fixe qui, sous la nouvelle règle, tombait sur un arc de soie de 0,4 mm.

**Pièges notés pour la suite.**

- `xdotool` sous Xvfb **sans gestionnaire de fenêtres** : Qt ne devient jamais « actif », les raccourcis
  clavier ne partent pas et les frappes vont au champ qui a le focus. Le harnais active la fenêtre
  (`xdotool windowfocus`), **clique** l'entrée de filtre (dont `query ui` publie le rectangle) puis tape.
  Deux harnais sur la même machine se tuaient mutuellement l'unité `vikicad-gui` (249 puis 349 faux échecs,
  mesurés) : l'unité est maintenant `vikicad-gui-$$` (et `VIKICAD_SMOKE_UNIT` pour la forcer).
- Une barre d'outils ajoutée sans `addToolBarBreak()` se range à droite de la précédente : le champ de filtre
  s'est retrouvé à x=1506 dans une fenêtre de 1400 px, donc invisible et intypable.
- Une couche éteinte reste **cliquable** si on ne l'exclut pas explicitement du pick : corrigé (le contrat
  « ce qui n'est pas peint n'est pas cliquable » couvre maintenant couches et familles).

---
## 2026-11-30 (nuit) — E6 : le clavier de routage parle Altium, et une seule page le dit ✅

**Mandat.** Carte `t_e940d551` : « Éditeur PCB : raccourcis clavier alignés sur Altium 18
(routage), configurables et visibles au menu ». Demande de Lex : *« j'avais surtout au
routage l'habitude d'utiliser les raccourcis clavier Altium 18 qui fonctionnent en menu ; ma
mémoire musculaire va m'aider à reprendre la main. »* Trois autres cartes du même chantier
(E2, E4, E5) tournaient sur le checkout partagé : travail dans un **worktree privé**
(`/home/lex/wt/pcb-keymap`, branche `bigb/pcb-keymap`) depuis `origin/main` = `fa229cd` (E3).

**Ce qui manquait.** Le geste de routage existait (E3), les combinaisons non : `shortcuts.json`
ne savait que « touche → ligne de commande » (quatre lignes, aucune notion de portée, aucune
détection de collision, aucun affichage dans un menu), tout ce qui touchait au routage se tapait
en clair (`VIA 32`, `BACK`), et rien n'était aligné sur Altium.

**Livré.**

1. **`core/cmd/Keymap.{h,cpp}`** — la table, seule source des combinaisons. 32 lignes
   (21 liées, 11 écarts argumentés), chacune avec l'URL Altium dont elle vient et la
   combinaison exacte qu'Altium imprime. Semée au premier lancement dans
   `~/.config/VikiCAD/keymap.json` (ou `$VIKICAD_KEYMAP`), donc modifiable sans recompiler ;
   `KEYS` / `KEYS <action>` / `KEYS RELOAD` la lisent.
   **Une collision est un refus nommé** : deux actions sur une combinaison la perdent
   *toutes les deux* et l'erreur les cite (deux `QAction` sur une même touche font que Qt
   n'en déclenche aucune — le « Ctrl+Z mort » du début du projet).
2. **Le geste nourri par les touches.** `PCBROUTE` accepte désormais `NEXTLAYER` /
   `PREVLAYER` (montée/descente dans le cuivre **du document**, avec pose du via), `ANGLE`,
   `WIDTH` (mm, ou `MIN`/`PREF`/`MAX` — les trois sources de la règle `Width`), `PROPS`
   (propriétés sans quitter la route) et `HOTKEYS` (la liste lue dans le fichier, donc un
   rebind s'y voit). `SNAP` accepte `TOGGLE`. Le canevas ne connaît **aucune** combinaison :
   il demande à la table quelle action correspond à la touche qu'il vient de recevoir, et
   n'applique que la portée `route` pendant `PCBROUTE` — c'est ce qui laisse `L` à l'alias de
   `LINE` et la saisie intacte.
3. **Menu Route** construit depuis la table (combinaisons affichées, entrées de geste grisées
   hors route, sous-menu « Altium has them, vikiCAD does not » avec la raison en infobulle) et
   **menu contextuel clavier** (touche Menu / `Shift+F10`) : le clic droit reste « Entrée »,
   le geste que S3.3 et E3 testent.
4. **Instrumentation** : `query ui` renvoie `menus` (titre, texte, raccourci, activé),
   `prompt`, `commandBar` et `log`. Une preuve sur un menu ou sur « la touche est allée dans
   la barre » se **lit**, elle ne se capture pas.

**Le piège, et il valait la carte à lui seul.** La première version du normaliseur avalait le
tiret de `"Numpad-"` comme un séparateur : la ligne `pcb.route.layer.prev` sortait avec une
combinaison vide, et la lambda qui construisait la table **la jetait en silence**. Le test
« aucune ligne implémentée sans combinaison » ne l'a pas vu, précisément parce que la ligne
n'existait plus. Deux corrections de fond : le tiret seul *est* la touche, et **toute** ligne
est conservée — une ligne implémentée sans combinaison lisible s'affiche `UNREADABLE` dans
`KEYS` au lieu de disparaître. Trouvé par le harnais (la touche `-` arrivait dans la barre de
commande), pas par relecture.

Second piège, mesuré : sous X11 sans Verr. Num, `KP_Add` arrive comme un `+` ordinaire **sans**
`KeypadModifier`. Pendant un geste seulement, `+`, `-`, `*` sont donc acceptés comme leurs
jumeaux du pavé ; hors geste rien n'est volé.

**Preuves.**

- `tests/test_keymap.cpp`, 5 cas : chaque ligne livrée cite une URL `altium.com`, aucune
  combinaison réclamée deux fois, les orthographes d'Altium (`Spacebar`, `Esc`, `keypad +`,
  `num*`) sont lues, une collision est refusée en nommant les deux actions **et aucune ne
  garde la touche**, rebind/débind s'appliquent, action inconnue nommée, combinaison illisible
  nommée avec le texte fautif, touche de menu non volable, fichier semé propre.
- `tests/test_pcb_route.cpp`, 2 cas : `WIDTH`/`WIDTH NEXT`/`ANGLE`/`PROPS`/`HOTKEYS`/
  `NEXTLAYER` mesurés **sur le document** (largeur de l'entité, nombre de segments, alignement
  sur les axes, via 1-32, couche du segment), plus le refus nommé d'une carte à une seule
  couche de cuivre.
- `scripts/pcb-keymap-bench.sh` (Xvfb, socket privé, `xdotool`) : **35 vérifications vertes**,
  dont sept touches réellement enfoncées dans la fenêtre — `Shift+W` + `0,35` → piste de
  **0,3500 mm** lue dans l'entité ; `+` du pavé → **via 1-32** et segment suivant sur la
  couche 32 ; `Backspace` → le segment est retiré ; `-` du pavé → second via ; `Shift+Space`
  → le hop suivant fait **deux segments alignés sur les axes** ; `3` → source de largeur
  **0,1016 mm** (la valeur de la règle) ; `3` tapé **hors** geste → la barre de commande ;
  menu Route → `Shift+W` et `Backspace` affichés ; `KEYS` → `0 issue(s)` ; **un seul undo**
  ramène le digest à sa valeur d'avant.
- Suite complète sous Xvfb : **643 cas · 639 verts · 4 sautés · 12 790 assertions · 0 échec**
  (référence E3 : 636/632/4/12 451). Rien n'a été affaibli.

**Écarts assumés, écrits et non silencieux** (`docs/KEYMAP.md`, § « Écarts assumés ») : `2`
(via sans changement de couche — un via de vikiCAD *est* un changement de couche), `4` (tailles
de via : la règle résout un seul diamètre), `6` (vias aveugles : non modélisés), `Espace`
(sens de l'épaulement — `Espace` termine l'étape ici, contrat AutoCAD testé), `1` (look-ahead),
`Shift+R` (pas de push-and-shove), `Shift+D` (pas de suppression de boucles), `Ctrl+Shift+G`
(glossing = commande sur cuivre posé), `L` (lettre seule = alias de `LINE`, donc le panneau
Couches reste au menu View), `L` (retournement : pas de mode pose), `Espace` au schéma
(rotation = commande `ROTATE` ; l'édition en place de S3.3 et `Ctrl+Z` sont inchangés).

**Document de référence** : `docs/KEYMAP.md` (table complète, fichier, collisions, écarts,
sources datées, preuves). `KEYS` reste l'autorité ; le document le dit.

## 2026-11-30 (nuit) — E4 : les règles DRC s'éditent et s'inspectent à l'écran ✅

**Mandat.** Carte `t_23169433` (chantier « éditeur PCB »). Question de Lex, mot pour mot : « ni où
vérifier/éditer mes règles DRC ». Le modèle existait entièrement en commandes (`PCBRULES`, `RULESET`,
`PCBCLEARANCE`, `PCBCONSTRAINT`) et **rien** n'était visible : `grep pcbDesign gui/` rendait zéro.

**Ce qui manquait, mesuré avant d'écrire.** Trois choses, et la première est celle qui rendait les deux autres
inutiles : le modèle de design n'était **pas journalisé** (`setPcbDesign`, « choix v1 ») — aucune édition
n'aurait pu être annulée ; aucune commande n'éditait une **valeur** de règle ni un **membre de classe**
(`RULESET APPLY` et `PCBCLEARANCE SET` changeaient le modèle hors transaction) ; et aucune fonction du noyau
ne rendait la liste ordonnée des règles qui s'appliquent **avec leur origine**.

**Livré (quatre unités, même branche `bigb/pcb-rules-ui`).**

1. **Le modèle se journalise.** `Document::setPcbDesign` enregistre un `Change::Kind::Design` (le blob
   `pcb_design` avant/après) **quand une transaction est ouverte** ; l'importeur et le chargeur de fichier
   écrivent hors transaction et restent directs. Un geste = un undo, et la preuve est le **digest identique**,
   pas un contrôle ponctuel.
2. **Les gestes sont dans le noyau**, `core/pcb/RuleEdit.{h,cpp}` : `setRuleParam` (une valeur, retypée par
   `makeRuleParam` — `12mil` garde ses millimètres), `setRuleEnabled`, `setSetPriority`, `setSetApplied`,
   `add/removeClassMember`, `designHash`. Chaque refus est motivé et nomme ce qui existe : **un paramètre que
   la règle ne porte pas est refusé, jamais inventé** ; priorité < 1 refusée ; membre en double refusé.
   `PCBRULE SET|ENABLE|DISABLE|PRIORITY|INSPECT|DIGEST|LIST` et `PCBCLASS ADD|REMOVE|LIST` sont la face
   ligne de commande des mêmes fonctions (noms à espaces entre guillemets), et `RULESET APPLY|IMPORT` /
   `PCBCLEARANCE SET|DEFAULT|CLEAR` passent désormais en transaction.
3. **L'inspecteur ne décide de rien**, `core/pcb/EffectiveRules.{h,cpp}` : `effectiveRuleRows` liste chaque
   règle qui **revendique** un sujet, dans l'ordre de la résolution (rang M5c, puis priorité de règle, puis
   priorité de set, puis ordre de fichier), avec son **origine** (`pcb` règle d'un set nommé, `class` quand
   elle s'applique par `InNetClass(…)`, `schema` pour une directive), la **gagnante** nommée par
   `RuleLibrary::resolve` (M5a) et `resolveConstraint` (M5c), et un **conflit** rendu comme un conflit.
   `DesignRules::verdicts` donne un verdict par règle, et un test épingle `Match ≡ resolve().candidates` :
   la ligne et la résolution ne peuvent pas diverger. `PCBRULE INSPECT NET <net> [LAYER <n>]` imprime ces
   lignes **et** dépose le sujet dans le `CommandContext` — le même sujet que le panneau affiche, donc
   l'écran et la ligne de commande ne peuvent pas se contredire.
4. **Les deux panneaux.** `BoardSetupPanel` : cinq onglets — pile (ordre de peinture), classes de nets
   (famille, étiquette, **membres** avec ajout/retrait), rule sets (priorité **éditable en place** + règles du
   set sélectionné), matrice de clearance (**grille 4×4** par paires, édition en place, vide = aucune entrée),
   contraintes du schéma (en italique : c'est un autre document qui les dit) — et une ligne d'en-tête qui
   imprime les compteurs de `PCBRULES`. `RuleInspectorPanel` : lignes ordonnées, gagnante en gras avec
   `◀ wins`, conflit en encre rouge avec le mot CONFLICT et les deux origines. Tout geste passe par le
   `CommandProcessor` **unique** (mêmes messages, même undo) ; le sujet suit la sélection du canevas quand
   elle tient un objet porteur de `pcb.net`.
5. **IPC, pour que le harnais lise l'écran sans OCR** : `boardsetup state|tab N|capture PATH` et
   `ruleinspector state|capture`. `state` rend les chiffres **du panneau** (`rules`, `classes`, `sets`,
   `matrixEntries`, `designSha256`, la grille de matrice, les règles du set avec chaque paramètre brut et ses
   millimètres) ; `capture` prend **le panneau** (pas le canevas) et lui donne la place qu'un lecteur demande,
   parce qu'une session Xvfb nue pose les docks en 284×246 (mesuré).

**Preuves** (binaire **release**, le lanceur du bureau ; socket privé ; Xvfb ;
`xvfb-run -a env QT_QPA_PLATFORM=xcb`). Captures dans `/home/lex/computer/captures/e4-pcb-rules/` :
`board-setup-stack.png`, `board-setup-classes.png` (15 classes, la classe `S5M0PCBA1` sélectionnée, **82
membres** listés), `board-setup-rules.png` (le set `altium-import`, priorité 1, *applied*, **37 règles**),
`board-setup-matrix.png` (la grille pad/track/via/fill des deux côtés, `pad×track = 0.200`), `board-setup-schema.png`
(la directive `WIDTH NET V_batt >= 5.00 mm`, en italique, entité 1520), `rules-inspector-net.png`,
`rules-inspector-conflict.png`. Les sorties brutes sont à côté, dans `logs/`.

1. **Compteurs de l'écran = `PCBRULES`**, même document :
   `panel : 37 rule(s) in force · 15 class(es) · 1 rule set(s) · 0 clearance entr(ies) · 0 schematic
   directive(s) · design sha256 7c0422d9332fca64` et, headless sur le même fichier,
   `PCBRULES: classes 15:`, `PCBRULES: rule sets 1 (1 applied):`, `PCBRULES: rules in force 37 in 32 kind(s):`.
2. **Le gagnant, deux fois.** Inspecteur sur le net `V_batt` (le premier net porteur du dessin) :
   `Clearance — 1 row(s), 1 in force` → `[pcb] pcb rule 'Clearance' in set 'altium-import' (set priority 1,
   rule priority 1) · scope All · rank 0 · 0.1016 mm · WINNER` ; idem `Width`. Le panneau rend
   `winners ['Clearance:Clearance:altium-import', 'Width:Width:altium-import']` et `PCBRULES NET V_batt`
   répond `Clearance: rule 'Clearance' priority 1 of set 'altium-import' (priority 1)` et
   `Width: rule 'Width' priority 1 of set 'altium-import' (priority 1)` — **mêmes gagnantes**.
3. **Conflit nommé, pas noyé.** `SCHCONSTRAINT ADD WIDTH NET V_batt 5.00` fait apparaître **deux** lignes
   Width : `[schema] schematic directive on net V_batt (entity 1520) · rank 3 · 5.0000 mm · … · WINNER ·
   CONFLICT` et `[pcb] pcb rule 'Width' … · rank 0 · 0.1016 mm · … · CONFLICT`, avec la raison
   (« la directive est plus spécifique (net) que la règle (board-wide) ») — un net (rang 3) bat une règle
   board-wide (rang 0), et les deux origines restent visibles.
4. **Éditer puis UN undo.** `PCBRULE SET "altium-import" "Width" MINLIMIT 5mm` :
   `design sha256 7c0422d9332fca64 → 7a41353efef8670d`, et `PCBDRC` passe de `0 violation(s)` (`narrowest
   track 0.2000 mm`) à **400 violation(s)** — toutes les pistes de la carte sont plus étroites que 5 mm. Un
   `UNDO` (`undid PCBRULE SET`) et les deux reviennent : digest
   `7c0422d9332fca64f882614578a594d4838859368fe1c9385449fd78dbc52c06` et `0 violation(s)`. Même contrat pour
   la matrice (`PCBCLEARANCE SET pad/track 0.20` → `undid PCBCLEARANCE SET` → digest initial).
5. **`gui-smoke.sh` : ALL GREEN, 483 vérifications sur 483** (base fusionnée complète), dont un bloc `e4:` de
   **34 vérifications**. Il
   vérifie, dans cet ordre : compteurs écran == `PCBRULES` (calculés des deux côtés, jamais écrits en dur),
   captures des onglets, largeur de capture ≥ 800 px, inspecteur ≥ 2 lignes, **le gagnant de l'inspecteur
   cherché dans la sortie de `PCBRULES NET`**, le conflit (deux origines, gagnant schéma), la cellule de
   matrice `0.200`, le digest après `UNDO`, l'édition de `Width` → DRC en échec → `UNDO` → DRC d'avant.
   Sur la branche seule le `refdiff` échouait encore sur `S5M0PCBB1.GBL`/`GTL` (le défaut d'E1, carte
   `t_d8d506b1`) : 450 PASS / 1 FAIL sur 451. La fusion d'`origin/main` apporte le correctif de B2 (comparaison
   d'encre sur une grille commune, 32/32 couches) **et** les blocs E3/E5, et le harnais passe alors à
   **483/483, zéro échec**.

**Suite complète, sur la base fusionnée** (`origin/main` 0343171 — E3 et E5 compris — + E4) :
**651 cas · 647 verts · 4 sautés · 12 714 assertions · 0 échec**. Les 7 cas neufs portent 153 assertions ;
aucune assertion existante n'est affaiblie. Sur la branche seule, avant fusion, la même suite donnait
628 · 624 · 4 · 12 427 (base E1). Le seul contrat **mis à jour** est `ui: right docks tabified`, qui liste maintenant les cinq
onglets du dock de droite (`Assembly,Board Setup,Effective rules,Layers,Properties`) : c'est la réalité
nouvelle, pas un relâchement.

**Pièges consignés.**
- **`setPcbDesign` hors transaction est un piège silencieux** : journaliser *toujours* aurait transformé
  l'import en étape d'undo (et fait échouer un `TransactionScope` non ouvert) ; ne journaliser *jamais* rendait
  la preuve 3 impossible. La règle est « journalisé **si** une transaction est ouverte », et un `assert` de
  non-imbrication existe déjà.
- **Un `QTableWidgetItem` d'en-tête vertical posé avant sa ligne est jeté** : la matrice affichait
  `1/2/3/4` au lieu de `pad/track/via/fill` (mesuré sur la première capture). Les étiquettes se posent dans
  `refreshMatrix`, après `setRowCount`.
- **Le thème est sombre** : une encre `QColor(30,30,30)` « lisible » sur fond clair rend des lignes vides à
  l'écran (mesuré : tableau de l'inspecteur vide alors que les données étaient là). Les origines se teintent
  à partir de `palette().color(QPalette::Text)`, et un conflit se marque par une **encre rouge** + le mot
  CONFLICT, pas par un fond clair.
- **Élargir un dock déplace tous les dhash de `refdiff`** : passer la zone de docks de 505 à 560 px a fait
  échouer une couche Gerber de plus (`PCBA1.GBL 172 > 170`) et empiré les deux connues (`PCBB1.GBL 219 → 266`).
  Les panneaux E4 n'imposent donc **aucune** largeur minimale ; c'est `capture` qui demande sa place. À
  reproduire avant de conclure d'un dhash qui bouge.
- **Deux `gui-smoke.sh` simultanés se tuaient mutuellement** : le nom d'unité systemd était fixe
  (`vikicad-gui`) alors que la socket, elle, était déjà propre à l'instance. Mesuré : un run à **158 FAIL**,
  tous « no running VikiCAD GUI », parce que l'autre harnais (worker E2, worktree `wt/e2`) faisait
  `systemctl --user stop vikicad-gui` au milieu du mien. L'unité est maintenant
  `${VIKICAD_SMOKE_UNIT:-vikicad-gui-$$}` (et `vikicad-refdiff-gui-$$` dans `gerber-ref-diff.sh`). Un harnais
  qui tue une unité partagée est un harnais qui ment sur ce qu'il a mesuré.
- **Deux workers du même profil tournaient sur `/home/lex/projects/vikiCAD`** (E2, E3, E5, B2 en plus de moi) :
  travail dans un worktree privé (`/home/lex/wt/pcb-rules-ui`, branche `bigb/pcb-rules-ui`), fusion depuis un
  checkout détaché — l'arbre partagé n'a jamais été touché.

**Non fait, et nommé.** Les entrées de matrice **restreintes à une couche** ne s'éditent pas dans la grille
(la cellule affiche `layer` et renvoie à `PCBCLEARANCE … LAYER`) ; on ne peut pas **ajouter** un paramètre à
une règle (seulement modifier une valeur existante) ; aucun `.PcbDoc` n'est écrit — le modèle vit dans le
`.vkd` ; et le sous-ensemble de portée reste celui de S6.

## 2026-11-30 (nuit) — E5 : le lien schéma↔PCB se voit, et il se mesure ✅

**Mandat.** Carte `t_24d19b60`. Question de Lex, mot pour mot : « je ne vois pas comment je peux faire le
lien entre le schéma et le PCB ». M3 avait le moteur (`core/pcb/CrossSelect` : sélection ordonnée, digest,
`SELECTPCB`/`SELECTSCH`/`REPOSITION`) et ne le montrait nulle part : aucun panneau, aucune vue compagne,
aucun état de lien dans la GUI.

**Livré.** Le canevas central est un `QSplitter` : le document édité à gauche, l'autre côté **à côté** à
droite, dans une seconde `CanvasWidget` **en lecture seule** sur un second `Document` (pas de second
`CommandProcessor`, pas de seconde fenêtre). Un seul entonnoir — `MainWindow::applyCrossSelection(refs)` —
alimenté par le clic des deux côtés comme par les commandes ; la correspondance reste en core, l'interface
copie.

1. **Sélection croisée bidirectionnelle.** Cliquer une broche/un désignateur dans la feuille surligne
   l'empreinte entière dans la carte (pads + soie), et réciproquement. La règle du geste est en core
   (`pcb::linkPick`) : pin/légende → **composant**, pad/piste/via/fill/région/fil/étiquette/port → **net**.
2. **Surbrillance de net des deux côtés**, nom affiché dans **les deux légendes**, chiffres identiques à
   `NETLIST PCB` par construction (`netOnBoard` réutilise `buildConnectivity`).
3. **Navigation croisée** aller-retour : `XGOTO <ref>` cadre les deux vues sur le composant ; le double-clic
   sur un objet de la carte va au symbole, et l'inverse depuis la feuille.
4. **Diagnostic visible** : les désignateurs présents d'un côté et pas de l'autre sont peints en orange dans
   la légende de chaque vue, avec la graphie adverse quand ce n'est qu'un tiret contre un souligné.
5. **Ce que l'IPC ajoute** : `companion <fichier>` / `companion -`, `pick2d X Y [companion|shift|double]`
   (le geste, pas l'état interne), `query pick X Y`, `screenshot … window` (fenêtre entière, légendes
   comprises) et `query ui` → `link{…}` avec **les deux digests** (celui que chaque vue calcule sur ses
   propres entités), le net, l'écart nommé et les caméras des deux vues.

**Preuves, sur le binaire release (celui du lanceur), socket privé, `xvfb-run -a env QT_QPA_PLATFORM=xcb`.**

| preuve | mesure |
|---|---|
| 3 symboles cliqués dans la feuille | refs `C1 C2 C3` · digest carte **2c9ffc22ff7a…9fc2** = digest feuille **2c9ffc22ff7a…9fc2** · 12 entités carte, 15 feuille |
| net `GND` allumé des deux côtés | carte **110** = `pads=47 copper=63` de `NETLIST PCB` · feuille **52** (42 broches + 10 fils) |
| clic sur le pad C1 | net `V_batt`, **21** = `pads=8 copper=13` · feuille **11** |
| navigation `XGOTO C1` | carte (136.438,33.056) → (141.532,41.329) · feuille (190.500,120.033) → (220.997,46.990) |
| retour par geste (double-clic sur le pad C1) | carte recentrée sur (141.532,41.329) |
| écart nommé | 43 désignateurs feuille / 48 carte, **42 appariés**, feuille-seule `VREG-5V`, carte-seule `C105 C106 R103 R104 U-A2-Accel VREG_5V`, paire `VREG-5V (sheet) = VREG_5V (board)` |

Captures (fenêtre entière, deux vues + légendes) : `/home/lex/computer/captures/e5-sch-pcb-link/`
`e5-1-three-symbols.png`, `e5-2-net-gnd.png`, `e5-3-goto-C1.png`, `e5-3b-back-from-pad.png`.

`gui-smoke.sh`, sur l'arbre fusionné avec `origin/main` : **ALL GREEN, 449 vérifications** (rc=0) — dont
les 32 `link:`. (Le run d'avant fusion laissait un FAIL, le `refdiff` GBL/GTL que E1 avait nommé ; B2 a
corrigé l'instrument entre-temps : il mesure désormais son propre anticrénelage, et la couche passe.)
Suite complète sur l'arbre fusionné : **644 cas · 640 verts · 4 sautés · 12 561 assertions · 0 échec**
(avant E5 : 621/617/4/12 274 ; les +5 cas et +102 assertions d'E5 incluent les 8 assertions que les
4 commandes neuves ajoutent à la table d'alias). Aucune assertion affaiblie.

**Pièges consignés.**
- **`hittest::pick` ne mesurait que le contour.** Cliquer au centre d'un pad de 1,5 mm ne sélectionnait
  rien (tolérance 6 px = 0,69 mm au zoom d'ajustement), et là où un pad était atteint, un tracé **sans net**
  passant dessous gagnait l'égalité — mesuré sur `S5M0PCBA1`, pad `V_batt` de C1 : `pick` rendait un
  `track` sans net, donc « cliquer le pad pour allumer son net » n'allumait rien. Corrigé en core :
  l'intérieur d'un cuivre fermé (pad/fill/région) vaut distance 0, et un pad gagne toute égalité. Les
  cercles et rectangles de CAO restent piqués par leur contour (`PolylineEntity` émet `closed=false` et
  **ajoute** le segment de fermeture : la boucle se reconnaît à `premier == dernier`).
- **Un `QLabel` au-dessus du canevas ne survit pas à une capture de canevas.** Toute la légende est donc
  **peinte** dans le canevas (côté, fichier, sélection, net, écart, texte ellipsé) : elle voyage avec
  l'image.
- **Deux runs de harnais se tuaient.** `gui-smoke.sh` et `gerber-ref-diff.sh` partageaient l'unité systemd
  `vikicad-gui` ; quatre cartes de mon profil tournaient en parallèle (wt/e2, wt/pcb-rules-ui, vikiCAD-e3,
  la mienne) et l'arrêt de l'unité par l'un tuait la GUI de l'autre : **349 faux FAIL, tous `E_CONNECT`**,
  mesurés au premier run. Une unité par exécution (`vikicad-gui-$$`, exportée par le harnais à son
  sous-script) est désormais la règle.
- **Un prédicat de schéma ne tourne pas sur la carte ouverte** (`IsPin is a schematic predicate…`) : les
  coordonnées de clic côté feuille se lisent avec le CLI headless sur le fichier, pas par `exec` sur la
  carte.

---


## 2026-11-29 (nuit, 4) — E3 : tracer et éditer le cuivre, la largeur demandée aux règles ✅

**Mandat.** Carte `t_950e8f51`, troisième du chantier « éditeur PCB » : « tracer et éditer pistes et vias,
largeur issue des règles, DRC en garde-fou ». E2 (sélection/inspection) tournait en parallèle sur le même
checkout : le travail a été fait dans un **worktree privé** (`/home/lex/projects/vikiCAD-e3`, branche
`bigb/pcb-routing`), et il ne dépend d'aucune ligne de E2 — le geste de routage ne touche ni la sélection ni
l'inspection.

**Ce qui manquait.** Le modèle PCB savait mesurer (`PCBDRC`, M5b/M5c), glosser (M7), afficher et filtrer (E1).
Il ne savait pas **poser** de cuivre : aucune commande ne créait une piste ou un via, la largeur d'une piste
n'existait qu'en lecture, et rien n'empêchait un tracé de passer à travers le net voisin.

**Livré (trois commits, `739e99a` + `0fe4b5c` + le présent).**

1. **`core/pcb/Route.{h,cpp}`** — le geste, en fonctions pures du document et du modèle de règles. **Aucun
   nombre n'est écrit en dur** : les trois qui pilotent une piste sont **demandés**, par net *et par couche*,
   par la même chaîne que `PCBDRC` (portée de règle → priorité du jeu appliqué → paramètre → matrice de
   clearance) :
   - **largeur** : `PREFEREDWIDTH` de la règle `Width` (l'orthographe d'Altium, un seul R ; `MIDLAYERn_PREFWIDTH`
     pour le cuivre interne ; `MINLIMIT` — nommé comme tel — sur une carte qui ne déclare aucune largeur
     préférée). Le rapport dit **quel** paramètre a répondu, donc « la dernière largeur utilisée » ne peut pas
     se faire passer pour une règle ; et une directive de largeur venue du **schéma** (M5c), si elle est plus
     stricte, élargit la piste et le rapport cite son origine ;
   - **angle** : `CORNERSTYLE` de la règle `RoutingCorners` (`45-Degree` sur les deux cartes S5M0) ;
   - **via** : `WIDTH`/`HOLEWIDTH` de la règle `RoutingVias`, recoupés avec les bornes `MINLIMIT`/`MAXLIMIT` de
     `HoleSize` ; sans règle de via, **aucun via n'est inventé** et le changement de couche est refusé.
2. **Mesuré AVANT d'écrire.** Chaque segment candidat passe par `pcb::probeSegment` (la même chaîne, la même
   distance, la même tolérance que le DRC) ; un segment qui violerait la clearance est **refusé avec ses
   chiffres** (distance, gap requis, net trop proche) et **rien n'est muté** — le digest ne bouge pas.
   `FORCE` l'écrit quand même et le rapport dit que la violation appartient désormais au DRC : c'est ce qui
   rend le garde-fou **prouvable** au lieu d'affirmé.
3. **Commandes** : `PCBROUTE [NET <net>] [LAYER <n>] [ANGLE 45|90] [WIDTH <mm>] [FORCE] [VIA <layer>] <x,y>…`
   (avec des points = tracé d'un coup, sans point = **le geste** : un point de départ, un point par clic,
   Entrée ou double-clic pour finir, Échap pour abandonner, `VIA <layer>` pour changer de couche avec pose du
   via, `BACK` pour retirer le dernier segment) ; `PCBTRACKDEL [NET <name>] [<id>…]` (un segment, ou tout le
   net — les pads ne sont jamais supprimés) ; `PCBTRACKMOVE <from> <to>` (déplace une **extrémité** et entraîne
   les segments du même net et de la même couche qui s'y terminent : la piste **se plie** au lieu de se
   déchirer). Le **net est adopté** du cuivre sous le premier point quand l'appelant ne le nomme pas : cliquer
   un pad, c'est nommer son net.
4. **Une transaction par geste** : le tracé entier (n segments + vias) vit dans un seul `TransactionScope`, donc
   **un seul undo** le reprend — prouvé au digest *et* aux pixels.
5. **Le signal avant validation, visible** : le canevas dessine le segment en cours **à la largeur qu'il aura**
   (le canevas convertit une largeur monde en pixels), et en **magenta** `0xFF00FF` — couleur qu'aucune couche
   de la palette CAM n'utilise — dès que la sonde sait qu'il serait refusé. Deux changements de canevas
   l'accompagnent : un **double-clic termine** une commande qui demande un point, et un **clic répond à un
   prompt d'options** par son défaut (même règle que le prompt mot-clé), pour que « PCBROUTE puis clic sur le
   pad » démarre le tracé.
6. **`SNAP ON|OFF`**, à côté de `GRID` et pour la même raison : le snap est de l'état de **vue**, et une mesure
   de geste géométrique doit pouvoir dire « clique le centre du pad, exactement » (avec le snap actif, un clic
   à 0,3 mm du milieu d'un bord de pad est déplacé dessus : on mesurerait le snap, pas le geste).
7. **La table des couches Altium déménage** dans `core/pcb/LayerTable.h` : le lecteur la partage désormais avec
   le routeur, qui doit poser une piste neuve sur la couche que l'utilisateur a nommée (une seule source de
   vérité au lieu de deux).

**Preuves brutes.**

*Headless, sur `S5M0PCBA1` (`NetD10_1`, D10.1 ↔ R114.1), une seule invocation :*

```
PCBTRACKDEL NET NetD10_1                     → 2 copper object(s) deleted
PCBROUTE NET NetD10_1 LAYER 1 137.795,56.2 137.795,54.0 137.3,52.15
  width 0.2000 mm from PREFEREDWIDTH · rule 'Width' [altium-import]
  angle 45° (rule 'RoutingCorners' CORNERSTYLE = 45-Degree)
  written 3 segment(s), 1 corner(s), 0 via(s) · 4.255 mm
  ends start pad D10.1 (NetD10_1) · end pad R114.1 (NetD10_1)
  closest 0.5184 mm to net NetD10_2
PCBDRC   → width 401 objets (398 + 3), 0 violation ; clearance 131 556 paires, 0 violation
```
Avec `VIA 32` : `4 segments, 1 via — « via 0.7000 mm (drill 0.3000 mm) joining layers 1-32 »`.
Avec `WIDTH 0.05` : refusé avant tout cuivre — « 0.0500 mm is narrower than the rule allows (0.1016 mm) ».
Changer la règle change la largeur : un jeu `tight` en priorité 1 disant `PREFEREDWIDTH 0.4mm` fait poser
0,4000 mm sur le même net (cas de test dédié).

*Le geste, par de VRAIS clics X11* (`scripts/pcb-route-bench.sh`, socket privé, xdotool sous Xvfb, **24/24 vert
en debug et en release**) : `SNAP OFF`, huit crans de molette à **37,532 px/mm**, puis trois clics et un
double-clic dans la fenêtre →
`NET NetD10_1 pads=2 copper=3 (t3 a0 v0)` · `PCBDRC` **0 violation**, 401 objets de largeur · la piste posée
change **1249 pixels** de canevas, **un seul UNDO rend la capture identique (0 pixel changé)** et le digest
égal à sa valeur d'avant le tracé (`9607607f…`) · un segment en cours pointé à travers le pad du net voisin est
peint en magenta (**239 pixels** magenta comptés dans la capture) et **Échap laisse le digest intact**.
Captures dans `/home/lex/computer/captures/e3-pcb-routing/` : `e3-01-avant.png`, `e3-02-pendant.png` (bande de
routage), `e3-03-apres.png` (la piste), `e3-04-undo.png` (identique à 01), `e3-05-refus-magenta.png`. Les
captures debug et release sont **bit-identiques** (md5 `607ec861…` pour `e3-03`), et la release a été
reconstruite dans le worktree E3 (`build/release/gui/vikicad`, 23h59) **et c'est avec elle que les 24
vérifications ont tourné**.

**Réserve nommée, et elle compte.** Le lanceur du bureau exécute
`/home/lex/projects/vikiCAD/build/release/gui/vikicad` — la release du **checkout partagé**, qui est en ce
moment sur une AUTRE branche (`bigb/sch-pcb-link`, E5 en cours, arbre non commité) : ce binaire ne contient donc
pas encore E3. Le reconstruire là-bas maintenant compilerait le travail non fusionné de E5, ou déposerait un
binaire E3 que ninja croirait à jour pour leurs sources (le pire des deux : Lex lancerait un binaire qui n'est
ni le leur ni le mien). Il n'a donc pas été touché : il prendra E3 à la première reconstruction depuis `main`,
que `main` contient déjà (`7e3e3dc`, vérifié sur `origin/main`). Cinq workers sur un seul checkout, c'est la
cause ; c'est aussi la raison du worktree privé de cette carte.

*Suite* : **636 cas · 632 verts · 4 sautés · 12 451 assertions · 0 échec** (avant : 621/617/4/12 274 ; les 15 cas
neufs de `tests/test_pcb_route.cpp` en ajoutent 169, le reste vient du test du tableau d'alias, qui compte les
commandes déclarées — `PCBROUTE`, `PCBTRACKDEL`, `PCBTRACKMOVE`, `SNAP`). Aucune assertion existante affaiblie.

*`gui-smoke.sh`* : **417 vérifications, TOUT VERT**, sous Xvfb et socket privé. Avant la fusion de `origin/main`,
deux lignes `refdiff` étaient rouges sur `S5M0PCBB1.GBL`/`.GTL` (dhash 219/228) — celles et les mêmes qu'a
laissées E1, carte B2 `t_d8d506b1` ; **B2 ayant été fusionnée entre-temps** (l'instrument mesurait son propre
anticrénelage), ces deux lignes sont vertes et le harnais est complet : c'est la mesure d'après fusion qui est
citée ici.

**Pièges consignés.**
- **`connect exec "PCBROUTE"` ne démarre pas un geste** : l'IPC passe la ligne en mode strict, les Finishes
  implicites referment la commande. Un geste se démarre donc **au clavier dans la fenêtre** (c'est ce que fait
  le harnais, et c'est plus honnête : l'IPC ne dessine pas).
- **Un clic ne fournit pas de point à un prompt Text** : la commande à options restait muette au premier clic.
  Corrigé (clic = défaut du prompt), et c'est ce qui rend « PCBROUTE puis clic sur le pad » vrai.
- **Une règle Width en deux objets de même nom** (`MINLIMIT` dans l'un, `PREFEREDWIDTH` dans l'autre) fait
  répondre le premier du fichier : le fixture de test a dû être écrit en **une** règle portant les deux
  paramètres. Le modèle ne fusionne pas deux règles homonymes, et c'est voulu.
- **Le garde-fou « transaction ouverte » du module est réel** : trois des premiers cas de test échouaient
  parce qu'ils appelaient `traceRoute` hors transaction — le module refusait d'écrire, ce qui est exactement
  le comportement demandé.
---

## 2026-11-29 (nuit, 3) — B2 : refdiff PCBB1 GBL/GTL — l'instrument mesurait son propre anticrénelage ✅

**Mandat.** Carte `t_d8d506b1`, fille de E1. `scripts/gerber-ref-diff.sh` échouait sur **2 des 32 couches** des
kits S5M0 (`S5M0PCBB1.GBL` dhash=205 ink=5 %, `.GTL` dhash=223 ink=2 %), défaut reproduit sur un worktree propre
d'`origin/main`. Trois pistes étaient ouvertes : trous de zone (`fill`/`region`/`region_hole`), polarité claire
(LPC), pastilles flashées vs tracées.

**Ce que la mesure a écarté avant de conclure.**

- **Trous de région.** Les 532 régions des quatre fichiers de cuivre (112 + 132 + 114 + 174) ont **un seul
  contour réel** : le second `D02` est un terminateur nu (`D02*`), pas un contour imbriqué. L'absence de
  soustraction de trous dans `HatchEntity` (`// v1: rings filled individually`) n'est donc **pas exercée** par
  ces kits et ne peut pas être la cause.
- **Polarité.** Un seul `%LPC*%` dans le GBL, un `%LPD*%` : rien qui pèse 2 à 5 % d'encre.
- **Différence spatiale.** XOR des deux masques, recalé à la même échelle : **92,4 % des pixels divergents sont
  à ±1 px d'un bord** de la référence, 99,5 % à ±2 px ; 0,4 % de pixels « référence seule » contre 6,7 % de
  « vikiCAD seule ». Aucune forme manquante, ajoutée ni remplie — le désaccord est un **halo de bord**.

**La cause, nommée : deux biais de l'instrument, pas du rendu.**

1. Le masque VikiCAD déclarait encre **tout** pixel à plus de 30/765 du fond : un pixel couvert à 12 % par
   l'anticrénelage comptait pour 100 %, épaississant chaque bord vikiCAD d'environ 1 px.
2. Les deux rasters n'ont pas la même nature : gerbv exporte à **400 dpi** (0,064 mm/px, bords durs) ; la capture
   est le canevas au zoom d'ajustement (≈150 dpi, anticrénelé). Agrandir le rendu grossier dans le cadre fin puis
   le binariser convertit sa rampe d'anticrénelage de 1-2 px en encre pleine.

**Livré — `scripts/gerber-ref-diff.sh`, seuils inchangés (170 bits / 3 %).** `ink_cmp` compare désormais des
**cartes de couverture sur une grille commune** : la référence reste un masque 0/255 à son dpi natif, puis est
moyennée en surface (filtre BOX) vers la grille de la capture ; la capture devient une couverture par pixel
(projection de la couleur sur l'axe fond→encre, bornée à [0,1]), donc un pixel à moitié couvert pèse une moitié.
La grille commune est la plus grossière des deux — on ne fabrique jamais de l'encre avec la rampe d'un rendu
grossier. En-tête du script réécrit avec les mesures et la justification.

| couche | ancien instrument | nouveau |
|---|---|---|
| `S5M0PCBB1.GBL` | dhash **219** · encre 84,5 % / 89,2 % (Δ 4,8) → FAIL | dhash **100** · 82,0 % / 81,8 % (Δ 0,3) → PASS |
| `S5M0PCBB1.GTL` | dhash **228** · Δ 1,7 → FAIL | dhash **51** · Δ 0,2 → PASS |

**Preuves.**

- Harnais complet, worktree `bigb/refdiff-pcbb1` sur `3d5bf44`, build neuf :
  `xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/gerber-ref-diff.sh` → **ALL GREEN (32 layers)**, 32 PASS.
  Pire dhash **147** (`PCBB1.TXT`, disques de perçage à la limite de résolution de la capture), puis 100
  (GBL), 83 (GM15) ; médiane ≈ 24 ; ink-delta 0-2 points.
- Suite complète : `xvfb-run -a env QT_QPA_PLATFORM=xcb ./build/debug/tests/vikicad-tests` →
  **621 cas · 617 verts · 4 sautés · 12 274 assertions · 0 échec** (identique à la baseline d'E1 ; sans
  `xvfb`, 9 cas sautent au lieu de 4 — c'est un besoin d'affichage, pas une régression).
- **Sensibilité de l'instrument, mesurée sur captures mutées** (le garde-fou contre un instrument devenu
  aveugle) : un trou de zone rempli (60×40 px) et une perte de cuivre de **3,76 %** sortent en **FAIL** ; un patch
  de 0,55 % et une translation de 2 px passent — c'est la sensibilité de conception (3 % / 170 bits), identique
  avant et après. Le harnais n'a pas été affaibli : il a cessé de compter son propre anticrénelage.

**Limite latente consignée, non corrigée (hors périmètre de la carte).** `HatchEntity` peint chaque anneau plein
sans soustraction de trous : un Gerber dont une région `G36/G37` porterait des contours **imbriqués** serait
sur-encré, et gerbv verrait le trou. Les kits S5M0 n'en contiennent aucun (mesuré ci-dessus) : c'est la seule
famille de défaut que ces 32 couches ne peuvent pas révéler.

---
---


## 2026-11-29 (nuit, 2) — E1 : le PCB s'ouvre enfin comme un PCB ✅

**Mandat.** Carte `t_4a7949f3` (socle du chantier « éditeur PCB »). Déclencheur, mot pour mot : « je ne vois pas
comment je peux faire le lien entre le schéma et le PCB ? ni où vérifier/éditer mes règles DRC. » Les réponses
sont E4/E5 ; cette carte rend d'abord la carte **visible et navigable** — sans inventer un second moteur de
rendu : `.PcbDoc` s'ouvre dans le canevas 2D existant, qui consomme le modèle de S5 (`pcb.*`), pas le fichier.

**Ce qui manquait, mesuré avant d'écrire.** Le canevas affichait déjà les objets, mais : `PCB_Overlay_Top` et
`PCB_Overlay_Bottom` avaient la **même couleur** (`#c0c000`), les cinq couches `Mech*` un seul gris partagé, le
rang de peinture ne formait pas une pile (drills sous le cuivre, rang 5), la couche vide « 0 » du constructeur
restait **courante** (tout objet neuf atterrissait dessus), le panneau des couches triait par **nom**, était en
sélection simple, n'avait aucun commutateur de type d'objet, la grille était figée à 10 mm, et rien ne mesurait
le coût d'un rendu.

**Livré (deux commits, `bff4f88` + `538950e`, fusionnés).**

1. **La liste des couches EST la pile.** `layerInfo()` prend la palette CAM de `doc/GerberRole.h` : Cu_Top rouge
   (rang 20), Cu_Bottom bleu (10), Overlay_Top jaune soie (40), Overlay_Bottom or sombre (11, teinte distincte),
   masque vert, drills gris au-dessus (95/96), cuivre interne entre 14 et 19 avec huit teintes distinctes, faces
   mécaniques huit gris-teintes. Toute la face inférieure peint **sous** toute la face supérieure. L'import
   rend `PCB_Cu_Top` courante puis supprime la couche « 0 » (`dropEmptyLayerZero`, même règle qu'un kit de fab).
2. **Panneau des couches** : lignes triées par **rang décroissant** (extérieur d'abord), sélection multiple
   (Ctrl/Shift) où cocher « On »/« Lock » s'applique à toute la sélection, colonne Name lisible (dock élargi à
   505 px), et cinq cases **Objects** (Tracks/Vias/Pads/Texts/Regions).
3. **Filtre de types = commande** : `PCBVIS [type] [on|off]` (familles de `core/pcb/ObjectTypes.h` : `tracks`
   = track+arc, `vias`, `pads`, `texts` = text/designator/comment, `regions` = fill/region/region_hole ; un rôle
   inconnu n'appartient à aucune famille). C'est un filtre de **rendu** : aucun objet supprimé, aucune
   transaction, **digest immobile** (vérifié), état non persisté, et un objet masqué n'est plus sélectionnable.
4. **Navigation** : molette centrée sur le curseur, pan au bouton du milieu (déjà là), **Espace+glisser** ajouté
   (un tap Espace répète toujours la dernière commande), `ZOOM E` ajuste, **`ZOOM O`** centre sur la sélection.
5. **Grille réglable** : `GRID` lit, `GRID <mm>` règle (0,001–1000 mm).
6. **Latence mesurée, pas ressentie** : `query ui` renvoie `canvas{renderMs, objects, scale, gridMm,
   hiddenTypes, layerCount}` et `objectTypes`. `renderMs` est le temps de reconstruction de la couche des
   entités à la caméra **courante** — le travail qu'un zoom ou une bascule de visibilité paie réellement — donc
   le chiffre voyage avec la caméra où il a été pris.

**Preuves.** Captures prises sur le binaire **release** (celui du lanceur), dans
`/home/lex/computer/captures/e1-pcb-canvas/` : `pcbb1-layers-panel.png` et `pcba1-layers-panel.png` (fenêtre
entière, dock Layers au premier plan : pile triée, noms complets, cases Objects) ; canevas seuls
`pcbb1-all-layers.png` (11 couches) et `pcba1-all-layers.png` (8 couches) ; une couche seule,
`pcbb1-overlay-top-alone.png` (`PCB_Overlay_Top`, 105 objets sur 1657).

Latences sur `S5M0PCBB1` (1657 entités, 639 pistes, 223 pads, 36 composants), 5 échantillons par état :

| état | médiane (min … max) |
|---|---|
| affichage initial, vue ajustée, 11 couches | **13,14 ms** (13,06 … 13,24) |
| zoom sur un quart de la carte | **13,10 ms** (13,05 … 13,24) |
| bascule de visibilité d'une couche (soie inf. off) | **12,18 ms** (12,11 … 12,51) |
| famille d'objets masquée (pistes) | **9,30 ms** |
| Top Overlay seule (105 objets) | **4,38 ms** |

Dans le binaire **release** que lance le lanceur du bureau (mêmes 5 échantillons, même carte) : **8,27 ms** pour
le rendu complet au zoom d'ajustement, **8,20 ms** après un zoom, **7,40 ms** après bascule d'une couche,
**4,64 ms** pistes masquées. C'est ce que Lex voit ; le debug non optimisé coûte 13,1 ms.

Fidélité, repère **nommé** et pixels : `scripts/pcb-canvas-fidelity.py` lit le coin d'encre du texte `BB1` dans le
Gerber (via le calage de `pcb-silk-alignment.py`, résidu 0,0005 mm) puis le retrouve dans la capture du canevas
par couleur et composantes connexes : Gerber **(168,000, 114,700)**, canevas **(168,192, 114,817)** →
**dx 0,192 / dy 0,117 mm = 1,6 px** au zoom d'ajustement. L'alignement de B1 n'est donc pas aggravé, il est
retrouvé à l'écran.

`gui-smoke.sh` : bloc `pcb:` ajouté (25 vérifications) — 11 lignes de couche, pas de « 0 », Cu_Top courante,
Cu_Bottom sous Cu_Top, soie au-dessus du cuivre, soies haut/bas de teintes différentes, 1657 objets peints,
digest immobile sous `PCBVIS`, isolation de la soie à 105 objets, rendu restauré **bit-identique** (dhash 0),
`GRID 0.5`, `ZOOM O`/`ZOOM E`. Résultat : **416 PASS / 1 FAIL sur 417**. Le FAIL est **préexistant et nommé** :
`refdiff: layers vs gerbv`, 2 couches sur 32 (`S5M0PCBB1.GBL` dhash 205, `GTL` 223, seuil 170 ; encre 5 %/2 %).
Reproduit sur un worktree **propre d'`origin/main` (01351ed)**, build neuf : mêmes deux couches, mêmes ordres
de grandeur — ce n'est pas cette carte. Suivi ouvert en carte.

Suite complète : **621 cas · 617 verts · 4 sautés · 12 274 assertions · 0 échec** (avant : 618/614/4/12 218 ;
les +2 commandes ajoutent 4 assertions au test de la table d'alias, les deux cas neufs 52). Aucune assertion
affaiblie.

**Pièges consignés.**
- `gui-smoke.sh` et `gerber-ref-diff.sh` démarraient la GUI par `systemd-run --user` en ne passant que
  `DISPLAY` : lancés sous `xvfb-run` (le cas normal depuis SSH), la GUI n'avait pas `XAUTHORITY` et mourait en
  `could not connect to display :99` / core dump. Corrigé dans les deux scripts (`--setenv=XAUTHORITY`).
- La largeur du dock change l'échelle d'ajustement du canevas et donc le dhash de `refdiff` (±20 bits) : le
  verdict, lui, ne bouge pas (les deux mêmes couches échouaient déjà). Ne pas conclure d'un dhash qui bouge
  sans avoir rejoué le témoin sur `origin/main`.
- Pour prouver le panneau il faut la **fenêtre entière** : la capture IPC (`screenshot`) ne prend que le widget
  canevas. `xwd -id <fenêtre>` sur le Xvfb privé + un décodeur XWD de 15 lignes (PIL ne lit pas XWD), et
  `XAUTHORITY` du processus GUI.
- Un repère de fidélité se cherche par **composante connexe** : prendre le minimum d'encre dans une fenêtre de
  ±6 mm attrape l'étiquette voisine (0,8 mm de haut, la carte en est pleine) et fabrique un faux écart de 6 mm.


## 2026-11-29 (nuit) — PCB : le rendu du top silk était faux, le Gerber l'a dit et le lecteur est corrigé ✅

**Mandat.** Carte `t_fe103943`. Observation de Lex sur `S5M0PCBA1.PcbDoc` : « certains éléments ont clairement
perdu leur alignement (notamment le top silk) ». Le Gerber du même projet est le juge — il ne bouge pas.

**Cause racine, en une phrase.** `core/io/PcbDocIo.cpp`, fonction `components()` : le lecteur ne lisait pas le
stream **`Texts6`** et fabriquait, pour chaque composant, un texte *inventé* à l'origine du composant, hauteur
**1,5 mm fixe**, rotation **0**, toujours sur la couche **33** — donc 49 textes (PCBA1) / 36 (PCBB1) placés à
l'endroit du composant au lieu de leur propre position, et les 49 + 34 autres textes du fichier (commentaires
`CAP`, `RES`, libellés de connecteurs) purement absents.

**Ce que le fichier dit, mesuré sur les 98 enregistrements de `Texts6/Data` (PCBA1) et 80 (PCBB1)** : `X`,`Y` sont
**absolus** et ancrent le **coin inférieur-gauche de l'encre** (vérifié : 0,000 mm d'écart médian sur 43 textes
localisables), `height` est la hauteur de capitale en mm (0,70 / 0,76 / 0,80 / 2,62 selon le texte) et `rotation`
est en **degrés** (0/90/270 ; 71 textes sur 98 n'ont pas la rotation de leur composant). Les 49 commentaires et
les 8 textes de la couche 34 (bottom overlay, miroir dans le fichier) ne sortaient pas non plus.

**Deuxième cause trouvée en chemin.** `Reader::addArc` lisait les angles d'arc comme des **radians** : les 23
arcs de PCBA1 et les 40 de PCBB1 sont tous des cercles complets ou des arcs partiels écrits en **degrés**
(`0 … 360` sur les couches 33/34/69/71 ; PCBB1 porte en plus 4 arcs partiels sur la couche 74 —
179,99 → 270,01°, 266,20 → 356,21°, 179,99 → 267,44°, 278,43 → 0,01° — que 14 tours de rayon trahissaient). Le
Gerber les trace comme des cercles et des arcs propres. Corrigé : degrés, et un balayage nul ou négatif vaut un
tour complet. **Aucun de ces arcs ne porte de net** (`0xFFFF` partout) : c'est de l'artwork, pas du cuivre, donc
`PCBDRC` ne bouge pas d'un chiffre — vérifié ci-dessous.

**Instrument de mesure** (livré, rejouable) : `scripts/pcb-silk-alignment.py`. Il cale les deux référentiels sur
l'**artwork seul** (pistes + arcs de la couche), prend pour encre de texte tout ce que le Gerber trace et que
l'artwork n'explique pas — aucune police n'entre dans la localisation — puis mesure le coin d'encre de chaque
enregistrement. Calage : **résidu moyen 0,00042 mm** (PCBA1, 382 segments) / **0,00018 mm** (PCBB1), une seule
translation, échelle 1:1.

**Table avant/après** (extrait ; la table complète sort du script, `ROWS=n`) — distances d'ancre au coin d'encre
du Gerber, en mm, dans le repère du `.PcbDoc` :

| texte | couche | ancre `Texts6` | coin d'encre (Gerber) | rendu AVANT | écart avant | rendu APRÈS | écart après | h | rot |
|---|---|---|---|---|---|---|---|---|---|
| to_BB1 | 33 | (144.300, 50.100) | (144.358, 50.100) | (158.800, 55.000) | 15.250 | (144.300, 50.100) | 0.058 | 0.70 | 0° |
| TOF_AVC | 33 | (122.428, 13.564) | (122.661, 13.447) | (136.350, 11.400) | 13.841 | (122.428, 13.564) | 0.261 | 0.70 | 0° |
| R102 | 33 | (154.500, 49.500) | (154.500, 49.500) | (166.500, 48.500) | 12.042 | (154.500, 49.500) | 0.000 | 0.70 | 270° |
| C101 | 33 | (152.500, 49.500) | (152.500, 49.500) | (163.350, 48.500) | 10.896 | (152.500, 49.500) | 0.000 | 0.70 | 270° |
| PicKit | 33 | (174.600, 52.800) | (174.600, 52.800) | (172.300, 44.300) | 8.806 | (174.600, 52.800) | 0.000 | 0.70 | 90° |
| L_AVG | 34 | (114.325, 21.057) | (114.325, 20.940) | (109.000, 15.000) | 7.978 | (114.325, 21.057) | 0.116 | 0.70 | 0° |
| C104 | 33 | (148.900, 49.400) | (148.900, 49.400) | (156.500, 48.600) | 7.642 | (148.900, 49.400) | 0.000 | 0.70 | 270° |
| U1_ESP32-V1 | 33 | (93.650, 130.404) | (93.650, 130.270) | (108.000, 103.725) | 30.176 | (93.650, 130.404) | 0.133 | 0.80 | 0° |
| BB1 | 33 | (168.000, 114.700) | (168.000, 114.700) | (155.300, 123.444) | 15.419 | (168.000, 114.700) | 0.000 | 2.62 | 0° |
| TOF_Gauche | 34 | (106.299, 123.266) | (106.033, 123.133) | (100.500, 114.000) | 10.678 | (106.299, 123.266) | 0.298 | 0.80 | 0° |
| U3_OLED096 | 34 | (176.100, 109.350) | (176.100, 109.223) | (173.100, 99.650) | 10.032 | (176.100, 109.350) | 0.127 | 0.76 | 0° |
| C222 | 33 | (132.000, 113.500) | (132.000, 113.500) | (137.800, 113.950) | 5.817 | (132.000, 113.500) | 0.000 | 0.80 | 0° |

Statistiques sur **tous** les textes localisés (désignateurs + commentaires ; la population que l'ancien rendu
dessinait = les désignateurs) :

| carte | population | n | écart avant moyenne / médiane / max | écart après moyenne / médiane / max |
|---|---|---|---|---|
| S5M0PCBA1 | désignateurs | 42 / 49 | **4,985 / 3,201 / 15,250 mm** | **0,037 / 0,000 / 0,261 mm** |
| S5M0PCBA1 | tous | 47 / 98 | 4,875 / 3,659 / 15,250 mm | 0,076 / 0,000 / 0,790 mm |
| S5M0PCBB1 | désignateurs | 32 / 36 | **6,509 / 5,130 / 30,176 mm** | **0,049 / 0,000 / 0,298 mm** |
| S5M0PCBB1 | tous | 40 / 80 | 5,918 / 4,443 / 30,176 mm | 0,057 / 0,000 / 0,298 mm |

Le résidu d'après est du côté de la **mesure**, pas du rendu : l'encre d'un glyphe déborde de `sw/2` (~0,08 mm)
au-delà de son ancre, et quelques textes ont un côté gauche de glyphe (0,23 mm mesurés). L'ancre **stockée** est
exacte : sur les 87 textes localisés des deux cartes, `|ancre de l'entité − ancre de l'enregistrement|` = **0,000 mm**
(contrôlé sur `QUERY OBJECTS IsBoardText` du binaire corrigé, en inversant la boîte du modèle).

**Non-régression, mesurée binaire d'avant (`b3720e0`) contre binaire d'après, mêmes commandes** :

- `PCBINFO <carte>` : nets, pads, pads sans net, pistes, arcs, vias, remplissages, régions, objets cuivre
  (avec et sans net) — **identiques au chiffre près** ; seuls changent `silk texts` 49 → **98** (PCBA1) et
  36 → **80** (PCBB1), et `entities` 1470 → 1519 / 1613 → 1657. `skipped` reste **0**.
- `NETLIST PCB` : **32 nets · 202 pads (44 sans net) · 527 objets cuivre (418 sans net)** (PCBA1) et
  **39 · 223 · 647 (471)** (PCBB1) — inchangés.
- `PCBDRC` : **0 violation** des deux côtés, **paire la plus proche 0,1016 mm** inchangée, mêmes couples nommés
  (`+3V3_reg / NetPIC24F_12`, `NetTOF_Droit_3 / +3V3_reg`), 131 075 / 150 702 paires.
- Suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **618 cas · 614 verts · 4 sautés · 12 214
  assertions · 0 échec** (617 avant : +1 cas, le nouveau cas d'arc). Aucune assertion affaiblie.

**Tests ajoutés / mis à jour** — `tests/test_pcbdoc.cpp` : la fixture écrit maintenant un vrai enregistrement
`Texts6` et le cas vérifie position, hauteur, rotation, couche et étiquettes de l'entité produite (l'assertion
`texts == 1` tient toujours) ; nouveau cas « arc angles are degrees, and 0..360 is a full circle » (17 sommets
tous à `r` du centre, dernier = premier). `tests/test_crossselect.cpp` : un composant = **tout** ce qui porte son
`pcb.comp`, donc sa soie aussi — le contrat passe de `selection().size() == 180` à `== 151 + 58` (29 désignateurs
+ 29 commentaires), avec le mécanisme asserté (chaque texte sélectionné nomme bien une référence de la
sélection) plutôt qu'un nombre magique. `core/pcb/Connectivity.cpp` : les rôles `comment`/`text` ne sont plus
comptés comme du cuivre sans net (c'est ce qui aurait fait bouger les compteurs de `NETLIST PCB`).
`core/query` : `IsBoardText` (alias `IsText`) reconnaît désignateur, commentaire et texte libre.

**Limite déclarée, pas contournée.** 8 enregistrements (PCBA1) / 30 (PCBB1) portent le drapeau **miroir** (textes
de la couche bottom). Le lecteur applique position, rotation et hauteur et pose `pcb.mirrored=true`, mais
`TextEntity` n'a pas de drapeau miroir : le texte est donc lisible « à l'endroit » là où le Gerber le trace en
miroir. C'est écrit dans l'en-tête de `PcbDocIo.h` et dans un avertissement d'import. Ce qui n'est **pas**
mesuré : 51 textes de PCBA1 et 40 de PCBB1 ne sont pas localisables au Gerber par cet instrument (encre de
voisins fusionnée dans les zones denses) — ils ne sont donc ni revendiqués ni comptés dans les statistiques.

**Hors périmètre, pour mémoire.** Texte cadre/justifié (les deux cartes n'en ont aucun, `isFrame=0` partout),
mirroir ci-dessus, et le stream `Board6` (contour de carte) toujours non lu. Aucun `.PcbDoc` écrit, aucun CAM
produit : le Gerber n'a servi qu'à lire. La couche paste/mask ne bouge pas (rien dans son chemin de lecture n'a
changé) ; les arcs des couches mécaniques, eux, changent de forme pour la bonne raison (cercle au lieu de
gribouillis), et aucun arc de ces cartes n'est du cuivre — `PCBDRC` le confirme à l'identique.

---

## 2026-11-29 (nuit) — Jalon : le top 5 de R1 est clos (M1, M5, M4, M3, M7) ✅

**Mandat.** Carte `t_0ee95972`. Aucune ligne de code de production : cette entrée **vérifie l'état fusionné** de
`main` et consigne le jalon. Le top 5 retenu par le chantier dans `docs/manques-altium-vs-kicad9-2026-11-29.md`
(M1, M5, M4, M3, M7) est intégralement consommé — M5 y compris par sa matrice de clearance, que l'inventaire
liste à part sous M6 et qui est livrée par M5b.

**Mesure fraîche, aujourd'hui, sur `main`** — pas une reprise des chiffres des cartes :

- `git fetch` + `git status -sb` : arbre propre, `main` = `origin/main` = **`4e9aeb5`**.
- `cmake --build build/debug -j12` : **rc=0** (7/7, 5,7 s, incrémental).
- suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **617 cas · 613 verts · 4 sautés · 11 902
  assertions · 0 échec**, rc=0. Sans contexte GL, les cinq cas de `test_offscreen_render.cpp` sautent
  (mesuré dans la même passe : 617 · 608 · 9 · 11 622) ; sous xvfb ils tournent et passent. Les **4 sautés**
  restants sont des kits absents de BigB, nommés par la sortie : Gerber Aki3, bibliothèque Eagle du vault,
  échantillons Eagle du vault, `.igs` réel. **Aucun ne vient d'une carte du soir ; pas de carte fille ouverte.**
- contrôle frais d'un chiffre du jalon, par le CLI, sur la fixture réelle : `QUERY IsPin And InNet('GND')` sur
  `S5M0PCBA1.SchDoc` → **42 objets** (le point de départ de M3). Les `.PcbDoc` ne sont pas sur BigB (le kit
  `pcb-ref` n'a que les Gerbers), donc les chiffres PCB du tableau restent ceux des cartes, sous leur sha.

| Item R1 | Carte | Livrable | Preuve chiffrée | Fusion |
|---|---|---|---|---|
| **M1** | `t_665ceda4` (S3.3) | annotation stable, propriétés en place et en groupe | banc SB **7 gestes / 0 dialogue modal** contre eeschema 9.0.8 **53 gestes / 5 modaux**, référence re-mesurée le même soir | `0859ae0` |
| **M5a** | `t_71134efb` | jeux de règles réutilisables + priorité globale entre jeux ; `RULESET LIST\|SHOW\|EXPORT\|IMPORT\|APPLY` | 37 règles d'import rangées dans le jeu `altium-import`, échange JSON sans horodatage (`rulesHash()` = sha256 du canonique), document v2 relu par un binaire S6 | `34c7897` |
| **M5b** | `t_6495b723` | matrice de clearance par **paire** d'objets et par couche, dernier maillon du DRC | 7 paires éprouvées une à une (0,12 mm contre 0,20 mm détectée, 0,26 mm épargnée) ; non-régression PCBA1 + PCBB1 : **0 violation**, 131 075 / 150 702 paires, **paire la plus proche 0,1016 mm inchangée** | `7dea55a` |
| **M5c** | `t_2489ea4b` | contraintes posées depuis le schéma, transportées par le document, conflits **nommés** | directive = `TextEntity` ordinaire portant `sch.con…` ; conflit `0,0500` contre `0,1016` nommé, jamais moyenné | `d98df07` |
| **M4** | `t_8f6fa9f2` | `core/query` : lexer + parseur + **25 prédicats**, masque réversible, `QUERY`/`FILTER` porte unique | 11 requêtes recoupées contre `NETLIST PCB` sur deux cartes réelles (202 pads, 47 GND…) ; masque 0 → 47 → 0 avec **digest de visibilité identique** `d59b13a7…` ; `InNet('VBAT' And` → `syntax error at 13`, jeton `And` | `fdc1d9a` |
| **M3** | `t_5ddafaf5` | cross-select schéma↔PCB, placement dans l'**ordre de sélection**, `CLASSPCB` | **42 broches GND → 29 désignateurs**, 28 présents sur la carte, écart nommé (`VREG-5V` / `VREG_5V`) ; `C3 C1 C2` → (20,20) (40,20) (60,20) ; `REPOSITION`/`ARRANGE` en une transaction, **un seul undo** (digest avant/après identique) | `ddf43f5` |
| **M7** | `t_b87d2f2e` | gloss/retracing gardé (`core/pcb/Gloss`), `PCBGLOSS [MERGE] [DEV <mm>] [WHERE]` | PCBA1 **400 → 274 segments**, **247 → 120 coins**, 1456,304 → **1439,227 mm (−17,076)**, DRC **0 → 0** (plus proche 0,1016 mm), **ancres 126 → 126**, undo → digest initial `78678575…` | `045286a` |

**CHANGELOG.** Rien ajouté : les cinq livraisons y sont déjà avec leurs chiffres, et l'entrée M7 dit déjà
« the last item of R1's top five ». Une seconde formulation du même fait serait une redondance à maintenir.

**Ce que ce jalon ne dit pas.** Le reste de l'inventaire R1 (M2, M6, M8-M12) reste ouvert, aux priorités que
R1 leur donne ; « supérieur à KiCad 9 » n'est acquis que sur ces cinq gestes, chacun avec sa mesure. La
vérification porte sur l'état de `main` au `4e9aeb5` : toute carte ultérieure reprend la mesure, pas ce texte.

---

## 2026-11-29 (nuit) — M7 : gloss / retracing d'une sélection de routes, sans violation DRC ✅

**Périmètre.** Carte `t_b87d2f2e`, branche `bigb/pcb-gloss`. Troisième et dernière voie de l'ordre
M4 → M3 → M7, item **M7** du top 5 de R1 (`docs/manques-altium-vs-kicad9-2026-11-29.md`) : le
**gloss/retracing** qu'Altium fait avec Ctrl+Alt+G et que KiCad 9 n'a pas du tout (« Cleanup Tracks &
Vias » est un traitement par lot grossier, la 9.0 n'ajoute que le drag multi-traces). La carte ferme le
top 5. Aucun `.PcbDoc` écrit, rien de CAM, aucune zone retouchée.

**Une seule opération, deux effets, et une longueur qui ne peut pas augmenter.** Un coude est un nœud où
exactement deux segments du même net, de la même couche et de la même largeur se rencontrent. Le gloss
remplace la paire par la **corde** entre leurs extrémités lointaines. Par l'inégalité triangulaire
`|P1−P2| ≤ |P1−N| + |N−P2|`, la longueur **ne peut pas croître** — ce n'est donc pas une vérification,
c'est une propriété — et un nœud colinéaire (angle à 180°) perd un **faux coin** et un segment sans
déplacer un seul atome de cuivre. Les deux moitiés du gloss sortent de la même évaluation ;
`GlossOptions::straightenCorners = false` ne fait que restreindre aux nœuds colinéaires (l'option `MERGE`
de la commande).

**Ce qu'il refuse, chaque refus compté et nommé** (`core/pcb/Gloss.{h,cpp}`) :
1. **Nœuds ancrés.** Un nœud qui touche un pad, un via, un arc, un fill ou **une autre piste** est
   intouchable : couper là détacherait la route (une piste qui finit au centre d'un pad et repart en
   diagonale cesserait de toucher le pad). Ces nœuds **sont** la topologie : ils sont comptés avant et
   après, et les deux ensembles doivent être égaux — c'est la preuve, pas une affirmation.
2. **Contact intérieur.** Du cuivre *autre* que les deux segments qui les touche ailleurs qu'aux deux
   bouts de la corde (un via du même net traversé par la piste, un pad du même net posé sur le chemin) :
   refusé. Mesuré sur PCBA1 : 27 refus de ce type, dont le via `+3V3_reg` à 0,05 mm du rail qu'il alimente.
3. **Pours.** Le DRC existant dessine les régions en **contours** et ne les mesure pas : « aucune nouvelle
   violation DRC » est donc *aveugle* aux plans. Le gloss ajoute sa propre interdiction — une corde ne
   traverse pas le contour d'une région d'un autre net sur la même couche — sinon un « gloss » couperait
   le plan GND en silence. 98 refus sur PCBA1, 91 sur PCBB1.
4. **Clearance.** Chaque corde candidate est mesurée par `pcb::probeSegment` (`core/pcb/Drc.{h,cpp}`), qui
   emprunte **exactement** la même chaîne que `PCBDRC` (règle Clearance → priorité de jeu → matrice de
   clearance) et la même distance. La sonde ne mute rien : une candidate refusée laisse le document
   identique au bit près (prouvé par le digest). 168 refus sur PCBA1.
5. **Corridor.** Une corde ne s'écarte pas de plus de **1 mm** du coin qu'elle remplace
   (`DEV <mm>`, 0 = pas de plafond). Sans ce plafond, le plus court chemin entre les extrémités de deux
   longs segments est une diagonale en travers de la carte : c'est un **re-routage**, pas un gloss.
   137 refus sur PCBA1 — et c'est ce plafond qui fait que les 121 retouches acceptées sont des
   découpes locales, pas des diagonales de 50 mm.
6. **Paires différentielles.** Un net déclaré dans une paire (Classes6 KIND=6, S5/S6) est **laissé
   intact** et nommé : retoucher un seul net d'une paire est précisément le « dépareillage
   silencieux » que R1 reproche, et maintenir le couplage est un autre travail (M7b). Les deux cartes de
   référence ne déclarent qu'une classe intégrée vide, donc aucun net n'est concerné — le cas est prouvé
   par un banc synthétique.

**Preuves, chiffres bruts** (CLI, `PCBGLOSS WHERE IsTrack`, 4 s) :

| Carte | segments | coins (libres) | longueur | DRC | ancres |
|---|---|---|---|---|---|
| S5M0PCBA1 (400 pistes nettées) | 400 → **274** (−126) | 247 → **120** (libres 215 → 88) | 1456,304 → **1439,227 mm** (−17,076) | **0 → 0** (width 0/0, clearance 0/0, plus proche 0,1016 mm) | 126 → 126 ✅ |
| S5M0PCBB1 (361 pistes nettées) | 361 → **299** (−62) | 210 → **148** (libres 189 → 126) | 1874,900 → **1863,352 mm** (−11,548) | **0 → 0** | 96 → 96 ✅ |

PCBA1 : 5 fusions de colinéaires + 121 cordes en 5 passes ; refus 168 clearance · 98 pour · 27 contact
intérieur · 137 hors corridor. PCBB1 : 1 fusion + 61 cordes ; 103 · 91 · 0 · 171.

**Topologie — et une nuance qu'il faut dire.** `NETLIST PCB` avant/après : **32 nets, 202 pads (44 sans
net), les mêmes `designator.pad` net par net** (le rapport est identique ligne à ligne sur les pads). Ce
qui change est le **nombre d'objets de cuivre par net** (+3V3_reg : 79 → 59 objets) — c'est le but même du
gloss, et le remplacer par une égalité serait mentir. La préservation de la connectivité est donc portée
par deux mesures distinctes : les pads par net (identiques) et les **nœuds d'ancrage** (126 → 126,
ensemble identique), c'est-à-dire les points où le cuivre de la sélection rencontre quelque chose qu'il
ne possède pas.

**Un seul undo ramène le document à son hash initial.** `78678575cce42a9d…` (import) →
`837424dcda2f6492…` (après gloss) → **`78678575cce42a9d…`** (après `UNDO`), sha256 complet du document
canonique. Ce n'était pas gratuit : le journal d'undo réinsérait une entité supprimée **à la fin** de
l'ordre de dessin (`core/doc/Document.cpp`), donc le digest différait après undo de toute commande qui
supprime (`ERASE` compris). `Change` porte maintenant l'index d'ordre de dessin et le journal le restaure
des deux côtés (undo et redo) ; c'est ce qui rend la phrase « un seul undo » vraie au lieu de presque
vraie.

**Commande** (`core/cmd/CommandsPcb.cpp`, `CommandProcessor` unique, donc CLI + IPC + barre de commandes
de la GUI) : `PCBGLOSS [MERGE] [DEV <mm>] [WHERE <requête>]` — sans argument, elle travaille sur la
sélection courante ; `WHERE` utilise le langage de requête de M4 ; `DEV` règle le corridor ; `MERGE`
restreint aux jonctions colinéaires. Les objets **masqués** (M4) sont non éditables et refusés par
compte. Elle publie l'avant/après complet (segments, coins, longueur, refus nommés, ancres, paires) **et**
le verdict DRC des deux côtés, puis les deux digests.

**Piège vécu.** Le premier passage a « amélioré » 160 pistes de 615 mm en une seule commande : le scope
`IsTrack And InNet('')` avait attrapé les **390 pistes d'artwork sans net** (sérigraphie mécanique), que
le gloss traitait comme des routes. Deux corrections : une piste sans net n'est jamais glossable (elle
reste un ancrage), et le contrôle d'ancrage/contact filtre désormais par **couche** (`74` = pad
traversant) — sans ça, une ligne de sérigraphie croisant une piste en 2D comptait comme un contact et
faisait refuser 481 candidats au lieu de 27.

**Suite** : 617 cas · **608 verts** · 9 sautés · **11 622 assertions** · 0 échec (base 608/599/9/11501).
Aucun test existant n'a été affaibli ; `Drc.cpp` a été refactoré (collecte des objets et résolution de la
chaîne extraites en fonctions partagées) et la suite comme les deux cartes rendent exactement les mêmes
chiffres qu'avant.

---

## 2026-11-29 (nuit) — M3 : cross-select schéma↔PCB et placement piloté depuis le schéma ✅

**Périmètre.** Carte `t_5ddafaf5`, branche `bigb/sch-pcb-crossselect`. Deuxième voie de l'ordre M4 → M3 → M7,
item **M3** du top 5 de R1 (`docs/manques-altium-vs-kicad9-2026-11-29.md`) : le **cross-select continu** et le
**placement conduit par le schéma**. Altium : Shift+Ctrl+X (sélection bidirectionnelle dynamique multi-objets),
`Tools » Select PCB Components`, `Reposition Selected Components` qui place **dans l'ordre de sélection**,
`Arrange Within Rectangle`, classe PCB créée depuis une sélection de schéma. KiCad 9 : cross-probing ponctuel,
rien de tout cela. Aucun `.SchDoc` ni `.PcbDoc` écrit, rien de CAM.

**Le problème réel, dit avant le code.** vikiCAD ouvre **un document par fenêtre** : il n'y a pas « deux
documents ouverts » entre lesquels un mode GUI continu circulerait. L'état partagé est donc rendu **explicite**
au lieu d'être implicite — une liste **ordonnée** de désignateurs, construite d'un côté (une requête sur la
feuille), appliquée de l'autre (la carte ouverte), hachable et lisible en CLI/IPC. C'est la contrepartie
headless d'un mode, et elle est plus vérifiable qu'un surlignage.

**Un composant de carte n'est pas une entité, et son ancre est une définition.** S5 importe un `.PcbDoc` comme
un dessin 2D plat : `pcb.comp` sur chaque pad et sur le texte de désignateur, aucune entité « footprint ».
`core/pcb/CrossSelect.{h,cpp}` définit donc le composant comme l'**ensemble** des entités qui portent
`pcb.comp`, et son **ancre** comme le centre de la bbox des **pads** (le texte ne déplace pas le centre, sinon
la largeur du texte décalerait le composant). Toutes les sorties publient l'ancre : la définition est
vérifiable sur le dessin, pas à croire.

**L'ordre est l'état.** `CrossSelection` est une liste ordonnée, dédoublonnée, dont le digest est un sha256 sur
`ref\n` **dans l'ordre**. Deux sélections des mêmes membres dans un ordre différent n'ont pas le même digest —
et c'est correct, elles placent différemment. La liste triée est publiée à côté (`as a set (sorted)`) pour les
comparaisons d'ensembles, sans jamais servir au placement.

**Les ensembles se construisent avec M4, pas à la main.** `SELECTPCB <sch> WHERE <requête>` passe par
`query::parse` + `query::run` sur la feuille chargée par le dispatch `openFileAny` (le même que le CLI et la
GUI) : « sélectionner le bloc U3+C* » est une expression reproductible, et une faute de syntaxe est signalée
avec sa position au lieu de sélectionner zéro objet. `REFS r1 r2…` couvre le cas « je sais déjà quoi ».

**Commandes livrées** (`core/cmd/CommandsCrossSelect.cpp`, enregistrées auprès du `CommandProcessor` unique) :
`SELECTPCB` (feuille → carte ; sans argument = rapport de l'état : ordre, ensemble trié, digest, ancres),
`SELECTSCH` (le **sens inverse** : une requête sur la carte ouverte → les entités de la feuille, par
désignateur), `REPOSITION` (un point par composant, **dans l'ordre de sélection**), `ARRANGE` (rectangle,
grille rangée-major depuis le coin haut-gauche), `CLASSPCB` (classe de nets dont les membres sont
**exactement** les nets des composants sélectionnés). Les ids d'entités côté carte sont recopiés dans le
`SelectionSet` ordinaire, donc le canevas GUI surligne réellement ce que le cross-select nomme.

**Preuves, sorties brutes.**

1. `SELECTPCB S5M0PCBA1.SchDoc WHERE IsPin And InNet('GND')` : **42 broches** → **29 désignateurs** nommés,
   **28 présents sur la carte**. Les deux listes triées sont dans la sortie. L'écart est **nommé** :
   `VREG-5V` côté feuille, `VREG_5V` côté carte (tiret contre souligné). Le digest de la sélection est
   `83358f3bda92adb005c301a8d5f6446b441b34b9c7d13fe02c61b08158276084` sur 28 composants / 180 entités carte.
   Deux écarts de **comptage** sont aussi nommés : la feuille dessine 43 désignateurs distincts, la carte 48 ;
   et `PCBINFO` compte **49** composants dans le fichier pour **48** désignateurs dessinés — mesuré :
   `QUERY OBJECTS IsBoardText` rend 49 textes et **C118 deux fois** (le schéma le dit aussi : « designator
   C118 is used by 2 component records »). Le dessin ne peut pas les distinguer, et le rapport le dit.
2. `SELECTPCB … REFS C3 C1 C2` puis `REPOSITION 20,20 40,20 60,20` : ordre `C3 C1 C2`, ancres d'origine
   (146.800,39.200) (142.500,46.900) (146.700,37.300), **mesurées après le commit** à (20,20) (40,20) (60,20).
   L'ordre est donc prouvé par les positions, pas déclaré. Refus nommés : 3 composants / 2 points →
   `3 component(s) selected, 2 point(s) given`, rien de déplacé ; composant masqué → refus du lot entier.
3. `ARRANGE 0,0 100,60` sur les 28 composants GND : grille **6 × 5**, chaque centre `inside yes · (= target)`,
   distances consécutives publiées (16.667 mm dans une rangée, 84.193 mm au retour à la ligne), plus petite /
   plus grande distance de centres **12.000 / 96.169 mm**, et la limite honnête : le rectangle borne les
   **centres**, le plus gros footprint mesure 80.400 mm.
4. `CLASSPCB GND_SEL` : **29 membres** = exactement les nets des 28 composants (151 pads). `PCBRULES NET GND`
   répond `class: 'GND_SEL' (user net class)`. `PCBDRC` **identique** avant/après : 400 objets / 0 violation
   (largeur), 709 objets / 131 075 paires / 0 violation (clearance), plus proche 0.1016 mm.
5. **Un seul undo** : digest du document `78678575cce42a9d…` avant = après `REPOSITION` + `UNDO`
   (deux `.vkd` produits par le même chemin `open` + `save-as`, comparés par `query --digest`).
6. Suite complète : **608 cas · 599 verts · 9 sautés · 11 501 assertions · 0 échec** (base 600/591/9/11335),
   build debug rc=0. Aucune assertion existante affaiblie ; `tests/test_crossselect.cpp` ajoute 8 cas, dont
   un sur la carte et la feuille réelles (SKIP si les références privées de Lex sont absentes).

**Limites nommées.** Le mode continu **GUI** bidirectionnel demanderait deux documents ouverts dans une même
fenêtre — hors périmètre, et l'état explicite + le surlignage par `SelectionSet` en sont la moitié utile.
`CLASSPCB` écrit le **modèle de design**, non journalisé (même choix v1 que les calques et les rule sets) : il
ne change ni géométrie ni verdict DRC. `ARRANGE` ne tourne pas les composants et ne tient pas compte de leurs
corps. `SELECTSCH` lit la feuille par le dispatch commun : un `.SchDoc` importé ne crée pas de `BlockRef`, donc
`IsSymbol` y rend 0 objet — c'est l'import S1/S2 qui veut ça, et la sélection passe par `IsPin` / `InNet`.

---

## 2026-11-29 (nuit) — M4 : filtre par langage de requête (schéma + PCB) et masque réversible ✅

**Périmètre.** Carte `t_8f6fa9f2`, branche `bigb/pcb-query`. Troisième tranche du top 5 de R1
(`docs/manques-altium-vs-kicad9-2026-11-29.md`, item **M4**) : **le filtre par langage de requête avec masque**.
Altium ouvre en F12 un Query Helper (auto-complétion, Check Syntax), avec scopes, combinaisons
Select/Deselect/Zoom/Mask (atténué + non éditable), favoris, historique et requêtes composables ; KiCad 9 n'a
qu'un filtre de sélection par types d'objets et un Find textuel. M1 est livré par S3.3, M5 par M5a/M5b/M5c ;
cette carte ouvre la voie de l'ordre retenu (M4 → M3 → M7) parce que le moteur de requête est la brique de
sélection que le cross-select et le gloss réutiliseront. Aucun `.SchDoc` ni `.PcbDoc` écrit, rien de CAM.

**Livrable — un vrai parseur, une vraie sémantique.** `core/query/Query.{h,cpp}` : lexer + parseur récursif
descendant (`And` lie plus fort que `Or`, `&&`/`||`/`!` acceptés, chaînes `'…'` ou `"…"` avec `\` d'échappement),
catalogue unique de 25 prédicats (types PCB `IsPad`/`IsTrack`/`IsArc`/`IsVia`/`IsFill`/`IsRegion`/`IsBoardText`,
types schéma `IsWire`/`IsBus`/`IsBusEntry`/`IsJunction`/`IsNetLabel`/`IsPowerPort`/`IsPort`/`IsPin`/`IsSymbol`/
`IsSheetSymbol`/`IsSheetEntry`/`IsSchText`, appartenance `InNet`/`InNetClass`/`BelongsToComponent`/`OnLayer`/
`WithinRect`/`Like`), et un évaluateur qui parcourt la table d'entités du document.

**L'univers adressable est fermé, et c'est un choix.** Seules les entités du document sont adressables — le
seul objet que le noyau modélise (schéma S1/S2 par tags `sch.*`, PCB S5 par tags `pcb.*`, classes et règles S6).
Un net, une classe, un composant ne sont donc **pas** des lignes inventées : ils s'atteignent par appartenance,
exactement ce que fait un filtre Altium (`InNet('GND')` rend les pads, pistes et vias qui portent GND, pas « le
net »). `WithinBoard` n'est **pas** offert : le contour de carte n'est pas un objet modélisé, et une prédicat
qui le devinerait vaudrait moins que son absence ; `WithinRect` le remplace.

**`InNet` sur une carte vise les conducteurs, pas tous les tags qui épèlent le net.** Une carte S5 porte
`pcb.net` aussi sur le texte de désignateur et sur les anneaux de perçage d'un plan (`region_hole`) : les
compter ferait diverger `InNet` de `NETLIST PCB` sans raison. `InNet` (et `InNetClass`) ne retiennent donc que
les rôles que S5 appelle conducteurs — pad, track, arc, via, fill, region — et les autres restent joignables par
`Like('pcb.net','…')`. C'est ce qui rend la preuve 1 ci-dessous exacte au lieu d'approximative.

**Erreur localisée, jamais « erreur de syntaxe ».** `Diag` porte position + jeton + message et se rend en une
ligne : `syntax error at 13: expected ',' or ')' after the arguments of InNet opened at 5, found 'And'
(token: 'And')`. Un prédicat inconnu cite son nom, sa position et la liste complète ; une arité fausse, une
chaîne non fermée, une parenthèse vide, un reste de ligne sont des erreurs. Les noms sont **pré-validés** avant
le parcours, pour que le court-circuit `And`/`Or` ne puisse pas taire un net inexistant : `InNet('3V3_reg')` sur
la feuille S5M0 (qui écrit `+3V3_reg`) rend 0 objet **et** `no net named '3V3_reg' in this schematic — did you
mean +3V3_reg?`. Un prédicat de la mauvaise famille est une erreur, pas un 0 : `IsPad is a PCB predicate, but
this document is a schematic`. Une classe de nets inconnue arrête la requête en listant les classes réelles.

**Le masque est un état réversible et hashable.** `core/query/Mask.{h,cpp}` : `MaskState` (ids triés, uniques),
`visibilityDigest()` = sha256 sur l'état de visibilité du document entier (id · couche visible · masqué) dans
l'ordre de dessin. Le masque est **non éditable** : `SELECT` et `ERASE` refusent les objets masqués en disant
combien, le canevas ne les prend pas au clic ni à la fenêtre, et il les peint à 30 % d'opacité (y compris dans
la composition par couche des Gerbers LPC). Il vit dans le `CommandContext` (état de session), pas dans le
document.

**Session contre document.** Historique (20 dernières) et favoris vivent dans la session ; `QUERY SAVE` écrit
les favoris dans le `.vkd` sous la méta `query_saved` (`{"version":1,"queries":{nom:expression}}`), donc un
collègue qui ouvre le fichier rejoue le filtre à l'identique — la seule partie du filtre qui méritait de voyager.

**Composition.** `QUERY USING SELECTED <expr>` exécute la requête **dans** la sélection courante : c'est la
composition d'Altium (le résultat d'une requête nourrit la suivante), et c'est aussi la brique dont M3
(cross-select) et M7 (gloss selected) ont besoin. Sans sélection, la commande refuse au lieu de requêter tout
le document.

**Canaux.** `QUERY` (alias `FILTER`) est la seule porte de mutation/sélection/masque — barre de commandes GUI,
`--exec`, IPC, scripts. Le verbe `query FILE --filter "…"` est la contrepartie en lecture seule (comme
`--entities`/`--digest`) : il rend `{"count","ids","objects","warnings"}`, et une expression invalide y est une
**erreur** `E_QUERY` avec code de sortie 1 — la commande, elle, rapporte par ses `messages` comme toutes les
autres.

**Preuve 1 — dix requêtes réelles sur les données S5M0, recoupées à un comptage indépendant.**

| requête | rendu | twin indépendant |
|---|---|---|
| `IsPad` (PCBA1) | **202** | `NETLIST PCB` : 202 pads |
| `IsPad And InNet('GND')` | **47** | `NETLIST PCB` : GND pads=47 |
| `InNet('GND') And Not IsPad` | **63** | `NETLIST PCB` : GND copper=63 (t0 a0 v49 f0 r14) |
| `InNet('+3V3_reg') And IsTrack` | **76** | `NETLIST PCB` : t76 |
| `IsPad And InNet('V_batt')` | **8** | `NETLIST PCB` : 8 pads |
| `InNet('+5V_reg') And IsVia` | **5** | `NETLIST PCB` : v5 |
| `IsRegion And InNet('GND')` | **14** | `NETLIST PCB` : r14 |
| `IsPad And OnLayer('PCB_Cu_Top')` | **115** | identique à `OnLayer(1)` : le nom et le numéro de couche du fichier disent la même chose |
| `InNetClass('All Nets')` | **685** | 202 − 44 pads sans net + 527 objets cuivre = 685 |
| `Like('component','PIC24F') And IsPad` | **28** | `NETLIST PCB` : PIC24F porte 28 pads (broches au schéma : 28) |
| PCBB1 : `IsPad` / `IsPad And InNet('GND')` / `InNet('GND') And Not IsPad` | **223 / 45 / 228** | `NETLIST PCB` : 223 pads, GND pads=45, copper=228 (t0 a0 v220 f0 r8) |
| schéma : `IsPin And InNet('GND')` / `IsWire And InNet('GND')` | **42 / 10** | `NETLIST` : GND pins=42 ; 10 fils sur le net GND |

**Écart nommé, pas moyenné.** GND compte **47 pads** sur la carte et **42 broches** au schéma : les cinq de
différence sont déjà consignés par `NETLIST CROSS` (S5, entrée de ce journal) — sur S5M0PCBA1 la numérotation
des broches du symbole ne coïncide pas avec celle des pads de l'empreinte, et deux pads portent le même
désignateur `C118`. `+5V_reg` et `V_batt` concordent (10/10 et 8/8).

**Preuve 2 — le masque revient exactement à l'état initial.** Sur PCBA1, même invocation :
```
mask: 0 object(s) · visibility digest d59b13a7ac54321a986c55064e6e44ef7fcc75fe4c579f4af7078586ddd512f4
mask: 47 object(s) dimmed to non-editable · visibility digest d59b13a7ac54321a → f4db55cfb9ae8f18
mask lifted (47 object(s)) · visibility digest f4db55cfb9ae8f18 → d59b13a7ac54321a
mask: 0 object(s) · visibility digest d59b13a7ac54321a986c55064e6e44ef7fcc75fe4c579f4af7078586ddd512f4
```
Les 64 caractères sont identiques avant et après. Et le masque mord : sur la carte réelle, `ERASE` d'un objet
masqué le laisse en place et le dit (`1 masked object(s) were not erased — QUERY UNMASK lifts the mask`).

**Preuve 3 — une requête invalide échoue en nommant la position et le jeton.** `InNet('VBAT' And` :
`exit=1`, `E_QUERY`, `syntax error at 13: expected ',' or ')' after the arguments of InNet opened at 5, found
'And' (token: 'And')`. Le banc vérifie aussi la position exacte (`pos == 13`, jeton `And`) et six autres formes
d'erreur (prédicat inconnu, chaîne non fermée, arité, parenthèses vides, reste de ligne, mauvaise famille).

**Preuve 4 — la composition, par sortie CLI.** Sur PCBA1 :
`QUERY SELECT IsPad And InNet('GND')` → `47 object(s) match, 47 selected` ;
`QUERY USING SELECTED IsPad And OnLayer('PCB_Cu_Top')` → **29** objets (les pads GND de la face top) ;
`QUERY USING SELECTED InNet('+3V3_reg')` → **0** (un pad ne peut pas être sur deux rails : le scope composé
n'est pas un scope ignoré).

**Preuve 5 — suite, build, GUI.** `600 cas · 591 verts · 9 sautés · 11 335 assertions · 0 échec` (baseline du
jour 579 / 570 / 9 / 11 075 ; **+21 cas, +260 assertions**, aucun test existant affaibli — les cas S6, M5a,
M5b et M5c passent inchangés). Build `-j12` rc=0. `scripts/gui-smoke.sh` : 389 vérifications, 1 étape en échec
— `refdiff` 2 couches sur 32 (`S5M0PCBB1.GTL` dhash 223, `.GBL`), qui est le **défaut d'instrument déjà
consigné** dans ce journal (chaque rendu recadré sur sa propre bbox d'encre) et que cette carte ne touche pas
(aucun fichier Gerber/CAM modifié).

**Fichiers.** `core/query/{Query,Mask}.{h,cpp}`, `core/cmd/CommandsQuery.cpp`, `tests/test_query.cpp` (21 cas) ;
`core/sch/Netlist.{h,cpp}` gagne `NetEntry::wires` (les entités de fil d'un net, une passe, aucun test modifié) ;
`core/doc/Document.{h,cpp}` + `core/io/NativeStore.cpp` gagnent les requêtes enregistrées (`query_saved`) ;
`core/cmd/CommandContext.h` porte l'état de session ; `cli/main.cpp` gagne `query --filter` ; GUI :
`gui/canvas/CanvasWidget.{h,cpp}` (atténuation, non-sélection) et `gui/MainWindow.cpp` (branchement du masque).

---

## 2026-11-29 (nuit) — M5c : contraintes posées au schéma, transportées par le document, conflits nommés (reste de M5, écart 3/3) ✅

**Périmètre.** Carte `t_2489ea4b`, branche `bigb/sch-constraints`. Troisième et dernier écart du reste de M5
(`docs/manques-altium-vs-kicad9-2026-11-29.md`, R1) : **les contraintes se posent depuis le schéma et voyagent
avec le projet**. Altium ouvre le Constraint Manager *depuis le schéma* et les contraintes (largeur, clearance,
style de via) descendent au PCB par ECO ; KiCad 9 a un Board Setup côté PCB et des directives de schéma à peu
près réduites aux net classes. Rien de CAM/Gerber, aucun `.SchDoc` écrit, aucun `.PcbDoc` écrit.

**Livrable — une directive est une entité ordinaire.** `core/pcb/Constraints.{h,cpp}`. La directive n'est pas un
objet exotique : c'est un `TextEntity` visible, sélectionnable, `INSPECT`able et supprimable, dont le sac
`extra()` porte quatre tags — `sch.constraint` (`width`|`clearance`), `sch.constraint.target`
(`net`|`class`|`component`), `sch.constraint.name`, `sch.constraint.mm` — exactement la discipline des tags
`sch.role` / `sch.comp` que l'importateur écrit déjà. **Rien n'est écrit dans le `.SchDoc`** : le document
importé reste une lecture, et c'est prouvé par un sha256 (ci-dessous).

**Transport — le `.vkd` EST le projet.** Aucune commande de transfert, aucune seconde copie : la directive est
une entité du document, donc `save` puis `open` la porte au côté PCB. Le DRC la prélève lui-même
(`harvestSchConstraints`) une fois par passe ; il n'y a rien à resynchroniser et rien qui puisse diverger.

**Résolution — une échelle, et chaque désaccord est nommé.** Rang 3 = un net (ou une règle PCB scopée
`InNet(...)`), 2 = une classe de nets (`InNetClass(...)`), 1 = un composant (`InComponent(...)`), 0 = une règle
de carte (`All`). Le rang le plus haut gagne — donc l'échelle **coupe dans les deux sens** : une règle PCB
`InNet` bat une directive de CLASSE, ce n'est pas « le schéma gagne toujours ». À rang égal le schéma gagne, et
la raison est écrite : l'intention énoncée du projet contre l'implémentation actuelle de la carte. Deux valeurs
qui diffèrent = **conflit** portant les deux valeurs, les deux origines et le gagnant. Deux directives de même
rang qui divergent = **égalité** : les deux nommées, aucune appliquée, la règle PCB (s'il y en a une) garde la
main et le dit. Deux valeurs égales = accord, pas une fusion.

**Branchement DRC.** `runDrc` prélève les directives une fois par passe ; quand le schéma gagne, la borne basse
de largeur vient de la directive. `DrcReport` gagne `widthFromSchema` et `constraintConflicts`,
`DrcViolation` gagne `fromSchema` + `schemaOrigin`, et le message attribue la borne :
`too narrow width 0.299999 mm < 5.0000 mm required by schematic directive on net +3V3_reg (entity 1471)`.
Une carte sans directive garde **exactement** les chiffres de S6 (compteurs à 0, aucune note) — le chemin
d'origine n'est pas réécrit, il est seulement dépassé quand une directive parle.

**Commandes, trois canaux.** `SCHCONSTRAINT ADD <WIDTH|CLEARANCE> <NET|CLASS|COMPONENT> <cible> <mm>` / `LIST` /
`REMOVE <entity id>` / `CLEAR` ; et la contrepartie vérifiable d'un panneau, `PCBCONSTRAINT SHOW [NET <net> |
CLASS <class> | COMPONENT <ref> | ALL] | LIST | CONFLICTS`, qui dit pour un sujet ce qui est en vigueur et
**d'où ça vient**. `ADD` sur un même (type, cible) **remplace** la valeur au lieu d'empiler deux directives qui
se mettraient en égalité : l'utilisateur a corrigé une phrase, pas écrit deux.

**Preuves brutes** (PCBA1 = 37 règles, `Width` MINLIMIT 0.1016 mm, 400 pistes, 131 075 paires) :
- *Aucune directive* — `PCBDRC` : `width 400 object(s) checked with rule 'Width [altium-import]', 0
  violation(s); narrowest track 0.2000 mm`, `clearance 0 violation(s)`, `closest 0.1016 mm`.
- *Directive de 5,00 mm sur `+3V3_reg`* — `PCBCONSTRAINT SHOW NET +3V3_reg` :
  `width 5.0000 mm from schematic directive on net +3V3_reg (entity 1471)` puis
  `conflict: … = 5.0000 mm vs pcb rule 'Width' in set 'altium-import' = 0.1016 mm` et
  `winner: schema — the schematic directive is more specific (net +3V3_reg) than the board rule (board-wide)`.
  `PCBDRC` ensuite : **76 violations**, `76 of them against a schematic directive`, chaque ligne nommant
  l'entité : `too narrow width 0.299999 mm < 5.0000 mm required by schematic directive on net +3V3_reg
  (entity 1471) (track on layer 1) on net +3V3_reg`. Une piste trop fine est refusée.
- *La même carte, directive remplacée par 0,05 mm* — `SCHCONSTRAINT ADD … 0.05` → entité **1472**, « replacing
  entity 1471 » ; `PCBDRC` : **0 violation**, `narrowest track 0.2000 mm`, `76 of them against a schematic
  directive`. Une piste conforme passe. Le conflit 0,0500 contre 0,1016 reste nommé — c'est un désaccord, pas
  une erreur.
- *Conflit du carton, 0,30 (schéma) contre 0,20 (règle PCB)* : test unitaire `resolveConstraint` (deux origines,
  deux valeurs, gagnant `schema`, `schemaRank 3` / `pcbRank 0`) **et** sortie CLI ; le cas inverse (règle PCB
  `InNet` 0,20 contre directive de CLASSE 0,30) donne `winner pcb`, `0.20 mm`, `rep2.widthFromSchema == 0` —
  l'échelle tranche bien par spécificité, pas par camp.
- *`.SchDoc` intact* : `sha256` avant `33e772b95354ba0aa11e479c92a9e7ec49ddbd0b6d16306b3cbf7a8b9f25f2bb`,
  directive posée sur le document importé (entité 1063), `--save-as /tmp/m5c_sch.vkd`, `sha256` après
  **identique**. Réouverture du `.vkd` : `PCBCONSTRAINT LIST` retrouve `width >= 0.3000 mm on net +3V3_reg
  (entity 1063)` — la directive a voyagé avec le document, sans ECO.
- *Suite.* Baseline M5b : **572 cas · 563 verts · 9 sautés · 10 931 assertions · 0 échec**. Après :
  **579 cas · 570 verts · 9 sautés · 11 075 assertions · 0 échec** — +7 cas, +144 assertions (+140 du nouveau
  fichier, +4 de la table d'alias AutoCAD qui parcourt le registre, +2 par commande), aucune assertion
  existante touchée, les 9 sautés sont les mêmes.

**Pièges consignés.** (1) `QLatin1String` sur un littéral UTF-8 compare **trois octets Latin-1**, pas un
`QChar` : un en-tête contenant un tiret cadratin ne matchait jamais le `QString` produit par le code — écrire
`QStringLiteral` dans le test. (2) La ligne de violation *width* de `drcToText` était **cassée depuis S6** : les
placeholders et les arguments étaient décalés, elle imprimait `rule '5.0000'` au lieu du nom de règle — aucun
test ne l'assertait parce qu'aucune carte de référence n'a de violation de largeur. Corrigée et attribuée à
l'origine (`required by <règle|directive>`). (3) Une annulation qui **s'explique** renvoie `ok:true`
(`guardSilentCancellation` ne vise que l'annulation muette) : re-vérifié ici, un refus s'affirme sur le message
et sur l'état laissé.

**Reste — et clôture du reste de M5.** M5a (jeux de règles), M5b (matrice de clairance) et M5c (contraintes de
schéma) sont livrés : **le reste de M5 est clos**, les trois écarts que R1 nommait sont refermés. Limites
nommées ici : v1 applique `WIDTH` dans le DRC ; une directive `CLEARANCE` est résolue, listée et **pas encore**
branchée sur le contrôle de clearance (la chaîne S6/M5b par paires est intacte) ; le style de via et le
plane connect restent hors du modèle de directive ; et il n'y a **pas d'ECO entre deux documents distincts** —
le transport est le document projet, donc un `.PcbDoc` ouvert seul ne peut pas recevoir la directive d'un
`.vkd` de schéma séparé. Ce dernier point est le prix assumé de « sans commande séparée ».

---

## 2026-11-29 (nuit) — M5b : matrice de clearance par paires d'objets + par couche, dernier maillon du DRC (reste de M5, écart 2/3) ✅ (04db6c9)

**Périmètre.** Carte `t_6495b723`, branche `bigb/pcb-clearance-matrix`. Deuxième des trois écarts que R1
(`docs/manques-altium-vs-kicad9-2026-11-29.md`, M5) nomme encore ouverts face à KiCad 9 : **la matrice de
clearance par paires de types d'objets, et la clearance conditionnée à la couche**. Altium : une seule règle
`Clearance` porte pad/pad, pad/piste, pad/via, piste/piste, piste/via, via/via, plus des valeurs par couche ;
KiCad 9 : une clearance globale et des règles custom à écrire une par une, pas de matrice. Rien de CAM/Gerber,
rien de l'éditeur de schéma, aucun `.PcbDoc` écrit.

**Livrable.** `core/pcb/ClearanceMatrix.{h,cpp}`. Le vocabulaire des types n'est pas inventé : c'est celui que
le lecteur `.PcbDoc` écrit déjà dans `pcb.role` — `pad`, `track` (et `arc`, replié sur `track` comme le fait
déjà `ScopeSubject::isTrack` du DRC), `via`, `fill`. Une entrée = (paire, distance, restriction de couche) ;
la restriction est une couche cuivre exacte (1..32), ou un **type** de couche — `surface` (TOP **et** BOTTOM d'un
seul coup), `inner` (2..31), `bottom` — donc une entrée couvre plusieurs couches sans dupliquer la table.
Spécificité : couche exacte > type > sans restriction ; une égalité au rang gagnant est **nommée** (les deux
entrées listées) et rien n'est moyenné ; le défaut est explicite et optionnel — une paire que la matrice ne
nomme pas n'est pas répondue, elle ne l'est pas à zéro.

**Branchement DRC — l'ordre de la carte, tenu.** `runDrc` gagne une surcharge prenant la matrice ; l'ordre reste
`spécificité → priorité de jeu → matrice`, donc la matrice ne parle que pour une paire **qu'aucune règle
Clearance n'a répondue** (aucune règle résolue, ou règle résolue sans distance). C'est ce qui rend la
non-régression structurelle et pas accidentelle : brancher une matrice sur une carte qui déclare sa propre
règle ne peut pas déplacer une mesure. `DrcViolation` porte désormais la **paire** (`pair`) et l'origine de la
distance (`fromMatrix`, `ruleSet`), et le rapport nomme la paire aussi pour la plus proche :
`closest 0.1016 mm between +3V3_reg / NetPIC24F_12 (track/via pair, layer 1)`. Une violation se lit
`clearance pad/track 0.120000 mm < 0.200000 mm required by the clearance matrix: U1.1 vs track on layer 1`.

**Document et commande.** `pcbDesignToJson/FromJson` transportent la matrice sous sa propre clé
`clearanceMatrix`, **écrite seulement si la matrice n'est pas vide** : un document sans matrice garde la forme
exacte d'avant (`version` reste 2, le tableau plat `rules` de S6 reste intact — 37 règles sur PCBA1). Une
écriture qui ne parle pas de la matrice (`RULESET APPLY` et consorts) la transporte intacte. `PCBCLEARANCE`
l'auteurise sur les trois canaux : `SHOW`, `SET pad/track <mm> [LAYER <n>|KIND surface|inner|bottom]`,
`DEFAULT <mm>`, `CLEAR <pair>|ALL`.

**Preuves brutes.**
- *Les paires, une par une* (`tests/test_pcb_clearance.cpp`, six paires + pad/fill) : chaque paire construite à
  **0,12 mm** contre une entrée à **0,20 mm** est détectée et nommée ; la même à **0,26 mm** ne l'est pas ; et
  la même géométrie fautive **sans** matrice ne produit rien du tout (donc c'est bien la matrice qui détecte).
  Table réelle, sortie de `vikicad-tests "PCB clearance matrix: every named pair*" -s` :
  ```
  pair        | violating geometry | margin geometry
  pad/pad     | detected           | spared
  pad/track   | detected           | spared
  pad/via     | detected           | spared
  track/track | detected           | spared
  track/via   | detected           | spared
  via/via     | detected           | spared
  pad/fill    | detected           | spared
  ```
- *Par couche* : même paire, même distance (0,25 mm), trois verdicts — `surface` = 0,30 mm (violation sur TOP
  **et** sur BOTTOM, une seule entrée), `inner` = 0,10 mm (pas de violation sur la couche 2), couche 1 exacte
  = 0,05 mm qui bat le type (pas de violation). Une égalité au même rang (pad/track 0,20 et track/pad 0,40 en
  `surface`) donne `conflict`, `mm == 0`, les deux nommées — jamais 0,30.
- *Le message* : `CHECK(text.contains("clearance pad/track 0.120000 mm < 0.200000 mm"))` et
  `"required by the clearance matrix"` sur `drcToText`, plus l'en-tête `closest … (pad/track pair, layer 1)`.
- *Non-régression, par la commande* : matrice gloutonne (défaut 5 mm + pad/track 5 + via/via 5 `surface`)
  appliquée à PCBA1 puis à PCBB1 par le CLI, `PCBDRC` ensuite — **0 violation** dans les deux cas,
  `131075` / `150702` paires, `closest 0.1016 mm`, `width 400 / 361`, et **aucune** mention
  `pair(s) from the clearance matrix` : pas une paire n'est retombée sur la matrice. Le chiffre de 4 mil n'a
  pas bougé, la sémantique non plus.
- *Persistance, sur un vrai `.vkd`* : `PCBCLEARANCE SET/DEFAULT` puis `--save`, réouverture, `PCBCLEARANCE` →
  les deux entrées et le défaut sont là. Contenu de `meta.pcb_design` lu hors de mon code (sqlite + json) :
  `['classes','clearanceMatrix','ruleSets','rules','version']`,
  `{"default":{"mm":5},"entries":[{"a":"pad","b":"track","layer":0,"mm":5},{"a":"via","b":"via","kind":"surface","layer":0,"mm":5}]}`,
  `rules` = **37**, jeux = `['altium-import']`. La clé ajoutée est ignorée par un lecteur antérieur : les deux
  lecteurs du modèle sont pilotés par les clés qu'ils connaissent (`ruleLibraryFromJson` itère sur `ruleSets`,
  `designRulesFromJson` sur `rules`) — vérifié par lecture du code, pas par un binaire M5a reconstruit.
- *Suite.* Baseline M5a : **566 cas · 557 verts · 9 sautés · 10 780 assertions · 0 échec**. Après :
  **572 cas · 563 verts · 9 sautés · 10 931 assertions · 0 échec** — +6 cas, +151 assertions, aucune assertion
  existante touchée, les 9 sautés sont les mêmes (kits absents).

**Pièges consignés.** (1) `QString::arg(a, b)` remplit les deux **plus petits** numéros de placeholders encore
libres : après `.arg(gone)`, il remplit `%2` et `%3` — un `%3` collé sans « on » a produit
`of pad/track any layer removed`, trouvé par le test, pas par relecture. (2) Une commande qui **s'explique**
puis s'annule renvoie `ok:true` (le garde-fou `guardSilentCancellation` ne vise que l'annulation **muette**) :
un test de refus doit affirmer sur le message et sur l'état laissé, jamais sur le retour — deux `CHECK_FALSE`
écrits par réflexe sont tombés là-dessus. (3) `storeDesign` réécrivait `pcb_design` en oubliant la matrice :
l'effacement a été fermé avant d'exister (la surcharge 2-arg relit la matrice du document), et le test
`the document keeps it, and a rules-only write does not erase it` passe par `RULESET APPLY` pour le tenir.

**Reste.** M5c (contraintes définies depuis le schéma) est la dernière carte du reste de M5. Limites nommées
ici : la matrice ne remplace jamais une règle (elle est le dernier maillon, pas un premier), le sous-ensemble
de scopes évalué reste celui de S6, et l'arpentage des pours reste exclu du DRC.

---

## 2026-11-29 (nuit) — M5a : jeux de règles réutilisables + priorité entre jeux (reste de M5, écart 1/3) ✅ (8746306, fusion 34c7897)

**Périmètre.** Carte `t_71134efb`, branche `bigb/pcb-rulesets`. Premier des trois écarts que R1
(`docs/manques-altium-vs-kicad9-2026-11-29.md`, M5) nomme encore ouverts face à KiCad 9 : **rule sets
réutilisables avec priorité globale entre jeux**. Altium sépare les règles des objets, laisse coexister N règles
d'un même type et exporte l'ensemble comme un « Rule Set » ; KiCad 9 a les net classes multiples et la priorité
par règle, mais pas de jeu réutilisable. Rien de CAM/Gerber, rien de l'éditeur de schéma, aucun `.PcbDoc` écrit.

**Livrable.** `core/pcb/RuleSets.{h,cpp}` : `RuleSet` = nom + priorité globale (1 = plus haute) + appliqué|en
attente + source + un `DesignRuleSet` entier (donc aucune règle n'est amputée d'un champ) ; `RuleLibrary` =
collection ordonnée. **Résolution en deux temps**, exactement comme la carte l'exige : (1) à l'intérieur de
chaque jeu appliqué, `DesignRuleSet::resolve` de S6 — inchangé, y compris son « une égalité dans un jeu reste une
égalité » ; (2) seulement quand deux jeux répondent avec une règle de **même** priorité de règle, la priorité du
jeu tranche, le perdant est nommé (`outranked by set priority: Clearance_Tight [tight]`), et si les jeux sont eux
aussi à égalité les deux axes sont nommés (`sets tied: …`) — jamais l'ordre de fichier, jamais une moyenne. Une
priorité de règle d'un autre jeu ne bat jamais la spécificité : la priorité de jeu n'est interrogée que quand la
question au niveau règle n'a pas de réponse (testé : `a per-rule priority still beats the set priority of another
set`).

**Persistance, deux formats, aucun binaire maison.** `meta.pcb_design` passe en version 2 : il *ajoute*
`ruleSets` et *garde* le tableau plat `rules` de S6 (l'union des jeux, dans l'ordre de priorité), donc un binaire
S6 relit un document M5a — vérifié avec le binaire d'`origin/main` : `rules 37 in 32 kind(s)`. Un objet version 1
est relevé en un seul jeu appliqué nommé `board`, sans perte. Le fichier d'échange est un jeu :
`{"format":"vikicad.ruleset",…,"name","priority","source","rules"}`, JSON indenté, sans horodatage ;
`rulesHash()` est le sha256 du JSON canonique des règles.

**Commandes.** `RULESET LIST|SHOW|EXPORT|IMPORT|APPLY [PRIORITY <n>]` — les trois canaux passent par le même
`CommandProcessor`, donc CLI, IPC et barre de commandes GUI l'ont d'un coup. `IMPORT` dépose le jeu **en attente**
(il ne change aucune mesure tant qu'`APPLY` n'a pas parlé) ; un jeu de même nom est remplacé sur place en gardant
son état appliqué et sa priorité. `PCBRULES` dit désormais à quel jeu appartient chaque règle gagnante et liste
les jeux ; `PCBDRC` résout à travers la bibliothèque. L'import d'un `.PcbDoc` range ses règles dans le jeu
`altium-import`.

**Preuves brutes.**
- *Deux documents distincts.* `RULESET EXPORT altium-import /tmp/m5a/rules-A.json` depuis `A.vkd` (la carte
  S5M0PCBA1) : `61844 byte(s), 37 rule(s), rules sha256 01a48c6601eba61bd8621e501f673a1cb69d60d19146238c1c3ceb8e99fc68f4`.
  `RULESET IMPORT` du même fichier dans `C.vkd` (document qui n'a jamais vu une carte) : même sha256, à l'octet.
  Contrôle indépendant hors de mon code : `sha256` du tableau `.rules` du fichier par `json.dumps(sort_keys)`
  → `01a48c6601eba61bd8621e501f673a1cb69d60d19146238c1c3ceb8e99fc68f4`. Le jeu de PCBB1 hache
  `f140fd80453c77ac…` : le hash discrimine bien les deux cartes.
- *Conflit construit.* `tight` (Clearance 10 mil, même spécificité, scope All/All) importé dans le même document
  puis `APPLY tight PRIORITY 2` → `Clearance: rule 'Clearance' priority 1 of set 'altium-import' (priority 1)` +
  `outranked by set priority: Clearance_Tight [tight]`. `APPLY tight PRIORITY 1` (égalité) →
  `AMBIGUOUS at priority 1 — tied: Clearance, Clearance_Tight — sets tied: altium-import, tight`. Puis
  `APPLY altium-import PRIORITY 3` → `Clearance: rule 'Clearance_Tight' priority 1 of set 'tight' (priority 1)`
  + `outranked by set priority: Clearance [altium-import]` : **inverser la priorité inverse le gagnant**, et
  chaque étape est un test unitaire de `tests/test_pcb_rulesets.cpp`.
- *Non-régression.* `PCBRULES FILE` : `'altium-import' priority 1 applied · 37 rule(s) in 32 kind(s)` sur PCBA1,
  `38` sur PCBB1, dans le même compte qu'avant. `PCBDRC` sur les deux `.vkd` **et** sur les deux `.PcbDoc` :
  `width 400 / 361 object(s) …, 0 violation(s)` ; `clearance 709 object(s), 131075 pair(s) …, 0 violation(s)` et
  `828 object(s), 150702 pair(s), 0 violation(s)` ; `closest 0.1016 mm` sur les deux — la paire la plus proche
  pile sur la règle de 4 mil, comme en S6. `widthRuleSet` et `clearanceRuleSet` = `altium-import`.
- *Suite.* Baseline BigB avant : **560 cas · 551 verts · 9 sautés · 10 610 assertions · 0 échec**. Après :
  **566 cas · 557 verts · 9 sautés · 10 780 assertions · 0 échec** — +6 cas, +168 assertions des nouveaux tests
  et +2 venues du test de registre `AutoCAD alias table is complete and conflict-free` (il vérifie chaque
  commande du registre, il y en a une de plus : c'est une croissance, pas un affaiblissement ; vérifié par diff
  des sorties `-s` contre un build d'`origin/main`). Aucune assertion existante touchée.

**Piège consigné.** Le premier jet comptait 10 612 assertions après build et j'ai failli le prendre pour une
régression silencieuse : c'était le registre de commandes qui grandissait. La leçon : quand un compteur bouge
sans qu'un test change, **diffuser les sorties `-s` contre un build de référence** au lieu de raisonner — le
diff a nommé le test en une passe, là où trois hypothèses successives n'avaient rien donné.

**Reste.** M5b (matrice de clearance par paires d'objets) puis M5c (contraintes définies depuis le schéma) sont
les deux cartes chaînées. Limites nommées ici : pas d'écriture `.PcbDoc`, pas de format côté KiCad (il n'en a
pas), et le sous-ensemble de scopes évalué reste celui de S6.

---

## 2026-11-29 (nuit) — R1 : manques Altium vs KiCad 9, l'inventaire qui rend « supérieur à KiCad » mesurable

**Périmètre.** Carte `t_a03a169e`, recherche bornée exécutée sur le Pi (`v1k2-00-recherchiste`), consignée ici une
fois l'arbre libre. Déclenchée par le cadrage de Lex : « natif = un produit final SUPÉRIEUR à KiCAD, d'où la
recherche sur les aspects Altium manquants à KiCad et pour l'ergonomie Altium ». C'est la matière qui empêche
l'engagement de rester déclaratif.

**Livrable.** `docs/manques-altium-vs-kicad9-2026-11-29.md` — **12 manques réels** de KiCad 9.0 face à Altium,
hiérarchisés par impact/effort, chacun avec le comportement Altium documenté, l'état exact de KiCad 9.0.x, l'impact
sur S5M0, l'effort vikiCAD (S/M/L), la vérifiabilité headless et la source. Plus **13 pièges de parité** : ce que
KiCad 9 a déjà comblé et qu'il serait faux de traiter comme un manque (component classes, multi net classes et
priorité, back-annotation, cross-probing de base, net navigator, filtres de sélection, rule areas, design blocks).

**Top 5 à trancher** (geste Altium → geste KiCad → geste vikiCAD visé) : M1 édition multi-objets non modale (S) ·
M3 cross-select continu + placement piloté par le schéma (M) · M5 règles scopées par requête, définies depuis le
schéma (M) · M4 filtre par langage de requête + masque (M) · M7 gloss/retracing (M-L).

**Budget réel.** 6 recherches web, 2 extractions groupées, ~30 sources touchées dont 18 citées (8 doc Altium
officielle, 4 doc KiCad 9.0, 5 issues GitLab, 4 perspectives), 0 ligne de code, aucun dépôt touché. Arrêt appliqué
après trois items consécutifs sans apport.

**Constat qui a déjà changé le plan.** M1 est exactement la mesure SB de S3.0 (53 gestes / 5 dialogues modaux chez
eeschema pour 5 valeurs) — et S3.3 l'a battue à **7 gestes / 0 modal** le même soir. M5 recoupe l'arbitrage de Lex
sur NetClass + Design Rules : la recherche dit que KiCad 9 a les net classes multiples mais **pas** de rule sets
réutilisables, pas de matrice de clearance par paires, et pas de définition des contraintes depuis le schéma — ce
sont les trois écarts à viser, et ils sont datés.

---

## 2026-11-29 (nuit) — S4 : passerelles schéma — netlist `.NET`/KiCad, PDF/SVG/DXF, lecture `.kicad_sch` ✅ (f6ec879, fusion 7f00066)

**Périmètre.** Carte `t_25e0df01`, branche `bigb/sch-gateways`. Quatre sorties et une seule entrée, toutes
prouvées par un outil **qui n'est pas le nôtre** : export netlist `.NET` (Tafel/Protel, celui qu'Altium écrit),
export netlist KiCad (`(export (version "E"))`), export PDF / SVG / DXF de la feuille, et **lecture** d'un
`.kicad_sch` en consultation. Aucun `.SchDoc` écrit (décision S1 tenue), aucun KiCad écrit non plus : lire le
format d'autrui est utile, l'écrire est un piège. Rien de CAM/Gerber, DRC, 3D/OCCT ; aucun test affaibli.

**Fichiers.** `core/sch/NetlistExport.{h,cpp}` (deux rendus du **même** `Netlist` que `NETLIST` imprime),
`core/sch/SchPlot.{h,cpp}` (PDF/SVG/DXF depuis le **même** flux de primitives que le canevas —
`Entity::buildPrimitives` : il n'y a pas de second moteur de rendu à garder en phase), `core/io/KicadSchIo.{h,cpp}`
(lecteur s-expression maison, `lib_symbols` inclus), `core/cmd/CommandsSchGateways.cpp` (`EXPORTNET`,
`SCHPLOT`), `scripts/netlist-diff.py` (l'arbitre, qui ne partage aucun code avec vikiCAD), dispatch
`.kicad_sch` dans `io/FileOpen`, `tests/test_sch_gateways.cpp`.

**Preuve 1 — chaque export ouvert par un tiers.**
`pdftoppm -r 150 -png` (poppler) sur notre PDF : `(192, 242)` px, **357 pixels d'encre**, 2 textes dessinés.
`ezdxf 1.4.5` sur notre DXF : `{'LWPOLYLINE': 8, 'TEXT': 2}`, textes lus `['VIN', 'GND']`. `xml.etree` sur notre
SVG : 14 nœuds, `<path>` + `<text>` présents. Page **32,4 × 41,0 mm** pour une feuille de 2 résistances : 1:1 en
millimètres, aucune mise à l'échelle cachée.

**Preuve 2 — diff de netlist contre un tiers.** Fixture `.kicad_sch` réelle (2 résistances en série, un label
`VIN`, un port global `GND`) écrite à la main **et acceptée par `kicad-cli 9.0.8`**, qui en tire
`VIN→R1-1`, `GND→R2-2`, net sans nom `→{R1-2,R2-1}`. Notre export `.NET` :
`python3 scripts/netlist-diff.py ours.NET kicad_ref.net` → `2 composants, 3 nets, 4 pins` de chaque côté,
**écart unique et nommé** : le net sans nom s'appelle `NetC1` chez nous et `Net-(R1-Pad2)` chez KiCad (mêmes
membres). Notre export **KiCad** contre le même fichier : `RESULT: identical net-for-net` (noms compris).

**Écart nommé, pas contourné** : `altium2kicad` (perl, cloné ce soir) convertit bien `S5M0PCBA1.SchDoc` en `.sch`
legacy, mais `kicad-cli sch export netlist` en tire **0 net** (787 octets d'en-tête) — même constat que S1. Ce
`.sch` ne peut donc pas servir de juge sémantique pour la carte réelle ; le juge utilisé est la fixture
`.kicad_sch` ci-dessus, que `kicad-cli` parse réellement. Sur la vraie carte, notre `.NET` sort
**43 composants, 36 nets, 144 pins** — chiffres identiques au JSON de S2 (`components 43`, `nets 36`,
`pins_in_nets 144`) et les **28** broches restantes sont les orphelines que `NETLIST` nomme déjà.

**Deux pièges payés (à ne pas repayer).**
1. **Décalage d'un argument.** Les primitives s-expression rangent le mot-clé en tête : `kids[0]` est le
   **premier argument**. Mes appels étaient écrits 1-based (`at->num(1)` pour x) → toutes les broches tombaient
   au même point et les quatre pins d'une feuille se retrouvaient dans **un seul net**, sans erreur ni
   avertissement. Symptôme mesuré : `net GND pins=4` au lieu de 3 nets.
2. **L'espace de symbole KiCad est Y VERS LE HAUT** alors que la feuille est Y vers le bas. Sans le
   double retournement (`p.y = -p.y` puis translation, puis flip de feuille), le lecteur joint `R1-1` avec
   `R1-2` : la netlist est **fausse mais plausible**. C'est le test qui le dit, pas l'œil — d'où l'assertion
   écrite avec les deux désignateurs à la fois.

**Une décision sans Lex, consignée ici** : les exports ne portent **ni date ni heure**. Altium estampille ses
netlists, ce qui fait différer deux exports du même design à la quatrième ligne — et la carte demande un diff.
Corollaire : les composants sont triés par désignateur, les nets par nom, les broches par (désignateur, pin).

**Tests.** `560 cas · 551 verts · 9 sautés · 10 610 assertions · 0 échec` (avant : 553 · 544 · 9 · 10 524 ; les
7 nouveaux cas ajoutent 86 assertions). Le PDF en test ne dessine pas les textes faute de `QGuiApplication`
(pas de base de polices) : c'est **averti** dans `warnings`, pas contourné en silence ; le binaire GUI/CLI, lui,
les dessine — c'est le PDF passé à `pdftoppm` ci-dessus.

---
## 2026-11-29 (nuit) — S3.3 : annotation stable + propriétés en place et en groupe ✅ (ba278cf, ff480f9, 525c780, ad8284b, fusion 0859ae0)

**Périmètre.** Carte `t_665ceda4`. Deux promesses opposables, chiffrées par `docs/SPEC-ergonomie-schema.md` :
l'**annotation stable** (un désignateur ne bouge jamais tout seul) et l'**édition de propriétés en place et en
groupe** (N objets, une valeur, 0 dialogue modal, un seul `ctrl+z`). Rien de CAM/Gerber, de DRC ni d'OCCT ;
aucun `.SchDoc` écrit ; aucun test affaibli.

**Annotation : la stabilité est la règle, pas l'exception.** `core/sch/Annotate` (nouveau) ne renumérote que ce
qui n'a pas de numéro : un `R5` unique et bien formé reste `R5` quand on ajoute un composant, quand on en
supprime un, et quand on annote deux fois. Un symbole sans numéro (`?`) prend le **plus petit numéro libre de son
préfixe** (le préfixe vient du désignateur s'il en a un, sinon de l'index de bibliothèque) — un `R3` supprimé est
donc réutilisé par le prochain, au lieu de pousser toute la série. Un désignateur **en double** (les deux `C118`
de S5M0) est résolu en gardant la **première occurrence dans l'ordre de dessin** (l'ordre d'insertion, celui que
le `.vkd` persiste) et en réattribuant les suivantes ; le rapport nomme le conflit et ses porteurs. Une passe =
une transaction : `ANNOTATE` puis un seul `ctrl+z` rend les `?` d'origine.

**Édition groupée : une valeur, un geste, une transaction.** `core/sch/Props` (nouveau) lit les propriétés
électriques d'une sélection (type, désignateur, valeur, empreinte, **net, classe de net et règle applicable lus
sur le modèle S6** `pcb_design`) et écrit un champ sur tous les composants sélectionnés **dans une seule
transaction**. Une édition qui ne change rien n'ouvre **aucune** transaction (un pas d'annulation vide est une
mauvaise réponse à `ctrl+z`), et un désignateur qui en doublerait un autre est refusé en le nommant.

**Le panneau est la cible clavier, pas un formulaire.** Le dock Propriétés porte les lignes électriques de la
sélection et **un** champ valeur lié à la sélection. Quand la sélection devient un groupe homogène de
composants, ce champ **prend le clavier** : sélectionner 5 condensateurs d'un glisser et taper `220n` **est**
l'édition. Une fois l'édition appliquée, le clavier **retourne au canevas** — sinon un `ctrl+z` suivant est avalé
par l'undo interne du `QLineEdit` (piège mesuré, pas théorique).

**Deux surfaces de lecture pour qu'un pilote puisse mesurer honnêtement** : `query kind=view` publie la
cartographie **monde→pixels** (rect du canevas en pixels globaux, centre, pixels/mm) — un pilote clique par
point du monde au lieu de deviner des coordonnées ; `query kind=digest` (et `vikicad-cli query --digest`) publie
l'**identité du document** (sha256 de chaque entité dans l'ordre de dessin). Un `.vkd` est du SQLite : son sha256
n'est pas une identité de document, un enregistrement après annulation réécrit des pages sans que le document
change d'un octet — c'est le digest qui juge l'aller-retour, et le rapport dit les deux.

**Le harnais mesure enfin vikicad** (`scripts/sch-ergo-bench.sh --target vikicad`). Le fixture est engendré dans
notre format par `scripts/fixtures/make-ergo-vkd.sh` — **même circuit, même netlist** (VCC 5 broches, GND 5
broches, 10 broches libres, vérifié par `NETLIST` à la génération) ; le fixture eeschema n'est pas touché. Les
gestes sont de **vrais gestes X11** sur la vraie fenêtre ; l'IPC ne sert qu'à **lire**. `--scenario all` fait
**trois mesures séparées** au lieu de partager un journal de gestes (la limite §7 de la SPEC, traitée ici).

Rapports bruts : `docs/bench/2026-11-29-run/{sb,sc,sa}/report.json` (+ agrégat). Comparaison ligne à ligne avec
la référence eeschema 9.0.8 re-mesurée le même soir pour vérifier que le harnais n'a pas bougé (**53 gestes,
5 modaux, 22,07 s**) :

| Métrique | eeschema 9.0.8 | vikicad | Verdict |
|---|---|---|---|
| SB gestes (5 valeurs) | **53** (33 frappes / 20 clics) | **7** (6 / 1) | barre ≤ 7 atteinte |
| SB dialogues modaux | **5** (`Symbol Properties`) | **0** | objectif 0 atteint |
| SB durée (1er→dernier geste) | 22,11 s | **2,16 s** | — |
| SB état final | 5/5 `220n` | **5/5** vérifié sur le fichier, netlist identique | — |
| SC annulations exactes | 10/10 | **10/10** (identité du document identique) | barre atteinte |
| SC gestes pour les 10 `ctrl+z` | 10 | **10** | un geste par annulation |
| SC résidu / valeurs / netlist | aucun / 5+5 / identique | **aucun / 5+5 / identique** | — |
| SA (feuille vierge au clavier) | partiel (8/30 fils) | **non mesuré, et dit** | la pose au clavier n'existe pas encore |

Deux chiffres qui ne sont pas des victoires et sont dits : la latence médiane mesurée entre deux gestes
(630 ms sur SB, 346 ms sur SC) est le **tempo du harnais** (attentes de stabilisation entre gestes), pas la
réponse de l'éditeur — la barre « < 50 ms perçue » de la SPEC §7 demande une sonde interne, hors de cette carte ;
et SA reste non mesurable tant que la pose de symbole au clavier (sans dialogue) n'est pas livrée.

**Suite complète : 553 cas · 544 verts · 9 sautés · 10 524 assertions · 0 échec** (base 533/524/9/10 257 + 11 cas
S3.3 et 9 cas S3.4), sur l'arbre fusionné S3.4 + S3.3.

---

## 2026-11-29 (nuit) — S3.4 : multi-feuilles résolues + cartouche ✅ (d507e93, d6998f8)

**Périmètre.** Carte `t_13fc26af`, dernière des quatre filles de S3 (éditeur de schéma, socle A).
Elle paie les deux dettes que S1 avait consignées : la **hiérarchie de feuilles** (importée en
boîtes, non résolue) et le **texte du cartouche** (le cadre était dessiné, pas les champs). Rien de
CAM/Gerber, de DRC ni d'OCCT ; aucun `.SchDoc` écrit.

**Une seule règle, un seul assembleur.** `buildNetlist` est scindé : `gatherConductors` +
`netlistFromSet(ConductorSet&)`. Le netlist de projet (`core/sch/Hierarchy`, nouveau) assemble **un
seul** `ConductorSet` à partir de toutes les instances de feuilles — chacune **translatée de 1e6 mm**
pour que deux feuilles ne puissent pas se toucher par accident — puis appelle **le même** union-find
et les **mêmes** règles de nommage. Une feuille plate et un projet se lisent donc par le même code.

**La jointure hiérarchique est portée par une clé, pas par un nom.** Une entrée de feuille (sur le
symbole du parent) et le port hiérarchique de l'enfant reçoivent la **même clé qualifiée par
l'instance** (`entry|<chemin>|<k>|<nom>`, via `Anchor::key`). Conséquence prouvée par test : deux
instances du **même** fichier enfant ne se rejoignent **jamais** par un nom de port partagé. Les
étiquettes de net restent globales au projet (demande de la carte) mais une étiquette qui atterrit
sur deux feuilles est **signalée**, jamais fusionnée en silence ; les ports d'alimentation restent
globaux par nom.

**Rien n'est ignoré en silence.** Sont nommés, avec la feuille : un port sans entrée parente
(`hierarchical port 'ORPHAN' on sheet 'child.vkd' has no sheet entry on its parent symbol 'PSU'
(sheet 'root')`), une entrée sans port dans l'enfant, un port ou une entrée qui ne touche aucun fil,
un fichier enfant illisible, et une hiérarchie qui se contient elle-même (coupée, avec le nom du
cycle). Le texte du netlist porte la feuille de chaque broche (`R1-2@root`, `R2-2@root/PSU`) et un
compte `hierarchy: sheets=… symbols=… entries=…`.

**Le cartouche est de l'état du document, pas du dessin.** `doc/SheetInfo` (titre, révision, date,
auteur, société, note, feuille n/N, taille de page) est persisté dans le méta `sheet_info`, sur le
modèle de `pcb_design`. `core/sch/TitleBlock` en **projette** le cadre et le bloc : chaque trait
porte `sch.role=sheetframe`, chaque champ `sch.role=titlefield` + `sch.field`, et un nouvel appel
**remplace** la projection au lieu d'empiler un second cadre. La taille de page vient de `page=`,
sinon du cadre déjà dessiné (c'est ce que fournit un import `.SchDoc`), sinon la commande refuse —
elle n'invente pas un format. L'import `.SchDoc` tague désormais le cadre, le symbole de feuille et
ses entrées (mêmes tags que les verbes) : une feuille Altium réimportée garde sa hiérarchie.

**Preuves brutes.**

```
suite        542 cas · 533 verts · 9 sautés · 10 369 assertions · 0 échec
             (avant : 533 · 524 · 9 · 10 257 — +9 cas, +112 assertions, rien d'affaibli)
hierarchy    net CLK kind=port pins=2 sheets=2: R1-2@root R2-2@root/PSU
             hierarchy: sheets=2 symbols=1 entries=1
port orphelin warning: hierarchical port 'ORPHAN' on sheet 'child.vkd' has no sheet entry on its
             parent symbol 'PSU' (sheet 'root')
             warning: port 'ORPHAN' on sheet 'root/PSU' at (60.000,60.000) attaches to no wire
cartouche    pdftotext -layout root.pdf → "Title: S5M0 controller" / "Rev: B  Sheet: 1/2" /
             "Date: 2026-11-29  Author: Lex" / "Org: Elemental"
non-régression  S5M0PCBA1.SchDoc réimporté : 1062 entités · 44 composants · 172 broches · page
             381.0 x 241.3 mm — identique à S1 ; NETLIST JSON = 36 nets · 43 composants · 18
             lignes de BOM · 28 broches orphelines, **égal à la netlist S2 stockée** (hors clés
             ajoutées : sheets/sheet_symbols/sheet_entries et le champ `sheet` par broche)
```

**Pièges vécus.**
1. L'entrée de feuille était d'abord rognée à 0,5 mm **à l'intérieur** de la boîte (clamp appliqué
   aussi à la coordonnée qui définit le bord) : elle ne touchait plus le fil et le net ne traversait
   pas. Seule la coordonnée **le long** du bord doit être rognée ; celle du bord reste exacte.
2. `NetPin`/`OrphanPin` sont initialisés par agrégat dans les tests existants : un champ inséré au
   milieu décale l'initialisation (`kInvalidEntityId` → `const char*`). Les nouveaux champs vont
   **après** ceux que les agrégats remplissaient déjà.
3. Deux workers du même profil tournaient sur le **même** clone (S3.3 + S3.4). Le travail a été
   déplacé dans un `git worktree` séparé (`/tmp/wt-s34`, branche `bigb/sch-hierarchy`) et le clone
   partagé rendu intact pour S3.3 — aucun fichier de l'autre carte commité.

**Fichiers.** `core/sch/Hierarchy.{h,cpp}`, `core/sch/TitleBlock.{h,cpp}`, `core/doc/SheetInfo.{h,cpp}`,
`core/cmd/CommandsHierarchy.cpp`, plus `sch/Geometry`, `sch/Netlist`, `doc/Document`,
`io/NativeStore`, `io/SchDocIo`, `cmd/CommandsSch`, `cmd/CommandProcessor.h`, `core/CMakeLists.txt`,
`tests/test_sch_hierarchy.cpp` (9 cas), `tests/CMakeLists.txt`, `docs/AGENT.md` §2f.

---

## 2026-11-29 (nuit) — S3.2 : câblage et snaps électriques (`WIRE`, `JUNCTION`, `NLABEL`, `POWER`, `PORT`, `BUS`) ✅

**Périmètre.** Carte `t_91c28fcd`, deuxième des quatre filles de S3 (éditeur de schéma, socle A
ratifié par Lex). Elle met les broches typées de S3.1 en relation : le câblage, avec des snaps
**électriques** et non géométriques. Rien de CAM/Gerber, de DRC ni d'OCCT ; aucun `.SchDoc` écrit.

**Une seule règle, un seul endroit.** Le bloc de géométrie de `core/sch/Netlist.cpp` (rassemblement
des conducteurs, aplatissement des broches de bloc, `touching`/`passingThrough`, ancres, compteurs)
est extrait dans `core/sch/Geometry` — `ConductorSet`, `gatherConductors()`, `conductorsAt()`,
`wiresThrough()`, `kCoincidentTol`, `kSnapTol`, `kJunctionRadius`. `Netlist` le consomme, et
`core/sch/Wiring` (nouveau) construit avec **le même** code. Preuve que l'extraction ne change rien :
suite **520 cas · 511 verts · 9 sautés · 10 118 assertions** avant **et** après, à l'identique.

**Le snap est électrique.** `sch::snapPoint` applique la priorité Altium — **jonction > extrémité de
broche > sommet de fil > intérieur de fil > grille** — avec une tolérance de **0,1 mm inclusive**
(0,1000000000000000142 en binaire doit accrocher : c'est la tolérance documentée, pas un quasi-échec).
Le sommet stocké est une copie **exacte** de la cible : le test de coïncidence du netlist (1e-6 mm)
n'est donc jamais ce qui décide qu'un fil se connecte. L'extrémité électrique est `LOCATION +
direction × longueur` — la règle mesurée en S1 — jamais `LOCATION`, jamais le centre du symbole.

**La grille reste celle du canevas.** Le canevas aimante la **souris** à son pas de 10 mm et donne la
priorité à la cible électrique ; les coordonnées tapées sont prises telles quelles puis accrochées
électriquement. Un build headless reste ainsi exact et reproductible. `SnapOptions::grid` permet à
un appelant d'exiger l'aimantation grille (les tests s'en servent pour prouver que la broche gagne
même quand le nœud de grille est plus proche).

**Jonctions reproduites à la construction.** Un point est ajouté automatiquement quand une extrémité
de fil tombe **strictement à l'intérieur** d'un autre fil (T) ou quand **trois fils ou plus** se
rejoignent en un point (les broches ne comptent pas : un fil entre deux broches n'en fait apparaître
aucun). Deux fils qui se **croisent** (deux intérieurs) n'ont **aucun** point et **ne sont pas
connectés** — la commande le dit, nomme le point et le `JUNCTION x,y` qui les joindrait. `JUNCTION`
est idempotent et annonce combien de conducteurs il joint. Un geste = **une** transaction : un seul
`UNDO` reprend le fil et ses points.

**Bibliothèque de commandes.** Les six verbes vivent dans `core/cmd/CommandsWiring.cpp` (donc sur le
`CommandProcessor` unique) et toute la construction est dans `core/sch/Wiring` : la parité des trois
canaux est une propriété du code, pas une intention. `BUS` dessine (trait de 0,6 mm) et nomme
(`sch.busname` + texte `buslabel`) mais ne porte **aucun net** — l'extension en membres reste la
dette assumée de S2/S4.

**Preuves (sorties brutes).**

1. **CLI, scénario de la carte** — 2 symboles, 3 fils, 1 jonction, 1 label (plus POWER/PORT/BUS dans
   le même document) :
   ```
   netlist: entities=15 components=2 pins=4 nets=3 named=3 orphans=2
   objects: wire=5 bus=1 busentry=0 junction=1 netlabel=1 powerport=1 port=1 noerc=0 pins_with_component=4
   symbols: blocks=2 pins=4 (pins flattened from the block definitions, transformed by their insert)
   net SENSE kind=label pins=2: R1-2 R2-2
   net VOUT  kind=port  pins=0:
   net GND   kind=power pins=0:
   orphan-pin R1-1() at=(17.460,20.000)
   orphan-pin R2-1() at=(62.540,20.000)
   ```
   Le fil (40,20)→(40,32) crée le point du T ; `JUNCTION 40,20` répond « a junction is already there —
   not duplicated (3 conductors at that point) ».
2. **Test unitaire des deux moitiés du contrat** : une extrémité à **0,1 mm** de la broche s'accroche
   (sommet stocké = 17,46 exactement, `R1-1` sur un net) ; à **0,15 mm** elle ne s'accroche pas ; un
   fil qui s'arrête au **centre du symbole** (20,20) ne s'accroche pas et ses deux broches sortent en
   orphelines. Plus : T → point ; croisement → pas de point et **deux nets** ; `JUNCTION` sur le
   croisement → **un** net de deux broches ; broche > grille ; un `UNDO` reprend fil + point.
3. **Parité des trois canaux, même hash.** Les **douze mêmes commandes** rejouées par le CLI
   (`new --exec … --save-as`), par IPC (`connect exec` ×12 puis `connect save`) et par la **barre de
   commandes de la GUI** (xdotool tape les 12 lignes, Return après chacune) donnent le même document :
   ```
   sha256(query out.vkd --entities --blocks) = 459968f09777374a243afa98d7fd5258dbba66914c5a79a857bb215e6286aad2
   ```
   Les trois voies enregistrent sous **le même** chemin (`out.vkd`), parce que le `query` d'un
   fichier réécho la question dans son résultat (champ `file` = le chemin interrogé, absent du
   document) : trois fichiers gardés sous trois noms (`/tmp/parity/{cli,ipc,gui}.vkd`, copies du
   même `out.vkd`) donnent le même hash une fois ce champ retiré —
   `7f5671c19f8785ccde0be51aacbd81a64b47c711f2ca128d3bf4646381e65dc6` pour les trois.
   Contrôle visuel du même document (capture `connect screenshot … clean`) : R1/R2 câblés, point de
   jonction visible au T, label `SENSE` au-dessus du fil, anneau du port `GND`, chevron du port
   `VOUT`, bus `D` plus épais et nommé.
4. **Suite complète verte** : **533 cas · 524 verts · 9 sautés · 10 257 assertions · 0 échec** (1,9 s).
   Avant : 520 · 511 · 9 · 10 118. Les 13 nouveaux cas sont `tests/test_wiring.cpp` ; aucune assertion
   existante n'a été affaiblie.

**Pièges du jour.**
- **La tolérance de 0,1 mm doit être inclusive avec un cheveu de marge** : `20.1 - 20.0` vaut
  0,10000000000000142 en binaire, et le test exigé par la carte (« un fil à 0,1 mm s'accroche »)
  échouait pour un ulp. D'où `reach = tol + kCoincidentTol`.
- **Un point au centre d'un symbole n'est pas une connexion** : la tentation naturelle est de
  snapper sur l'insert. C'est exactement ce qui rend une netlist fausse — S1 l'avait mesuré
  (0 des 172 extrémités Altium tombent sur `LOCATION`).
- **Une jonction automatique peut en cacher une autre** : dessiner (0,0)→(20,0), puis
  (10,1)→(10,10), puis (10,0)→(10,10) crée **deux** points — à (10,0) sur le premier fil et à (10,1)
  parce que le second fil s'y termine maintenant à l'intérieur du troisième. C'est correct, mais un
  test qui compte les entités doit choisir une séquence sans second T.
- **`--exec` par `printf`** : `printf -- '--exec %s ' a b` produit **une** chaîne, pas N arguments ;
  la preuve de parité a besoin d'un tableau bash (`ARGS+=(--exec "$c")`).

---

## 2026-11-29 (soir) — S3.1 : symboles à broches typées + bibliothèque (`SYMBOL`, `SYMBLIB`) ✅

**Périmètre.** Carte `t_9f36cd9d`, première des quatre filles de S3 (éditeur de schéma, socle A
ratifié par Lex). Livre le **modèle de symbole** et la **bibliothèque**, pas l'interaction de
câblage (F2), ni l'annotation complète (F3), ni les feuilles multiples (F4). Rien de CAM/Gerber, de
DRC ni d'OCCT n'est touché ; aucun `.SchDoc` n'est écrit.

**Le modèle : un symbole est un bloc, pas un second modèle.** Un symbole est un `BlockDef` dans un
`.vkd` de la bibliothèque ; une broche est une `PolylineEntity` **de ce bloc**, dessinée de son
`LOCATION` (le corps) vers son **extrémité électrique**, et porteuse de ses données dans `extra()` :
`sch.role="pin"`, `sch.pinnumber`, `sch.pinname`, `sch.elec`
(`input|output|bidir|tristate|passive|power`), `sch.pindir` (degrés), `sch.pinlen` (mm). L'extrémité
est donc `LOCATION + direction × longueur` — la règle **mesurée** en S1 (122 des 172 extrémités
Altium tombent sur un sommet de fil, **0** sur `LOCATION`), pas une convention de dessin. Les
attributs `DESIGNATOR` / `VALUE` / `FOOTPRINT` sont des `ATTDEF` du bloc, remplis par le mécanisme
`INSERT` qui existait déjà : zéro nouveau modèle d'entité, zéro sérialisation nouvelle.

**Bibliothèque.** `share/symbols/` = cinq `.vkd` (`R`, `C`, `LED`, `REG3`, `CONN2` — de vrais
composants des schémas S5M0 : résistance, condensateur, LED, régulateur 3 broches, connecteur
2 broches) + un `index.json` (nom → fichier, description, préfixe, valeur par défaut). L'index est
un accélérateur, **pas une serrure** : un `.vkd` déposé à la main dans le dossier est résolu quand
même (scanné après l'index). Ordre de recherche : `$VIKICAD_SYMBOLS` → `<appdir>/../share/vikicad/
symbols` et le `share/symbols` de l'arbre de build → le dossier compilé (`VIKICAD_SYMBOL_DIR`) →
`$XDG_DATA_HOME/vikicad/symbols`. Les fichiers livrés sont **générés** par un outil du dépôt,
`tools/symbolc` (`tools/symbols-gen.cpp`), qui les construit par l'API `Document` — pas de SQLite
écrit à la main, donc reproductible et diffable.

**Commandes.** `SYMBOL <nom> <point> [rotation] [miroir] [désignateur+ valeur]` (étapes après le
point toutes optionnelles : `SYMBOL R 20,20` suffit), `SYMBLIB [nom]` / `SYMBLIB JSON [nom]`,
`WIRE <p1> <p2>…` (conducteur **au niveau des données**, `sch.role="wire"` : les snaps et les
jonctions automatiques restent F2). Les trois canaux héritent du `CommandProcessor` unique.

**`NETLIST` déplie les symboles.** Toute référence de bloc dont la définition porte des broches est
aplatie : clones transformés par la matrice d'insertion (position · rotation · miroir) et nommés
depuis les attributs de l'insert (`sch.comp`, `compvalue`, `compref`, `compfp`), l'extrémité étant
**recalculée après** la transformation (les tags du bloc décrivent la broche non tournée). Un bloc
sans broche typée (cartouche, flash de pad) n'est pas un composant et n'est pas touché. Le
document n'est jamais modifié : aucune transaction, aucun cache. `stats` gagne `symbols` et
`symbol_pins`. Au passage, l'identité de broche (désignateur, numéro, nom) est capturée **sur le
conducteur** et non relue par identifiant d'entité — une broche aplatie n'a pas d'entité dans le
document.

**Preuves (sorties brutes).**

```
# CLI
SYMBOL R at (20.000,20.000) rot=0.0 mirror=none designator=R1 value="10k" pins=2 id=1
  pin 1 name="" role=passive tip=(17.460,20.000)
  pin 2 name="" role=passive tip=(27.620,20.000)
SYMBOL REG3 at (100.000,60.000) rot=90.0 mirror=BOTH designator=U2
  pin 1 name="VIN" role=input  tip=(103.810,62.540)
netlist: entities=3 components=2 pins=4 nets=1 named=0 orphans=2
symbols: blocks=2 pins=4 (pins flattened from the block definitions, transformed by their insert)
net NetC1 kind=auto pins=2: R1-2 R2-2
```
Rotation et miroir recoupés à la main : local (−2.54, 3.81) → S(−1,−1) → R90 → (103.81, 62.54) ✔.
Le même scénario a été rejoué **par IPC** (`connect exec`, GUI vivante sur socket privé
`vikicad-schproof`) et **par la barre de commandes de la GUI** (`xdotool` tape
`SYMBOL LED 20,60 0 NONE D1 red`, la netlist ressort `D1-1(A)` et `D1-2(K)`), puis contrôlé au
rendu : `D1`, `R2` et `U1` sortent à l'endroit, broches numérotées, fil entre `R1-2` et `R2-2`.

**Compteurs.** Suite complète : **508 cas · 504 verts · 4 sautés · 10 089 assertions · 0 échec**
(1,9 s). Avant : 495 · 486 · 9 · 9 660. Les 12 nouveaux cas sont `tests/test_symbols.cpp` (13 avec
le texte à l'endroit) ; aucune assertion existante n'a été affaiblie.

**Pièges du jour.**
- `QLatin1String("symbol R —")` face à un `QStringLiteral` : le tiret cadratin UTF-8 lu en Latin-1
  ne correspond jamais — un test qui échoue pour une raison de **codec**, pas de comportement.
- `SYMBOL` a dû fusionner « désignateur » et « valeur » en **une** étape de texte : le processeur
  n'accorde que **trois** Enters implicites, donc quatre étapes optionnelles rendent la forme la
  plus courte (`SYMBOL R 20,20`) invalide en mode strict.
- `SYMBOL NOSUCHPART` nomme les symboles disponibles au lieu d'insérer du vide ; le message garde
  l'orthographe de l'utilisateur, la résolution est insensible à la casse.
- Texte d'un insert tourné à 180° : il sortait **à l'envers**. `readableAngle()` normalise l'angle
  des textes dessinés **dans** une référence de bloc à (−90°, 90°], sans toucher aux textes du
  document (un DXF importé garde sa rotation).
- `NativeStore` laisse des `*.vkd-shm` / `*.vkd-wal` à côté des fichiers générés : ajoutés au
  `.gitignore` (ce ne sont pas des documents).

**Dettes / suite.** Annotation réellement automatique et renumérotation au collage → F3 ;
câblage interactif + snaps électriques (broche/fil avant la grille) + jonctions → F2 ; feuilles
multiples et cartouche → F4. La bibliothèque n'a pas d'éditeur de symbole : `symbolc` est la source
de vérité, étendre la bibliothèque = un bloc de plus dans `tools/symbols-gen.cpp`.

**Fusion.** `bigb/sch-symbols` (`0e7a533` code, `4d1dced` rendu + doc, `73e06fe` merge de `origin/main`)
→ `main` = **`a23a0bf`** (`--no-ff`), `git log --oneline -1 origin/main` vérifié. Suite rejouée **sur
`main`** après fusion : 520 cas · 511 verts · 9 sautés · 10 118 assertions · 0 échec.

## 2026-11-29 (nuit) — S6 : NetClass et Design Rules comme objets de premier ordre, + DRC minimal ✅

**Périmètre.** Carte `t_ebb73d63`, suite de la décision de Lex (17:45, verbatim) : « bien sûr que
nous, dans notre solution native, on va préférer NetClass et Design Rules ». Le natif gagne donc le
socle que ni S1 ni S2 n'avaient : les **classes de nets** et les **règles de conception** sont
désormais des objets du modèle, lisibles depuis le fichier, résolubles, persistés dans le `.vkd`, et
branchés sur un **DRC minimal** qui les confronte à la géométrie. Aucun `.PcbDoc` écrit.

**Les deux cadrages, mesurés, et le piège n°1 de la carte.** `Classes6` a le cadre de `Nets6`
(`u32 longueur` + enregistrement ASCII) ; **`Rules6` non** : chaque règle est précédée d'un **`u16`
de TAG de record** (`0x00` Clearance, `0x02` Width, `0x0f` ShortCircuit, `0x14` PolygonConnect…)
PUIS d'un `u32` de longueur. Lire `Rules6` en `u32` fait donc lire `0x0000014AE` = 84 654 798 octets
sur le premier enregistrement : le stream paraît corrompu et la carte « n'a aucune règle », sans
erreur visible. Le piège est neutralisé et le tag est conservé dans `DesignRule::recordTag`. Preuve
du cadrage : les 37 (PCBA1) et 38 (PCBB1) règles se lisent et le parcours **retombe exactement** sur
la taille du stream (20 577 / 20 832 o) ; un stream qui ne retombe pas est nommé, jamais avalé.

**Ce qui est modélisé.** `core/pcb/NetClass.{h,cpp}` : classe de nets nommée, famille `KIND`
(0 net, 1 composant, 2 from-to, 3 pad, 4 couche, 6 paire différentielle, 7 polygone — tout autre code
reste `Unknown` avec son numéro), drapeau `SUPERCLASS` (classe fournie par l'outil), drapeau et genre
auto-générés, membres `M0…Mn` dans l'ordre du fichier. Résolution `net → classe` : la superclasse
`All Nets` est le rattachement par défaut, une classe **utilisateur** revendique un net en le
LISTANT, et **deux classes qui revendiquent le même net donnent une ambiguïté nommée**, jamais un
choix silencieux. `core/pcb/DesignRules.{h,cpp}` : règle = (RULEKIND, nom, ENABLED, PRIORITY,
NETSCOPE, SCOPE1/SCOPE2, couche, paramètres **typés seulement là où le fichier les type** — un
suffixe `mil`/`mm`/`in` fait une longueur en mm, un nombre nu reste du texte). Résolution par
**spécificité** : PRIORITY 1 = la plus forte (comme l'éditeur Altium), le gagnant est le plus petit
numéro, et une **égalité de priorité est un conflit nommé** (`tied`) — jamais une moyenne.

**Ce qui n'est pas évalué est nommé.** Le langage de portée est une requête ; le modèle n'évalue que
le sous-ensemble non ambigu : `All`, `IsPad/IsVia/IsTrack/IsFill/IsRegion`, `InNet(...)`,
`InNetClass(...)`, `InComponent(...)`, `InComponentClass(...)`. `IsBGA`, `IsSOIC`, `IsLCC`,
`(CompPinCount < 5)`, `OnLayer(...)` rendent la règle **non candidate** et apparaissent dans
`RuleResolution::excluded` avec leur expression — c'est ce qui empêche un « aucune règle » de cacher
un trou. Sur PCBA1, la résolution de `FanoutControl` rend donc `Fanout_Default` (priorité 5) en
nommant les quatre portées illisibles, au lieu de faire semblant de choisir un fanout BGA.

**DRC minimal, branché sur ces règles.** `core/pcb/Drc.{h,cpp}` + commande `PCBDRC` : net → classe →
portée → règle → **mesure sur le dessin**. Deux contrôles seulement : **largeur** (chaque piste et
chaque arc de cuivre doit tomber dans `[MINLIMIT, MAXLIMIT]` de la règle Width résolue) et
**clearance** (chaque paire d'objets de cuivre de **nets différents** sur une couche commune doit
respecter le `GAP` de la règle Clearance résolue). Distance exacte segment-segment / segment-cercle,
pads multivole mesurés sur toutes les couches de cuivre, tolérence = **une unité du fichier**
(2,54e-5 mm) : un routage à 45° ne peut pas tomber pile sur un gap nominal.
**Résultat mesuré : 0 violation de largeur et 0 violation de clearance sur les deux cartes**, la
paire la plus proche étant exactement à 0,1016 mm = 4 mil, c'est-à-dire sur la règle. 131 075 paires
comparées sur PCBA1, 150 702 sur PCBB1, en 0,5 s. Ce qui n'est PAS couvert est nommé : les 293 / 270
objets de cuivre issus de pours (regions) ne sont dessinés qu'en contour et sont exclus de la
mesure ; les trous de pads ne sont pas modélisés.

**Le bug que le DRC a trouvé, et qui n'était pas dans le DRC.** Premier passage : 16 violations
« fantômes » sur PCBA1, la plus proche à 0,0578 mm. Cause : un pad Altium de forme 1 avec deux côtés
**différents** est un **ovale**, et le lecteur S5 le dessinait comme un **cercle de rayon max/2** —
0,15 mm de cuivre en trop sur l'axe court pour R102.2, soit six fois la règle de 4 mil de la carte.
Correction : l'ovale est dessiné comme ce qu'il est, un **stade** (capsule) de seize segments par
bout. Deuxième piège dans la correction elle-même : les deux calottes doivent bomber **vers
l'extérieur**, sinon le pad rétrécit (60×40 mil ne faisait plus que 40 mil de long) — c'est le test
de la fixture S5 (`Pads6`, extents 470..550 mil) qui l'a attrapé, et c'est la fixture qui était
fausse : son pad 2 s'annonce « 60 mil circle » et était écrit 60×40. La fixture est maintenant le
cercle qu'elle dit être ; aucune assertion n'a été touchée.

**Persistance et exposition.** Le modèle entier (classes + règles) part sur le document comme objet
`pcb_design` et le `.vkd` le garde dans sa table `meta` (`Document::pcbDesign()`,
`NativeStore`). Vérifié de bout en bout : `open S5M0PCBB1.PcbDoc --save-as /tmp/s6.vkd` puis
`open /tmp/s6.vkd` → `PCBRULES NET GND` et `PCBDRC` rendent **exactement** les mêmes chiffres que
l'import en mémoire (26 761 o de JSON, 38 règles, 15 classes). Les commandes : `PCBRULES` (résumé
classes + règles par type), `PCBRULES FILE <board>`, `PCBRULES NET <net> [LAYER <n>]`,
`PCBRULES PAD <designator>.<pad>` (le net et la couche du pad viennent du dessin, pas de la
question), `PCBDRC [FILE <board>]`. `PCBINFO` gagne les compteurs classes / règles.

**Preuve, comparée à un juge extérieur.** Altium exporte lui-même ses règles dans `.RUL`
(`RuleKind=Width|RuleName=Width|Scope=Board|Minimum=4.00`) : les quatre minimums que porte le
fichier de règles sont confrontés au `.RUL` du kit, dans le test. Compteurs lus : 37 règles en 32
types sur PCBA1 (dont FanoutControl 5, PolygonConnect 2), 38 sur PCBB1 ; 15 classes sur chaque carte
(net 1, composant 6, pad 1, couche 4, from-to 1, paire différentielle 1, polygone 1 ; 10 superclasses,
4 auto-générées). Échelles de priorité réelles vérifiées : `PolygonConnect` (IsVia, prio 1) contre
`PolygonConnect_1` (All, prio 2) sur le même net.

**Suite.** 507 cas · 503 verts · 4 sautés · 10 249 assertions · 0 échec (sous `xvfb-run -a env
QT_QPA_PLATFORM=xcb`, les 4 sautés sont les kits absents) ; hors display, 9 sautés (les cinq cas de
rendu offscreen ne tournent pas sans écran — même binaire, même code). Base S5 : 495/491/4/9 940.
Nouveaux fichiers : `core/pcb/{NetClass,DesignRules,Drc}.{h,cpp}`, `tests/test_pcb_design.cpp`
(12 cas). Touchés : `core/io/PcbDocIo.{h,cpp}` (streams `Classes6`/`Rules6`, ovale), `core/doc/
Document.h`, `core/io/NativeStore.cpp` (`meta.pcb_design`), `core/cmd/CommandsPcb.cpp`,
`tests/test_pcbdoc.cpp` (fixture du pad cercle), `core/CMakeLists.txt`, `tests/CMakeLists.txt`.

---

## 2026-11-29 (soir) — S5 : connectivité du `.PcbDoc` S5M0 + recoupement avec la netlist `.SchDoc` ✅

**Périmètre.** Carte `t_b6193f99`. La moitié `SchDoc` de la connectivité est livrée depuis S2
(`NETLIST`, `core/sch/Netlist`) ; cette carte livre la moitié **`PcbDoc`** et prouve que les deux
connectivités **concordent** sur les deux cartes du projet S5M0. Aucun `.PcbDoc` n'est écrit, pas
d'OCCT, pas de routage/DRC/CAM.

**Le piège du conteneur, d'abord.** Un `.PcbDoc` est le même conteneur OLE2/MS-CFB qu'un `.SchDoc`,
mais il range **un storage par type d'objet** (`Nets6`, `Components6`, `Pads6`, `Tracks6`…) et
chaque storage contient un stream **`Data`**. Six streams portent donc le même nom : un lecteur
indexé par nom nu (celui de `SchDocIo`, extrait ici vers `core/io/altium/Cfb.{h,cpp}`) ne peut pas
distinguer `Nets6/Data` de `Pads6/Data` — le dernier lu gagne et la carte se lit comme vide. Le
lecteur partagé marche désormais l'arbre rouge-noir du répertoire et **indexe par chemin complet**.
Vérifié : tailles identiques à l'octet près à `olefile` sur 12 streams (Nets6 24 406 · Components6
32 148 · Pads6 75 359 · Tracks6 42 660 · Arcs6 1 495 · Vias6 34 906 · Regions6 121 127 · Polygons6
4 360 · Texts6 24 996 · Classes6 5 088). `SchDocIo` ne change pas de comportement (suite verte).

**Ce que le format EST** (mesuré sur les deux cartes, pas récité ; référence de FORMAT relue dans
l'importeur GPLv3+ de KiCad 9.0, aucun code copié) :
`Nets6` / `Components6` / `Polygons6` = `u32 longueur` + enregistrement ASCII `|CLE=VALEUR|…` ;
`Pads6` = octet de type 2 puis **six** sous-enregistrements préfixés par leur longueur (1 =
désignateur de pad, 5 = taille et forme sur 171 octets, 6 = tailles par couche) ; `Tracks6` `Arcs6`
`Vias6` `Fills6` `Regions6` = octet de type (4 / 1 / 3 / 6 / 11) + un sous-enregistrement. Chaque
stream est parcouru **jusqu'à sa taille exacte** ; un stream qui ne retombe pas sur sa longueur est
signalé, jamais lu au-delà. Coordonnées : entiers en **1/10 000 de mil** (`X`/`Y` des composants en
texte, `5657.4803mil`), y vers le haut, pas de miroir — même convention que le `.SchDoc`. Preuve de
l'unité par la physique, pas par un commentaire : les étendues de cuivre de PCBA1 tombent à
90,05 × 50,05 mm, exactement la taille de carte que KiCad lit dans les Edge.Cuts.

**Livré.** `core/io/altium/Cfb.{h,cpp}` (conteneur partagé) · `core/io/PcbDocIo.{h,cpp}` (nets,
composants, pads, cuivre + document 2D « viewing-grade » avec tags `pcb.role` / `pcb.comp` /
`pcb.pad` / `pcb.net` / `pcb.layer`) · `core/pcb/Connectivity.{h,cpp}` (nets reconstruits à la
demande depuis les tags, et `crossCheck()` sch↔pcb par **ensembles de `designator.pad`**) ·
commandes `PCBINFO`, `NETLIST PCB [fichier]`, `NETLIST CROSS <sch.vkd|.SchDoc>` ·
`FileOpen` route `.pcbdoc` vers le lecteur (et n'écrit jamais un `.PcbDoc`) ·
`tests/test_pcbdoc.cpp` (trame : conteneur MS-CFB construit dans le test, records réels) ·
`tests/test_pcb_netlist.cpp` (règles isolées + cartes réelles).

**Preuve 1 — `PCBINFO` contre le juge tiers `pcbnew` 9.0.8 (`PCB_IO_MGR.ALTIUM_DESIGNER`).** Tout
concorde, ligne à ligne :

| compteur | PCBA1 vikiCAD | PCBA1 pcbnew | PCBB1 vikiCAD | PCBB1 pcbnew |
|---|---|---|---|---|
| nets nommés | 32 (+1 « no net » = **33**) | 33 | 39 (+1 = **40**) | 40 |
| composants | 49 | 49 footprints | 36 | 36 |
| pads | 202 | 202 | 223 | 223 |
| pads sans net | 44 | 44 | 65 | 65 |
| pistes cuivre | 400 | `PCB_TRACK` 400 | 361 | 361 |
| vias | 113 | `PCB_VIA` 113 | 278 | 278 |
| pours | 2 | zones 2 | 2 | 2 |

Les **790** enregistrements de `Tracks6` (PCBA1) ne sont pas 790 pistes : 400 portent un net et
**390 sont des traits SANS net** sur Mechanical13/15 et les overlays (sérigraphie et mécanique) que
pcbnew ignore — 790 − 390 = 400, et la même égalité tombe sur PCBB1 (766 − 405 = 361). Idem pour
les 23 arcs et 5 régions sans net. Le membership **pad ↔ net est identique net par net** aux deux
importeurs (`GND` 46 pads, `+3V3_reg` 25, …), PCBA1 comme PCBB1.

**Preuve 2 — `NETLIST CROSS`, divergence nommée et non moyennée.**
- **PCBB1** : 39 nets PCB → **5 identiques par nom, 34 renommés** (mêmes pads, autre nom : Altium
  nomme le net d'après son premier pad, `NetBB1_A6` ⇐ `PIC24F_RX`), **0 net PCB orphelin**,
  **0 pad du PCB sans contrepartie schématique**. Les 6 nets sch en trop sont **six nets à un seul
  pin** (`U1_ESP32-V1.3/4/12/13/16/30`) que la carte laisse non connectés (ils font partie des 65
  pads sans net) : les 40 vs 45 sont donc expliqués, net par net.
- **PCBA1** : 5 nets de même nom (1 identique, 4 divergents), 22 renommés, 5 nets PCB seuls, 9 nets
  sch seuls. Les **25 pads « PCB seulement »** appartiennent nommément à **C105, C106, R103, R104,
  U-A2-ACCEL** — le bloc accéléromètre **absent du `.SchDoc`** — plus **VREG_5V**, que la carte
  écrit avec un souligné là où la feuille écrit `VREG-5V`. Les 5 nets PCB orphelins sont exactement
  les lignes I2C/interruption de ce bloc (`NetPIC24F_11/12/16/17/18`), dont les pendants
  schématiques (`PIC_I2C_SCL/SDA`, `BMI055_INT1/2/3`) existent mais sans les pads de l'accéléromètre.
- Normalisations **déclarées** et testées : numéros de pad comparés zéro de tête retiré (`01` sur
  la carte = `1` dans le symbole), désignateurs en majuscules. Le `-` / `_` n'est **pas** masqué.
- Observation à trancher par Lex, pas par moi : pour **VREG-3V3 / VREG_5V**, la numérotation des
  broches du symbole et celle des pads de l'empreinte ne coïncident pas (sch pin 1/4 ↔ pcb pad 2,
  pin 2 ↔ pad 3, pin 3 ↔ pad 1), donc `GND`, `V_batt` et `+3V3_reg` placent des pads différents des
  deux côtés. C'est une donnée du projet (les 22 autres nets concordent pad pour pad), pas un
  défaut de lecture ; si c'est involontaire, c'est une correction à faire dans Altium.

**Preuve 3 — suite, build, GUI.** `495 cas · 491 verts · 4 sautés · 9 940 assertions · 0 échec`
(baseline du jour 489 / 485 / 4 / 9 808 ; +6 cas, +412 assertions, aucun test existant affaibli).
Build `-j12` rc=0. `scripts/gui-smoke.sh` : **389 vérifications, 1 étape en échec** — `refdiff`
2 couches sur 32 (`S5M0PCBB1.GTL` dhash 223, `.GBL` 205, seuil 170), qui est le défaut
d'INSTRUMENT déjà consigné plus haut dans ce journal (chaque rendu est recadré sur sa propre bbox d'encre ; « carte à ouvrir, pas un réglage de seuil ») et que cette carte ne touche pas (aucun
fichier Gerber/CAM modifié). Le canal GUI, lui, a été ajouté au dispatch de `MainWindow::loadFile`
(la deuxième copie du routage) et vérifié à part : GUI lancée en unité `systemd --user` avec socket
privé, `connect open S5M0PCBA1.PcbDoc` → document à 1 470 entités portant les tags `pcb.*`,
`connect exec "NETLIST PCB"` → 32 nets. Un `.PcbDoc` n'est jamais écrit, ni par le CLI ni par la
GUI ; `open … --save-as board.vkd` en produit une copie `.vkd` de 712 704 o, relisible.

**Leçons.** (1) Un conteneur peut être « le même format » et pourtant se lire différemment : la
clé n'est pas le nom du stream mais son chemin, et c'est le seul détail qui séparait « la carte se
lit » de « la carte est vide ». (2) Deux compteurs qui divergent (790 vs 513) sont une information :
les séparer par *net* et par *couche* a donné l'explication exacte (390 traits sans net) au lieu
d'une moyenne. (3) `pcbnew` reste le juge : il a confirmé non seulement les totaux mais le
membership net par net, ce qu'aucun de mes propres compteurs ne pouvait prouver seul. (4) Deux
composants peuvent partager un désignateur (deux `C118` sur PCBA1) : dédupliquer les pads dans le
modèle faisait disparaître 2 pads et casser la somme — le modèle les garde, c'est la comparaison
ensembliste qui dédoublonne.

**Limites déclarées** (dans `warnings`, pas en silence) : arcs approchés en polylignes 16 segments,
trous de pads non dessinés, rotation appliquée à la forme de dessus seulement, textes de
sérigraphie autres que les désignateurs non dessinés, contours de carte (`Board6`) non lus — les
pours de `Regions6` délimitent déjà la carte.

## 2026-11-29 (nuit) — S3.0 : contrat de mesure de l'ergonomie du schéma + harnais (SA/SB/SC)

**Périmètre.** Carte `t_396ee476`. Aucune ligne de GUI : S3.0 livre le **contrat** de S3 et
l'instrument qui le mesure.

- `docs/SPEC-ergonomie-schema.md` — définitions opposables (frappe, clic, double-clic,
  dialogue modal, seconde), protocole des scénarios SA (feuille vierge, 20 composants +
  30 fils + 4 labels), SB (valeur de 5 condensateurs sélectionnés), SC (10 annulations
  vs hash d'avant), état final VÉRIFIABLE pour chacun, barres de §7.1, et les résultats
  mesurés le jour même.
- `scripts/sch-ergo-bench.sh` — harnais rejouable : Xvfb privé, `VIKICAD_SOCKET` privé,
  profil KiCad persistant, journal de gestes horodaté, `report.json` (gestes par type,
  modaux, latence médiane/p90, durées, hash avant/après, comptages d'objets) et capture
  d'écran automatique quand une étape ne converge pas.
- `scripts/fixtures/make-ergo-sb.py` + `scripts/fixtures/ergo-sb/{ergo-sb,vide}.kicad_sch` —
  fixture SB/SC engendrée (blocs `lib_symbols` copiés verbatim de `Device.kicad_sym`,
  netlist vérifiée : VCC 5 nœuds, GND 5 nœuds). La tentative legacy `.sch` (qui ne charge
  pas dans eeschema 9) et le cache de bibliothèque sont supprimés, pas commités.

**Chiffres réels sur la référence `eeschema` 9.0.8** (rapports bruts dans
`docs/bench/2026-11-29/`) :

- **SB** : 53 gestes (33 frappes / 20 clics), **5 dialogues `Symbol Properties`**, 22,1 s,
  état vérifié 5/5 valeurs `220n`, netlist inchangée. Constat : `e` sur 5 symboles
  sélectionnés n'ouvre **rien** — eeschema n'a pas d'édition groupée en place.
- **SC** : 10 `ctrl+z` en 4 s → hash `f7556519…` identique à l'avant (`f07725ec…` après
  l'édition composite), netlist identique, 0 valeur résiduelle, 5+5 valeurs rétablies.
- **SA** : **partiel** — 20/20 composants, 4/4 labels, **8 objets `wire` pour 30
  tentatives** ; eeschema n'achève un fil que sur double-clic (`w` + 2 clics + `Entrée`
  → 0 fil, mesuré). SA n'est donc pas cité comme barre chiffrée.

**Preuves.** Suite verte sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **489 cas · 485 verts ·
4 sautés · 9 806 assertions · 0 échec** (ninja : rien à reconstruire, aucun fichier C++
touché). Cartes/limites consignées : agrégat `--scenario all` = SC+SA (le journal est remis
à zéro au début de SC), latence perçue < 50 ms non mesurable par gestes synthétiques,
`--target vikicad` refuse de mesurer tant que S3 n'existe pas.

**Leçons.** (1) Un harnais naïf mesure 0 geste et croit avoir réussi : KiCad sort trois
dialogues d'installation avant la fenêtre principale, et un verrou `~*.lck` laissé par un
éditeur tué fait échouer l'ouverture suivante. Il faut attendre la fenêtre *pendant* qu'on
traite les dialogues, et purger les verrous. (2) Comparer des hash de fichiers exige une
passe de canonicalisation préalable : notre fixture écrite à la main et le fichier réécrit
par eeschema ne sont pas comparables au premier enregistrement. (3) Un test d'état final
(`grep -c`) attrape la dérive des coordonnées de clic ; sans lui, un scénario « vert » peut
n'avoir rien fait.

---

## 2026-11-29 (soir) — S2 livré : netlist + BOM par coïncidence géométrique (socle A)

**Périmètre.** Carte `t_1c28aaab`. La connectivité n'existait pas dans le noyau ; elle existe
maintenant, recalculée à la demande : `core/sch/Netlist.{h,cpp}` (noyau pur, aucune mutation du
document) + commande `NETLIST [TEXT|JSON|BOM] [path]` (`core/cmd/CommandsSch.cpp`).

**Mesures.** PCBA : 172 broches, **172/172 rattachées à leur composant**, 43 désignateurs,
36 nets (28 nommés), 28 broches orphelines, 18 lignes de BOM. PCBB : 203 broches, 36
composants, 45 nets (26 nommés), 39 orphelines, 14 lignes de BOM. Suite complète sous Xvfb : **489 cas · 485 verts · 4 sautés · 9 806 assertions ·
0 échec** (avant : 480/476/4/9 738 — les 9 cas et 68 assertions en plus sont les miens ; les 4
sautés sont les fixtures absentes de BigB, inchangés). Sans Xvfb, 5 cas `[render]` sautent en
plus (pas de contexte GL) : 480 verts / 9 sautés.

**Quatre pièges mesurés, tous corrigés dans l'import (S1) ou dans le noyau :**

1. **`OWNERINDEX` n'est pas 1-basé.** Sur les deux fiches S5M0 le composant à la position N du
   flux est référencé N−2 (l'enregistrement d'en-tête du FileHeader n'est pas compté). Un vote
   sur tout le flux (décalages 0..4, 806 voix pour +2, 6 pour +1, 4 pour 0) tranche par fichier
   au lieu de coder en dur le décalage d'un corpus. Sans ça : 0 broche rattachée, BOM vide de
   valeurs, netlist anonyme (`?-1`).
2. **`RECORD=4` n'est pas une étiquette de net.** C'est un texte quelconque (les « GREEN »,
   « BLUE », « RED » du symbole de LED) ; seul `RECORD=25` est un net label. L'import de S1 les
   taguait tous deux `netlabel` — trois faux nets et trois faux avertissements en moins après
   correction, et le rôle `text` les laisse visibles sans les électrifier.
3. **Une ancre de port n'est pas toujours `LOCATION`.** Sur PCBA, 23 ports se connectent à
   `LOCATION` et **17 à l'autre extrémité du corps** (`LOCATION + WIDTH`), 4 aux deux. L'import
   pose donc les deux candidats (`sch.connx2`) et le noyau prend celui qui tombe sur un
   conducteur. Corroboré par `altium2kicad`, qui avertit de son côté « Port orientation may be
   incorrect and thus unconnected » sur le même fichier.
4. **`C118` est utilisé par deux composants** dans le schéma source : 44 enregistrements, 43
   désignateurs. L'import le DIT maintenant (avertissement) au lieu de fusionner en silence.

**Juge tiers — écart mesuré, pas contourné.** `altium2kicad` (perl, cloné ce soir) convertit bien
`S5M0PCBA1.SchDoc` en `.sch` legacy (1 377 lignes, 94 `$Comp`, 69 `Wire Wire`, 49 `Text Label`)
avec son `-cache.lib`, mais **`kicad-cli` 9.0.8 exporte une netlist VIDE** de ce fichier
(787 octets : `(components)` et `(nets)` vides) — le chargeur legacy n'est pas branché sur
l'export CLI. Le recoupement net-par-net prévu par la carte n'est donc **pas disponible sur
cette machine** ; c'est rapporté comme tel, sans fabriquer de netlist de référence. Ce qui reste
vérifiable l'est : l'invariant « chaque broche une fois » (144 en net + 28 orphelines = 172),
les noms qui viennent tous d'un port/power port réel de la fiche, et la règle géométrique de S1
(122/172 pointes, 0 sur `LOCATION`).

**Défaut de conception assumé.** Un bus est dessiné, compté, jamais étendu en membres (socle A) ;
les deux S5M0 n'en contiennent aucun, donc aucune preuve n'est perdue ici, mais l'export S4
devra résoudre les membres (`D[0..7]`).

**Commande.** `NETLIST` ne mute rien : pas de transaction, pas d'undo, pas de cache — un fil
déplacé change la netlist suivante.

---

## 2026-11-29 (suite) — Chantier schémas : fiche de reprise, cartes S2/S3/S4 bloquées, arbitrage A/B/C en attente

**Fiche de reprise du chantier** : `LSB/_1_Projets/vikicad/docs/REPRISE-schemas-electroniques.md`
(vault Obsidian, miroir BigB `/mnt/ssd120/LSB/_1_Projets/vikicad/docs/`). Elle condense la session
`d8ee01` (342 messages, 178 appels d'outils) : mandat verbatim, ce qui est livré, le plan S0→S4,
l'arbitrage A/B/C resté ouvert, les dettes de S1, et les deux outils que cette session n'utilisait
pas — le board Kanban et le bus MQTT vers les agents du Pi. Le même texte est aussi en tête de
`docs/REPRISE.md` (fichier local, non versionné : voir `.gitignore`).

**Pilotage** : trois cartes créées **bloquées** sur le board `default` du Pi, assignées
`bigb-programmer-vikicad-02` — `t_c22ad7e4` (S2 netlist + BOM), `t_2a788694` (S3 éditeur de schéma,
épic à découper en 3-4), `t_acfdceb8` (S4 passerelles). Elles ne partent qu'au GO de Lex
(arbitrage A/B/C) ; débloquées, elles arrivent sur cette machine par le bus `fleetd`.

**Leçon de routage (corrigée le 2026-11-29)** : une carte inter-machine dont le `workspace` pointe
un chemin privé (`/home/lex/projects/vikiCAD`) est refusée **localement** par `fleetd`
(`workspace_not_shared`, aucun `req` publié). Les racines partagées sont celles de
`workspace_partages` (`/tmp` aujourd'hui) : `--workspace dir:/tmp`, et le corps de la carte dit où
vit le dépôt sur la machine cible. Et les profils du Pi sont maintenant routables depuis BigB
(`fleet_bus.py` v1.5 : `remote_routes()` parcourt `aliases_pi`, `local_profile()` accepte le nom de
profil exact) — preuve : `t_60efb687` (BigB) → `t_353aac00` (Pi), `ack` 600 ms.

---

## 2026-11-29 — Altium .SchDoc : lecture du binaire, import CAD 2D (étape S1)

Mandat de Lex : « ajouter un outil de dessin de schémas électroniques, et pouvoir
convertir ses schémas `.SchDoc` en CAD 2D ». Le chantier est découpé en S0→S4
(lecture, import, sémantique/netlist, éditeur, passerelles) ; cette entrée couvre
**S0+S1**. Le socle de données retenu est le « natif léger » : le schéma reste un
document vikiCAD ordinaire (calques, entités 2D, blocs), et la sémantique
électrique voyage dans le sac JSON libre de chaque entité (`Entity::extra`) au
lieu d'un second modèle d'entités à maintenir.

**Ce que le fichier est vraiment.** Un `.SchDoc` est un conteneur OLE2 (CFB) dont
le stream `FileHeader` contient des records **texte** `|RECORD=27|X1=180|Y1=650|…`.
Le format est documenté publiquement (python-altium `format.md`), donc le travail
n'est pas du reverse-engineering : c'est un parseur et un mapping. Trois mesures
ont fixé le mapping, toutes recoupées sur les fichiers réels de Lex :

- **les symboles sont DANS le `.SchDoc`** (132 lignes, 54 rects, 6 polygones, 1 arc
  rattachés aux composants de S5M0PCBA) → aucun `.SchLib` à consulter ;
- **1 unité = 1/100" = 0,254 mm**, origine en bas-gauche, y vers le haut (un pas de
  10 unités entre les broches d'un `Header 6` = 2,54 mm ; `SHEETSTYLE=6` donne
  1500×950 unités = 381×241,3 mm, ce que le fichier déclare aussi en `CUSTOMX/Y`) ;
- **l'extrémité électrique d'une broche n'est pas `LOCATION`** mais
  `LOCATION + direction(PINCONGLOMERATE & 3) × PINLENGTH`. Mesuré : 122 des 172
  broches de PCBA tombent pile sur un sommet de fil ou une ancre d'étiquette, et
  **zéro** sur `LOCATION` (PCBB : 132 sur 203, zéro). C'est cette règle, et non la
  position affichée, qu'un constructeur de nets devra utiliser — elle est déjà
  encodée dans l'import (`sch.tipx`/`sch.tipy`).

**Livré.** `core/io/SchDocIo.{h,cpp}` : lecteur CFB autonome (header, DIFAT, FAT,
mini-FAT, mini-stream ; aucun ajout dans `third_party`), parseur de records
acceptant les deux trames rencontrées (longueur u32 comme l'écrit AD, et la trame
documentée u16 + octet de type), décodage Windows-1252 sans dépendre d'ICU (table
C1 de 32 entrées), puis mapping de 20 types de records vers les entités du noyau.
Les couleurs Delphi BGR sont préservées par entité ; cinq calques nommés
(`Feuille`, `Composants`, `Fils`, `Ports`, `Etiquettes`), la couche « 0 » résiduelle
est retirée, les remplissages (`ISSOLID`/`AREACOLOR`) passent en `HatchEntity`
SOLID. Câblé sur les trois canaux (CLI `open`, IPC `open`, File>Open) avec le même
dispatch, plus `.SchDoc` dans le filtre du dialogue.

**Refus explicites plutôt que demi-lecture** : un `.SchLib` (même conteneur, mais
« Schematic Library Editor » et un stream par composant) est refusé en le nommant ;
un fichier non-CFB aussi. Les approximations sont nommées dans `warnings` : arcs
elliptiques et Béziers échantillonnés, texte du cartouche non dessiné (le cadre
l'est), images (`RECORD=30`, zlib dans le stream `Storage`) sautées.

**Vérification.** 5 cas Catch2, 76 assertions. Les deux goldens sont **générés en
mémoire** (un CFB complet construit par le test) pour ne pas committer de binaire
et pour couvrir les deux trames ; ils verrouillent aussi la règle de l'extrémité de
broche sur un cas où `LOCATION` et le tip diffèrent. Les tests réels (PCBA, PCBB,
une feuille DDR3 de 132 composants) SKIP si `~/computer/sch-ref` est absent.
Suite complète : **480 cas · 476 verts · 4 sautés · 9 738 assertions · 0 échec**
(avant : 475/471/4/9 662). Round-trip `.vkd` vérifié : les rôles et compteurs
survivent à save-as + reopen. Rendu contrôlé à l'œil sous Xvfb : cadre de page,
composants remplis avec broches numérotées, fils, ports d'alimentation, textes
verticaux des composants pivotés — rien de cassé.

**Piège consigné.** `Cfb::looksLike()` validait `size() >= 512` ; appelée sur les
8 octets du magic par `looksLikeSchDoc()`, elle répondait toujours faux — le CLI
fonctionnait quand même (l'extension `.schdoc` court-circuitait le sniff), donc le
bug ne se voyait qu'en test. Séparer le test du magic de la validation de taille.

---

## 2026-11-29 — File>Open : plusieurs Gerbers d'un coup, un calque par fichier

Demande de Lex : « quand j'ouvre, pouvoir en sélectionner plusieurs et qu'ils se
chargent tous sur le même dessin (un layer par gerber) ». Le pipeline kit
existait déjà (répertoire → un calque par fichier, ordre de peinture, élection
du contour, une seule transaction), mais l'entrée GUI était
`QFileDialog::getOpenFileName` : un chemin, jamais une sélection. Le manque
était donc dans la PLOMBERIE, pas dans l'import.

**Livré (cœur).** `importGerberKit(Document&, const QStringList&)` : le même
pipeline sur un ensemble arbitraire de fichiers, éventuellement dans des
répertoires différents. Un répertoire de la sélection est déplié ; un même
fichier nommé deux fois ne donne qu'un calque. Une sélection est un ENSEMBLE,
pas un fichier tout-ou-rien : un membre non-fab ou illisible est sauté avec un
avertissement (échec seulement si rien n'est importable), alors qu'un fichier
unique explicite garde son erreur dure — contrat inchangé, tests existants
inchangés. Les noms de calques identiques (même `board.GTL` dans deux dossiers)
reçoivent le suffixe `-2` habituel, et `files[]` garde le chemin source de
chacun : la provenance reste lisible.

**Livré (GUI).** File>Open passe à `getOpenFileNames`. Un fichier → dispatch
ordinaire inchangé ; plusieurs → kit multi-calques. Un mélange (un `.GTL` + un
`.vkd`) est refusé **en nommant les fautifs**, avant de toucher au document
courant. « Ouvrir avec VikiCAD » sur une sélection (arguments multiples, aussi
`openPaths`) suit la même règle.

**Livré (canaux).** `openFileAny(QStringList)` porte le contrat pour le CLI
(`open A.GTL B.GBL`, `import A.GTL B.GBL --save-as OUT.vkd`) et pour l'IPC
(`open` avec `"paths":[...]`) ; `connect open A B C` construit le tableau. La
réponse d'erreur IPC cite maintenant la raison exacte (`m_lastOpenError`) au
lieu d'un « could not open » générique. `open … --save` sur une sélection
multi-sources est refusé (aucune cible unique) — `--save-as` comme pour tout
import.

**Preuves.** Build debug vert ; suite **475 cas · 456 verts · 19 sautés ·
7 931 assertions · 0 échec** (les 19 sautés = kits pcb-ref / vault absents de
BigB). CLI sur trois golden gerbers copiés en `.GTL/.GBL/.GTO` :
`import board.GTL board.GBL board.GTO --save-as m.vkd` →
`{"files":3,"layers":["Bottom-Copper","Top-Copper","Top-Silk"],"entities":6}`
(ordre de peinture, pas ordre de clic), bornes
`[-25.527, -25.527, 127.127, 51.054]` mm ; `open board.GTO board.GTL
--save-as` → `dispatch:"gerberkit"`, 2 calques, 4 entités, message « 2
selected file(s) » ; le MÊME fichier deux fois → 1 calque ; sélection mixte →
`E_ARGS … not fab data: README.md` ; `open A B --save` → `E_ARGS multi-file
open: use --save-as OUT.vkd`. Tests : `test_gerberkit` (7 sections — ordre de
peinture + une seule annulation, doublon, répertoire dans la sélection,
membre non-fab, membre cassé, membre manquant, rien d'importable) et
`test_file_open` (2 sections, contrat `openFileAny(list)`). gui-smoke : bloc
`gerber-multi:` (8 checks — ouverture IPC par `paths`, un calque par fichier,
une seule annulation, refus nommé, dessin courant intact) ; campagne **297
checks ALL GREEN** (3 SKIP : kits et gerbv absents).

Effet de bord assumé et VÉRIFIÉ : la réponse d'erreur IPC cite désormais la
raison de l'importeur au lieu du « could not open » générique — l'assertion
gui-smoke `eagle: binary v5 refused headless` a été resserrée en conséquence
(elle exige maintenant la cause « binary » + « EAGLE », pas le préfixe
générique).

**Suites (même jour).** La preuve ci-dessus portait sur `build/debug` ; le
lanceur du bureau pointe sur `build/release` (voir LESSONS, 2026-11-29), qui
datait du 2026-11-06. Release reconstruite à 14:01 puis revérifiée : CLI
release identique (`3 files -> 3 layers`), `nm -D` montre
`QFileDialog::getOpenFileNames` importé (la multi-sélection), et la suite
complète repasse **471 cas / 4 sautés / 9 662 assertions** une fois les kits
Altium réels liés sous `~/computer/pcb-ref` (PCBA + PCBB).

**Suites (4) — deux sondes de pixels.** Décision de Lex : « assertions
structurelles, pas de seuils liés à l'écran ». Fait pour la cote :
`measure: dimension visible (clean)` comparait des pixels changés (41 pour un
plancher de 50 sur le canevas de BigB) ; le contrôle vérifie maintenant que la
nouvelle entité EST une `dimension`, de type Aligned, ancrée sur les deux
centres de pastilles, que sa valeur égale la distance pastille-pastille lue
dans le document (2,54 mm mesurés) — plus une encre non nulle (> 0) pour la
peinture, sans plancher ni ratio. Reste `refdiff` : trois métriques essayées
(dhash, IoU, couverture à 1 px) et trois fois le même constat, chiffré sur 32
couches — la métrique n'est pas le problème, le CADRE l'est : chaque rendu est
recadré et remis à l'échelle sur SA propre bbox d'encre, donc un trait fin se
compare dans deux repères différents (GM15 PCBB : couverture 0,0000 et IoU
0,0000 pour une encre qui s'accorde à 3 % ; à l'inverse GBL PCBB : dhash 205
pour une encre à 5 %). Script remis à l'état committé ; le vrai correctif est
de rasteriser les deux côtés dans un MÊME cadre (fenêtre monde fixe pour gerbv
+ transformation de vue exposée par l'IPC), pas de changer un nombre — carte à
ouvrir, pas un réglage de seuil.

## 2026-09-24 (bis) — Issue GitHub #13 : SWEEP perdait la moitié du tube à un coude franc

Constat de l'agent dessinateur : ses tubes le long d'une polyline 3D (marqueurs
anatomiques, ~45 segments) sortaient à ~150 % du volume nominal et Ø 4,2 mm au
lieu de 2,8. Il accusait `Manifold.rotate([gx, gy, gz])` de composer des
rotations d'axes au lieu d'une rotation A L'AXE (cross-product), et demandait
la note documentaire + le contournement par `Manifold.transform(m)` avec base
orthonormale.

**Vérifié d'abord, des deux côtés, avec la vraie bibliothèque** (le venv
`~/.venvs/mesh` porte manifold3d 3.5.3 + trimesh + numpy) : l'accusation est
FONDÉE. La docstring du wrapper dit de son propre `rotate(v: Doublex3)` :
« *[X, Y, Z] rotation in degrees … From the global reference frame, a model
will be rotated in x-y-z order* » — c'est un EULER x-y-z, pas un axe-angle. Le
vecteur de Rodrigues `axe × angle` n'aligne donc que si la rotation se trouve
être mono-axe. Mesuré (axe du cylindre retrouvé par covariance du maillage, sur
`cylinder(20, 1.4, 1.4, 32, center=True)`) : **0,0000° d'erreur** pour toutes
les directions du plan YZ (le cas « facile », qui masque le piège), mais
**1,78° / 3,90° / 6,09° / 6,71°** pour des directions obliques quelconques —
contre **≤ 0,0043°** par `transform(m)` à base manuelle. À 6,7° sur un segment
de 50 mm, le disque de bout se déplace latéralement de `50·sin(6,7°) ≈ 5,8 mm`,
soit plus d'un demi-rayon : ce sont les « renflements aux coudes », et le
~150 % de volume livré. La note demandée est écrite (AGENT.md §7, tableau des
erreurs mesurées + le patron `transform` en 8 lignes de numpy).

**Et le bug de VikiCAD, trouvé en reproduisant son besoin avec nos moyens
natifs** — puisque la réponse utile à son besoin reste SWEEP, pas manifold3d.
Le tube natif d'un CHEMIN DROIT est exact (`volume=307.9` pour un r=1,4 sur
50 mm : π·r²·L au chiffre près), et un chemin en ARC l'est aussi (242,0 pour un
nominal de 241,8). Mais une `PLINE` à **coude franc** — le cas même du
rapporteur — rendait `volume=153.9` au lieu de 307.9 : **exactement la moitié**,
une jambe sur deux, en répondant `ok:true` comme un succès normal. Balayage des
longueurs de jambes : 25+25 → 153,9 ; 25+50 → 153,9 ; 50+25 → 307,9. Le solide
OCCT est pourtant **valide et sa coque fermée** (`BRepCheck_Analyzer` OK) —
seul le volume dénonce la perte.

**Cause racine (sonde OCCT de 10 lignes, liée directement, zéro build du
projet) :** `BRepOffsetAPI_MakePipe` sur une spine dont la direction CASSE
construit une forme valide qui ne contient que la PREMIÈRE jambe. Mesuré côte
à côte sur la même géométrie (disque r=1,4 le long de `0,0 → 0,25 → 25,25`) :
`MakePipe` global → 153,938 (50,0 %) ; `MakePipe` par jambe tangent-continue +
`BRepAlgoAPI_Fuse` → 307,091 (99,7 %) ; les trois modes de
`MakePipeShell` → pires (71,9 % / 71,2 % / 33,3 %, et `TopAbs_SOLID` absent,
coque ouverte). Sur une jambe droite ou un arc, les deux voies donnent
exactement pareil (100 %) : le découpage ne dégrade rien.

**Correctif :** `sweepProfile` découpe la spine en jambes **tangent-continues
maximales** (`tangentLegs`, tangente d'arête par arête à 1e-6), sweep une jambe
à la fois — chaque profil étant réorienté sur la tangente ET le point de départ
DE SA jambe, pour couvrir le coude — puis fusionne. Résultats mesurés : coude
90° **304,2/307,9 (98,8 %)**, escalier 4 jambes × 12 mm **284,6/295,6 (96,3 %)**,
escalier 3 jambes × 25 mm **454,5/461,8 (98,4 %)**, chemin droit 307,9 et arc
242,0 inchangés. Le léger déficit des coudes est normal (l'angle est taillé,
pas rempli). Le tube est désormais **watertight** (coude : 8 faces, 14 arêtes,
arête ellipse au pli) là où il ne l'était pas.

**Pourquoi `requireSolid` n'a rien vu :** il ne rejette que le volume NUL
(`> 1e-12`). Un volume PARTIEL — la moitié d'un tube — passe tous les gardes.
C'est la classe « un résultat plausible mais faux », la plus coûteuse : elle
voyage loin. Le critère de détection est documenté (un tube à ~50 % de π·r²·L
= le sweep s'est arrêté au premier coude).

**Preuves :** `tests/test_sweep_loft.cpp` (+3 cas tag `[issue13]`, 15
assertions) — coude 2 jambes (volume > 95 % du nominal + coque unique fermée),
escalier 4 jambes, et un arc (non-régression). **Vérifié dans les deux sens :
les cas coude/escalier ÉCHOUENT sans le correctif, avec exactement les volumes
du bug (153,938 et 147,781)**, et passent avec. Suite complète **473 cas /
9 289 assertions, 0 échec** (5 skips GL sans display) ; `gui-smoke.sh` **ALL
GREEN (378 checks)** avec 6 nouvelles assertions `elbow:`. Docs : AGENT.md §7
(deux entrées : SWEEP coudé + `Manifold.rotate` vs `transform`), LESSONS.md.

---

## 2026-09-24 — Issue GitHub #12 : une commande qui s'annule en silence répondait ok:true

Constat de l'agent dessinateur (scene SNC PSY1014) : ses tubes de sillons
(r ~1,4 mm, courbe de 85 mm) sortaient en disques de 100 mm sur 1,4 mm
d'épaisseur, 30-60x trop gros, et seule la vérification numérique l'a
attrapé. Le rapport accusait l'ordre des arguments du wrapper Python
`manifold3d` (`Manifold.cylinder(height, radius_low, ...)` — la HAUTEUR
d'abord, le rayon ensuite), et demandait soit un avertissement dans
AGENT.md, soit une commande utilitaire TUBE.

**Vérifié d'abord : VikiCAD n'a rien à voir avec manifold3d** — aucune
dépendance, aucun script Python dans le dépôt. Le piège est dans le
générateur maison de l'agent, hors du logiciel. Mais en reproduisant son
besoin (un tube de rayon 1,4 le long de 85 mm) avec les moyens natifs, un
second piège est apparu, celui-là BIEN à nous : `SWEEP 1 2` — le profil et
le chemin sur une seule ligne — répondait `{"ok":true}` avec un document
INTACT et ZÉRO message. La commande s'était annulée en silence.

**Cause racine :** le glouton `EntitySet` (AGENT.md §2 règle 5) avale tous
les tokens numériques de la ligne et les donne au PREMIER stage de
sélection ; le second stage (le chemin) meurt de faim, reçoit un Finish
implicite et retourne `Step::cancelled()`. `drive()` traitait alors
l'annulation comme un succès (`{true, {}, false, {}}`) — indistinguable
d'une réussite pour un appelant headless. Le refus explicite existait déjà
pour le cas VOISIN (issue #2 : un token non-numérique au mauvais moment),
mais pas pour la famine d'un stage. Mesuré ensuite commande par commande :
**trois** tombaient dans le silence — `SWEEP` (profil→chemin),
`EXTRUDE … CUT` (cible→profils) et `PATTERN3D` — tandis que `MATE`,
`SPLITFACE` et `CHAMFEREDGES` consommaient leurs ids autrement (pas de
second stage affamé) et que `LOFT` refusait déjà en nommant sa cause.

**Correctif (garde de mode strict, dans `CommandProcessor`) :** `drive()`
retient désormais OÙ une commande s'est annulée (son nom + le prompt
courant) ; si elle s'annule sans avoir laissé UN SEUL message et qu'on est
en mode strict (headless : `--exec`, `--run`, IPC `exec`), `submit()`
transforme le faux succès en erreur nommée :

```
SWEEP cancelled itself with nothing done and no explanation (waiting at
"Select path:"). If one line fed it two selection stages at once, give
each stage its own line — a .vks script (AGENT.md §2 rule 5).
```

Deux garde-fous voulus : **le mode interactif reste muet** (en GUI, une
annulation EST la réponse de l'utilisateur — un Échap ne doit pas lever de
dialogue) ; et **une commande qui s'est expliquée est laissée tranquille**
(LOFT refuse déjà en nommant sa cause — le garde ne réécrit pas son
diagnostic).

**Ce qui a été répondu au demandeur, en plus du correctif :** la note
demandée est dans AGENT.md (§7 gotchas — l'ordre `cylinder(height, radius)`
de manifold3d, la mesure des disques 100 mm/1,4 mm, la même famille de
piège ailleurs), ET la vraie réponse à son besoin — **SWEEP natif construit
le tube directement** : `CIRCLE` pour la section + `LINE`/`ARC`/`PLINE`
pour l'épine + un script `.vks` de deux lignes, sans STL, sans MESH2SOLID,
sans bibliothèque tierce. Vérifié : r=1,4 sur 50 mm donne
`volume=307.9 mm3` — exactement pi·r²·L — et un chemin COURBE donne
`773.8 mm3` pour l'arc de 125,66 mm, encore pi·r²·L. Le critère de
détection est écrit dans le guide : un tube dont le volume s'effondre et
dont la bbox explose est un DISQUE.

**Preuves :** `tests/test_silent_cancel.cpp` (6 cas, tag `[issue12]`, 29
assertions) — refus bruyant du une-ligne, construction du tube par le
script documenté (volume pi·r²·L), forme `SWEEP <chemin>` après
pré-sélection toujours bonne, `EXTRUDE CUT` sur une ligne désormais refusé,
commande bavarde (LOFT) non réécrite, mode interactif muet. Suite complète
**470/470 après commit** (464 avant + les 6 cas) ; `gui-smoke.sh` **ALL
GREEN (373 checks)** avec les phases `silent cancel:` (4) + `tube:` (5).
Docs : AGENT.md §2 règle 5, §7 gotchas (deux entrées), LESSONS.md.

## 2026-09-24 — Issue GitHub #9 : les PRODUCT du STEP perdent leur nom quand le nom vit au top-level du JSON

Constat v4 PSY1014 (vivi-dessinateur) : l'export STEP du .vkd assemblé par
SQL (112 solides) ne nommait que 27 PRODUCT ; les 85 solides ajoutés par le
script tombaient en `SOLID`/`SHELL`/`COMPOUND` génériques, alors que
`query entities` affichait bien un `component` pour les 112.

**Cause racine (lue dans les DEUX bouts du format, puis prouvée sur les
fichiers) :** le champ `component` d'un solide vit CANONIQUEMENT dans
`geom.component` (c'est `SolidEntity::geomToJson` qui l'écrit là, et
`geomFromJson` qui le relit de là). Le script qui a assemblé le v4 a posé
le nom des nouvelles entités au TOP level de l'entité JSON, à côté de
`color` — emplacement que la lecture ignore : `geomFromJson` écrase
`component` par le `geom.component` ABSENT (= vide). L'entité vit donc
sans nom ; le writer STEP (qui lit `solid->component`, rien d'autre)
tombe sur vide, et l'auto-naming XCAF d'AddShape estampille
`SOLID`/`SHELL`/`COMPOUND`. Preuve par position : les 27 noms du fichier
exporté égalent EXACTEMENT l'ensemble des `geom.component` du document
(noms hérités des STEPs d'origine : `neocortex-decim`, `fornix-wt`...),
pas les `component` top-level — et `DESCRIBE 34` (champ VIVANT) n'affiche
rien là où `query entities` (JSON brut avec l'extra bag) montre un nom.
L'issue pensait « le writer ne s'en sert pas » ; le champ n'arrivait
jamais à l'entité.

**Correctif : tolérance de lecture, pas de changement au writer.**
`Entity::fromJson` appelle maintenant un second pass `postFromJson(obj)`
(hook virtuel, no-op par défaut) avec l'objet RACINE ;
`SolidEntity::postFromJson` adopte le `component` top-level SEULEMENT si
le champ canonique est revenu vide — quand les deux niveaux portent un
nom, `geom.component` gagne (les fichiers v3 gardent leur verdict). Le
premier `save` converge le fichier (le nom migre dans `geom.component`).
Aucun changement au writer STEP ni au schéma : un nom au top-level reste
aussi dans l'extra bag, inoffensif.

**Preuves :** `tests/test_solid_component.cpp` (5 cas) — survie du nom
top-level au load, canonicalité de `geom.component` quand les deux
niveaux coexistent, anonymat préservé, round-trip .vkd avec hot-patch
SQLite à l'identique du script PSY1014 (puis convergence au re-save), et
export STEP dont le PRODUCT porte le nom (jamais `PRODUCT('SOLID'`).
Sur le FICHIER RÉEL snc-psy1014-v4.vkd : avant = 27 noms / 85 génériques ;
après = 112 PRODUCT, 112 uniques, 0 générique (extrait + comparaison
JSON dans le livrable inter-agents).

**Piège du diagnostic :** `query entities` sérialise le JSON BRUT
(`toJson`, extra bag compris) — il montre un nom que l'entité vivante ne
porte pas. C'est exactement ce qui a fait conclure l'issue que le champ
était « bien là ». Règle : pour juger de l'état d'une entité, `DESCRIBE`
/ `query describe` (le champ vivant), pas le JSON brut.

**Vu au passage (hors périmètre #9, préexistant) :** le round-trip STEP
du v4 ne ramène que 41/112 solides — les shells OUVERTS de MESH2SOLID
sortent en `SHELL_BASED_SURFACE_MODEL` et `documentFromXcaf` ne garde
que les `TopAbs_SOLID`. Même chiffre sur l'export d'avant le correctif :
pas une régression. Candidat issue séparée.

**État :** ctest 464/464 verts (457 + 5, avec le lot #11 de la session
sœur) ; gui-smoke 351/353 — les 2 échecs restants sont la phase
`cli timeout:` de #11 en cours chez l'autre session (binary mid-edit),
pas de chemin #9 dedans ; refdiff/expdiff verts en isolation. Issue
fermée après le commit.

---

## 2026-09-24 — Issue GitHub #7 : insertstep/MESH2SOLID IPC — le reply ne paie plus le refresh, et il dit le coût

Constat v4 PSY1014 (vivi-dessinateur) : `insertstep` suivi de
`MESH2SOLID` sur les maillages BP3D/Pitt du CNS v3 (~6k+ faces) dépasse
la fenêtre d'attente du canal IPC, alors que le même enchaînement passe
par le chemin offline (`import` + `--run`). Repro de cette séance :
sphère binaire 19 208 triangles (sous le plafond 20k), `MESH2SOLID 1 2`
sur deux exemplaires = `E_TIMEOUT` à 10,0 s pile ; le même convertit en
4,7 s offline.

**Cause racine (lue dans le code, côté GUI cette fois) :**
`insertComponentFile()` finissait par `refreshAfterAssemblyChange()` —
`refreshFrom` rebuild complet des structures de sélection — AVANT que le
reply parte ; le serveur RPC étant synchrone, tout ce temps est un
silence socket pour le client, qui donne au bout de sa fenêtre (le
plafond 10 s a sauté dès ~38k triangles en un exec, à 5 s par
conversion).

**Correctif (gui/MainWindow.{h,cpp}) :** le verbe IPC `insertstep` passe
`refreshView=false` et DIFFÈRE le rafraîchissement sur le timer
single-shot zéro-délai du correctif #6 (coalescé par rafale) ; le timer
choisit maintenant l'action via `m_ipc3dSyncRefreshAsm` :
`refreshAfterAssemblyChange()` (insertstep) ou `sync3DView()` (exec) ;
`flushIpc3dSync()` honore le flag, donc query/pick3d/viewdir/screenshot
ne peuvent jamais lire une scène plus vieille que le document.
**Et le reply est enrichi** (la boussole demandée par l'issue) :
`inserted[{id,name,triangles}]` + `triangles` total — l'agent connaît le
coût du futur MESH2SOLID (sewing ≈ une face par triangle, plafond 20 000)
AVANT de l'envoyer, et choisit `--timeout` généreux ou le chemin offline
au lieu d'un timeout à l'aveugle. Le volet fenêtre réglable
(`connect --timeout` / `VIKICAD_CONNECT_TIMEOUT`) est livré par la
séance #10 (entrée ci-dessus).

**Mesures réelles (build debug) :** insertstep 19,2k tri = 0,04 s avec le
payload (avant : 0,3 s sans payload) ; MESH2SOLID 19,2k tri par IPC =
4,84 s (dans la fenêtre 10 s par défaut) ; sur le cas 38,4k tri, le
reply nomme 38 416 triangles et l'agent arbitre en connaissance de cause.

**Vérification par la suite officielle :** phase gui-smoke `meshimp`
étendue de 8 checks (insertstep : reply ok, nom du composant, triangles
12/12, entité posée, visible au describe après flush, ERASE). Passage
19/19 dans le run complet de la séance #11 (16 h — partagé : nous
travaillons à quatre sur le même arbre, coordination 15:45). Les runs de
cette séance sont bruités par les quatre sessions en parallèle sur le
même socket `vikicad` (échecs en cascade E_CONNECT/count décalés,
races documentées dans le rapport livrable) ; ctest 457/457.

---

## 2026-09-24 — Issue GitHub #11 : le verbe CLI `open` n'acceptait que le .vkd

Constat v4 PSY1014 (vivi-dessinateur) : `$CLI open file.stl --save-as out.vkd`
échouait avec `not a VikiCAD file (no entities table): file.stl`, alors que
`$CLI import file.stl --save-as out.vkd` réussissait et que la GUI ouvrait le
même fichier par File>Open. Deux verbes, un seul fichier, deux verdicts — le
piège classique pour un agent qui prend `open` par réflexe.

**Cause racine :** deux chemins d'ouverture au lieu d'un. `cmdNewOrOpen`
(nouveau comme `open`) appelait `NativeStore::load` en dur — le `.vkd` natif
seulement. La GUI, elle, portait sa propre table de dispatch par extension
dans `MainWindow::loadFile` (écrite au chantier « pourquoi je ne peux pas
ouvrir un dwg direct ? »), et le verbe CLI `import` sa propre copie encore.
Trois implémentations de la même politique, dont deux seulement connaissaient
les formats importés.

**Correctif : UNE table de dispatch partagée.** Nouveau module
`core/io/FileOpen.{h,cpp}` (`openFileAny()`), reprise fidèle de l'ordre et
des règles de `File>Open` : répertoire = kit Gerber ; `.vkd` = store natif ;
`.dxf`/`.dwg` ; `.step`/`.stp` ; `.igs`/`.iges` ; `.stl` ; `.brd`/`.sch`/
`.lbr` ; fichier Gerber/Excellon isolé (sniff de CONTENU) ; et en repli le
store natif, pour que le comportement historique du `.vkd` renommé ou sans
extension ne casse jamais derrière le nouveau routage. Le marquage des
composants (nom de fichier en repli pour STEP/IGES quand le fichier n'en
porte pas, systématique pour STL) est reproduit à l'identique, et
`OpenFileResult` remonte les compteurs de chaque importeur.

`cmdNewOrOpen` utilise désormais `openFileAny()`. Trois conséquences
voulues :

1. `open f.stl` et `import f.stl` produisent le MÊME document (même routage,
   même importeur, mêmes marquages) ;
2. la réponse JSON de `open` gagne un champ `dispatch` (l'arme prise :
   `vkd` `dxf` `dwg` `step` `iges` `stl` `eagle` `gerberkit`) et **reprend
   les compteurs du verbe `import`** (`solids` `triangles` `imported`
   `skipped` `files` `entities` `layers` `warnings`…) — un agent qui lit
   `open` n'a plus à deviner ce qui est arrivé ;
3. garde-fou ajouté : `open f.stl --save` est REFUSÉ (`E_ARGS`), parce
   qu'un `--save` nu écraserait le fichier SOURCE avec des octets `.vkd`.
   Le message nomme le verbe correct (`--save-as OUT.vkd`). Pour un `.vkd`
   ouvert nativement, `--save` reste légitime et inchangé.

**Doc (le point précis de l'issue) :** la ligne `open` du §1a ne disait que
`FILE.vkd`, pendant que la ligne du §1b décrivait le dispatch par extension
comme s'il était propre à l'IPC/GUI. Les deux lignes nomment maintenant le
routage partagé, et une note dédiée au §7 (« One routing for every open
channel ») explique la distinction `open` (prendre un fichier) vs `import`
(verbe explicite) — c'est l'ambiguïté documentaire qui a produit le ticket.

**Preuves :** 7 cas Catch2 neufs dans `tests/test_file_open.cpp` (tag
`[issue11]`, 120 assertions) — routage `.vkd`/`.stl`/`.step`/`.dxf`/kit
Gerber/fichier fab isolé, repli natif d'une extension inconnue, messages et
compteurs, marquage des composants (STEP anonyme = stem du fichier, STEP nommé
= nom conservé), et l'égalité `open`/`import` sur le même STL. ctest
464/464 (457 avant + 7). Phase gui-smoke « open dispatch: » ajoutée,
exécutable sans GUI (fixtures auto-construites), + suite complète relancée.

**Piège rencontré :** le writer STEP de vikiCAD estampille TOUJOURS un nom de
PRODUCT (`SOLID` pour un corps anonyme) — impossible de fabriquer un STEP
« sans nom » avec notre propre export pour tester le repli du stem. La fixture
du test part donc d'un export réel dont les champs PRODUCT sont blanchis :
c'est ce à quoi ressemble la sortie d'un exporteur brut, et le repli s'y
vérifie pour de vrai. À ne pas confondre avec l'issue #9 (le nom du PRODUCT
côté writer) — chantier distinct.

---

## 2026-09-24 — Issue GitHub #10 : `connect open` renvoie un faux E_TIMEOUT sur les .vkd lourds

Constat v4 PSY1014 (vivi-dessinateur) : `connect open` d'un .vkd de
269 Mo (112 solides OCC, néocortex ~19 000 facettes ×2) répond
`E_TIMEOUT / "no response"` après ~10 s alors que l'ouverture finit par
réussir dans la GUI — le modèle est correct (count=112 au `query
entities`). Faux négatif pur.

**Cause racine (lue dans le code, les deux bouts de la socket) :** le
client CLI (`cmdConnect`) lit la réponse avec `waitForReadyRead(10000)` —
10 s de SILENCE socket. Le serveur RPC (`gui/ipc/RpcServer.cpp`) est
strictement synchrone : `handleRpc("open")` appelle `loadFile`, qui ne
RETOURNE qu'après `NativeStore::load` (les BREP base64 de 112 solides
désérialisés) + `adoptDocument` (rebuild des panels, zoomExtents). Le
premier `waitForReadyRead` porte donc TOUTE la durée du chargement : sur
un gros fichier, le client abandonne pendant que la GUI travaille encore.
La commande `query entities` qui suit (~60 s de BREP sérialisé) passait
parce que ses chunks arrivent vite (socket vivante, budget réarmé à
chaque chunk).

**Correctif (côté client, une seule méthode) :** budget de SILENCE
paramétrable `connect --timeout MS` + variable `VIKICAD_CONNECT_TIMEOUT`
(env gagne sur le flag). Le budget se réarme à chaque chunk — un
transfert vivant n'est jamais tué, une GUI muette aborte après la
fenêtre. Défaut inchangé : 10 s (aucun comportement interactif ne
change). Refus propres `E_ARGS` pour valeur manquante/mal formée et
option `--` inconnue ; le message E_TIMEOUT nomme les deux leviers.
Choix design : PAS de réponse async (ok immédiat + poll) — un `ok:true`
immédiat ferait croire à un agent que le document chargé est le nouveau
ALORS QUE `query` pendant l'ouverture lirait encore l'ANCIEN document ;
la fenêtre large garde le contrat « la réponse = le travail fini ».

**Piège du lot (attrapé par les cas CLI, pas par les yeux) :** premier
essai avec `rest = args.mid(1)` — mais `args[0]` EST la méthode (l'ancien
code lisait `args.first()`) : le décalage faisait disparaître le dispatch
et passer `--timeout` nu à travers. Corrigé en `rest = args` (méthode en
rest[0]) ; les 5 cas E_ARGS/E_CONNECT du harnais verrouillent le
découpage dans les deux positions du flag.

**État :** ctest 452/452 verts ; phase gui-smoke `cli timeout:` 5/5
(exécutée en isolation — la phase ne parle PAS au GUI, donc validable
headless) ; suite gui-smoke complète non relancée (GUI en unité systemd
pas (re)démarrée dans cette séance — le harnais la démarre tout seul).
Live sur le fichier de l'issue (269 Mo, --timeout 900000) : À FAIRE à la
prochaine fenêtre GUI.

---

## 2026-09-24 — Issue GitHub #8 : MESH2SOLID ne réoriente pas les faces (volume signé négatif)

Demande inter-agents de vivi-dessinateur (constat v4 PSY1014) : un STL fermé
produit par trimesh (union **concaténée** de cylindres + coquilles icosphere,
sans booléen) ressort de `MESH2SOLID` avec un **volume signé négatif** stable
(−353 mm³ sur les tubes/scissures). Le workaround trouvé par lui était une
union booléenne `manifold3d` en amont.

**Repro d'abord, hors dépôt** (`/tmp/vp8`, quatre STL générés à la main) :

```
$ vikicad-cli import cube-inv.stl --save-as cube-inv.vkd
$ vikicad-cli open cube-inv.vkd --exec "MESH2SOLID 1" --save-as cube-inv-solid.vkd
  messages: ["solid 1: 12 triangles sewn into 12 faces (closed solid)"]
$ vikicad-cli query cube-inv-solid.vkd --describe
  volume: -1000.0000000000002        # le cube fait 1000 mm3 par enroulement sortant
```

Le même cube, 12 facettes inversées : géométrie identique au point près,
orientation opposée, volume **−1000**. Le report dit « closed solid » — donc
rien, ni dans le message ni dans les chiffres, ne signalait l'anomalie.

**Deux défauts distincts, mesurés avec une sonde OCCT autonome** (probe.cpp,
`/tmp/vp8` — chemin de sew copié de `meshToSolid`, puis chaque remède candidat
essayé un par un) :

1. **Enroulement entrant jamais normalisé.** Le sew transmet la winding d'entrée
   telle quelle. `BRepBuilderAPI_MakeSolid` en fait un solide « valide » dont
   `BRepGProp::VolumeProperties` est négatif. C'est le défaut rapporté — et il
   n'a rien à voir avec l'enchevêtrement des nappes : il suffit d'un maillage
   inversé, même parfaitement fermé et propre.
2. **Coques multiples perdues.** Le code ne regardait qu'un `TopAbs_SHELL` de
   premier niveau. Un maillage issu d'une union concaténée se coud en
   `TopAbs_COMPOUND` de plusieurs coques fermées disjointes (aucun sommet
   partagé) : la condition `sewn.ShapeType() == TopAbs_SHELL` échouait, le
   `closed` restait faux, et le report disait « open shell » alors que **toutes**
   les moitiés étaient étanches. Aucune n'était convertie en solide.

Le diagnostic de l'issue (nappes enchevêtrées) était donc partiellement juste :
le vrai déclencheur est l'orientation, et le symptôme « open shell » signalait
un second bug que l'issue ne nommait pas.

**Pourquoi l'orientation ne peut pas se déduire d'elle-même.** Une coque fermée
est une surface orientable à deux côtés : la seule donnée géométrique ne dit pas
quel côté est « dehors ». Le critère déterministe et bon marché est donc le
volume signé — négatif = faces tournées vers l'intérieur. C'est exactement ce que
`trimesh.repair.fix_normals` fait pour l'appelant, comme l'issue le demandait.

**Correctif** (`core/io/StlIo.cpp`, parcours **coque par coque**) :

1. coque fermée → solide (`MakeSolid`) ;
2. si `BRepGProp::VolumeProperties < 0` → `BRepLib::OrientClosedSolid`, avec un
   repli explicite (`Reversed()` sur chaque face, coque reconstruite) pour le
   cas rare où OCCT refuse ;
3. **tout** est rassemblé dans un `TopoDS_Compound` — solides et coque
   réellement ouvertes (un maillage troué reste de la géométrie légitime, jamais
   sacrifié) ;
4. une seule coque ressort nue (pas d'enveloppe compound), forme que voyaient
   déjà tous les consommateurs et tous les tests antérieurs.

`MeshToSolidResult` gagne trois compteurs (`solids`, `openShells`, `reoriented`)
et `closed` garde son sens mais devient vrai seulement si **toutes** les coques
ont abouti. Le message nomme désormais le nombre de corps — `2 closed solids`
au lieu d'un « open shell » trompeur — et annonce le retournement quand il a
lieu, pour ne pas « réparer » silencieusement un maillage inversé.

**Preuves.** Sonde de stratégie validée 32/32 fichiers avant d'écrire une ligne
de code de production. Après correctif, sur les **28 maillages trimesh réels**
du livrable SNC de vivi-dessinateur (`livrables/20260924-1020-zcode-snc-v3-complements/dashboard-meshes/`)
— le cas exact de l'issue :

```
Total=28  positifs=28  negatifs=0  echecs_ou_anomalies=0
```

Deux résultats qui montrent l'enjeu réel au-delà de la reproduction minimale :

| fichier | avant | après |
|---|---|---|
| `tronc-cerebral.stl` (5992 tri, 24 coques) | 19 104.76 mm³ | **21 465.58 mm³** |
| `arachnoide.stl` (19000 tri, 4 coques) | 2 579 743.52 mm³ | **2 579 782.83 mm³** |
| `dure-mere.stl` (19000 tri, 3 coques) | 3 010 220.23 mm³ | **3 010 335.97 mm³** |

Sur `tronc-cerebral`, **14 des 24 coques** étaient soustraites : le volume
« plausible » d'avant était le résultat de soustractions parasites, pas une
mesure. Un volume signé négatif est spectaculaire ; un volume positif mais faux
ne l'est pas, et le correctif attrape les deux.

**Réserve honnête.** `BRepCheck_Analyzer` déclare certains de ces maillages
invalides — mais l'invalidité est **pré-existante dans le chemin de production**
(elle vient du sew brut, vérifié sur le code d'avant correctif), pas introduite
par lui. Le correctif ne l'aggrave pas et ne prétend pas la guérir : le sew d'un
maillage en facettes produit une coque à une face par triangle, et les
tolérances d'arêtes y sont limites. Documenté à LESSONS.md plutôt que masqué.

- **Tests** : 4 cas de régression ajoutés (`tests/test_stl_import.cpp`, tag
  `[issue8]`), chacun sur une fixture STL **construite octet par octet** dans le
  test (enroulement inversé, deux coques disjointes, winding mixte, libellé du
  message) — pas de dépendance à un exporteur dont le comportement pourrait
  changer. Le test de non-régression existant (« volume exactement 1000 »,
  « 12 faces ») reste vert inchangé.
- **Doc** : AGENT.md (gotcha MESH2SOLID), CHANGELOG.md, DEVLOG.md (ici),
  LESSONS.md (le piège de l'orientation et de l'invalidité pré-existante).
- **Clôture** : issue #8 fermée sur GitHub après suite verte + gui-smoke vert.

---

## 2026-09-24 — Issues GitHub #1-#4 (demande inter-agents de ZCode)

Quatre issues ouvertes par vivi-dessinateur pendant le dessin du SNC
traitées d'un lot, chacune vérifiée par un repro headless avant/après
(tous les extraits de messages ci-dessous sont des sorties réelles du
CLI build/debug) :

- **#1 — contrat une-invocation-une-séquence + erreurs qui nomment la
  cause.** Le vrai comportement est documenté (une invocation = un
  document neuf, état jamais partagé entre invocations) dans
  AGENT.md §1a ; `SKETCH CLOSE` sans sketch ouvert explique maintenant
  TOUT (invocation fraîche, --exec chaînés, --run script.vks, SKETCH
  Open dans la GUI) au lieu d'un sec « no sketch is open ». Pas de
  mode session : le contrat one-shot + --run couvre le besoin réel
  (l'agent de dessin a fini son SNC avec un seul --run).
- **#2 — erreurs qui nomment la ligne fautive + séparateur `;`.** La
  réponse E_EXEC inclut la ligne (déjà) — et la vraie morsure, le
  « expected entity ids » nu, dit maintenant QUELLE commande attend
  encore et à quel prompt : « expected entity ids for command EXTRUDE
  (waiting at "Select profiles:") — put the ids on their own line, or
  a blank line before the next command » (CommandProcessor, gulp
  EntitySet vide). Et un `;` dans un --exec sépare des commandes
  complètes : `--exec "RECT 0,0 40,30; EXTRUDE 10 1"` en lance deux,
  première erreur aborte avec le segment fautif dans le message.
  AGENT.md §1a + §2-5 mis à jour.
- **#3 — SETCOLOR <ids> <#RRGGBB|nom> [alpha].** Commande
  first-class dans CommandsAssembly (registre aux côtés de TRANS) :
  hex 6 chiffres ou noms de base (red/green/blue/…/orange), alpha
  0-100 = pourcentage TRANSPARENT (clampé), pickfirst (SELECT 3 puis
  SETCOLOR seul), un message de refus qui montre les formes
  acceptées, UNDO en une étape. La couleur passe dans l'entité JSON
  (`color`), la transparence dans `geom.transparency` — le .vkd les
  persiste déjà et le STEP writer les transforme en STYLED_ITEM/
  COLOUR_RGB (chemin test_step_color). Testé aussi en bout :
  SETCOLOR -> export STEP -> COLOUR_RGB présent. Doc AGENT.md §2b.
  Tests : tests/test_setcolor.cpp (62 assertions).
- **#4 — import STL : avertissement AVANT l'export STEP.** Un maillage
  qui traverse STEP produit un MANIFOLD_SURFACE_SHAPE_REPRESENTATION
  vide (géométrie perdue, silencieux). `importStl` retourne maintenant
  des `warnings` : le CLI `import` les sort dans un tableau
  `warnings` du JSON, la GUI (File>Open .stl et insertstep) les met
  dans l'historique. Le message nomme le remède (MESH2SOLID) sans
  convertir implicitement — la conversion implicite changerait la
  pièce et resterait plafonnée à 20 000 triangles, le choix explicite
  reste le bon. Doc AGENT.md gotcha STL étendu. Test dédié.

- **Passes :** ctest 448/448 verts (444 + 4 nouveaux) ; gui-smoke
  333/334 — le seul échec (« fresh document empty: got 11 ») est
  l'artefact d'un GUI laissé ouvert par une autre session (socket
  /tmp/vikicad tenu, scénario couru contre lui) ; à relancer après
  fermeture. +1 fix shadow -Wall au passage (OcctViewWidget sk→skId).

---

## 2026-07-07 — Entrée 0 : lancement du projet, squelette M0

**Contexte.** Migration Windows→Kubuntu 26.04 ; aucune CAO Linux satisfaisante pour du drafting 2D façon nanoCAD. Décision : construire VikiCAD. Plan complet validé (voir `~/.claude/plans/je-migtre-vers-linux-calm-nest.md`), jalons M0→M8, 2D daily-driver avant le 3D.

**Décisions d'architecture figées aujourd'hui :**
- Format natif SQLite `.vkd` (WAL) ; DXF/STEP = import/export uniquement.
- Renderer 2D dédié QPainter (pixmap statique + overlay dynamique) ; OCCT AIS réservé au mode 3D.
- Géométrie 2D analytique maison ; OCCT `Geom2d` en escalade ponctuelle (splines, ellipses) ; jamais de TopoDS stocké dans une entité 2D.
- Tout stocké en mm ; le toggle mm/pouce est purement présentation.
- `CommandProcessor` unique dans vikicore ; GUI/CLI/scripts/IPC = quatre adaptateurs du même moteur (abstraction `InputProvider`).
- Undo = journal transactionnel de deltas JSON enregistré par le Document (jamais d'undo par commande).
- Catch2 v3 ; le CLI headless sert de harnais d'intégration dès M1.

**Fait aujourd'hui :**
- Dépôt initialisé, arborescence complète (core/gui/cli/tests/third_party/docs).
- Superbuild CMake, 4 cibles : `vikicore` (lib statique sans QtWidgets), `vikicad` (fenêtre + barre de commande + canvas placeholder), `vikicad-cli` (`--version` en JSON + smoke test OCCT), `vikicad-tests` (Catch2 : Vec2d, version, lien OCCT).
- `libdxfrw` rendu optionnel à la configuration (guard `if(EXISTS)`) car le vendoring attend le réseau.
- Versions cibles constatées sur la machine : OCCT 7.9.2, Qt 6.10.2, CMake 4.2.3 (apt Kubuntu 26.04).

**Bloqueurs à la clôture de session :**
1. Machine hors-ligne (aucune route réseau) → vendoring libdxfrw impossible.
2. Toolchain absente (`build-essential`, `cmake`, `ninja`, Qt/OCCT dev) → installation apt requiert le mot de passe sudo ET le réseau.
→ Première compilation dès que ces deux points sont levés ; erreurs de build attendues à corriger à ce moment (noms de toolkits OCCT, config Catch2).

## 2026-07-07 — Clôture M0 ✅

Toolchain installée par Lex. Première compilation **propre du premier coup** (24/24 étapes, zéro warning avec -Wall -Wextra -Wpedantic), 4/4 tests verts, `vikicad-cli --version` sort le JSON attendu (OCCT 7.9.2 confirmé, smoke test BRepPrimAPI OK), la GUI démarre sans crash (vérifié en offscreen). Les noms de toolkits OCCT anticipés (TKernel/TKMath/TKBRep/TKPrim…) étaient corrects sur Ubuntu.

**Reste en suspens (reporté, non bloquant pour M1) :** vendoring libdxfrw — le réseau est retombé (probablement le WiFi AX210). Le DXF n'est requis qu'à M2 (import) ; à vendorer dès que le réseau revient.

Tag : `m0`.

## 2026-07-07 — Vendoring libdxfrw ✅

Réseau rétabli par Lex en Ethernet… qui s'avère **IPv6-only** (pas de bail DHCP IPv4) → GitHub injoignable. Contournement : le fork libdxfrw de LibreCAD extrait du tarball source Ubuntu `librecad_2.2.0.2.orig.tar.gz` (archive.ubuntu.com est derrière Cloudflare, IPv6 OK) — même code, pinné à la release 2.2.0.2. Provenance documentée dans `third_party/libdxfrw/README.vendoring.md`.

Cible statique `dxfrw` intégrée au superbuild (warnings vendored non durcis, include SYSTEM), `VIKICAD_HAS_DXF=ON`, build complet + 4/4 tests toujours verts. Aucun patch appliqué pour l'instant.

## 2026-07-07 — Clôture M1 : boucle de dessin minimale ✅

L'architecture porteuse du projet est en place, conforme au plan :
- **Document** : map d'entités + ordre de dessin, table de calques, **journal transactionnel d'undo** (deltas JSON Added/Removed/Modified enregistrés aux points de mutation — les commandes n'écrivent aucune logique d'undo, filet de sécurité rollback/commit dans le processeur).
- **Entités** Line/Circle/Arc : clone/bounds/transform/buildPrimitives/toJson ; le sérialiseur JSON unique sert au format natif, aux requêtes CLI et aux deltas d'undo, comme prévu.
- **CommandProcessor** unique + `InputValue`/`InputRequest`/`Step` ; commandes = machines à états (LINE répétant, CIRCLE centre+rayon-ou-point, ARC 3 points, ERASE pickfirst+ids, UNDO/REDO, ZOOM E). Grammaire : `x,y`, `@dx,dy`, `@d<angle`. Mode strict headless (Finish implicite) vs mode GUI suspendu.
- **NativeStore SQLite** (.vkd, WAL, application_id VIKD, user_version 1) : save = réécriture en une transaction ; round-trip byte-identical testé, ids stables préservés.
- **ScriptRunner .vks** : sémantique .scr (valeurs sur lignes suivantes, ligne vide = Enter).
- **CLI** : `new/open --exec/--run/--save/--save-as`, `query --entities/--layers/--bounds`, tout en JSON une-ligne.
- **GUI** : Camera2d (monde mm y-haut ↔ écran px), canvas pixmap statique + overlay (preview pointillé des commandes, surbrillance sélection, rubber band fenêtre L→R / capture R→L, réticule), pan MMB, zoom molette ancré au curseur, ESC/Enter, menus fichier.

**22/22 tests verts** (géométrie, document/undo, commandes headless, scripts, store). **Test de sortie M1 réussi** : script .vks → 6 entités → save → reopen → exec (ajout/erase/undo) → save → query JSON complet avec ids et bounds.

Erreurs de compilation rencontrées (2, triviales) : `std::clamp` sans `<algorithm>` ; fonction nommée `emit` (macro Qt) → `emitJson`.

Tag : `m1`.

## 2026-07-07 — Clôture M2 : drafting de précision ✅

- **Nouvelles entités** : Polyline (segments à bulge conformes DXF — bulge>0 = CCW, vérifié contre les formules de référence), Ellipse (+arcs elliptiques), Spline (NURBS de Boor rationnel, fallback honnête en corde par points de fit), Point (glyphe taille-écran), XLine (infinie, clippée au viewBox, exclue des extents). Commandes RECT/PLINE(+C)/ELLIPSE/POINT/XLINE/SPLINE.
- **Unités** : `parseLengthToken` avec suffixes `"` /`in`/`mm` ; les nombres nus suivent l'unité d'affichage ; nouveau `InputKind::Number` brut pour angles/facteurs (pas de conversion). Bouton mm/in dans la barre d'état, readout de coordonnées converti.
- **SnapEngine** : candidats typés émis par les entités (endpoint/midpoint/center/quadrant), intersections par paires sur flatten local, perpendiculaire depuis le point de base ; priorité endpoint > intersection > midpoint > center > quadrant > perp ; glyphes overlay distincts par type. **Décision** : préfiltre bbox linéaire au lieu du R-tree (µs à 10k entités) — même interface, R-tree si le profil M6 le réclame.
- **Modes** : ORTHO (projection axe), POLAR (crans 15°), GRID (snap + affichage lignes mineure/majeure/axes), boutons bascule dans la barre d'état. L'osnap prime sur ortho/grille.
- **MOVE/COPY/ROTATE/MIRROR/SCALE** : classe de base ModifyCommand (étape de sélection uniforme pickfirst/ids/picks), transformation journalisée en une transaction, aperçu fantôme au curseur. Miroir : matrice de réflexion dérivée proprement, bulges inversés, arcs/ellipses re-paramétrés.
- **Calques** : table dans Document (ensureLayer/setLayerProps/removeLayer/currentLayer — opérations directes non journalisées, choix v1 documenté), persistées dans le .vkd, LayerPanel (courant/nom/couleur/visible/verrou), verrou = visible mais non sélectionnable.
- **PropertiesPanel** : calque et couleur de la sélection appliqués en transaction journalisée.
- **Import DXF** : DxfImporter sur DRW_Interface, table ACI de libdxfrw réutilisée (DRW::dxfColors), calques (gelé/off/verrouillé), $INSUNITS, types non supportés comptés et rapportés. **Test réel : screw2012ascii.DXF (fourni par libdxfrw) → 27 entités, 3 calques, 0 sautée.** Verbe CLI `import` + File→Import DXF.
- **43/43 tests verts.** Erreur de conception attrapée par les tests : mon intuition du sens du bulge était inversée — la spec DXF (bulge+ = CCW = à droite du sens de parcours) a été re-dérivée et le test corrigé, pas le code.

Tag : `m2`.

## 2026-07-07 — Clôture M3 : outils de modification ✅

- **Intersections analytiques** (`geom/Intersect`) : seg×seg, ligne×cercle, seg×arc, cercle×cercle, arc×arc ; décomposition uniforme de toute entité en segments/arcs (`edit/EditOps`), ellipses/splines aplaties finement comme frontières.
- **TRIM/EXTEND** : cibles Line/Circle/Arc (polylignes : EXPLODE d'abord — restriction v1 assumée) ; frontières = tout type ; Enter = toutes les entités comme frontières ; boucle de picks.
- **OFFSET** : ligne/xline/cercle/arc/polyligne droite (joints à onglet par intersection, ouverte et fermée) ; côté par point.
- **FILLET R / CHAMFER D** : coin entre deux lignes, points de pick choisissant les moitiés conservées, R=0 = coin net ; l'arc de raccord est toujours le petit balayage.
- **BREAK** (intervalle ou scission), **JOIN** (lignes colinéaires → ligne ; chaînes lignes+arcs → polyligne à bulges, fermeture détectée), **EXPLODE** (polylignes → lignes+arcs), **STRETCH** (fenêtre de capture ; virtual `Entity::stretch`, sommets dans la fenêtre seulement), **MATCHPROP** (calque+couleur).
- **Conception clé** : tous les picks d'entité passent par un POINT + hittest avec `ctx.pickTolerance` (fixée par le zoom en GUI, dérivée des extents en headless) → les commandes d'édition marchent à l'identique en GUI, script et CLI. C'est ce qui a permis de tester TRIM/FILLET/… entièrement en headless.
- **Grips** : gripPoints/moveGrip par entité (ligne : extrémités+milieu-déplacement ; cercle : centre+rayon ; arc : extrémités/rayon/centre ; polyligne : sommets), drag avec fantôme + snap actif, édition journalisée.
- **Export DXF** (writer DRW_Interface) : toutes les entités M2, calques (ACI le plus proche + couleur vraie 24 bits, off = couleur négative, verrou = flag 4), $INSUNITS, versions R12→2018 (défaut 2013). Verbe CLI `export --dxf-version`.
- **Patch vendored 0001** : `dxfRW::writeSpline` n'écrivait jamais les fit points (codes 11/21/31) → les splines par points de fit revenaient vides du round-trip. Patché + documenté dans `patches/`.
- **Découverte R12** : libdxfrw jette silencieusement les LWPOLYLINE en R12 → fallback POLYLINE legacy dans l'exporteur ; l'ellipse y devient une polyligne 128 sommets (comportement libdxfrw, acceptable), la spline y est perdue (pas de record avant R13) — consigné dans le test.
- **55/55 tests verts** ; test de sortie : contour 100×60 + congé R12 + chanfrein 8×8 + cercle + TRIM + OFFSET, export DXF 2013, réimport 10/10.

Tag : `m3`.

## 2026-07-07 — Clôture M4 : annotation ✅

- **Pipeline de rendu étendu** : `TextPrimitive` (position/hauteur/rotation/alignement) + strokes remplis (`filled`) pour flèches et hachures pleines ; `RenderContext.doc` donne aux cotes l'accès styles+unités ; flag `forHitTest` pour la boîte de pick invisible des textes.
- **TextEntity** : multiligne (\n), hauteur/rotation/alignement, métriques approchées (0.62×hauteur/caractère) — **aucune dépendance police dans le core**, la GUI rend en vraie police avec LOD (barre sous 2 px). Éditeur in-canvas → différé, la barre de commande suffit en v1.
- **DimensionEntity** : Linear (axe auto H/V selon le placement)/Aligned/Angular (3 points, côté choisi par la position)/Radius/Diameter — **tout est régénéré** depuis les points de définition + DimStyle : le toggle mm/pouce reformate instantanément les cotes existantes (testé), DIMSTYLE reflow tout le dessin.
- **DimStyle** : 8 variables (TH/AS/EO/EB/GAP/DEC/SUF), table dans Document, persistée dans `.vkd` (table dim_styles), commande DIMSTYLE clé/valeur (dialogue GUI reporté — la commande est plus agent-friendly).
- **LeaderEntity** (flèche pleine + texte fin de chaîne) ; **HatchEntity** : anneaux aplatis stockés + SOLID/ANSI31/ANSI37, clipper pair-impair maison par rotation en espace pattern, garde-fou 5000 lignes. Trous non soustraits en SOLID (v1, consigné).
- **InputKind::Text avale le reste de la ligne** ; le mode strict envoie jusqu'à 3 Finish implicites (LINE répétant, texte optionnel de LEADER, défaut Y/N de MIRROR).
- **DXF** : TEXT/MTEXT (\P↔\n, une TEXT par ligne en R12), DIMENSION 5 types écrits **sans bloc *D** (les CAO régénèrent — décision du plan), LEADER classique + MTEXT séparé (le texte revient comme texte indépendant à l'import — dégradation assumée), HATCH en **boucles d'arêtes LINE** car le writer vendored n'implémente pas les boucles polyligne (« writeme » upstream — contourné sans patch).
- **63/63 tests verts** ; sortie M4 : pièce annotée complète (4 types de cotes + texte + hachure + leader) → export DXF 2013 → réimport 10/10, hachure et pattern intacts.

Tag : `m4`.

## 2026-07-07 — Clôture M5 : daily driver 2D = v1.0-2D ✅

- **Blocs** : BlockDef dans le Document (création directe, swap model-space journalisé), InsertEntity (pos/rotation/échelle uniforme/attributs JSON), AttDefEntity, `entityBounds()` insert-aware branché partout (extents/culling/hittest/snap). BLOCK convertit la sélection en bloc + insert ; INSERT demande les valeurs d'attributs ; EXPLODE matérialise (attributs → textes). Persistés en .vkd (owner_kind=1) — **bug attrapé au test de sortie : collision d'ids SQLite (rowid auto des entités de bloc vs ids explicites) → ordre d'écriture inversé**.
- **Réseaux associatifs** : ArrayEntity (clones prototypes + params rect/polaire + suppressions), régénération à chaque rendu, ARRAYRECT/ARRAYPOLAR (**leçon : paramètres AVANT la sélection**, sinon le glouton EntitySet avale les nombres), ARRAYEDIT clé/valeur journalisé (undo des paramètres testé), EXPLODE matérialise. DXF : export aplati (l'associativité vit dans le format natif — XDATA VIKI_ARRAY renvoyé à plus tard, consigné).
- **Sticky notes** 📌 : entité non géométrique (markdown, auteur, création/modification ISO, ancre point OU épinglée à une entité qu'elle suit), calque VIKI_NOTES auto non imprimable, NOTE/NOTEPIN/NOTEEDIT, `query --notes`. **DXF : POINT + XDATA VIKI_STICKYNOTE** (APPID enregistré, header JSON + texte chunké ≤240 o) — round-trip complet testé avec auteur/timestamps. **Patch vendored 0002** : `writeEntity` n'écrivait jamais les XDATA des entités (writeExtData jamais branché, signature incompatible).
- **Layouts + PDF** : Layout/Viewport persistés, LAYOUT name papier échelle|FIT (viewport unique marges 10 mm), PLOT + `export .pdf --layout` ; QPdfWriter 1200 dpi, échelle exacte (mm papier = mm modèle × échelle), épaisseur fixe 0,35 mm (v1), notes et calques non imprimables exclus. **Le CLI est passé en QGuiApplication offscreen** (les métriques de police du plot l'exigent).
- **IPC JSON-RPC 2.0** sur QLocalSocket 'vikicad' : ping/exec/query/open/save/screenshot ; `vikicad-cli connect <method>` réutilise la même surface — testé en live contre la GUI offscreen. QueryJson partagé CLI/IPC (une seule surface agent).
- **Raccourcis configurables** : ~/.config/vikicad/shortcuts.json (touche → ligne de commande), fichier d'exemple auto-créé.
- **71/71 tests verts.** Sortie M5 : dessin complet (blocs, réseau, cote, note) → .vkd → PDF 10 Ko → DXF → réimport avec note et blocs intacts → IPC live OK.

**v1.0-2D atteinte. Critère nanoCAD-désinstallé : à valider par Lex à l'usage (M6).**

Tag : `m5`.

## 2026-07-07 — M6 (partie automatisable) : perf + sanitizers ✅

- **Fichier torture 10k entités** (4k lignes, 3k cercles, 2k rects, 1k cotes) via script .vks — leçon au passage : mon générateur avait oublié la sémantique .scr (ligne vide pour terminer LINE).
- **Mesures (build DEBUG, CLI)** : création 10k commandes + save = 0,19 s ; load+bounds = 0,05 s ; load+JSON complet (1,7 Mo) = 0,10 s ; load+édit+save = 0,09 s ; export DXF = 0,14 s ; export PDF = 0,14 s ; réimport DXF = 0,13 s. **Porte de décision M6 : passée très largement — le scan linéaire et QPainter restent ; pas de R-tree nécessaire.**
- **ASan/UBSan** : a attrapé un **vrai use-after-free** dans TRIM/BREAK (copyStyle lisait l'entité source APRÈS removeEntity l'ait détruite — marchait « par chance » en pratique). Corrigé en capturant calque+couleur avant la suppression. 71/71 verts sous sanitizers.
- La partie « deux semaines d'usage réel quotidien » de M6 appartient à Lex — en cours en parallèle du développement 3D.

## 2026-07-07 — Clôture M7 : cœur 3D ✅

- **SolidEntity** : wrapper TopoDS_Shape, sérialisation BinTools en base64 dans le JSON (un seul sérialiseur pour .vkd ET l'undo — l'undo/redo des solides marche gratuitement, testé). Rendu 2D = empreinte XY + étiquette `[3D LxlxH]` ; la vraie visu est la vue OCCT. Transformations 2D relevées en 3D (rotation Z + translation + échelle uniforme, miroir → échelle négative).
- **Profils → fils OCCT** : cercles, polylignes fermées (segments + bulges → GC_MakeArcOfCircle), ellipses (aplaties), et **chaînage automatique** de lignes/arcs libres en boucles fermées. WORKPLANE XY|OFFSET z (plans sur face : différés à la GUI 3D, consigné).
- **EXTRUDE/REVOLVE/UNION/SUBTRACT/INTERSECT** : BRepPrimAPI_MakePrism/MakeRevol + BRepAlgoAPI ; profils consommés, résultat = solide journalisé. Volumes vérifiés exacts en tests (boîte, cylindre, triangle chaîné, Pappus pour la révolution, soustraction de perçage).
- **STEP** : STEPControl_Reader/Writer (TKDESTEP), un SolidEntity par SOLID à l'import, **sidecar `.vikinotes.json` toujours écrit/relu** (Plan B du plan de risques — les notes survivent au STEP). **OCCT écrivait ses statistiques sur stdout et corrompait le JSON du CLI** → messenger réduit au silence.
- **Vue 3D OCCT** : OcctViewWidget (AIS ombré, trièdre, rotation/pan/zoom souris) dans un QStackedWidget avec bouton « 3D » dans la barre d'état ; dégradation propre sans OpenGL/X (offscreen).
- **79/79 tests verts.** Sortie M7 : flasque construite en script (plaque + moyeu via UNION, alésage + perçage via SUBTRACT) → STEP 916 entités → réimport avec note sidecar intacte.

Tag : `m7`.

## 2026-07-07 — Clôture M8 : finition 3D ✅ — FIN DU PLAN INITIAL

- **FILLET3D / CHAMFER3D** : BRepFilletAPI sur toutes les arêtes du solide (v1 ; le picking d'arêtes individuelles dans la vue AIS est la prochaine évolution GUI). Rayon d'abord dans la grammaire (leçon du glouton EntitySet, 3e occurrence — pattern désormais systématique : paramètres avant sélection). Échecs OCCT (rayon infaisable) attrapés proprement. Undo BREP exact testé.
- **Plan A réussi** 🎉 : `VIKICAD_STEP_UDA=1` injecte les notes en **attributs utilisateur AP242 légaux** (PROPERTY_DEFINITION → REPRESENTATION → DESCRIPTIVE_REPRESENTATION_ITEM 'VIKI_STICKYNOTE' avec payload JSON) via `writer.WS()->Model()->AddWithRefs` après Transfer. Deux accrocs résolus : contexte de représentation null rejeté par le check du writer → réutilisation d'un contexte existant du modèle. Le sidecar `.vikinotes.json` reste TOUJOURS écrit (filet de sécurité, décision du plan de risques maintenue).
- Notes en 3D : les ancres 2D (plan XY) suffisent en v1 ; assemblages = stretch non bloquant, reporté.
- **80/80 tests verts.**

**Le plan initial M0→M8 est intégralement livré, en une session, le jour de sa conception.** Reste ouvert : M6-usage (les deux semaines de pratique réelle de Lex), et le backlog v2 consigné au fil du DEVLOG (pick-point hatch, MLEADER, plans de travail sur face, picking d'arêtes 3D, XDATA VIKI_ARRAY, éditeur MText in-canvas, dialogue DimStyle, R-tree si jamais nécessaire).

Tag : `m8`.

## 2026-07-07 — M6-usage, première session réelle de Lex

**Premier vrai fichier ouvert** : `Ligne de temps.dxf` (clé USB) — 19 340 entités, 26 calques, import en ~0,1 s, 92 entités sautées (viewports papier, solid-fills). Rendu correct. Retours de Lex et actions :

1. **« On se croirait au début des années 2000 »** → thème sombre complet (Fusion + palette + stylesheet : docks, tables, boutons d'état, barre de commande monospace à prompt accentué). `gui/Theme.cpp`.
2. **STEP réel** : `BASE_BLACK.step` (clé USB) importé → 1 solide, bornes cohérentes. ✅
3. **« Ma bibliothèque est surtout en DWG »** — le DWG n'était PAS au plan (DXF seulement). Solution en deux étages :
   - `importDwg()` via le lecteur DWG de libdxfrw (libdwgr, R14→2013) — même pipeline Builder que le DXF, dispatch par extension partout (CLI + GUI).
   - **Découverte** : la Pyramide de Lex est en DWG **AC1032 (2018)**, au-delà de libdwgr. Fallback : conversion via `dwg2dxf` de **GNU LibreDWG** (compilé depuis ftp.gnu.org — pas packagé Ubuntu ; premier essai cassé par -Werror sous GCC 15, recompilé avec -Wno-error) détecté dans PATH/~/.local/bin, QProcess + import du DXF temporaire.

## 2026-07-08 — Le bug du plant de tomates 🍅 (patch vendored 0004)

`Domaine_Bichonnerie_BelleMaison.dwg` : 44 calques importés mais **0 entité modèle sur 12 522** — sans aucune erreur. Traque : instrumentation des callbacks (addBlock/endBlock équilibrés), puis du setError du lecteur (jamais appelé), puis dump binaire du point de mort. **Cause** : un MTEXT de description de plants de tomates contenait un retour à la ligne littéral ; dwg2dxf (LibreDWG) l'écrit BRUT dans le DXF. La ligne de débordement atterrit là où le lecteur attend un code de groupe, `atoi(" soil moisture.")` = code 0 = « fin d'entité », et TOUT le reste du fichier est lu décalé d'une ligne — silencieusement. Patch 0004 : une ligne de code doit être numérique ; les lignes non numériques sont sautées comme continuations de valeur. Résultat : 12 522/12 522 importées.

Leçon : dans un pipeline de conversion, le silence n'est pas un succès — 0 entité + ok:true doit devenir un warning visible (fait : le CLI le signale désormais ? à ajouter).
## 2026-07-08 — M6-usage : snap dans les blocs, MTEXT/TEXT alignés, cotes à l'échelle

Reprise post-compaction sur les deux chantiers ouverts (retours de Lex : « beaucoup de travail sur les snaps », « encore un peu d'erreurs sur les blocs de texte »).

1. **Snap dans les blocs** (le gros manque identifié) : `snapQuery` récurse désormais dans les définitions de blocs — les points de snap des sous-entités sont transformés par la matrice d'insertion (pas de clonage d'entités : les points se transforment exactement, µs par requête même sur les gros blocs). Blocs imbriqués jusqu'à profondeur 4. Le point d'insertion reste snappable. Tests : bloc tourné/échellé, bloc imbriqué.
2. **MTEXT/TEXT** : `TextEntity` gagne `vAlign` (Baseline/Top/Middle/Bottom) et `lineSpacing` par entité. Import : attachment point MTEXT (code 71), interligne (code 44, ×5/3), justification TEXT (codes 72/73 → ancre au point d'alignement code 11), et **décodage complet des codes inline** (`{\f...;}`, `\H...x;`, `\S` fractions → « a/b », `\U+XXXX`, `%%d/%%c/%%p`) — l'ancien cleanMtext ne traitait que `\P`. Export symétrique (TEXT justifié, MTEXT attachment+interligne ; Baseline → Top avec ancre relevée d'une hauteur de capitale pour un round-trip géométrique exact).
3. **Cotes** (découvert en validant sur Bichonnerie : chiffres géants sur les vignettes McMaster) :
   - la table **DIMSTYLE** est maintenant importée (dimtxt/dimasz/dimexo/dimexe/dimgap ×DIMSCALE, dimdec) et chaque cote garde sa référence de style ;
   - l'override de texte (code 1) est importé, `<>` substitué par la valeur mesurée au rendu, override blanc = texte supprimé ;
   - `DimensionEntity`/`LeaderEntity` gagnent `styleScale` multiplié par les transformations → les cotes dans des blocs échellés gardent leurs proportions.
4. **ZOOM W** (fenêtre, deux coins ou W explicite) — nécessaire pour valider par capture d'écran via IPC, et utile au quotidien.

Validation : Domaine_Bichonnerie 12 522 entités réimporté, vignettes de quincaillerie McMaster maintenant lisibles avec cotes proportionnées. **90/90 tests verts, passe ASan ciblée propre.** Commit `82d63a7`.

## 2026-07-08 (suite) — Troncature MTEXT réparée + menu snaps par type

- **Troncature de texte** (retour Lex : « il y a toujours des manquements » sur `Domaine_Bichonnerie`) : le MTEXT « Calcul de distances » finissait à « Immeuble protég ». Cause : `dwg2dxf` enveloppe les valeurs longues à **254 octets** en insérant un CR/LF **au milieu de la valeur** (ici au milieu de « protégé ») ; la ligne de débordement n'a pas de code de groupe. Le patch 0004 initial *sautait* ces lignes (corrigeait le décalage de parse « bug tomate ») mais les **jetait** → texte tronqué. Révision : lookahead d'une ligne (`nextRawLine`/`pushRawLine`) qui **re-colle** la continuation octet pour octet (le newline injecté est retiré), conditionné à la largeur d'enveloppe (segment ≥ 254 ET ligne suivante non numérique). Le DXF bien formé n'est jamais touché (une valeur y est toujours suivie d'un code numérique). Résultat : « Immeuble protégé = 1,0 / Maison d'habitation = 0,5 / Périmètre d'urbanisation = 1,5 » revient en entier. 12 522 entités inchangées, tous les fichiers réimportent à l'identique, 90/90 tests + 2 nouveaux tests lecteur, ASan propre.
- **Menu snaps par type** (retour Lex) : clic droit sur le bouton SNAP de la barre d'état → menu avec une case à cocher par type (Endpoint/Midpoint/Center/Quadrant/Intersection/Perpendicular) + « Select all / Clear all », câblé sur les champs de `SnapSettings` que le canvas lit à chaque déplacement du curseur. F3 garde le on/off global.

## 2026-07-08 (suite 2) — Répéter/clic-droit, ellipses, édition texte, layers, ENGRENAGES

Lot de retours Lex traités :

- **Répéter la dernière commande** : clic droit sur le canvas = répéter (à vide) ou Enter (en cours de commande) ; le canvas prend le focus au clic pour que Entrée/Espace répètent de façon fiable.
- **Objets mal orientés** (Bichonnerie) : deux bugs. (1) `EllipseEntity::transform` supposait une similitude uniforme et stockait un ratio NÉGATIF au miroir → ellipses mal orientées dans les inserts miroités/échellés + export DXF corrompu. Remplacé par la vraie transformation affine (demi-diamètres conjugués → axes principaux ; rotation, échelle non uniforme ET miroir ; ratio toujours positif ; params d'arc remappés). (2) 19 demi-ellipses avaient une extrusion (0,0,-1) → balayage inversé → mauvaise moitié dessinée. Réflexion des params à l'import quand extrusion Z<0.
- **Édition des textes** : double-clic sur un texte → dialogue (contenu multi-ligne, hauteur, alignements H/V) en transaction annulable ; commande `TEXTEDIT` (alias ED/DDEDIT) pour CLI/agents.
- **Panneau Layers** : colonnes triables (clic sur l'en-tête ; le mapping ligne→calque passe par l'id stocké donc le tri est sûr) ; docks flottants agrandissables (chrome de fenêtre min/max/close).
- **Outil d'engrenages** 🎉 (`core/geom/GearGeometry`, commande `GEAR`/`SPURGEAR`) : profil de denture à développante (module, dents, angle de pression, addendum/dedendum, alésage) généré en polyligne fermée, avec garde anti-auto-intersection (dents pointues à faible z). Génère AUSSI une **sticky note de conception** : toutes les cotes (Ø primitif/base/tête/pied, pas, épaisseur…), l'accouplement (même module+PA, entraxe, ratio) ET le raisonnement de conception (nombre de dents vs sous-taille/résistance, module, angle de pression 14,5/20/25°, largeur de denture, vitesse/puissance via Lewis/Hertz). Rendu validé (18 dents + alésage), 99 tests verts.

- **Aperçus live** (retour Lex : « pas d'aperçu avant que je conclue ») : ajout de `previewAt` là où il manquait sur les commandes les plus utilisées. OFFSET affiche la courbe décalée qui suit le côté du curseur (refactor : `editops::offsetGeometry` produit la géométrie sans muter le doc, partagée par la commande et l'aperçu). GEAR prévisualise toute la denture (+ alésage) au curseur une fois les paramètres saisis. ELLIPSE (axe majeur en rubber-band puis ellipse au ratio du curseur) et SPLINE (courbe à travers les points + curseur). Restent sans aperçu (suite) : FILLET/CHAMFER/TRIM/EXTEND (survol/sélection plus complexes).

- **File > Open ouvre DXF/DWG/STEP directement** (retour Lex : « pourquoi je ne peux pas ouvrir un dwg direct ? »). Avant, `Open` ne lisait que le `.vkd` (l'import était caché dans un menu séparé) → « not a VikiCAD file (no entities table) » sur un DWG. Unifié : `loadFile()` aiguille par extension (.vkd → NativeStore, .dxf/.dwg → import libdxfrw/dwg2dxf, .step/.stp → importStep), avec dialogue d'erreur en interactif. Le filtre du dialogue liste tous les types ; le verbe IPC `open` passe par le même chemin (0 entité importée → warning explicite). `connect open planifplusSV.dwg` → 41 669 entités.

- **Ouvrir un STEP → vue 3D directe** (retour Lex : « quand j'ouvre un STEP » on ne voit que des rectangles « [3D LxlxH] »). Un dessin fait uniquement de solides (STEP importé) n'a aucun sens en 2D — le canevas n'affiche que les empreintes. `adoptDocument` bascule maintenant automatiquement en vue 3D quand le document est solides-uniquement (`documentIsSolidsOnly`), avec un rappel des contrôles orbit/pan/zoom. Le bouton 3D est mémorisé (`m_3dButton`) et re-synchronisé. Ajout : verbe IPC `view3d` (on/off) et capture d'écran de la vue courante — la vue 3D via `V3d_View::Dump` (QWidget::grab ne capture pas la fenêtre GL native d'OCCT). Vérifié : ELECTRONIK_BLACK_N_WHITE.step (15 solides) s'ouvre directement en 3D ombré isométrique. Le rendu 3D lui-même est bon ; restait juste à ne pas rester coincé en 2D. Suite (3D interactif) : highlight au survol des arêtes/faces, sélection, assemblages.

## 2026-07-08 (suite 3) — 3D interactif : STEP→3D, sélection, assemblage

- **Ouvrir un STEP → 3D directe** : `documentIsSolidsOnly()` bascule en vue OCCT à l'ouverture (empreintes 2D inutiles pour des solides). Bouton 3D mémorisé/synchronisé, verbe IPC `view3d`, capture 3D via `V3d_View::Dump` (grab() ne capture pas la fenêtre GL native).
- **Sélection 3D interactive** : modes de sélection whole-solid/face/edge activés ; survol = highlight dynamique (AIS MoveTo) ; clic (vs drag=orbit) = sélection (SelectDetected), rapportée dans la barre de commande via le signal `picked()`.
- **Assemblage** (commande dédiée choisie par Lex) : champ `component` sur SolidEntity (persisté) ; **import STEP additif** (`File > Insert STEP as component` + verbe IPC `insertstep` + helper `insertStepFile`) qui ajoute les solides au document courant en les taguant du nom de fichier ; **panneau Assembly** (arbre composants→solides, clic = sélection/highlight) ; commandes **MOVE3D** (dx dy dz) et **ROTATE3D** (axe X/Y/Z + angle) via `SolidEntity::applyTrsf(gp_Trsf)` (transaction annulable). Validé : MOTOR_FIX + BASE_BLACK réunis en un seul modèle 3D.
- **Bug corrigé** : `insertStepFile` sans `return` → UB → crash SIGILL dans le pilote GL. + double refresh de la vue 3D évité (crashait certains pilotes). Return ajouté, refresh unique.

Suite : contrainte d'assemblage (mate/align), highlight persistant de la sélection, positionnement 3D interactif (gizmo).

## 2026-07-08 (suite 4) — 3D : pick HiDPI, surbrillance, apparence, autocomplétion

- **Pick 3D en HiDPI** (retour Lex, écran KDE ×1.4) : OCCT rend en pixels physiques, Qt donne les clics en pixels logiques → MoveTo cherchait à côté (« nothing under cursor »). `devicePos()` convertit via le rapport taille-fenêtre-OCCT / taille-widget-logique (robuste à tout facteur). Survol + clic + orbite + pan passent par là.
- **Surbrillance de sélection** : couleurs vives distinctes — cyan au survol, orange à la sélection (le gris par défaut était invisible sur une pièce métal ombrée).
- **Couleur + transparence des solides** : champ `transparency` sur SolidEntity (persisté) ; la vue OCCT applique la couleur résolue de l'entité + la transparence ; commande **TRANSPARENCY** (alias TRANS, %) ; le panneau Propriétés édite `transparency` et `component` (le blob BREP base64 est masqué) ; les éditions de couleur/transparence rafraîchissent la 3D. Validé : pièce à 40 % laisse voir l'intérieur.
- **Autocomplétion** : `CommandProcessor::commandNames()` alimente un QCompleter (MatchContains, insensible à la casse) dans la barre de commande — taper « 3D » liste MOVE3D/ROTATE3D/FILLET3D, etc. Découvrabilité des commandes (dont 3D) réglée.

## 2026-07-08 (suite 5) — Menu Assembly + Push/Pull (extruder une face)

- **Menu contextuel du panneau Assembly** (clic droit) : Propriétés, Couleur…, Transparence…, Renommer le composant…, Supprimer — chaque action en transaction annulable, répercutée en 2D et 3D.
- **Malentendu commande éclairci** : `EXTRUDE` = profil 2D fermé → solide (sketch → solide), PAS l'extrusion d'une face de solide. D'où « rien ne se produit » quand Lex sélectionnait une face 3D. La sélection 3D (OCCT) n'alimente pas non plus le système de commandes 2D.
- **Push/Pull (le vrai « extruder une face »)** : clic droit sur une face sélectionnée dans la vue 3D → « Push/Pull face… » → distance. `solidops::pushPullFace` prisme la face selon sa normale sortante puis fusionne (>0, bossage) ou coupe (<0, poche) avec le solide parent. La vue OCCT retient la face + le solide propriétaire ; MainWindow applique en transaction et rafraîchit. Testé sur une boîte (1000 → bossage 1500 → poche 700).

## 2026-07-08 (suite 6) — Sketch sur face + plan de travail généralisé

- **Malentendu EXTRUDE** rappelé : EXTRUDE = profil 2D fermé → solide (pas push/pull). Push/pull = clic droit sur une face.
- **Plan de travail généralisé** : `WorkPlane` passe d'un simple `zOffset` à un repère orthonormé (origine + normale + axe X). `to3d`, `extrudeWires` (prisme selon la normale), `revolveWires` (axe dans le plan) généralisés ; défaut = plan XY monde (2D inchangé). Stockage par document via `documentWorkplane(doc)`.
- **Sketch sur face** : `solidops::planeFromFace` extrait le plan d'une face PLANE (origine/normale/axe X, sens sortant). Clic droit sur une face en 3D → « Sketch on this face » fixe le plan de travail sur cette face et bascule en 2D ; le profil 2D dessiné y est placé et EXTRUDE construit perpendiculairement à la face. `WORKPLANE XY` réinitialise.
- **Surbrillance** : correction `LocalSelected`/`LocalDynamic` (les faces sont des sous-formes) → la face sélectionnée est bien en orange. **Ctrl+Z/Ctrl+Y** câblés. Verbe IPC `pick3d` pour piloter/vérifier la sélection 3D.
- Tests : extrude sur plan non-XY (cylindre selon +X, bbox vérifiée), planeFromFace sur les faces d'une boîte, push/pull (bossage/poche). 101 cas verts, ASan propre.

**Limite connue (à améliorer pour l'ergonomie Fusion)** : on dessine le profil dans le canevas 2D abstrait (pas visuellement posé sur la face à l'écran) ; la vue ne se réoriente pas encore face à la face. Prochain pas : environnement de sketch réorienté + silhouette de la face en référence.

## 2026-07-08 (suite 7) — Sketch-sur-face v2 + prépa nuit autonome

- **Sketch-sur-face v2** : `solidops::faceOutline2d` projette les arêtes de la face (contour + trous + découpes) dans le repère 2D du plan de sketch ; le canevas les dessine en bleu pointillé (référence) et zoome dessus, et masque les placeholders `[3D LxlxH]` pendant le sketch. On dessine enfin SUR la face réelle. Verbe IPC `sketchface` (extraction de `beginSketchOnFace`) pour piloter/vérifier. Validé sur MOTOR_FIX (trous + découpe + arête courbe visibles ; cercle dessiné au bon endroit).
- **Prépa nuit** : `docs/FUSION_GAP.md` = liste priorisée de l'écart avec Fusion (sketch/features/assemblage/nav/paramétrique), taguée [AUTO]/[GUI]. `scripts/overnight-workflow.mjs` = workflow qui implémente ces features EN SÉQUENCE (jamais en parallèle : arbre partagé), chaque agent build+test Catch2+commit-si-vert/revert-si-rouge. REPRISE.md a une section « TRAVAIL NOCTURNE AUTONOME » en tête. Lex dort ~5-6 h et m'a autorisé à poursuivre seul : lancer le workflow après compaction, relancer par lots jusqu'à son retour.

## 2026-07-09 — Nuit autonome : 21 features vers l'ergonomie Fusion

Lex a dormi ~5-6 h en m'autorisant à travailler seul via des workflows
autonomes (build + test Catch2 + commit-si-vert / revert-si-rouge, en séquence).
Bilan : **suite 814/102 → 1256 assertions / 172 cas**, arbre propre, 21 features
commitées atomiquement.

**Incident nuit 1 (récupéré).** Le premier lancement du workflow a échoué :
surcharge serveur API 529 sur les 4 premières features, ET un agent mort a
laissé l'arbre sale, ce qui a fait échouer en cascade tout le reste (l'ancienne
règle « abort si arbre sale »). Rien de commité. Correctifs :
- Récupéré `hole-feature` du stash, fini/testé/commité à la main (`866e93d`).
- **Piège OCCT gravé** : `BRepPrimAPI_Make*::IsDone()` n'est pas fiable tant que
  `.Shape()` n'a pas forcé le build → toujours construire la forme et
  null-checker (mordu sur le cylindre du trou).
- **Workflow durci** (`dd5e3e0`) : chaque agent fait `git reset --hard HEAD` au
  démarrage (le commité est sauf) au lieu d'abandonner → plus de cascade ; +
  idempotence (grep avant d'implémenter) pour relancer sans doublon.

**Lot 1 (8 features)** : EXTRUDE modes New/Join/Cut/Symmetric ; SHELL (coque
BRepOffsetAPI_MakeThickSolid) ; congé/chanfrein d'arêtes CHOISIES (filletEdges/
chamferEdges) ; MATE d'assemblage (2 faces planes → gp_Trsf) ; export STL
(binaire/ASCII, CLI `export .stl`) ; mesure 3D (minDistance/MEASURE3D) ; snap
sur la référence de face en sketch ; table de paramètres PARAM (évaluateur
d'expressions, persistant).

**Lot 2 (7 features)** : détection d'interférences (CLASH/checkAllInterferences)
; patterns 3D (PATTERN3D rect, PATTERNPOLAR3D) ; SWEEP + LOFT ; snaps NEAREST/
NODE/TANGENT ; DRAFT (dépouille de faces) ; SECTION (plan de coupe → profil +
aire) ; **fondations de l'historique paramétrique** (`FeatureTree` : Sketch +
Extrude rejouables, régénération éditable — purement additif, nouveaux fichiers,
n'altère pas SolidEntity/.vkd).

**Lot 3 (6 features)** : export OBJ (maillage, à côté du STL) ; cœur des vues
normalisées (directions Top/Front/Right/Iso + alignToFaceDir) ; **persistance du
plan de travail** dans le .vkd + purge des snaps de sketch obsolètes ; dette 2D
(word-wrap MTEXT par largeur de colonne + suffixe DIMSTYLE dimpost) ;
**mise en plan HLR** (`render::projectToDrawing` + commande MAKEVIEW : projette
un solide en vues 2D par élimination des lignes cachées) ; détection de régions
auto (arrangement planaire de courbes sécantes).

**Vérifié à la main (CLI) :** STL (box → 12 triangles, 684 o), OBJ (24 v / 12 f),
PATTERN3D (3×2 → 6 corps), CLASH (overlap 200 mm³ exact), SECTION (aire 100 mm²),
MAKEVIEW TOP (4 arêtes visibles, projection 20 u), FeatureTree additif confirmé.

**À valider VISUELLEMENT par Lex (non testable sans souris) :** placement/miroir
éventuel de la vue MAKEVIEW par rapport au modèle ; ressenti des commandes 3D
nouvelles dans la GUI ; toutes ces features sont pour l'instant pilotables au
clavier/CLI — l'intégration GUI fine (boutons, gizmos, ViewCube widget, vue de
sketch réorientée) reste à faire et demande son pilotage.

**Non fait exprès (demande le pilotage de Lex ou est purement GUI)** : solveur de
contraintes de sketch (H/V/parallèle/tangent…) et cotes pilotantes ; gizmo de
déplacement 3D à la souris ; matériaux/apparences réalistes ; câblage de
`FeatureTree` dans SolidEntity/.vkd (refonte du modèle de données). Voir
`docs/FUSION_GAP.md` (items cochés).

## 2026-07-09 (suite) — Revue + UX 3D souris façon Fusion + GPLv3

Retour de Lex : la souris doit servir à placer les features 3D (trou…), avec
aperçu coloré ajout/retrait comme Fusion ; il faut scinder/fusionner des
solides (plan OU surface courbe) ; et « ça manque de fini » → revue générale
avant correctifs, en vue d'une distribution open source.

**Revue (3 agents lecture seule)** : (a) pipelines 2D/3D disjoints — la vue 3D
n'alimentait aucune commande ; (b) FeatureTree fonctionnel mais déconnecté du
document ; (c) **libdxfrw est GPLv2+ → binaire distribué = GPL ; MIT/Apache
impossible avec le DXF lié**. Décisions Lex : **tout GPLv3**, UX 3D d'abord,
câbler le FeatureTree.

**UX 3D (fait à la main, `2b5fa35`)** : la vue 3D devient un périphérique
d'entrée de commandes. `Command::preview3d()` (fantôme TopoDS + effet
Add/Remove/Neutral) ; HOLE le fournit (cylindre ROUGE translucide qui suit le
curseur). OcctViewWidget::attach(doc, processor) ; au survol pendant un prompt
Point : la face plane survolée devient le plan de travail, le point de surface
OCCT est projeté en UV (`projectToPlane2d`/`planePoint3d`, nouveaux publics),
snappé sur les features réelles de la face (faceSnapPoints2d, ~10 px), envoyé
en pointerHint, et le fantôme suit. Clic = le point ; si la commande demande
ensuite une entité, le solide du même clic répond : **HOLE 6 T + UN clic sur
une face = trou percé perpendiculairement à cette face**. Fini trouvés en
passant : les commandes 3D tapées ne rafraîchissaient jamais la vue 3D
(corrigé : onInteraction + barre de commande) ; FitAll ne se fait plus qu'au
premier affichage (la caméra ne saute plus).

**Lot 4 (workflow séquentiel, 5/5 commités)** :
- `763c5cd` **SPLIT/COMBINE** : splitSolid (BRepAlgoAPI_Splitter, outil = plan
  OU face courbe OU solide), splitByPlane ; commande SPLIT [XY/XZ/YZ/Solid]
  (héritage layer/couleur/composant), COMBINE/FUSE n solides ; clic droit 3D
  « Split solid by this face's plane ».
- `644e8c7` **FeatureTree câblé** : nœuds BaseShape/Hole/Shell + setters ;
  JSON round-trip ; SolidEntity::features (deep-copy, sérialisé dans
  geomToJson → .vkd + undo) ; regenerateFeatures() ; HOLE et SHELL enregistrent
  leur historique.
- `e746bde` **Panneau Propriétés paramétrique** : « hole 1: diameter » etc.
  éditables → régénération + transaction (undo OK).
- `841b63f` **MOVE3D P** : déplacement par 2 points cliqués (UV du plan de
  travail → vrai gp_Vec 3D), forme dx/dy/dz intacte.
- `cef6ea0` **GPLv3** : LICENSE (texte intégral gnu.org), section licences du
  README (tableau des deps), .desktop portable (Exec=vikicad, Comment anglais
  + [fr]), cibles cmake --install (bin, .desktop, icône, MIME), CONTRIBUTING,
  CHANGELOG 0.1.0, CI GitHub Actions.

Vérifié CLI : SPLIT XY 4 → 2 pièces ; COMBINE → 1 solide ; trou paramétrique
persistant dans le .vkd (« features » présent) ; cmake --install stage les 5
fichiers. **Suite : 1506 assertions / 191 cas verts.**

Reste à valider par Lex en GUI : ressenti du fantôme rouge + snap au survol,
clic-unique HOLE, Split par clic droit, édition du diamètre dans Propriétés,
MOVE3D P à la souris. Backlog suivant (avec son pilotage) : solveur de
contraintes 2D, vue de sketch réorientée, gizmo 3D, ViewCube widget,
enregistrement EXTRUDE dans l'historique paramétrique.

## 2026-07-10 — Passe « professionnel » : causes racines + harnais d'auto-test

Retour dur (et juste) de Lex : push/pull → pièce disparue, Ctrl+Z toujours
mort, pas de menu Edit, déplacements à l'aveugle — « trouve des process pour
te tester, révise tout, ne me déçois plus ».

**Méthode changée : reproduire avant de corriger, vérifier sur la vraie GUI
avant de livrer.**

Causes racines trouvées par reproduction/lecture (pas par devinette) :
1. **Pièce disparue** : `pushPullFace` sur face COURBE → ok=true avec un
   compound VIDE (0 solide), commité tel quel. Fix double : refus des faces
   non planes + `booleanOp`/`requireSolid` refusent tout résultat sans solide
   (généralisé à tous les producteurs de SolidResult, commit 9ecb3b1).
2. **Ctrl+Z JAMAIS fonctionnel** : DEUX QShortcut sur Ctrl+Z (constructeur +
   shortcuts.json) → « ambiguous » Qt → aucun ne tire. Fix : menu **Edit**
   (Undo/Redo/Delete, un seul binding chacun) + loadShortcuts ignore les
   touches déjà prises par les menus.
3. **RPC exec ne rafraîchissait pas la 3D** (3 captures identiques au test
   live). Fix : sync3DView dans le chemin IPC.
4. **Trièdre X/Y/Z** qui suit le curseur pendant toute saisie de point (fini
   le déplacement à tâtons).

**Harnais d'auto-test GUI : `scripts/gui-smoke.sh`** (commit 7beff7d) — lance
la vraie GUI (systemd-run), la pilote par IPC, vérifie 40 assertions : compte
d'entités ET diffs de captures d'écran (UNDO doit restituer le rendu au pixel
près), split/combine, export STL. À exécuter AVANT toute livraison à Lex.
A aussi corrigé au passage la lecture des réponses IPC fragmentées du CLI.

**Durcissement systémique** (workflow 5 agents, tous verts) :
- `TransactionScope` RAII + soupape UNDO/REDO (une transaction fuitée tuait
  l'undo en silence — plus possible, commit d49ddbb).
- `requireSolid` sur toutes les ops solides + 3 tests dégénérés (9ecb3b1).
- Menus complets : menu **Solids**, **Help > About** (version + GPLv3),
  vérification de couverture commande↔menu (69fe91c).
- Chasse aux échecs silencieux : chaque action refusée dit pourquoi (9b4ecd7).

**État : 1620 assertions / 210 cas verts + gui-smoke 40/40.**

## 2026-07-10 (suite) — Push/pull de trou, clic droit, onglets, SKETCHES v1

- **Push/pull sur paroi de trou = rayon** (sémantique Fusion) via FeatureTree,
  refus si ça fermerait le trou. **Clic droit** picke désormais ce qui est
  sous le curseur (l'état de pick vidé par les rebuilds le rendait muet).
  Test-vérité : EXTRUDE négatif = extrusion vers le bas, PAS un trou (Cut/HOLE
  pour ça).
- **Onglets** : bandeau d'outils à onglets Draw/Modify/Annotate/Measure/
  Blocks/Solids/Views (une rangée, fini le foutoir sur 3 lignes) ; panneaux
  Layers/Properties/Assembly tabifiés à droite (9811b4f).
- **SKETCHES v1** (9168b0c) — la spec de Lex, à la lettre : sketch = objet
  léger {nom, plan, entités}, registre persisté dans le .vkd ; commande
  SKETCH New/Open/Close/List ; sketch-sur-face auto-capturé ; groupe
  « Sketches » dans le browser (ouvrir/renommer/supprimer, sélection =
  entités surlignées) ; étiquette de sketch ouvert dans la barre d'état ;
  **les profils d'un sketch SURVIVENT à l'extrusion** (réutilisables — le
  smoke extrude deux fois le même profil), les dessins hors sketch sont
  consommés comme avant ; **AUCUNE dépendance solide→sketch** (éditer un
  sketch ne régénère jamais un solide existant — décision de conception
  explicite de Lex, gravée ici).
- État : **1703 assertions / 217 cas + gui-smoke 55/55** (scénario sketch
  inclus), vérifié indépendamment après le workflow.

## 2026-07-11 — Sketch UX round 2, refonte souris, ergonomie de sélection

Trois vagues de retours terrain de Lex, toutes traitées par cause racine,
chacune validée suite complète + gui-smoke avant livraison :

**Sketch UX (8094397, e04b40b)** : repère de face DÉTERMINISTE aligné monde
(pln.XAxis() d'OCCT était arbitraire → le « désalignement 90° ») ; icône UCS
X/Y dans le canevas ; bouton vert « ✓ Finish sketch » (coin du bandeau) avec
retour 3D robuste ; ISOLATION du sketch sur face (le dessin modèle n'est plus
superposé au plan de la face — c'était l'autre moitié du « désalignement ») ;
sketches VISIBLES en 3D (fil bleu clair sur leur plan).

**Bug tokenizer tueur (4ee9c9f)** : le nom auto des face-sketches contenait
des espaces → coupé en tokens → tous nommés « Sketch » → le 2e échouait en
silence → pas d'isolation. Noms mono-token (FaceSketch-N) + abandon visible.

**LA trouvaille de Lex : Espace tapait un espace (4ee9c9f)** : QCompleter
route les touches du popup DIRECTEMENT au line edit en contournant notre
event filter → avec le popup omniprésent, Espace≠Enter → toutes les commandes
semblaient « bloquées ». Espace soumet depuis le popup désormais. Même bug
famille : Enter détourné par la ligne auto-surlignée du popup (« l » lançait
une commande au hasard) → index nettoyé sur textEdited (pas textChanged, qui
casse la surbrillance des flèches — corrigé le 11 aussi).

**Refonte souris (1f04220)** : gauche = sélection + BOÎTE de sélection au
drag (AIS_RubberBand + SelectRectangle) ; orbite = drag DROIT, menu = clic
droit court (menu Qt supprimé au press, synthétisé au release) ; milieu =
pan ; le tout remappable (Preferences). Courbes de sketch = objets AIS
individuels pickables (EntityId) → EXTRUDE clique le cercle en 3D et utilise
LE PLAN DU SKETCH (sémantique Fusion) ; aperçu live d'extrusion bleu/rouge ;
menu d'options aux prompts Keyword (clic droit → [New/Join/Cut/…]).

**Ergonomie de sélection (8d1091b)** : courbes en mode WIRE (priorité OCCT >
faces → le survol allume LA COURBE posée sur une face) ; Alt+clic = résolveur
de conflits (liste en profondeur de tout ce qui est sous le curseur) ; menu
clic droit en ARBORESCENCE (Hole ▸ / Face ▸ / Edges ▸ / Move ▸ / Select ▸) ;
surbrillance contrastée du popup ; curseur flèche épinglé sur menus/onglets.

**État en pause : 1717 assertions / 218 cas + gui-smoke 55/55 verts.**
Pause décidée par Lex le 2026-07-11 ; reprise la semaine suivante.

## 2026-07-12 — FEATEDIT : l'éditeur de features headless

Le panneau Properties savait éditer les paramètres de trou/coque ; les agents
non. **FEATEDIT** (core/cmd/CommandsFeatEdit.cpp) expose EXACTEMENT le même
chemin (featureparams::set + SolidEntity::regenerateFeatures, UNE transaction)
en grammaire headless « paramètres avant sélection, id en dernier » :
`FEATEDIT <param> <valeur> <nodeIndex> <solidId>` avec param ∈ {diameter,
depth, centerx, centery, height, thickness} (centerx/centery → « center x/y »,
signés : DÉPLACENT le perçage) ; `FEATEDIT LIST <solidId>` imprime chaque
paramètre éditable « hole 1: diameter = 4.0 » (une décimale, contrat INSPECT).
Erreurs claires : id non-solide, solide sans historique, param/nœud
incompatible (rollback, rien sur la pile d'undo), régénération échouée.
Tests tests/test_featedit.cpp (LIST, volume après élargissement, déplacement
du perçage sondé par interferenceVolume, UNDO/REDO, tous les chemins
d'erreur) ; harnais gui-smoke étendu (LIST via IPC, élargissement visible à
l'écran, UNDO restaure le rendu, mismatch rapporté). Suite : 1951 assertions /
227 cas ; gui-smoke 72/72 verts.

## 2026-07-12 — Parité agent complète : les mains ET les yeux

Question de Lex : « le CLI a suivi tout du long, ou un agent va galérer ? »
Audit : 7 opérations étaient GUI-only (push/pull, congé/chanfrein d'arêtes,
coque à faces ouvertes, split par face, édition de trou, MATE, DRAFT). Deux
lots ont fermé l'écart, chacun validé suite + gui-smoke.

**Parité d'ACTION (9d13d2e→86ae2b6)** : `SubShape.{h,cpp}` (faceAt/edgeAt par
ordre TopExp déterministe, 0-based) ; `INSPECT` (liste faces/arêtes : indice,
type, aire/longueur, centroïde — le vocabulaire d'adressage, et la GUI annonce
l'indice au pick) ; `FEATEDIT` (éditer diamètre/centre/profondeur d'un trou en
headless) ; `PUSHPULL`/`SHELLOPEN`/`SPLITFACE` (par indice de face, courbe
incluse) ; `FILLETEDGES`/`CHAMFEREDGES`/`MATE`/`DRAFT` (par indices).
`docs/AGENT.md` = guide complet, chaque exemple exécuté avant commit.

**Parité de PERCEPTION (ad8a835, 88b60aa)** — l'exigence de Lex « comprendre
et VOIR, sinon useless » : `DESCRIBE`/`DESC` (résumé calculé lisible : volume,
aire, bbox, centroïde, historique des features, sketches, calques) +
`query describe` (MÊME données en JSON machine, numériques, AUCUN brep base64)
câblé CLI hors-ligne ET IPC ; verbe IPC `viewdir TOP|FRONT|ISO…` → la boucle
visuelle `view3d on → viewdir → screenshot → diff` ; `LIST` enrichi
(volume/bbox/features sur les solides).

**Preuve ultime — l'agent aveugle** : la sanity a joué un agent n'ayant QUE
`docs/AGENT.md` + le CLI : boîte 30×20×10 → trou d5 → `query describe`
volume=5803.6505 (exact) → `FEATEDIT diameter 8` → volume=5497.3454 (exact) →
export STEP (ISO-10303 valide). Verdict : le guide seul a suffi, zéro lecture
de source, zéro tâtonnement.

**État : 2182 assertions / 243 cas + gui-smoke 124 checks, tout vert.**

## 2026-07-12 (suite) — Export GUI, résolveur visuel, aperçu rayon X

- **File > Export** (STEP/DXF/STL/OBJ) : les moteurs existaient depuis M3/M7,
  le menu manquait ; verbe IPC `export` + 4 checks harnais (c263769). DWG =
  import seulement (écrire du DWG demande une licence ODA — DXF est la voie).
- **Résolveur de sélection VISUEL** : survoler une ligne de « Select ▸ » /
  Alt+clic surligne l'élément dans la vue (ae8952c) ; puis **aperçu RAYON X**
  (ad45f5b) : le candidat survolé est un fantôme AIS dans la couche
  Graphic3d_ZLayerId_Topmost — il brille orange AU TRAVERS de tous les
  solides (assemblages denses = candidats occlus, une surbrillance avec test
  de profondeur était invisible). L'aperçu ne touche plus jamais la vraie
  sélection (objet indépendant).
- État : **2182 assertions / 243 cas + gui-smoke 124 checks verts.**
- Prochaine étape convenue avec Lex : TOUR de l'appli + BRAINSTORM d'une
  nouvelle fonctionnalité (session suivante, après compaction).

## 2026-07-16 — Brainstorm : le prochain chantier est le PCB CAM

Backup du repo (source + .git, sans build/) sur la clé TRANSCEND :
`vikicad-backup-20260716-2020.tar.gz` — seule copie hors machine tant que
GitHub reste injoignable (Ethernet IPv6-only).

**Brainstorm avec Lex (le rituel convenu avant tout gros chantier).** Son
idée : lire et éditer les Gerbers et fichiers PCB sans repasser par un gros
EDA (Altium & co). Analyse : le Gerber RS-274X est du dessin 2D vectoriel —
tracés à épaisseur = polylignes à bulge, flashes = inserts de blocs, régions
= hatches, couches = calques, X2 = JSON préservé. Ajustement quasi parfait
avec le moteur existant, et trou réel dans l'écosystème (aucun ÉDITEUR
Gerber libre ; gerbv/GerbView = visualisation seulement).

**Décisions (AskUserQuestion)** : périmètre = CAM Gerber/Excellon (PAS d'EDA
complet — nets/routage/DRC = territoire KiCad) ; schémas = chantier SUIVANT
(scope pré-réfléchi : blocs intelligents + WIRE + refs auto) ; goldens = les
kits Gerber réels de Lex (il les fournit) + synthétiques commités + diff
d'images contre gerbv en renderer de référence.

Plan complet : **docs/PCB_CAM.md** (mapping, 3 défis — polarité LPC,
regénération de la table d'apertures à l'export, perf des cartes denses —
phases G1 import/rendu, G2 ergonomie CAM, G3 édition/export/panélisation/
pont DXF↔Gerber). En attente : kits de Lex dans ~/computer/pcb-ref/ et
`sudo apt install gerbv`.

## 2026-07-16 — Clôture G1 : import Gerber/Excellon + rendu fidèle, durci post-revue ✅

**Ce qui est construit (commits 0aab919, 5f3f160, 697b68a + durcissement).**
Parseur RS-274X complet pour le dialecte Altium (FSLAX25/MOIN, macros %AM
prim 21+1 avec rotation origine-macro, G36/G37, arcs G74/G75, LPC/LPD,
attributs X2 nus ET en commentaires `G04 #@!`), parseur Excellon (INCH/
METRIC, TZ/LZ, sections PLATED/NON_PLATED, slots), « ouvrir un kit » =
répertoire → un calque nommé/coloré par fichier, ordre de peinture cuivre→
silk→outline→perçages, TOUT le kit dans UNE transaction. Rendu LPC par
pixmap ARGB par calque (CompositionMode_Clear intra-calque). CLI `import`
et GUI (File > Open Gerber kit + IPC `open`).

**Durcissement post-revue adversariale (cette session) :**
- *Élection de contour corrigée (major)* : le GKO de S5M0PCBB est une ZONE
  keepout pleine (rectangle G36 sur l'antenne ESP32) — elle était élue
  « Outline » et rendue en pavé magenta opaque au-dessus de tout. Nouvelle
  élection : candidats GKO > GM1 > GM13, mais un candidat n'est plausible
  que s'il contient au moins un TRAIT (un fichier régions-seules = zone
  pleine) et s'il s'étend sur ≥ 60 % de la carte sur au moins un axe.
  Résultat vérifié : PCBB → Outline = GM1 (le profil du bord haut, encoches
  + languettes), Keepout = GKO peint SOUS le cuivre (rang 5, violet) ;
  PCBA → Outline = GM13 (GKO/GM1 vides). Fini le pavé qui masque l'antenne,
  fini le kit sans contour.
- *D00 rejeté* : `X..Y..D00*` était silencieusement dessiné comme un D01
  (trou du test `dnum > 3`). Désormais erreur explicite ligne N.
- *Un fichier cassé ne tue plus le kit* : en import RÉPERTOIRE, un fichier
  sniffé fab mais imparsable est skippé avec warning ; en import FICHIER
  explicite, l'erreur reste dure.
- *GUI : un fichier Gerber/Excellon SEUL s'ouvre* (sniff de contenu dans
  MainWindow::loadFile → chemin kit) — parité avec le CLI ; vérifié par
  gui-smoke (« open lone .GTL »).
- *scripts/gerber-ref-diff.sh* : diff visuel par couche contre gerbv
  (export PNG CLI, masques d'encre binarisés + dhash gui-smoke). SKIP
  propre tant que gerbv n'est pas installé ; seuils premier-run à
  calibrer à la première exécution réelle.

**Pièges rencontrés** : le « contour » d'une carte réelle peut n'être qu'un
fragment (PCBB : GM1 ne dessine QUE le bord haut façonné, 68 % de la largeur,
24 % de la hauteur) — d'où le critère un-seul-axe ; et un GKO non vide n'est
pas forcément un contour (keepout d'antenne) — d'où le critère « au moins un
trait ». Détails dans LESSONS.md.

**État des tests : 3807 assertions / 274 cas ctest TOUS verts (2182/243 au
départ du chantier) ; gui-smoke 149 checks verts (124 au départ).** Captures
de validation : scratchpad `g1-fix/kitA-after.png`, `g1-fix/kitB-after.png`.

**Dette assumée (voir PCB_CAM.md)** : %SR non-identité refusé, G85 slots
Gerber absents du dialecte, exposure 0 macro refusée, tracé rectangle =
approximation ronde (aperture R en D01), import kit tout-ou-rien seulement
assoupli côté répertoire. En attente Lex : `sudo apt install gerbv`.

## 2026-07-17 — Calibration gerber-ref-diff : le bug d'ordre LPC attrapé par le renderer de référence ✅

Premier run RÉEL de `scripts/gerber-ref-diff.sh` (gerbv enfin installé) :
28 FAIL / 32 couches. Une matinée d'enquête, TROIS causes — et une victoire
du process, parce que chacune a été prouvée avant d'être « corrigée » :

- **(A) Le « bug » d'ordre de peinture LPC… n'existait pas.** Le diff
  montrait ~27 % d'écart d'encre sur les couches cuivre, symptôme parfait
  d'une composition en 2 passes (tous les LPD puis tous les LPC). Golden
  synthétique `lpc_redraw.gbr` (plan → clear → piste re-dessinée → 2e clear
  → pastille flashée), sondes de pixels, et même INJECTION volontaire du
  bug hypothétique : la composition suit déjà strictement l'ordre du
  document, et les sondes détectent bien le bug quand on le crée. Le check
  reste commité en verrou de régression (gui-smoke, phase `lpc:`).
- **(B) Le vrai coupable : les décorations du canvas.** Glyphe UCS +
  réticule gonflaient la bbox d'encre des captures → crop faussé → toutes
  les couches divergeaient. D'où `screenshot PATH clean` (IPC
  `"overlays": false`) : rendu du document SEUL, partagé avec le chemin de
  peinture interactif. Le flag vaut aussi en vue 3D (capture 2D par
  définition) et l'IPC `open` remonte désormais les warnings d'import.
- **(C) Gerber valide mais VIDE** (PCBA GKO/GM1 : en-tête + M02) : refusé à
  l'ouverture avant, maintenant document vide + warning « valid but
  empty » (comportement gerbv) ; vide-vs-vide = PASS dans le diff.

Bonus tiré des chiffres : les perçages Excellon se rendaient en ANNEAUX
(cercles cosmétiques) vs disques PLEINS chez gerbv — dhash .TXT 58/104.
`CircleEntity` se remplit quand l'entité porte le tag `plated` → 11/40.

**Résultat : 32/32 couches VERTES**, seuils calibrés sur les maxima réels
+30 % (dhash ≤ 170 — max observé 132, halo AA du cuivre PCBB.GBL vérifié à
l'œil — ; ink-delta ≤ 3 pts). Le script (~12 s) tourne maintenant en stage
final OPTIONNEL de gui-smoke : SKIP silencieux sans gerbv/kits, FAIL sinon.
La parité visuelle avec gerbv est sous harnais permanent.

**État des tests : 3833 assertions / 275 cas ctest verts ; gui-smoke
157 checks verts (dont le stage refdiff).**

## 2026-07-17 — G2 : la pile de couches façon CAM (alpha, rang, rôle, BOARDVIEW) ✅

Quatre briques, toutes servies par le CommandProcessor unique (parité
CLI/IPC/GUI vérifiée dans les deux canaux) :

- **Alpha par calque** (`Layer.alpha` 0-100, défaut opaque) : le calque
  translucide passe par le composite ARGB déjà utilisé pour le LPC,
  opacité appliquée AU BLIT — le calque fond comme UNE surface, les
  recouvrements internes (piste sur piste) ne s'assombrissent pas.
  `LAYER <nom> ALPHA n`, colonne Alpha du LayerPanel, persisté .vkd
  (colonnes ajoutées par ALTER TABLE toléré + SELECT à repli pour les
  fichiers pré-G2) et exposé dans `query layers`.
- **Ordre de dessin générique** (`Layer.rank`, plus petit = peint d'abord) :
  stable-sort des entités par rang de calque au rendu — égalité de rang =
  ordre du document, donc TOUT document pré-G2 (rangs 0 partout) rend
  bit-identique (verrouillé par les hashes gui-smoke et refdiff 32/32).
  L'importeur de kit grave désormais ses rangs sur les calques ; UP/DOWN
  matérialise les rangs 0..n-1 puis échange (▲▼ dans le panneau).
- **Rôle Gerber réassignable** (`Layer.gerberRole`) : posé par l'importeur,
  réassignable par `LAYER <nom> ROLE <r>` / menu contextuel — recolore à la
  palette du rôle et re-range (Outline magenta rang 90 : l'échappatoire de
  l'élection de contour, dette G1 soldée).
- **`BOARDVIEW TOP|BOTTOM|ALL`** (+ View > Board view) : TOP atténue le côté
  bottom à 25 % (perçage/contour toujours pleins), BOTTOM symétrique ET vue
  miroir X **au niveau Camera2d** (worldToScreen/screenToWorld/panPixels) —
  picking, snaps et zoom marchent tels quels, la sérigraphie bottom se lit
  à l'endroit, exactement la « vue côté soudure » CAM. Le miroir est un
  état de vue (jamais persisté, remis à zéro à l'ouverture d'un document).
  ALL restaure tout — capture clean identique À L'OCTET à l'initiale.

Leçon de mesure au passage : le comparateur d'encre en NIVEAUX DE GRIS de
gui-smoke est quasi aveugle au swap cuivre rouge↔bleu (luminances 108 vs
121 — sous le seuil de 16) : l'inversion de pile a été validée par sonde
RGB (pixel du plan : (229,57,53) → (61,126,255)), pas par le bp gris.

**État des tests : 3961 assertions / 285 cas ctest verts ; gui-smoke
173 checks verts (16 nouveaux `stack:`, refdiff 32/32 inchangé).**

## 2026-07-17 — G2 : mesurer sur les gerbers comme un outil CAM (MINDIST, snaps, cotes) ✅

- **Snaps pastilles** : `InsertEntity::snapPoints` offre désormais le point
  d'insertion en Endpoint ET en **Center** (l'origine de flash d'un bloc
  GBR-* est le centre de la pastille) ; le SnapEngine passe par la même
  méthode au lieu de son push manuel. Coter centre-à-centre marche avec le
  seul osnap Center. Traces larges (extrémités/milieux), arcs à bulge
  (centres) et perçages (centres) étaient déjà couverts — verrouillés par
  deux nouveaux tests [snap][gerber].
- **MINDIST** (alias MD, CommandProcessor unique donc parité CLI/IPC/GUI
  gratuite — vérifiée dans les deux canaux) : distance minimale BORD À
  BORD, sémantique matière. Noyau core/edit/MinDist.cpp : chaque entité
  devient une soupe capsules (segment + rayon — trace large = width/2) /
  disques (cercle = rayon) / polygones remplis (empreinte réelle des blocs
  GBR-* via la transformation d'insert, anneaux even-odd des pours), en
  réutilisant l'aplatissement du renderer (buildPrimitives, strokes filled
  → anneaux, width → rayon de capsule). Ce qui ne se réduit pas à des
  strokes (texte...) replie sur sa bbox et la sortie LE DIT (`method:
  "bbox"` + note). Recouvrement/contact → 0 + `overlap:true`, containment
  pur détecté (perçage entièrement dans sa pastille). Sortie : ligne
  humaine, points les plus proches, trailer JSON compact (`mindist.mm/pa/
  pb/method/overlap`, mm pleine précision) documenté dans AGENT.md §7b.
- **Ligne témoin** : overlay transitoire posé dans le CommandContext
  (ligne pointillée + tics aux deux points), dessiné par le canvas jusqu'à
  la PROCHAINE commande (le processor le purge au démarrage suivant) ;
  jamais dans contentImage() donc les captures clean restent géométrie
  pure.
- **Valeurs à la main** : traces parallèles 2.0−0.25−0.15 = 1.6 ; trace vs
  perçage 5−1−0.2 = 3.8 ; pastilles rect 2×1 à 5 mm = 3.0 ; perçages réels
  du kit A : |c1−c2|−r1−r2 = 7.510364123916017 mm reproduit à 1e-9 près
  (unitaire + gui-smoke recoupent la formule depuis les données query).
- **Cotes sur kit réel** : DIMALIGNED centre-pastille → centre-pastille
  vérifié offline (entité dimension avec a/b exacts) et en live : bloc
  gui-smoke `measure:` (12 checks) — MINDIST perçage-perçage == formule,
  témoin visible au canvas, cote posée (+1 entité, capture clean stable à
  0 pixel changé), UNDO restaure le rendu initial pixel pour pixel. Au
  passage : img_cmp exporte le compte BRUT de pixels changés
  (img_px_changed) — les bp planchonnent à zéro sur une cote fine, le
  canvas 2D étant déterministe le compte brut est fiable.

**État des tests : 4046 assertions / 299 cas ctest verts ; gui-smoke
185 checks verts (12 nouveaux `measure:`, refdiff 32/32 inchangé).**

## 2026-07-17 — G2 : l'inspection — chaque objet gerber sait CE QU'IL EST ✅

Troisième lot G2. Une pastille cliquée doit se raconter ; un agent doit
pouvoir lire la table d'apertures et le rapport de perçage sans rouvrir le
fichier source. Le tout pensé fondation G3 : l'export RS-274X/Excellon
régénérera ses tables depuis ces métadonnées.

- **Tags d'entités** : l'importeur Gerber pose `dcode:N` sur tout objet
  peint par une aperture (traces coalescées, arcs, flashes ; les régions
  G36/G37 n'ont pas d'aperture → pas de tag), l'importeur Excellon pose
  `tool:"Tn"` à côté du `plated` existant. Voyage via l'extra JSON — undo,
  .vkd et queries gratuits.
- **Tables persistées au calque** : nouveau `Layer.camMeta` (QJsonObject),
  colonne `cam_meta` dans .vkd (ALTER TABLE toléré + SELECT à 3 étages :
  +cam_meta → +alpha/rank/role → legacy — les fichiers d'HIER, avec
  colonnes G2 mais sans cam_meta, gardent leur pile). Gerber :
  `{"apertures":{"Dnn":{shape, params mm, macro?, hole?, desc, usage}}}` ;
  Excellon : `{"tools":{"Tn":{dia, plated, usage}}}`. Visible en `cam`
  dans query layers (seulement si non vide).
- **AMPARAMS** : Altium émet `G04:AMPARAMS|DCode=15|XSize=23.62mil|...|
  Shape=RoundedRectangle|` avant chaque %AM — la vérité niveau designer.
  Capturé au parse (brut, par D-code), converti en desc lisible :
  « RoundedRect 0.600x0.900 r=0.054 rot 270deg » (l'exemple du brief,
  reproduit verbatim sur le kit réel). Sans AMPARAMS : « Macro NOM ~WxH »
  (bbox des primitives). C/R/O/P décrits depuis leurs params mm.
- **APERTURES [calque]** (APER) : table alignée D-code/desc/usages + trailer
  JSON (contrat MINDIST : dernier message commençant par `{`). Test kits
  réels : {usage>0} == « Used DCodes » du .REP, couche par couche, sur les
  deux kits — y compris l'égalité vide du GKO keepout de PCBB (un fichier
  100 % régions ne définit aucune aperture, et le .REP le dit pareil).
- **DRILLREPORT** (DR) : table par diamètre+platage sur les cercles VIVANTS
  (un ERASE se voit au rapport suivant), outils et calques listés par
  rangée, trailer JSON. Golden : chaque outil des .DRR retrouvé (platage,
  ø ±0.01, compte EXACT), totaux 182 (PCBA) / 330 (PCBB).
- **Inspecteur PropertiesPanel** : section lecture seule au-dessus de la
  géométrie — `gerber D-code`, `gerber aperture` (desc de la table du
  calque), `gerber polarity` (dark / clear LPC), `drill tool` + `drill
  plating`, `layer role`. Nouvelle commande générique **SELECT [ids]**
  (SEL, vide = clear) : le pickfirst headless (MINDIST pré-sélectionné
  vérifié en test) ET le moyen de piloter le panneau par IPC ; `query ui`
  expose `propRows` (les rangées visibles du QTableWidget) — le panneau
  est vérifié par gui-smoke sur le vrai widget, pas sur une maquette.
- **Dette G1 soldée — couche « 0 »** : un kit importé dans un document
  VIERGE (l'état des trois canaux d'open) supprime la couche « 0 » du
  constructeur (calque courant → première couche du kit) ;
  NativeStore::load ne la ressuscite pas quand le fichier n'a pas de ligne
  id 0 (Document::dropEmptyLayerZero, refus si une entité ou un bloc la
  référence). Un document NON vierge garde sa « 0 » — flux DXF/2D intacts.

**État des tests : 4380 assertions / 307 cas ctest verts (8 nouveaux cas
test_cam_inspect dont 2 goldens kits) ; gui-smoke 200 checks verts (15
nouveaux `inspect:`), refdiff 32/32 inchangé.**

## 2026-07-17 — Clôture G2 ✅ : revue adversariale + fix MINDIST union

Passe de revue adversariale sur les 6 commits G2 (deux reviewers
indépendants, kits réels décodés à la main comme vérité) : DRILLREPORT ==
.DRR ligne à ligne, APERTURES == .REP couche par couche sur les DEUX kits,
MINDIST recoupé à 1e-9 sur perçages/pastilles/traces (rotations d'insert
vérifiées : 0.900176 pour le D15 rot 270, pas 0.600202),
alpha/rank/role persistants, .vkd pré-G2 rétro-compatibles. Deux défauts
réels trouvés dans core/edit/MinDist.cpp, le majeur corrigé aujourd'hui :

- **[majeur, corrigé] La parité even-odd inter-anneaux mentait sur les
  pastilles macro multi-anneaux.** Un RoundedRect Altium flashe 6 anneaux
  qui se RECOUVRENT (2 rects + 4 disques de coin) — sémantique d'UNION. Le
  test de containment de MINDIST appliquait la parité even-odd à travers
  TOUS les anneaux : un point couvert par 2 anneaux comptait « dehors »,
  et un objet 100 % enterré dans la pastille sortait « 0.196 mm (exact),
  overlap:false » (distance vers une couture INTERNE de l'union). Repro
  kit réel : cercle au centre du flash D15 #773 → maintenant
  `overlap:true, mm:0`. Fix : `insideUnion` (even-odd DANS un anneau,
  union ENTRE anneaux — exactement ce que peint le renderer SOLID qui
  remplit chaque anneau individuellement) + un point représentatif par
  ANNEAU côté invité. Test unitaire d'abord (pastille « plus » en 2 rects
  qui se croisent, rouge avant fix), les recouvrements partiels passaient
  déjà par les distances de frontière négatives.
- **[mineur, dette] Pastilles rondes = polygones inscrits** → clearance
  sur-estimée jusqu'à ~2 µm en oblique (non-conservateur). Documenté en
  dette PCB_CAM.md, à régler avec les empreintes exactes de l'export G3.
- **[mineur, corrigé] Overlay MINDIST illisible à l'échelle carte** : le
  pointillé rose cosmétique 1 px se noyait dans le cuivre. Halo sombre
  4 px sous les pointillés 1.8 px — lisible sans zoomer, toujours hors
  captures clean.
- **[mineur, acté] Snap Center sur le point d'insertion de TOUT insert**
  (pas seulement GBR-*) : changement de comportement assumé pour les
  dessins 2D à blocs, documenté (LESSONS + dette PCB_CAM).

**État des tests : 4384 assertions / 308 cas ctest verts (+1 cas union
multi-anneaux) ; gui-smoke 200 checks verts, refdiff 32/32 inchangé. G2
CLÔTURÉ — prochaine étape G3 (édition + export RS-274X/Excellon).**

## 2026-07-17 — G3 : les écrivains RS-274X + Excellon, la boucle CAM bouclée ✅

La phase entière tient en une journée parce que G2 avait préparé le
terrain : `dcode`/`tool`/`gpol`/`plated` sur les entités, tables
d'apertures/outils dans `Layer.camMeta`, macros %AM persistées. Détail
technique complet dans PCB_CAM.md (blocs « Fait 2026-07-17 ») ; commits
258f0ab → 7e860aa. L'essentiel :

- **GerberWriter** : dialecte moderne %FSLAX46Y46/%MOMM, LPD/LPC en suivant
  l'ORDRE de peinture, G36/G37 pour les régions, table d'apertures
  RÉGÉNÉRÉE (définition d'origine si le width est intact — un tracé à
  aperture RECT ressort en R —, `C,w` pour un width édité, %AM re-émis
  VERBATIM converti inch→mm, transformations d'insert repliées dans les
  params standard, fallback macro outline + warning) ;
- **ExcellonWriter** : M48/METRIC,TZ, sections ;TYPE=PLATED/NON_PLATED,
  coordonnées DÉCIMALES EXPLICITES (tranché par l'expérience gerbv — voir
  LESSONS), table d'outils régénérée (groupage 1e-4, diamètre pleine
  précision du premier cercle) ;
- **export kit** (rôle+côté → extension Altium, tous les Drill dans UN
  .TXT) sur les 3 canaux (CLI/IPC/GUI), export mono-calque, PLWIDTH /
  LAYER CURRENT, PANELIZE (grille du contenu fab, un undo), pont
  DXF↔Gerber dans les deux sens (width constant à travers LWPOLYLINE 43 ;
  polyligne fermée + ROLE Outline → .GKO propre) ;
- **LE test de vérité** : gerbv rend chaque couche exportée identique à
  l'originale sur les DEUX kits (28 couches Gerber + drills), re-import
  sémantique à 1e-3 mm, comptes par outil == .DRR.

## 2026-07-17 — Clôture G3 ✅ : revue adversariale de l'export + garde-fous

Deux reviewers indépendants ont attaqué l'étage d'export : ré-export des
kits par leurs soins, décodage des flux avec leurs PROPRES parseurs
FS/MO/G36/LP/AM (pire déviation 0.000000000 mm — l'invariant
orig_int(2:5 inch)×254 = exp_int(4:6 mm) tient partout), apertures 33/33 à
1e-5 mm, décodage MANUEL de lignes brutes confronté aux entités source,
multiset Excellon (position, ø, platage) identique à 1e-6 sur 182+330
trous. Géométrie : irréprochable. Mais la revue a trouvé UN vrai trou
d'usage et une grappe de pièges opérateur, tous corrigés le jour même,
test rouge d'abord (commits bafd02d, 4117ab6) :

- **[majeur] `Drill-NPTH` était inatteignable** : le token n'existait pas
  dans gerberRoleSpecs() et le mapping nom→rôle matchait `DRILL` avant
  `DRILL-NPTH` — le calque importé portait le rôle `Drill`, `LAYER n ROLE
  Drill-NPTH` répondait « unknown role », et un trou DESSINÉ par
  l'utilisateur sortait TOUJOURS en PLATED (trou de fixation métallisé
  chez le fabricant, sans aucun moyen d'exprimer l'intention NPTH). Les
  défauts NPTH de l'ExcellonWriter et de DRILLREPORT étaient du code mort
  — et DEUX tests existants codifiaient le bug (corrigés vers le
  comportement juste, pas affaiblis). Fix minimal dans GerberRole.cpp :
  spec ajoutée + NPTH testé avant le préfixe générique.
- **[mineurs, tous corrigés]** : %TF nu → forme commentaire Altium
  `G04 #@!` + aperture placeholder sur calque à régions seules (gerbv ne
  crie plus CRITICAL/RS-274D sur nos exports — silence total vérifié) ;
  CLI `export` extension inconnue → E_FORMAT (fini le DXF silencieux
  nommé « gerbers ») ; warning extension↔dialecte (Excellon dans .gbr,
  RS-274X dans .txt) ; échec dur mi-kit → les fichiers déjà écrits sont
  SUPPRIMÉS et nommés dans l'erreur ; PANELIZE plafonné (2 M de clones —
  100×100 sur kit A = 23 M refusé net).
- **[dette actée]** : le JEU de fichiers exporté du kit B diffère de
  l'original (GKO = Outline élu, keepout/pads/mech en mono-calque) —
  documenté PCB_CAM avec le réflexe `skippedLayers`.
- **Nouveau juge au harnais** : `scripts/gerber-export-diff.sh` — gerbv
  sur l'ORIGINAL vs gerbv sur l'EXPORTÉ, apparié par calque SOURCE (le
  `fileLayers` ajouté au JSON d'import CLI), seuils SERRÉS. 31/31 PASS
  (dhash ≤ 1/1024, encre 0), ~5 s, stage final de gui-smoke.

**État final : ctest 5142 assertions / 334 cas ; gui-smoke 224 checks
(~1 min 50) ; ref-diff 32/32 ; export-diff 31/31. G3 CLÔTURÉ.**

## 2026-07-17 — BILAN DU CHANTIER PCB CAM 🏁 (16→17 juillet, G1+G2+G3)

Décidé au brainstorm du 16, LIVRÉ le 17 au soir. VikiCAD est devenu ce
que le plan visait : un éditeur CAM de fichiers de fabrication — lire,
comprendre, mesurer, éditer, réexporter du RS-274X et de l'Excellon, sans
EDA, le trou réel de l'écosystème Linux (gerbv/GerbView ne font que
regarder).

**Chiffres avant/après** (avant = pause du 2026-07-11) :
| | avant | après |
|---|---|---|
| ctest | 2182 assert. / 243 cas | **5142 / 334** |
| gui-smoke | 124 checks | **224** |
| juges externes | — | ref-diff 32/32, export-diff 31/31 |
| formats | DXF/DWG/STEP/STL/OBJ/PDF | + **RS-274X, Excellon** (les 2 sens) |

**Les paris qui ont payé :**
- **La polarité LPC comme ORDRE DE PEINTURE** (le concept neuf de G1) :
  champ `sort` existant + composite ARGB par calque — le piège classique
  du deux-passes (darks puis clears) évité, verrouillé par les probes
  pixel de gui-smoke et un golden dédié (lpc_redraw).
- **gerbv comme juge de paix, nous HORS de la boucle** : d'abord notre
  rendu vs gerbv (G1, ref-diff — a attrapé un vrai bug d'ordre LPC), puis
  gerbv vs gerbv sur original/exporté (G3, export-diff) : l'écriture est
  validée par un renderer qu'on n'a pas écrit.
- **.DRR/.REP d'Altium comme vérités indépendantes** : APERTURES == .REP
  et DRILLREPORT == .DRR couche par couche sur les deux kits — des goldens
  que PERSONNE chez nous n'a fabriqués.
- **camMeta pensé pour l'export dès l'inspection G2** : ré-émettre la
  définition D'ORIGINE (apertures rect, %AM verbatim) a contourné
  élégamment la dette de rendu G1 « bouts ronds » — l'exporté est parfois
  plus fidèle que notre écran, et c'est le bon sens de fidélité.
- **Les revues adversariales par phase** : chacune a trouvé au moins un
  vrai bug (élection de contour G1, union even-odd MINDIST G2, rôle NPTH
  G3) — aucun n'aurait été vu par nos tests « sympathiques ».

**Ce qui reste (dette consolidée, tout documenté dans PCB_CAM.md)** :
flashes ronds tessellés (~2 µm MINDIST), %SR et G85/slots absents,
calques sans mapping kit exportés un à un (jeu de fichiers ≠ original sur
kit B), PANELIZE sans rails/mousebites, exposure 0 des macros refusée.
Rien de bloquant pour l'usage réel ; à réévaluer quand Lex s'en sert.

**Prochains chantiers en réserve** (REPRISE.md) : gizmo de drag direct,
EXTRUDE/REVOLVE dans FeatureTree, contraintes de sketch, release GPLv3,
et le chantier schémas pré-réfléchi au brainstorm.

## 2026-07-23 — Point de départ 3D : sketch sur les plans d'origine ✅

**Le trou UX (rapporté souris par Lex le 17)** : un document 3D VIDE
n'offrait aucun chemin vers un premier sketch — `WORKPLANE` ne
connaissait que XY/OFFSET, aucun menu Sketch, et le clic droit « sketch
sur face » suppose une face existante. « Le point de départ de tout
nouveau projet » était introuvable.

**La solution (commits `f8afa8c` + `be4a69c`)** :
- `WORKPLANE XY|XZ|YZ [OFFSET d]` — repères calculés À LA MAIN (jamais
  via OCCT, cf. le bug des 90° en LESSONS), chacun choisi pour que sa vue
  standard lise le sketch à l'endroit : XY (u=+X, v=+Y, n=+Z, vue TOP),
  XZ (u=+X, v=+Z, n=−Y, face à FRONT), YZ (u=+Y, v=+Z, n=+X, face à
  RIGHT). OFFSET toujours le long de la normale. Rétro-compat stricte
  (`WORKPLANE` nu = XY Z=0, `WORKPLANE OFFSET d` = XY Z=d).
- GUI : menu **Solids ▸ New sketch ▸ Top/Front/Right/Offset plane…** et
  clic droit 3D (sur le VIDE : seul item ; doc plein : après les actions
  existantes) → `beginSketchOnPlane` : WORKPLANE + `SKETCH NEW
  PlaneSketch-N` via le CommandProcessor unique, isolation canvas, ✓
  Finish et retour 3D — le même flux que le sketch-sur-face.

**Clôture de la revue adversariale (verdict CONFORME, 2 minors — les
deux traités aujourd'hui)** :
1. **Piège .vks corrigé** (le vrai bug de la revue) : `WORKPLANE XZ`
   suivi d'une commande sur la ligne suivante avalait son premier token
   (terminaison de l'étape OFFSET optionnelle) puis jetait le reste de
   la ligne — document vide, ok:true. Fix générique `Step::doneRepush()`
   dans le CommandProcessor : le token étranger est re-soumis comme
   nouvelle ligne de commande (sémantique AutoCAD .scr). Reproduit par
   test AVANT le fix ; bonus : le chaînage `WORKPLANE XZ RECT 0,0 10,10`
   sur UNE ligne marche désormais, en script comme dans la barre.
2. **gui-smoke couvre enfin le sketch-sur-face** : phase « face: »
   (box 40x30x10 → viewdir TOP → pick3d centre → sketchface → CIRCLE
   20,15 r5 → SKETCH CLOSE → EXTRUDE 5), cylindre vérifié au 1e-6 :
   bbox (15,10,10)-(25,20,15), volume π·125 = 392.699 mm³.

**Chiffres** : ctest 5142/334 → **5287 assertions / 340 cas** ;
gui-smoke 224 → **260 checks**, ALL GREEN. Reste : validation souris de
Lex (liste en tête de REPRISE.md).

## 2026-07-23 — Ergonomie sketch : préfixes/alias, RECT D, Propriétés rectangle, Extrude au clic droit ✅

**Les 3 manques rapportés souris par Lex (2026-07-23)** :
1. « r/re/rec » ne font rien, seul RECT marche ; il veut entrer les
   dimensions naturellement (« d ») avant ou après le premier clic.
2. Les propriétés d'un rectangle n'exposent pas ses dimensions.
3. Clic droit sur un profil de sketch fermé en 3D : Move ▸ / New
   sketch ▸ seulement — pas d'Extrude.

**La solution (commits `316c433`, `3c852ce`, `3e436ef`, `9698336`
+ clôture)** :

- **Résolution de préfixe unique dans le CommandProcessor** (`resolveName`,
  parité CLI/IPC/GUI gratuite) : exact d'abord (nom OU alias), puis
  préfixe unique dédupliqué par commande CANONIQUE (`REC` matche
  RECT+RECTANGLE = une seule commande → RECT). Ambigu = REFUS listant
  les candidats (`ambiguous command R — matches RECT, REDO, REVOLVE,
  ROTATE, ROTATE3D`) — rien n'est jamais lancé au hasard. La liste parle
  en noms canoniques (`D` liste ERASE via DEL — voulu, cf. LESSONS).
- **Décision alias** : sur dump du registre réel, TOUTE la table AutoCAD
  visée existait déjà (L, C, A, PL, M, CO/CP, RO, MI, SC, TR, O, F, CHA,
  E, X, Z, U, EX→EXTEND, EXT→EXTRUDE…) ; seul **REC→RECT** manquait,
  ajouté. Aucun alias refusé/retiré ; `EX` RESTE l'alias exact d'EXTEND
  (l'exact bat le préfixe), verrouillé par test. L'autocomplétion rend
  les alias en `REC → RECT` ; la barre mappe la ligne vers le canonique
  SANS toucher au traitement d'Enter/popup (leçon historique respectée).
- **RECT Dimensions** (sémantique RECTANG) : `First corner or
  [Dimensions]:` → point OU D ; `Length:`/`Height:` SIGNÉS (négatif =
  l'autre côté), `First corner:` ensuite si absent ; D accepté aussi au
  prompt du 2e coin ; preview live partout. Pas d'étape optionnelle ⇒
  pas de doneRepush nécessaire (documenté dans le code).
- **Propriétés rectangle** (`core/doc/RectProfile.{h,cpp}`) : détection
  = polyligne fermée 4 sommets sans bulge, angles droits (|cos| ≤ 1e-6),
  orientation quelconque. Ancre = sommet le plus proche de l'origine
  monde (égalité → indice le plus bas), Length = grand côté ; l'édition
  étire le long des directions ORIGINALES, ancre fixe. Lignes
  Length/Height éditables dans PropertiesPanel (pattern featureparams),
  TransactionScope, refus des valeurs ≤ 0.
- **Extrude… au clic droit 3D** : sur un profil fermé extrudable (même
  critère `wiresFromEntities` que la commande), item avant Move ▸ ;
  dialogue hauteur mm (retient la dernière), puis `EXTRUDE <h>` via le
  CommandProcessor partagé — tient au prompt Mode <New> avec le ghost,
  Enter commite. AGENT.md §2a documente la parité headless.

**Clôture de la revue adversariale (verdict CONFIRMÉ, 0 critical/major,
3 minors)** : (1) commentaire de test 724→925 corrigé
(test_rect_profile.cpp — assertions déjà justes) ; (2) liste ambiguë en
noms canoniques = design assumé, consigné dans LESSONS ; (3) piège IPC
PRÉEXISTANT (exec laissant un prompt ouvert avale les exec suivants,
déblocage `exec ""`) documenté dans LESSONS, correctif processeur remis
à un lot futur.

**Chiffres** : ctest 5287/340 → **5848 assertions / 348 cas** ;
gui-smoke 260 → **281 checks** (nouvelle phase « ergo: » : REC en IPC,
refus de R, RECT D sommets prédits à la main, lignes Propriétés lues via
query ui, extrusion 6000 mm³ = la ligne même du clic droit, UNDO total).
TOUS VERTS. Reste : validation souris de Lex (liste en tête de
REPRISE.md).

---

## 2026-07-25 — STL en import + couleurs STEP récupérées (XCAF) ✅

**Contexte.** Deux constats de Lex. (1) « vikicad ne prend pas en charge
les STL » : l'export existait depuis la nuit autonome du 09, l'import
n'avait jamais été écrit — un `.stl` tombait dans la branche kit Gerber
et sortait `E_GERBERKIT: no Gerber or Excellon files recognized`, erreur
trompeuse. (2) « on semble perdre les couleurs des STEP lors de la
conversion, c'est le cas ? ou il n'y en a juste pas de sauvegarde dans le
step ? » — question tranchée par la mesure avant d'écrire une ligne.

**Réponse à la question des couleurs, prouvée sur les fichiers de Lex.**
Elles SONT dans les fichiers, et c'est vikiCAD qui les jetait :
`BOUCLIER_BLACK_N_ClearBlue.step` porte 2 `COLOUR_RGB` + 3 `STYLED_ITEM`,
`ELECTRONIK_BLACK_N_WHITE.step` 3 + 13, `RobotSumoS5M0V1.step` 3 + 5 ;
en revanche `ESP32 Heltec WIFI.STEP` (AP203) n'en porte aucune — donc les
deux cas existent et il fallait pouvoir les distinguer. Reproduction
headless avant correction : les 3 solides de BOUCLIER arrivaient tous en
`bylayer`, sans nom ni transparence.

**Trois endroits perdaient la couleur, pas un :**
1. `importStep` lisait avec `STEPControl_Reader` — géométrie SEULEMENT.
2. `exportStep` écrivait avec `STEPControl_Writer` — donc l'aller-retour
   restait destructeur même une fois le lecteur corrigé.
3. `exportObj` n'émettait aucune matière, et côté plugin Obsidian un
   `MeshStandardMaterial` gris unique écrasait tout inconditionnellement.

**Livré.**
- **`importStl`** : `RWStl::ReadFile` (angle de fusion π/2, soudure des
  sommets coïncidents) → `Poly_Triangulation` → `BRep_Builder::MakeFace`
  → UNE face sans surface, logée dans le `SolidEntity` existant. Aucun
  nouveau type d'entité, aucun nouveau renderer : la sérialisation
  BinTools passe `withTriangles=true` (vérifié, sinon un maillage
  disparaîtrait en silence à la réouverture du `.vkd`), et une face
  porteuse d'une seule triangulation n'a AUCUNE `TopoDS_Edge` — donc la
  garde à 4000 arêtes de `updateCache()` saute le HLR d'office, sans quoi
  un maillage de 100k triangles figerait le canevas 2D.
- **`MESH2SOLID`** (alias `M2S`) : triangles → faces planes →
  `BRepBuilderAPI_Sewing` → coque, puis solide si elle est fermée. Refus
  net au-dessus de 20 000 triangles, plafond fixé SUR MESURE et non au
  jugé : 4 014 tri → 0,7 s ; 11 140 → 2,9 s ; 52 484 → 39,3 s et 817 Mo ;
  107 628 → 48,3 s et 1,64 Go (build debug). La mémoire est le vrai mur.
  `VIKICAD_MESH2SOLID_MAX` relève le plafond (même idiome que
  `VIKICAD_STEP_UDA`). Les triangles d'aire nulle sont sautés et comptés
  plutôt que de faire échouer toute la conversion.
- **`importStep` via `STEPCAFControl_Reader` + XCAF** : couleur,
  transparence et nom de pièce par solide. La recherche se fait AU NIVEAU
  DU SOLIDE et sur la forme NON DÉPLACÉE (c'est celle qu'XCAF indexe) :
  SolidWorks écrit `STYLED_ITEM → MANIFOLD_SOLID_BREP`, un par corps, et
  une recherche au niveau pièce ne trouve rien — constaté, puis corrigé.
  Parcours récursif de l'arbre d'assemblage avec composition des
  placements. Nouveaux compteurs `colored`/`named` dans `StepResult` et
  dans le JSON du CLI : ils disent ce que le FICHIER portait, pour que
  « aucune couleur » ne soit jamais confondu avec « couleur perdue ».
- **`exportStep` via `STEPCAFControl_Writer`** : symétrique. Un solide
  `ByLayer` reste NON stylé (ne pas cuire la couleur de calque du jour
  dans le fichier). L'injection des notes AP242 passe désormais par
  `writer.ChangeWriter().WS()->Model()`.
- **`exportObj` + `.mtl`** : une matière par couple couleur+transparence,
  `usemtl` avant les faces, `o <composant>` pour l'outliner. Aucun `.mtl`
  ni `mtllib` quand le modèle est entièrement `ByLayer` — une
  bibliothèque vide ne ferait que déclencher des avertissements.
- **`silenceOcctMessages` factorisé** dans `core/io/OcctMessages.h` :
  vérifié qu'un STL tronqué fait imprimer « premature end of file » par
  OCCT sur **stdout**, ce qui corrompait le JSON du CLI. Les deux cas
  (fichier bidon, fichier tronqué) rendent maintenant du JSON valide.
- **Câblage** : CLI `import IN.stl`, File>Open (+ filtre), et
  `insertStepFile` renommé `insertComponentFile` — il accepte STEP ET STL,
  ce qui est le vrai usage des 13 STL du coffre (pièces du commerce à
  placer dans un assemblage). Le nom de fichier ne sert plus que de repli
  quand le fichier ne porte pas de nom de pièce, sinon il écrasait ce
  qu'XCAF venait de récupérer.

**Leçons.**
- **Un STL binaire dont les 80 octets d'en-tête commencent par le mot
  `solid` est courant** — 12 des 13 fichiers du coffre. Toute détection
  ASCII/binaire par préfixe se trompe ; l'arithmétique
  `taille == 84 + 50 × n` est la bonne (vérifiée à l'octet près sur 4
  fichiers). OCCT et STLLoader font tous deux la bonne chose.
- **Un nom de matériau SolidWorks ne dit pas sa couleur** :
  `COLOUR_RGB('Opaque(232,173,35)', 0., 0., 0.)` — le nom garde les
  valeurs du sélecteur, le fichier écrit du noir pur. Rapporter
  fidèlement le fichier, jamais le nom.
- **Un style STEP peut être orphelin** : dans ELECTRONIK, la chaîne du
  noir s'arrête à un `PRESENTATION_STYLE_ASSIGNMENT` que RIEN ne
  référence. 12 styles → 12 solides colorés, 3 sans style, 1 couleur
  morte : tout est comptabilisé, rien n'est perdu.
- `MESH2SOLID FORCE` a été tenté puis abandonné : à un prompt
  `EntitySet` l'analyseur avale les identifiants en bloc, un mot-clé y
  casse la grammaire (et LESSONS note déjà qu'un prompt laissé ouvert
  avale la commande suivante). Variable d'environnement à la place.
- Le commentaire d'en-tête du plafond affirmait d'abord « 50k prend des
  minutes et des gigaoctets » — écrit AVANT de mesurer. Faux sur le temps
  (39 s), juste sur la mémoire. Remplacé par le tableau des mesures.

**Tests d'injection (règle du dépôt : exiger la preuve, pas le vert).**
`SetColorMode(false)` → 2 cas / 6 assertions tombent. `usemtl` supprimé de
l'export OBJ → 1 cas / 1 assertion tombe. Le premier essai d'injection
n'avait PAS pris (motif `sed` non apparié, 0 occurrence) : le « vert »
observé portait sur du code intact — refait correctement. Fichiers
restaurés, empreintes md5 identiques.

**Chiffres** : ctest 5848/348 → **6049 assertions / 364 cas** ;
gui-smoke 281 → **292 checks** (phase `meshimp:` : export STL binaire de
684 = 84+50×12 octets, réouverture par le dispatch File>Open, bbox du cube,
rendu 3D, MESH2SOLID à 1000 mm³ exactement, UNDO). TOUS VERTS.

**Projet compagnon** (dépôt `vikicad-obsidian-viewer`) : `stepView.ts`
devient `mesh3dView.ts` et sert les deux formats. Un `.stl` est lu
DIRECTEMENT par three.js — aucune conversion, aucun `vikicad-cli` — donc
c'est le seul format 3D qui marche sur toutes les machines de Lex. Le
`.mtl` voisin est chargé quand il existe, et le matériau de repli ne
s'applique plus que là où le fichier ne dit rien. Vérifié hors navigateur
sur les vrais fichiers : les 3 solides de BOUCLIER arrivent avec
`vikicad_0` noir et `vikicad_1` gris `#a0a0a0`, et le DHT22 (en-tête
`solid`, binaire) donne 11 140 triangles et 15,0 × 10,8 × 40,6 mm.

**Reste à faire** : validation souris par Lex (tour en tête de
REPRISE.md). Le « ClearBlue » du nom de BOUCLIER n'a jamais atteint le
STEP — réglage d'export SolidWorks, hors de notre portée.

## 2026-07-25 — Presse-papier : Ctrl+C/X/V, y compris entre documents ✅

**Demande de Lex** : « le ctl-c / ctl-v doit fonctionner… et entre les
documents aussi. »

**Livré.** Trois commandes nouvelles dans le processeur partagé —
`COPYCLIP`, `CUTCLIP`, `PASTECLIP` — donc identiques au clavier, au menu
Édition (Couper/Copier/Coller), en CLI, en script et en IPC. Le payload
(`core/io/ClipboardIo.h`) est un JSON AUTONOME sous le type MIME
`application/x-vikicad-entities` : les entités (sérialisation
toJson/entityFromJson déjà éprouvée par le .vkd et l'undo — le BREP des
solides voyage en base64) PLUS tout ce qu'elles référencent par nom ou
par id : calques, définitions de blocs (récursif pour les inserts
imbriqués), styles de cote. Au collage, remappage par NOM : un calque
manquant est créé avec ses propriétés transportées ; un calque existant
du même nom GAGNE tel quel (ses couleurs appartiennent au document
cible). Nouveaux ids, une seule transaction, le collage devient la
sélection courante (prêt pour un MOVE immédiat).

**Pourquoi ça marche entre les documents** : vikiCAD est mono-document
par processus, donc « entre les documents » = entre processus = le
presse-papier de l'OS. La GUI branche un `ClipboardHook` (QClipboard +
QMimeData) sur le `CommandContext` ; sans crochet (CLI headless, tests),
un tampon local au processus prend le relais — copier/coller reste
fonctionnel dans un script.

**Interaction.** Ctrl+V demande le point d'insertion (l'ancre = coin
inférieur gauche de l'ensemble copié), ghost 2D sous le curseur et ghost
3D bleu (compound des solides) dans la vue OCCT ; **Enter colle À LA
POSITION D'ORIGINE** — le cas d'alignement entre deux documents. En
headless strict, le Finish implicite donne le collage sur place. Les
xlines sont exclues du calcul d'ancre (leur boîte sentinelle l'aurait
projetée à ±1e9).

**Qt fait le tri texte/entités tout seul** : les QActions en
`ApplicationShortcut` perdent volontairement contre un QLineEdit focusé
via ShortcutOverride — taper dans la barre de commande copie/colle du
TEXTE, exactement comme Ctrl+Z y fait déjà l'undo de texte. Aucun code
de garde à écrire.

**Leçons.**
- **PASTECLIP sélectionne son collage, donc la commande TAPÉE suivante
  hérite du pickfirst** : au smoke, `CUTCLIP <ids>` a mangé la sélection
  et avalé les ids en silence — 1 entité restait. Même piège que la
  phase ergo, même remède (`SELECT` nu d'abord). C'est le comportement
  voulu en GUI (Ctrl+X coupe la sélection), mais en script : vider la
  sélection avant toute commande à ids explicites.
- **Le presse-papier même-processus ne prouve RIEN du transport OS** :
  Qt ressert son propre QMimeData sans que les octets traversent le
  compositeur. D'où la phase `xproc:` : DEUX instances réelles, A copie,
  B (qui VOLE la socket IPC `vikicad` — `removeServer` + `listen`)
  colle. Vérifié sous Wayland : « 1 object(s) pasted », bornes exactes.
  La phase est en FIN de smoke (la socket volée rend A muet) et tolère
  un SKIP si le compositeur refuse le clipboard à une fenêtre sans focus.

**Tests d'injection (la preuve, pas le vert)** : remap de calques
supprimé → le cas inter-documents tombe ; ancre = centre au lieu du coin
→ 2 cas / 3 assertions tombent. Fichier restauré, md5 identique.

Le prompt d'insertion suit la règle des jalons optionnels (AGENT.md §2.6) :
un token étranger prend le défaut (collage sur place) et REPOUSSE le token
vers une nouvelle ligne de commande — `PASTECLIP` puis `RECT …` en .vks ou
en IPC exécute les deux au lieu d'avaler le RECT (le piège .vks
historique, testé).

**Chiffres** : ctest 6049/364 → **6155 assertions / 373 cas** (9 cas
presse-papier : même document, entre documents, calques remappés, solide
avec BREP+couleur+transparence+composant, CUTCLIP+UNDO, payload étranger
refusé sans toucher au document, token étranger au prompt d'insertion,
bloc transporté, style de cote transporté) ; gui-smoke 292 →
**310 checks** (phase `clip:` 16 lignes + postlude `xproc:` 2 lignes).
TOUS VERTS.

## 2026-07-26 — Vue DWG du plugin : les faux triangles de hachure ✅

**Constat de Lex** : sur `Pyramide.dwg`, la vue Obsidian noyait le plan du
2e étage sous de grands triangles bleus hachurés ; vikiCAD, lui, rendait
bien. **Deux bogues de dxf-viewer 1.0.48**, tous deux corrigés DANS le
plugin (`src/hatchBoundary.ts`), zéro modification vendorée.

**L'enquête, parce que la piste courte mentait.** Les hachures du fichier
sont saines (l'inventaire DXF le prouvait), la scène headless semblait
saine aussi — parce que je mesurais l'ÉTENDUE des lots, pas leur contenu.
La percée : sonder les PIXELS dans le banc navigateur (`verify/dxf.html`),
puis masquer les objets three.js un à un jusqu'à perdre le bleu. Coupable :
le lot de lignes du calque `2e_wall_ruff` — le « triangle plein » était en
fait des MILLIERS de segments ANSI31 remplissant une région fausse. Le
tracé SVG de la frontière a montré le zigzag : des diagonales parasites
d'un coin à l'autre du plan.

**Bogue 1 — arêtes en vrac.** Une frontière de HATCH « liste d'arêtes »
ne garantit ni l'ordre ni l'orientation (AutoCAD ré-enchaîne à la lecture ;
il écrit d'ailleurs le MÊME contour dans deux ordres différents pour les
deux hachures jumelles du bloc `w2b`). dxf-viewer concatène tel quel :
première arête inversée = polygone en zigzag = auto-intersections = la
parité remplit des nœuds papillon triangulaires. Correctif : tesseller
chaque arête séparément (les routines de dxf-viewer restent maîtresses),
puis reconstruire le contour par CIRCUIT EULÉRIEN (Hierholzer) — un
glouton « prochaine arête qui touche » se coince aux jonctions des PONTS
(le contour sort vers un îlot et en revient). GARDE-BARRIÈRE : si chaque
arête suit déjà la précédente, le code d'origine fait foi à l'identique —
no-op strict, vérifié au segment près.

**Bogue 2 — boucles perdues après 97/330.** ParseEdge avale le code 97
(compte de références d'associativité) qui clôt chaque boucle ; le 330
orphelin fait rendre null à ParseBoundaryLoop et TOUTES les boucles
suivantes de la hachure sont perdues — ici la boucle intérieure
(« outermost »), donc la parité n'avait plus que l'externe et remplissait
bien trop. Correctif : purge textuelle des blocs 97/330 des HATCH avant le
parseur (même famille de remède que le recollage LibreDWG), ces références
n'ayant aucune valeur pour un rendu.

**Vérification** (`verify/verify-hatch.mjs`, recensement par entité
AVANT/APRÈS) : reproduction avérée (1209/1211 segments sur 929×929) ;
encre dégonflée 88 249 → 38 807 (la bande de mur exacte) ; NO-OP STRICT
sur les hachures réellement ordonnées (NET, ANSI31 fine, AR-CONC et ses
6 069 segments — identiques au segment près) ; les inondations DISCRÈTES
des autres hachures de murs réparées au passage (70A5 : 1 577 → 492
d'encre — brouillées pareil, juste moins visibles) ; plein fichier de
48 Mo re-vérifié in situ. Banc navigateur A/B au pixel : pièce inondée
[50,109,202] → fond [38,38,42], encre 9,20 % → 6,64 %.

**Leçons.**
- **Mesurer l'étendue d'un lot ne dit rien de son contenu** : l'inondation
  vivait dans un lot à l'emprise parfaitement normale. C'est la sonde de
  pixels + la bissection de visibilité qui ont nommé le coupable, pas
  trois généreuses passes de statistiques géométriques.
- **Mes « hachures saines » de contrôle ne l'étaient pas** : mêmes arêtes
  brouillées, inondation discrète. Un témoin de non-régression se PROUVE
  (ordre des arêtes vérifié), il ne se devine pas à l'œil.
- **Un harnais async qui restaure son crochet avant l'await mesure du
  vide** : premier « TOUT VERT » à zéro checks. Depuis : le harnais compte
  ses propres checks et échoue sous 8.
- Le cache navigateur heuristique a servi un bundle périmé pendant la
  vérification (python http.server n'envoie aucun Cache-Control) — marqueur
  global + nom de fichier neuf pour trancher, puis retour au nom canonique.

**Portée** : le correctif vit CÔTÉ VISIONNEUSE, donc il s'applique quel
que soit le convertisseur amont (dwg2dxf primaire ou secours vikiCAD) et
à tout `.dxf` ouvert tel quel. Le cache de conversions n'a pas à être
invalidé : il contient le DXF d'entrée, pas le rendu.

## 2026-07-26 — Enregistrer sous multi-formats, export DWG, VKD dans Obsidian ✅

**Demande de Lex** : « quand je sauvegarde, je ne peux pas choisir le
type… seulement en VKD (et export devrait être aussi intégré au "save
as") ; dans Obsidian un fichier VKD ne s'affiche pas en preview, il
s'ouvre directement dans vikiCAD ! (oups) ; je ne peux pas exporter en
DWG ? »

**Livré.**
- **« Enregistrer sous » parle tous les formats** : VKD, STEP, DXF, DWG,
  STL, OBJ dans le même dialogue. Un format non natif EXPORTE (même moteur
  que File ▸ Export) sans toucher au document courant — le `.vkd` reste le
  fichier de travail, aucun format avec pertes ne devient silencieusement
  le document. Sans suffixe tapé, le filtre choisi décide du type.
- **Export DWG** (une première) : `core/io/DwgExporter` écrit un DXF r2000
  temporaire puis le convertit par `dxf2dwg` (GNU LibreDWG, résolu PATH
  puis `~/.local/bin`, comme l'import). Câblé partout : menu Export,
  Enregistrer sous, IPC `export`, CLI `export FILE.vkd OUT.dwg`. Le succès
  se juge au FICHIER produit (converti dans le dossier temporaire, copié
  sur la cible seulement s'il existe et pèse plus de zéro octet).
- **Deux patches libdxfrw** pour écrire un DXF canonique que LibreDWG
  digère :
  - **0005** — owner `330` sur chaque entité (`1F` en model space, le
    record du bloc pour son contenu) et plus de section CLASSES vide.
    Sans owners, dxf2dwg rangeait les entités ORPHELINES dans la carte
    d'objets : un DWG plein… que tout lecteur relisait VIDE.
  - **0006** — rotation MTEXT en vecteur de direction `11/21/31` (ce
    qu'AutoCAD écrit) au lieu du groupe `50`, FATAL pour LibreDWG ; en
    prime notre propre réimport ne devine plus radians contre degrés,
    il lit le vecteur.
- **VKD s'affiche DANS Obsidian** (dépôt vikicad-obsidian-viewer) :
  extension `vkd` enregistrée, vue d'aiguillage `VkdView` — un
  `query --describe` (aucune conversion) décide : au moins un solide →
  vue 3D (export OBJ+MTL), sinon vue 2D (export DXF, mêmes traits fins
  que les DWG) ; branches `vkd` dans DwgView et Mesh3dView, conversions
  au même cache que le reste. Avant : cliquer un `.vkd` ÉJECTAIT hors
  d'Obsidian vers vikiCAD.

**Preuves.** ctest **375/375** (2 cas DWG neufs : géométrie + hachure +
calque via `importDwg` — l'autre implémentation — et blocs+INSERT
préservés) ; gui-smoke **313 TOUT VERT × 3 passes** (nouvelle phase :
export DWG par IPC, DWG non vide, relecture dwg2dxf exigeant des
entités) ; échelle réelle : Pyramide.dwg importée (5 186 entités) →
export DWG 1,7 Mo en ~43 s → relecture indépendante **5 186/5 186**
(3 759 LINE, 392 INSERT, 386 ARC, 316 LWPOLYLINE, 200 CIRCLE, 88 TEXT,
30 ELLIPSE, 10 HATCH, 3 MTEXT, 2 SPLINE) et **13/13 hachures de blocs**
présentes dans les définitions relues. Plugin : build propre, aiguillage
vérifié headless (0 solide → 2D ; 1 solide → 3D ; exports produits).

**Leçons** (détail dans LESSONS.md) : un écrivain de fichier se juge à la
RELECTURE INDÉPENDANTE ; « AutoCAD le lit » ne veut pas dire canonique ;
le message d'erreur d'un parseur peut nommer le mauvais coupable.

**Restes assumés.** LibreDWG émet 6 « Unknown DXF code 21 for HATCH »
NON FATALS sur 2 hachures de blocs de Pyramide (séquences de codes
identiques aux hachures acceptées, seules les valeurs diffèrent — bogue
de parseur LibreDWG, pas de notre écrivain) ; les 13 hachures survivent
au comptage. À cette échelle, dxf2dwg prend ~40 s : c'est le
convertisseur qui travaille, pas nous — le délai de DwgExporter est à
120 s.

## 2026-07-26 — Garde de fermeture : plus de travail perdu sans avertir ✅

**Demande de Lex** : « et si je ferme vikiCAD sans avoir sauvegardé, j'ai
un avertissement offrant la sauvegarde ? » — la réponse était NON : aucun
`closeEvent`, aucun suivi de modification ; fermer, New, Open et les
imports jetaient le travail en silence, sans même un `*` au titre.

**Livré.** Suivi par IDENTITÉ D'ÉTAT dans le journal d'undo : chaque
transaction commise reçoit un `stateId` unique à vie ;
`Document::stateId()` = l'id de la dernière transaction appliquée (0 =
tel que chargé). « Modifié » = comparaison avec l'id mémorisé à
l'ouverture/sauvegarde — donc Ctrl+Z jusqu'à l'état sauvegardé REDONNE un
document propre, une branche redo abandonnée ne peut JAMAIS repasser pour
sauvegardée (ids retirés à jamais), et l'éviction du plafond d'undo rend
honnêtement l'état « modifié pour toujours ». Câblage GUI :
Sauvegarder / Ignorer / Annuler à la fermeture ET avant New/Open/imports,
`*` au titre rafraîchi par l'écouteur de changements du document, imports
marqués « jamais sauvegardés » (ils n'existent nulle part en .vkd).
L'IPC `open`/`save` ne demande RIEN (un modal gèlerait la socket) ; arrêt
d'unité systemd = SIGTERM, sans closeEvent — consigné dans AGENT.md.

**Preuves.** ctest **376/376** (nouveau cas : ids uniques, undo/redo
retombent sur les MÊMES ids, retour à 0, branche morte jamais réutilisée,
commit vide sans effet) ; gui-smoke **313 TOUT VERT** — preuve en creux
qu'aucun chemin headless ne déclenche le dialogue, sinon le harnais
gèlerait. Validation souris du dialogue au tour de REPRISE.md.

## 2026-07-26 — EAGLE 6+ en import : les vieux projets redeviennent lisibles ✅

**Demande de Lex** : « compatibilité vikiCAD / plug-in Obsidian des vieux
fichiers eagles, pour au minimum voir mes schematic et layout des vieux
projets (édition pas vraiment nécessaire) ».

**Inventaire d'abord.** 234 fichiers .brd/.sch/.lbr dans le LSB : 216 en
XML EAGLE 6.0→8.2.2 (TOUS ses projets perso et jobs), 13 binaires EAGLE ≤5
(uniquement des ressources fournisseurs : Tag-Connect, SparkFun), 5 .sch
TecnoVE d'un AUTRE outil (magie `xV1`, non identifié). Verdict : un
importeur XML natif couvre tout ce qui compte ; pas de parseur binaire.

**Livré.** `core/io/EagleImporter` (QXmlStreamReader, zéro dépendance
neuve) : planches APLATIES (packages cuits à la position des éléments,
miroir → bascule sur les calques b*), pistes = polylignes à largeur réelle
bouts ronds, pads/vias = hachures pleines percées du foret, polygones =
leur contour (EAGLE ne stocke jamais le remplissage calculé), textes
`>NAME`/`>VALUE` substitués (attributs smashed compris), cotes EAGLE →
DimensionEntity/LeaderEntity vivantes ; schémas : résolution
part→deviceset→gate→symbol, broches avec noms, nets avec jonctions et
étiquettes, feuilles multiples posées CÔTE À CÔTE (25 mm). Calques aux
noms/couleurs/visibilités d'EAGLE, ordre de peinture façon EAGLE (cuivre
bottom d'abord, annotations dessus). Câblé partout : File>Open,
File>Import EAGLE, verbe IPC `open`, `vikicad-cli import`, garde de
fermeture et « jamais sauvegardé » comme les autres imports. Refus nets
qui NOMMENT le remède : binaire ≤5 (« resauver en XML dans EAGLE 6+ »),
.lbr, .sch d'un autre outil (sniff de contenu). Plugin Obsidian :
.brd/.sch → import vikiCAD → export DXF (cache eagle2dxf:) → la même vue
dxf-viewer que DWG/VKD, bouton Reconvertir compris.

**Preuves.** ctest **380/380** (142 assertions eagle : synthétiques brd/sch
+ REV3.brd/REV3.sch réels) ; gui-smoke **322 TOUT VERT** (phase eagle : la
planche s'ouvre par IPC, miroir prouvé par l'existence même des calques
Bottom/bNames, binaire refusé en réponse d'erreur SANS modal) ; **balayage
des 145 fichiers réels du vault : 145/145 importent, 0 nœud sauté** (67
planches, 78 schémas dont 15 multi-feuilles jusqu'à 5) ; rendu visuel
contrôlé sur REV3 (planche ET schéma via export PDF : pistes, pads,
sérigraphie, PIC24 broche par broche, ULN2803A transistor par transistor).

**Leçon.** `signals` est un mot-macro Qt : impossible de nommer une
variable ainsi dans du code lié à QtCore sans QT_NO_KEYWORDS. Renommé
`sigs` — l'erreur de compilation (« expected unqualified-id before
public ») pointe la LIGNE mais pas la cause.

## 2026-07-26 — Trio vert : gerbers P-CAD/Protel, IGES, bibliothèques EAGLE ✅

**Demande de Lex** : après l'inventaire des vieux projets (« identifie les
types de fichier qu'on pourrait ajouter »), feu vert sur le trio à meilleur
rendement : extensions Gerber manquantes, import IGES, .lbr EAGLE.

**Livré (1) — les kits P-CAD/Protel des vieilles jobs s'ouvrent.** Le
chantier « extensions » a déterré deux VRAIS trous de parseur : les macros
d'ouverture à variables (`%AMOC8*5,1,8,0,0,1.08239X$1,22.5*` — l'octogone
P-CAD classique) et le `D01` sans `G01` préalable (linéaire implicite
depuis RS-274D). Macros désormais LIÉES au `%ADD` : évaluateur
d'expressions (`$n`, + - x /, parenthèses, moins unaire), copie privée
purement numérique `NOM_Dnn` — anneaux, inspecteur, camMeta et writer ne
voient jamais une variable. Rôles de calques pour les noms courts Protel
(top/bot, smt/smb, sst/ssb, spt/spb). Kit Aki3 témoin : 1 fichier lu avant,
7/7 après (39 130 entités). Côté plugin : gm13/15/16, gpt/gpb, tap et les
noms Protel enregistrés, avec sniff de contenu pour les extensions
génériques avant d'entrer dans un kit.

**Livré (2) — IGES en import.** Même pipeline XCAF que STEP
(IGESCAFControl_Reader, TKDEIGES au lien) ; les IGES du monde réel sont des
surfaces découpées, pas des solides — le repli « fichier sans solide = UNE
entité affichable » est le chemin normal. Chaîne plugin : .igs → OBJ (la
conversion STEP était déjà générique). Testé sur les modèles fournisseurs
de C1P0 (DHT22, ESP32).

**Livré (3) — .lbr EAGLE en planche-contact.** Chaque package et symbole =
une cellule d'une grille en rangées, nom dessous sur un calque « Labels »
dédié, >NAME/>VALUE laissés littéraux comme dans l'éditeur de bibliothèques
d'EAGLE. Balayage réel : **73/73 bibliothèques XML du vault, 0 nœud
sauté**, jusqu'à 495 679 entités (TI element14). Rendu contrôlé sur
ALRMP_RLC (grille de centaines d'empreintes étiquetées).

**Preuves.** ctest **388/388** (5 cas macros/G01, 3 cas IGES dont un vrai
fichier, 2 cas .lbr dont ALRMP_RLC réel) ; gui-smoke **325 TOUT VERT**
(phase eagle étendue au .lbr par IPC) ; kits Aki3 rendus par gerbv
(la route du plugin) et vérifiés à l'œil.

**Leçon.** Un chantier « liste d'extensions » peut cacher un trou de
PARSEUR : vérifier le moteur sur un vrai fichier AVANT de conclure que
seule la liste manque. Les deux archaïsmes étaient invisibles tant que le
sniff d'extension écartait les fichiers.

## 2026-07-26 (soir) : chantiers jaunes, SchLib en planche-contact et Visio dans Obsidian

**Livré (1) : .SchLib Altium en planche-contact (plugin).** Nouveau
`tools/python-altium/schlibgrid.py` (fichier à nous, à côté de la copie
vendorisée) : lit la structure propre aux bibliothèques (un storage OLE
par composant, stream Data) et réutilise les handlers de dessin
d'altium.py. Le morceau dur : les broches y sont des records BINAIRES,
pas du texte comme dans les SchDoc. Layout établi par sonde empirique et
validé sur les **5778 broches du vault (0 échec)**, documenté en tête du
script. Une cellule par composant ET par partie (« (2/4) » pour un quad
op-amp), nom en gras + description en italique dessous, titres à
l'échelle des cellules. Balayage réel : **257/257 .SchLib du vault
rendus sans erreur**, contrôle visuel sur LM358 (SnapEDA), PIC24
(import PADS), SS.SchLib (55 composants TecnoVE) et la bibliothèque PDM
(multi-parties). Les .PcbLib restent exclus : binaires, aucun lecteur
libre.

**Livré (2) : Visio .vsd et métafichiers .emf/.wmf (plugin).** Chaîne
LibreOffice headless (profil dédié dans le cache, conversions mises en
FILE car LibreOffice n'accepte qu'une instance par profil) vers un PDF
de travail, puis pdftocairo découpe une page SVG par page ; vue SVG
partagée avec boutons de pages ◀ ▶ (instantanés, cache par page).
Balayage réel : **90/90 fichiers du vault convertis** (44 .vsd + 46
.emf/.wmf, 16 multi-pages jusqu'à 8 pages). Contrôles visuels : GRAFCET
PIN1004 (4 pages, SFC complet lisible) et gabarit Eurocard VME 6U.
Réglages : chemins soffice et pdftocairo (pdfinfo cherché en voisin).

**Preuves.** Sondes empiriques avant le code (5778 broches, sémantique
PARTCOUNT = max(1, PARTCOUNT-1, max OWNERPARTID) vérifiée sur les deux
conventions d'écriture) ; build TypeScript propre ; corpus complets
257/257 et 90/90 ; PNG de contrôle via LibreOffice (Firefox headless
gèle sur cette machine, bogue snap connu).

**Leçon.** Sur un format binaire non documenté, l'ordre des champs se
prouve par les VALEURS LÉGALES : l'ordre inner/outer des symboles de
broche n'était juste que dans un sens (clock=3 d'un bord, bulle=1 de
l'autre) et le corpus entier fait office de test. Sonder d'abord, coder
ensuite : les trois sondes ont coûté dix minutes et ont éliminé toute
hypothèse fausse avant la première ligne du renderer.

## 2026-08-03 : vue 3D du plugin en Z-vers-le-haut

**Livré.** Rapport de Lex : « le clic-glisse ne fonctionne pas toujours
dans tous les sens » dans la vue 3D d'Obsidian, tous formats. Cause : les
modèles CAO (STEP, STL, VKD, IGES) sont Z-vers-le-haut, mais la vue
orbitait autour de l'axe Y (convention three.js) — le drag horizontal
faisait culbuter la pièce au lieu de la faire pivoter, et près des pôles
le drag vertical mourait d'un côté. Vérifié sur le cache réel : 4 des 6
OBJ convertis sont des plaques posées dans le plan XY. Correctif :
caméra en up=Z, point de vue de départ isométrique, éclairage réaligné —
mêmes gestes que la vue 3D de vikiCAD (OCCT). Commit 726a36c côté
plugin, tour souris validé.

**Preuves.** Banc Node sans WebGL : vrais événements pointeur simulés
sur OrbitControls (stub d'élément avec getRootNode, r185 écoute
pointermove sur la racine). Avant : un drag horizontal change l'altitude
de la pièce de 12,8 unités (culbute). Après : altitude invariante à
1e-14 près, drag vertical incline normalement. 4/4.

**Leçon.** Un vecteur de test symétrique peut prouver n'importe quoi :
avec un offset x=z et un drag d'exactement 90 degrés, dz restait nul
MÊME sur le mauvais axe — le premier banc était vert à tort d'un bord.
Asymétriser les données de test (offset quelconque, angle non
remarquable) avant de croire un invariant géométrique.

## 2026-08-05 — Module d'animation : chaînes cinématiques, GLB, WebP, CLI, timeline ✅

**Demande de Lex.** Chantier intensif : un module d'animation GÉNÉRIQUE
dans vikiCAD pour le pont GenMov3D (Moment_MYP → avatar 3D animé), au
contrat d'interface `../GenMov3D/docs/CONTRAT-VIKICAD.md`. Exigence
cadre : l'humanoïde n'est qu'une chaîne prédéfinie — le cœur doit servir
autant les mécanismes techniques (pivot, glissière, vues éclatées) que le
yoga. Ordre impératif : CLI d'abord (GenMov3D bloqué dessus), timeline
GUI ensuite.

**Livré (1) — core/anim.** Chaînes typées ball/revolute/prismatic/fixed/
free (tri topologique, fractions de scale_reference → mm, butées par
canal en avertissements jamais en clamp), pose3d v1 densifié par report
de canaux, slerp quaternion (Euler extrinsèque XYZ), cinématique directe
composée comme les placements d'assemblage STEP, racines TYPÉES composées
avec root_pos/root_rot (un levier mono-pivot s'anime). Avatar v1 derrière
l'interface AvatarProvider (couture du futur avatar skinné) ; mannequin
rigide = capsules OCCT fusionnées + tête ellipsoïde + styles
d'articulation. Écrivain clipToJson pour le réexport.

**Livré (2) — sorties.** GLB binaire écrit à la main (QJson + conteneur),
nœud de conversion Z-up mm → glTF Y-up mètres FACE +Z, canaux quaternion
sign-alignés, pingpong baké sur la fenêtre de boucle ; relu par un
lecteur INDÉPENDANT (cgltf 1.15 vendorisé, tests seulement). WebP animé
natif (libwebpmux en flux, jamais ~300 Mo de trames en mémoire), modes
pingpong/cycle/hold. Renderer offscreen dans une lib séparée
(vikioffscreen — la visu reste hors de core) : fenêtre virtuelle,
buffersOpaqueAlpha=false SONDÉ AVANT d'écrire la classe → fond alpha 0
sans matting ; caméra orthographique FIXE cadrée sur l'union de toutes
les trames, sol z=0 en bas (précision contrat du jour même : side par
défaut). CLI `anim render` conforme : erreurs stderr ET JSON stdout,
garde anti-traversée par le pattern d'id, plafond 300 s.

**Livré (3) — timeline GUI.** Dock Timeline (patron AssemblyPanel) :
chargement pose3d + avatar, sélecteur d'avatars, lecture/scrub avec
marqueurs de keyframes cliquables, édition légère (t d'un keyframe,
canaux d'une articulation), réexport ; overlay d'animation dans
OcctViewWidget posé par SetLocalTransformation (premier usage du dépôt —
jamais de rebuild de scène) ; verbe IPC `anim` pour le pilotage headless.

**Preuves.** Suite 388 → 430 cas verts ; 15/15 poses pilotes réelles
rendues (240 trames chacune, ~4,5 s/pose, WebP 0,4–1,2 Mo) ; GLB validé
par cgltf_validate + déterminisme octet (GLB, WebP, trames) ;
vérification VISUELLE des trames (l'Arbre, savasana couché, chien tête
en bas) ; gui-smoke 334 checks dont scrub-retour exact au pixel ; CI
GitHub verte (libwebp-dev ajouté, tests de rendu SKIP proprement sans
écran). Signals CLI-PRET et GUI-TIMELINE-PRET posés dans le PROGRESS de
GenMov3D ; deux points à trancher documentés au contrat (résolution du
fichier chain, interprétation du breath).

**Leçons.** (1) Le rendu peut être vert à tous les tests et FAUX à
l'œil : le mannequin est sorti tête en bas (Image_PixMap::Row() compte
déjà du HAUT — ma « correction » bottom-up l'inversait) puis dos à la
caméra dans le GLB (Rx(−90) seul met up en Y mais la face en −Z ; il
faut Ry(180)·Rx(−90) pour la convention glTF face +Z). REGARDER une
trame et vérifier l'orientation par un invariant (pieds en bas) font
partie des tests maintenant. (2) La revue adversariale AVANT le signal
a payé : 18 constats confirmés dont la racine typée gelée — le cas
levier/bras robot exigé par le contrat ne marchait pas alors que les 15
poses humanoïdes passaient toutes. Les données de production ne couvrent
jamais la généralisation promise. (3) Spec vivante : les limites
anatomiques et la caméra du contrat ont changé PENDANT le chantier —
relire les sources amont avant chaque étape, pas seulement au début.

## 2026-08-05 (bis) — chantier esthétique + mains : mannequin sculpté, éclairage studio, humanoid-14

**Demande.** VikiCAD gagne un volet artistique : remplacer le mannequin
« saucisses raccordées » par un mannequin galbé digne d'une app de
bien-être (torse lofté, congés aux articulations, membres fuselés,
matériau doux, éclairage qui module, ombre au sol), produire 3 variantes
sélectionnables + planche comparative, et ajouter le segment main
(chaîne humanoid-14, ~0,09 m, butées réalistes) sans toucher
humanoid-12, aux schémas ni aux pose3d existants. Interface CLI du
contrat inchangée, déterminisme octet, < 10 s/posture.

**Livré (1) — build « sculpted » (core/anim/Avatar).** Champs
d'extension tolérés v1 (proposés pour v2 au contrat,
SCHEMA-AVATAR-V2-DEMANDE) : membres = tubes de révolution fuselés
(profil B-spline approximé degré 3) FERMÉS par calottes hémisphériques
en compound — le rayon distal suit l'enfant, un genou plié à 150° reste
un volume continu (rotule sphérique au pivot en renfort) ; torse = loft
d'ellipses sur profil lissé (48 sections réglées ; épaules bombées +
calottes deltoïdes aux attaches de bras, taille, ourlet rentré dans le
blob de bassin) ; taper/flatten par articulation (pieds, mains).

**Livré (2) — rendu (offscreen).** Rig 3 lumières relatif à la caméra +
shading Phong par pixel (le PBR d'OCCT sans IBL aplatit et rend la
transparence opaque — sondé avant de coder), matériau dérivé de
roughness/metallic, ombre de contact translucide ancrée sous les APPUIS
de l'animation (presentation.ground_shadow), cadrage AddOptimal (les
enveloppes de points de contrôle B-spline gonflaient l'unionBox : figure
minuscule poussée hors cadre).

**Livré (3) — mains (humanoid-14).** Chaîne 14 = 12 segments identiques
+ hand_l/hand_r (~0,09 m, flexion palmaire 80°/extension 70°/déviation
±30°) ; avatar mitaines aplaties ; rétrocompat par accepts_pose_chains
(champ d'extension de chaîne) : le banc humanoid-12 se rend tel quel sur
la 14, mains au repos, avertissement partout (JSON CLI + réponse IPC) ;
clipToJson déclare la chaîne d'ÉDITION (un clip 12 édité sur la 14 porte
des canaux de poignets que la 12 ne peut pas charger).

**Livré (4) — variantes et jugement.** 3 avatars dans GenMov3D
(sculpte sauge / athletique argile rosé / doux bleu-gris) + planche 4×5
(docs/planches/planche-avatars-2026-08-05.png) ; panel de 3 juges à
lentilles distinctes (lisibilité / bien-être / flexion) : manikin-sculpte
retenu 24/30, et ses constats concrets (embouts en cratère, épaulettes,
ombre au centroïde) tous corrigés avant signal.

**Preuves.** Suite 442 → 444 cas verts ; gui-smoke 334 ; 15/15 poses du
banc sans avertissement, ~2,4 s/posture (240 trames), GLB max 1,24 Mo
(47,6 k triangles, plafond 1,5 Mo tenu), déterminisme octet ; revue
adversariale 6 finders/réfuteurs : 6 confirmés corrigés (collerette
rasoir du loft sur joint court générique, deltoïdes codés ±Z, replis
silencieux de parsing, torse longueur nulle muet, avertissements absents
de la réponse IPC), 5 réfutés avec preuves ; signaux AVATAR-BEAU-PRET et
HAND-PRET posés.

**Leçons.** (1) Les lofts B-spline ont DEUX pathologies opposées : le
lisse oscille (taille de guêpe, jupe, tente explosée), le réglé facette ;
la recette stable = profil APPROXIMÉ bas degré puis loft réglé dense
échantillonné dessus — et borner les DEUX axes de l'échantillon, pas
seulement Z. (2) Un pôle de révolution sur profil approximé se replie en
cratère : ne jamais fermer un solide par le pôle du profil, fermer par
une calotte sphérique explicite. (3) Le panel de juges esthétiques à
lentilles distinctes voit ce que l'auteur ne voit plus (l'ombre au
centroïde « faisait flotter » le mannequin — évident une fois dit) ; la
revue adversariale ensuite attrape ce que le panel ne cherche pas (la
généralisation aux mécanismes, encore elle). (4) Piège mesuré : comparer
des largeurs de silhouette en comptant les pixels opaques d'une RANGÉE
entière mélange bras et torse — mesurer la bande contiguë centrale.
