# VikiCAD — DEVLOG

Journal de développement. Une entrée par session de travail significative ; une entrée obligatoire à chaque clôture de jalon.

---

## 2026-12-19 — REBUILD-RELEASE : le sélecteur de fichiers de PR #28 est dans le binaire release (carte `t_c0b3f48a`) ✅

**Mandat.** Le lanceur de Lex (`~/.local/bin/vikicad` → `build/release/gui/vikicad`) datait du 2026-12-18 19:47 (release de PR #27) : il précédait PR #28 (`bigb/ouvrir-fichier`, merge `b18be92` sur `origin/main`) qui a livré OUVRIR-FICHIER dans le debug. Reconstruire le release et prouver le correctif **sur le binaire release**, sans toucher au code.

**État de départ.** `git fetch origin && git status -sb` propre ; `HEAD = origin/main = b18be92c61e39c9c178a9b0fdd869060d03a4176` ; `git merge-base --is-ancestor b18be92 HEAD` vrai ; `core/io/DialogDirs.cpp`, `gui/FileDialog.cpp`, `scripts/open-dialog-proof.sh` présents ; entrée DEVLOG OUVRIR-FICHIER du 2026-12-19 en tête ; aucun `vikicad` résiduel (`pgrep -x vikicad` vide). Les anciens binaires release étaient datés 2026-12-18 19:47–19:48.

**Rebuild release.** `cmake --build build/release -j12` → **rc=0, 0 erreur**, 56 cibles recompilées (dont la NOUVELLE cible `vikicad-gui-open-dialog-tests`, régénérée par le cache release). Mtimes et sha256 :

- `build/release/gui/vikicad` — 12 349 104 o · 2026-12-19 07:56 · `b7a4ce8d695d955390734c27491609267bf3e63941e30fdfe7a7b2913e6a816c`
- `build/release/cli/vikicad-cli` — 10 693 608 o · 2026-12-19 07:55 · `ad5149510c1d9c5a970af9ec1e77f4e62ea525d7ee03a906a22cf85aa7ab3f3c`
- `build/release/tests/vikicad-tests` — 21 457 568 o · 2026-12-19 07:55 · `7b0704340bb9afa1179e18de4228a3f57a0ee00b3720fde12d0d2b43b7b3899f`
- `build/release/tests/gui/vikicad-gui-open-dialog-tests` — 12 417 976 o · 2026-12-19 07:56 · `eaee479f23cc80690a6b1a9e3bd814afae35285fcb2c8cce93b7b7125a225510`

**Preuve brute — tests release.** Suite complète `./build/release/tests/vikicad-tests` : **996 cas · 917 verts · 79 sautés · 16 198 assertions passées · 0 échec**, rc=0 (les 79 sautés = kits S5M0 absents). `QT_QPA_PLATFORM=offscreen ./build/release/tests/gui/vikicad-gui-open-dialog-tests` : **6 passed, 0 failed, 1 skipped**, rc=0 (le skip = `screenshotOfTheRealDialog` sans `VIKICAD_DIALOG_SHOT`), dont `queryUiPublishesOpenDialogStateAndPlaces`, `realQtFileDialogOpensOnStartDirWithReadablePlaces`, `realQtFileDialogSidebarNavigatesAndShowsGotoPath`.

**Preuve brute — IPC sur le binaire release (fenêtre neuve).** Unité systemd `--user --collect` éphémère `vikicad-rel-od-3827557`, `VIKICAD_SOCKET=vikicad-rel-od-3827557`, `TMPDIR=/tmp`, `VIKICAD_RECENT`/`VIKICAD_DIALOG_DIRS`/`VIKICAD_PASSERELLE_PREFS` redirigés dans `/tmp/vikicad-rel-od-env.rJecMq/`, sous `xvfb-run -a env QT_QPA_PLATFORM=xcb build/release/gui/vikicad` ; `MainPID 3827566`, processus `vikicad` pid 3827600, `readlink /proc/3827600/exe` → `/home/lex/projects/vikiCAD/build/release/gui/vikicad`, `lstart Sat Dec 19 07:59:13 2026`, socket `/tmp/vikicad-rel-od-3827557` possédé par pid 3827600.
- Fixture créée par le CLI release : `vikicad-cli new --exec "WORKPLANE XZ" --exec "SKETCH" --exec "RECT 0,0 40,30" --save-as /tmp/vikicad-rel-od-env.rJecMq/fixture/piece-release.vkd` (73 728 o, 1 entité).
- `connect ping` → `{"ok":true,"result":{"pong":true}}`.
- `connect open /tmp/vikicad-rel-od-env.rJecMq/fixture/piece-release.vkd` → `{"ok":true,"result":{"ok":true}}`.
- `connect query openDialog` (et `openDialog` dans `query ui`, 15 101 o) → `startDir: "/tmp/vikicad-rel-od-env.rJecMq/fixture"` (= dossier du fichier ouvert), `docDir` identique, `recentDir` identique, `kind: "open"`, `lastDir: ""` (prefs vierges redirigées, aucun dossier accepté encore), `places` = `MODELS — /mnt/models` · `Media_and_Games_SSD — /mnt/models489` · `LSB — /mnt/ssd120` · `ssd240-data — /mnt/ssd240-data` (rôle `volume`) · `Accueil — /home/lex` · `Document — vikicad-rel-od-env.rJecMq/fixture`.
- Capture PNG du vrai dialogue Qt par le binaire release (`vikicad-gui-open-dialog-tests screenshotOfTheRealDialog`, `VIKICAD_DIALOG_SHOT_DOC` = fixture) : `release-open-dialog-fixture.png`, 1120 × 700, 53 569 o, sha256 `d8b52a130829f4c4a5cfa1f7653a2afe4c1ac9e52d03fabe6a9f2104bd2cd539` — dossier courant `/tmp/vikicad-rel-od-env.rJecMq/fixture`, fichier `piece-release.vkd` listé, sidebar `MODELS — /mnt/models`, `Media_and_Games_SSD — /mnt/models489`, `LSB — /mnt/ssd120`, `ssd240-data — /mnt/ssd240-data`, `Accueil — /home/lex`, `Document — …/fixture`, bouton `Aller au chemin… (Ctrl+L)`. Seconde capture sur `/mnt/ssd120/x.vkd` : `release-open-dialog-ssd120.png`, 68 930 o, sha256 `8ac1f98952f9c9e38f9a4f0bf578bef04c6c67ecaee83ecfa894575f55d4b08b` — **identique octet pour octet à la capture debug de la carte `t_a27ebb22`** (même rendu sur release).
- Unité `inactive` après `systemctl --user stop`, `pgrep -x vikicad` vide, aucune fenêtre de Lex touchée.

**Pièges mesurés.** (1) `--exec "EXTRUDE 25"` échoue sur `new` avec `no sketch is open` : la commande `SKETCH` seule démarre un plan mais pas un sketch nommé (`SKETCH New <name>`) — la fixture de preuve reste valide avec 1 entité. (2) `screenshotOfTheRealDialog` asserte `rowCount > 0` sur le dossier photographié : un dossier de fixture vide fait échouer la capture pour une bonne raison (rien à montrer) ; avec la fixture `.vkd` dans le dossier, la capture passe. (3) `VIKICAD_SOCKET` relatif se résout sous `TMPDIR` : le CLI est lancé avec `TMPDIR=/tmp` pour joindre le socket systemd. (4) Ne pas nommer deux captures du même script avec le même fichier de sortie — la seconde écraserait la première.

**Livraison.** Entrée DEVLOG seule (aucun code touché), branche `bigb/rebuild-release-ouvrir-fichier`, PR GitHub (jamais de push direct sur `main`). **À faire par Lex : fermer puis relancer sa fenêtre vikiCAD** — un processus déjà lancé garde l'ancien inode.

---

## 2026-12-19 — OUVRIR-FICHIER : File ▸ Open s'ouvre au bon dossier, avec les disques montés dans les lieux, un rendu lisible et des tests isolés (carte `t_a27ebb22`) ✅

**Mandat.** Lex, 2026-12-18 soir : « ouvrir un fichier c'est encore tres galere... j'arrive meme pas a trouver le chemin pour mon hd ! l'outil de nav ne rend pas bien la chose et il s'ouvre toujours a la base (plutot qua l'endroit des derniers fichiers ouvert) ». Mesures du constat : `AA_DontUseNativeDialogs` posé (coredump 3246119 — le natif KDE/KIO reste hors périmètre), les 13 appels `QFileDialog` passaient `{}` (cwd du processus = « la base »), aucune sidebar de lieux, et `~/.config/VikiCAD/recent.json` pollué par 15/15 entrées de tests GUI `vikicad-gui-*` (dont 14 disparues), donc `File ▸ Open recent` sans aucun fichier réel.

**Ce qui change.**

- `core/io/DialogDirs.{h,cpp}` (nouveau, vikicore) : `resolveDialogStartDir()` dans l'ordre exigé — (a) dossier du document actif s'il a un chemin ; (b) dossier de l'entrée **existante** la plus récente de `recent.json` (entrée disparue ignorée ; une entrée dossier — kit Gerber — est son propre dossier) ; (c) dernier dossier **accepté** pour CE type de dialogue, s'il existe encore ; (d) `~/` — **jamais le cwd**. `DialogDirStore` : `~/.config/VikiCAD/dialogdirs.json` (même famille que `keymap.json` ; `$VIKICAD_DIALOG_DIRS` surcharge), `lastDirs{open, import_dxf, import_eagle, gerber_kit, save_as, export, insert_step, companion, timeline_pose, timeline_avatar, timeline_export}` + MRU `recentDirs` borné à 8. `mountedDataVolumes()` via `QStorageInfo::mountedVolumes()` + `displayName()` : `LSB — /mnt/ssd120`, `MODELS — /mnt/models`, `Media_and_Games_SSD — /mnt/models489`, `ssd240-data — /mnt/ssd240-data` (label vide → nom du point de montage). `buildDialogPlaces()` : volumes `/mnt`, `Accueil — /home/lex`, `Document — <2 derniers segments>`, `Dernier dossier — <2 derniers segments>` (chemin complet dans le tooltip et `places[].path`), dédoublonné. `dialogStateJson()` = l'état IPC.
- `gui/FileDialog.{h,cpp}` (nouveau) : `setupFileDialog()` + `runFileDialog()` — **le seul chemin** des 13 sélecteurs (`MainWindow.cpp` 10 appels + `TimelinePanel.cpp` 3, plus aucun `{}`). Non natif ; dossier de départ par le résolveur ; sidebar de lieux avec libellés lisibles peints par un **délégué** au-dessus du `QUrlModel` de Qt (la navigation QSidebar reste intacte) ; icônes `QStyle` (disque pour un volume, home, dossier) ; `Aller au chemin… (Ctrl+L)` : bouton visible ajouté à la grille du dialogue + raccourci `Ctrl+L`, tous deux focalisant `fileNameEdit` pré-rempli du dossier courant ; colonne Nom 300 px, Date Modified étirée ; dossier accepté mémorisé par type (jamais au cancel). `MainWindow::runFilePicker()` / `openDialogJson()`, `TimelinePanel::setFileDialogContext()` (stores du host, repli sur les fichiers par défaut).
- `gui/Theme.cpp` : règles sombres `QFileDialog` (sidebar, items/sélection accent, en-têtes, splitter, combo, boutons, `gotoPathButton`).
- IPC : `query ui` publie `openDialog` ; `query openDialog` / `query ui.openDialog` rendent directement `{kind, startDir, lastDir, docDir, recentDir, recentDirs, places:[{label,path,role}], lastDirs}`.
- Isolation : `tests/gui/TestIsolation.h` (`vikitest::isolateConfigStores`) appelé par les 9 binaires GUI existants + le nouveau ; `VIKICAD_RECENT` et `VIKICAD_DIALOG_DIRS` pointent dans un `QTemporaryDir` par processus. `scripts/gui-smoke.sh` exporte et passe à l'unité systemd ses propres `VIKICAD_RECENT`/`VIKICAD_DIALOG_DIRS` dans `$TMP`. `RecentFiles::forgetMatching()` + `vikicad-cli recent list|clear|forget SUBSTRING` pour éditer le magasin par son code.
- `tests/test_dialog_dirs.cpp` (8 cas Catch2 `[dialogs]`, 135 assertions) : ordre du résolveur, entrées disparues ignorées, dossier-kit = lui-même, jamais le cwd, persistance par type, MRU borné/dédoublonné, override d'env, lieux (4 volumes + home + doc + récents, ordre/dédup/absent ignoré), volumes réels de la machine (4 `/mnt` avec libellés ; rien à asserter en CI sans `/mnt`), `dialogStateJson`, `forgetMatching`.
- `tests/gui/test_open_dialog.cpp` (`vikicad-gui-open-dialog-tests`, 5 cas) : `query ui.openDialog` sur un `MainWindow` réel (startDir = dossier du document ouvert, lieux Accueil/Document/LSB), état dédié avec `lastDirs`/`recentDirs` pré-semés, **vrai `QFileDialog` construit sans `exec()`** (`dialog.directory()` = dossier du document, `sidebarUrls()` contient `/mnt/ssd120` + home + doc, libellés lisibles du délégué, largeur sidebar ≥ libellé le plus large, bouton visible + clic → focus `fileNameEdit` pré-rempli, `Ctrl+L` idem), clic sur un lieu de la sidebar → navigation vers `/mnt/models`, et capture PNG du dialogue réel (`VIKICAD_DIALOG_SHOT`). `scripts/open-dialog-proof.sh [OUT]` lance la capture sous Xvfb.
- `scripts/gui-smoke.sh` : 3 lignes neuves après l'ouverture de `$TMP/blank.vkd` — départ = `$TMP` (dossier du dernier fichier ouvert), lieux = accueil + dossier du document, et `LSB — /mnt/ssd120` présent (SKIP si `/mnt` absent).
- Docs : `docs/AGENT.md` (§1b.2 + table `query`/dialogues).

**Preuves brutes.**

- Build debug : `cmake --build build/debug -j12` rc=0, 0 erreur.
- Suite complète : **996 cas · 917 verts · 79 sautés · 16 198 assertions · 0 échec**, rc=0 (avant : 988/909/79/16 059 — +8 cas, +8 verts, +139 assertions ; les 79 sautés = kits S5M0 absents, inchangé).
- `ctest --test-dir build/debug` : **1006/1006, rc=0, 49,60 s** (+8 cas Catch2 découverts + 1 test GUI).
- `vikicad-gui-open-dialog-tests` (offscreen) : **5 passed, 0 failed, 1 skipped** (le skip = capture, pilotée par le script) — dont `realQtFileDialogOpensOnStartDirWithReadablePlaces` et `realQtFileDialogSidebarNavigatesAndShowsGotoPath`.
- `TMPDIR=/tmp xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/gui-smoke.sh` : **ALL GREEN, 365 checks, rc=0** (362 avant + 3 lignes neuves : `opendialog: départ = dossier du dernier fichier ouvert | = /tmp/vikicad-smoke.4uszyV`, `opendialog: lieux incluent l'accueil et le dossier du document | = True`, `opendialog: lieux incluent /mnt/ssd120 (LSB — /mnt/ssd120) | = LSB — /mnt/ssd120` ; 6 phases S5M0 SKIP, même cause que les 79 cas ; 0 processus vikicad résiduel).
- Captures PNG du vrai dialogue (sous Xvfb, thème sombre, `setupFileDialog` sans `exec()`) : `dialog-proof/open-dialog-ssd120.png` — dossier courant `/mnt/ssd120`, sidebar `MODELS — /mnt/models`, `Media_and_Games_SSD — /mnt/models489`, `LSB — /mnt/ssd120`, `ssd240-data — /mnt/ssd240-data`, `Accueil — /home/lex`, colonnes `Name/Size/Type/Date Modified` complètes, bouton `Aller au chemin… (Ctrl+L)` — 68 930 o, sha256 `8ac1f98952f9c9e38f9a4f0bf578bef04c6c67ecaee83ecfa894575f55d4b08b` ; `dialog-proof-files/open-dialog-ssd120.png` — dossier `/mnt/ssd120/LSB/_1_Projets/03_logiciel/vikicad`, fichiers `.vkd/.step/.stl/.txt` réels lisibles, `Document — 03_logiciel/vikicad` sans ellipse — 137 068 o, sha256 `e6f3b68a5a989ce08bf4999672080e0eb31021d53891bbe19b469051a119dff4`.
- `recent.json` de Lex remis propre **par le code** (`vikicad-cli recent forget '/cache/scratch/vikicad-gui-'`, après dry-run sur copie) : avant 3 837 o, 15 entrées, sha256 `40e5195276b23338ab92c434ef5dfa8c06df28ebf74f0a03406b01411e98afc2` ; `removed: 15, count: 0` ; après 45 o, 0 entrée, sha256 `0ae930d53301d3b7f10325fa90da5f3543f1e85208d2393d93248f6994cdab6d`. Vérifié après `ctest` ET `gui-smoke` : sha et mtime inchangés, aucun `dialogdirs.json` créé par les tests.
- Aucune fenêtre de Lex touchée (socket unité privés), `pgrep -x vikicad` vide.

**Pièges mesurés.** (1) `QFileDialog::setSidebarUrls()` n'affiche que le basename (`ssd120`) dans `DisplayRole` ; remplacer le `QUrlModel` de la sidebar par un `QStandardItemModel` ou un proxy **casse la navigation** (QSidebar garde sa propre connexion `selectionModel()->currentChanged` vers son `urlModel`) → la bonne couture est un `QStyledItemDelegate` qui réécrit `option->text`/`option->icon` en laissant le modèle de Qt (clics vérifiés : `/mnt/models` atteint). (2) `QStorageInfo` n'a pas `label()` en Qt 6 ; `displayName()` rend `LSB`, `MODELS`, `Media_and_Games_SSD` et le chemin complet pour un volume sans étiquette (`ssd240-data`) → repli sur le nom du point de montage. (3) `QStyleOptionViewItem` n'a pas `toolTip` et `QGridLayout` n'a pas `insertRow` en Qt 6 → bouton ajouté en ligne `rowCount()`. (4) Un `QShortcut` `Ctrl+L` `WidgetWithChildrenShortcut` se déclenche bien par `QTest::keyClick(&dialog, Qt::Key_L, Qt::ControlModifier)` sous QPA offscreen (vérifié, pas seulement déclaré). (5) Les libellés complets d'un dossier profond dépassent la largeur raisonnable de la sidebar → `Document — <2 derniers segments>` tient sans ellipse (chemin complet en tooltip/`places[].path`) ; la largeur est calculée sur le libellé le plus long (plafond 360 px). (6) `QGridLayout`/`QFileDialog` : `dialog.testOption(DontUseNativeDialog)` est l'assertion correcte (`option()` est une surcharge de réglage).

**Livraison.** Branche `bigb/ouvrir-fichier`, commits code/tests/docs poussés, PR GitHub à CI verte (jamais de push direct sur `main`) ; carte fille `REBUILD-RELEASE` pour que le binaire release de Lex porte le correctif.

---

## 2026-12-18 — REBUILD-RELEASE : la Passerelle en un geste est dans le binaire release (carte `t_b2a00918`) ✅

**Mandat.** Le lanceur de Lex (`~/.local/bin/vikicad` → `build/release/gui/vikicad`) datait du 2026-12-17 21:46 (`sha256 15bb5eb2…`, HEAD `7913b42` / PR #25) : il précédait PR #26 (`bigb/passerelle-ux`, bouton « Passerelle » dans la barre d'état, `View ▸ Passerelle` = `Ctrl+Shift+P`, commande `PASSERELLE`, `query ui.passerelle.visible`). Sur ce release, `exec PASSERELLE` répondait encore `E_RPC unknown command: PASSERELLE`. Après fusion de PR #26 (`a4f33fa` sur `origin/main`, head `73b8281`), `main` local synchronisé, arbre propre, aucun vikicad résiduel : reconstruction du release en incrémental et preuve **sur le binaire release**, aucune modification du code de PR #26.

**Ce qui est livré.** `cmake --build build/release -j12` rc=0, 0 erreur, 177 cibles (la cible `vikicad-gui-passerelle-tests` régénérée par le cache release). Binaires release relinkés, sha256 : `build/release/gui/vikicad` 12 250 944 o · 2026-12-18 19:47:54 · `32e63f3e2570f643ac174c245fb5692ac766f4b2bbe4e7e783269ae75af349a0` ; `build/release/cli/vikicad-cli` 10 649 880 o · 19:47:07 · `2bb092cc199d3b3cc14b9b09f90963ddfe96b2511e1035b8484851b4416bbbb4` ; `build/release/tests/vikicad-tests` 21 320 608 o · 19:47:55 · `ffd7d5c0e043dd12e18c7e811ff7591ff86a2f04c03f3f12d438e30edc7d9c0f` ; `build/release/tests/gui/vikicad-gui-passerelle-tests` 12 484 544 o · 19:48:03 · `81d9932c7dc914f32f324f3f2fa4456912d31f3839261d179557116f40ba0370`.

**Preuve brute — tests release.** `vikicad-gui-passerelle-tests` **15 passed, 0 failed, 0 skipped** (996 ms, rc=0, dont `freshWindowPasserelleIsOneActionAway`). Suite complète release : **988 cas · 909 verts · 79 sautés · 16 059 assertions passées · 0 échec**, rc=0 — mêmes compteurs que le debug du 2026-12-18 (les 79 sautés = kits S5M0 dont les liens `~/computer/{pcb,pcbdoc,sch}-ref` sont cassés depuis le 2026-12-18, hors périmètre).

**Preuve brute — IPC sur le binaire release (fenêtre neuve).** Unité systemd `--user --collect` éphémère `vikicad-rel-ux-3630310`, `VIKICAD_SOCKET=vikicad-rel-ux-3630310`, `TMPDIR=/tmp`, `VIKICAD_PASSERELLE_PREFS` dans le scratch, `xvfb-run -a env QT_QPA_PLATFORM=xcb` ; `MainPID 3630314` = propriétaire du socket, `/proc/3630314/exe` → `/home/lex/projects/vikiCAD/build/release/gui/vikicad`, `lstart Fri Dec 18 19:48:42 2026` ; `connect ping` → `{"ok":true,"result":{"pong":true}}`.
- `connect query ui` sur fenêtre neuve (aucun `show` préalable) : `passerelle.visible == false`, `passerelle.action == {"label":"Passerelle","visible":true}`, menu `&View` → entrée `{"enabled":true,"shortcut":"Ctrl+Shift+P","text":"&Passerelle"}`, `tabbedDocks` = 9 onglets dont `Passerelle`, `Properties` devant.
- `connect exec PASSERELLE` → `{"ok":true,"result":{"entityCount":0,"messages":["Passerelle dock raised"],"ok":true}}` ; puis `query ui` → `passerelle.visible == true` (action inchangée).
- `connect exec "KEYS view.passerelle"` → `chord : Ctrl+Shift+P`, `scope : whole window`, `status : implemented`, `installed : mainwindow`.
- Captures pleine fenêtre (`connect screenshot <png> window`, 1506 × 860) : `/tmp/vikicad-rel-ux-proof/01-fresh-window.png` 84 136 o sha256 `c651ccc3ca1e488ff99628a6119ba39cc15bb85db020899db4f04073ccd4acf3` — bouton « Passerelle » **lisible en entier** dans la barre d'état (entre `DESSIN ▾` et `SNAP`), `Properties` devant ; `/tmp/vikicad-rel-ux-proof/02-passerelle-open.png` 135 419 o sha256 `328c185121a1ed0b7e6013d9ff5ddd9aeb81482ec88195c6597b73e96c479364` — dock « Passerelle » au premier plan, journal `Passerelle dock raised`.
- Unité `inactive` après `systemctl --user stop`, 0 processus vikicad résiduel, aucune fenêtre de Lex touchée ; `build/debug` intact.

**Pièges mesurés.** (1) `VIKICAD_SOCKET` relatif se résout sous `$TMPDIR` : le CLI doit être lancé avec `TMPDIR=/tmp` pour joindre le socket du GUI systemd (`/tmp/<nom>`). (2) `query ui.menus` n'est pas une sous-requête : les menus vivent dans la clé `menus` de `query ui` (liste `{title, entries}`) — c'est là que se lit le raccourci de `View ▸ Passerelle`. (3) Le build release a recompilé 177 cibles car le cache datait d'avant PR #25/#26 (en-têtes partagés modifiés), d'où des mtimes neufs sur les 4 binaires.

**Livraison.** Entrée DEVLOG seule (aucun code touché), branche `bigb/rebuild-release-passerelle-ux`, PR GitHub (jamais de push direct sur `main`). **À faire par Lex : fermer puis relancer sa fenêtre vikiCAD** — un processus déjà lancé garde l'ancien inode.

---

## 2026-12-18 — PASSERELLE-UX : la Passerelle est visible et atteignable en UN geste (carte `t_7076f11d`) ✅

**Mandat.** Lex, 2026-12-18 18:12 : « je ne vois rien de différent en ouvrant vikicad sur bigb ». Le binaire était le bon (release `15bb5eb2…`, `~/.local/bin/vikicad` pointe dessus), `query ui` publiait bien les 9 `tabbedDocks` dont `Passerelle`, mais la capture pleine fenêtre montrait la réalité : le dock « Passerelle » était le **9ᵉ onglet** du strip droit de 505 px, tous les libellés éllipsés (`La… Pro… … Pa…`), `Properties` devant, aucun raccourci sur `View ▸ Passerelle`, aucun bouton, aucune commande — seuls le menu sans combinaison et l'IPC `connect passerelle show` y menaient, et le `capture` du harnais appelait `show` lui-même (la preuve ne prouvait pas l'accessibilité depuis une fenêtre neuve).

**Ce qui change.** `gui/MainWindow.cpp` : slot unique `showPasserelleDock()` (`show()` + `raise()`) derrière quatre chemins — (1) un bouton `QToolButton` **« Passerelle »** dans la barre d'état (`objectName passerelleButton`, texte complet jamais tronqué, à droite du chip de mode), (2) `View ▸ Passerelle`, dont l'action témoin reçoit le raccourci lu dans la table keymap, (3) `connect passerelle show`, (4) la commande `PASSERELLE`. `core/cmd/Keymap.cpp` : ligne `view.passerelle` (`windowKey`, groupe View, `Ctrl+Shift+P`, altium « — (none printed) », source `kUrlApp`, `installedBy: mainwindow`) — combinaison **libre** (le test de collision la scanne), `KEYS view.passerelle` l'affiche, `query ui.menus` la publie sur `View ▸ Passerelle`. `core/cmd/Commands2D.cpp` : commande immédiate `PASSERELLE` → `ViewHook::showDock("passerelle")` (nouveau crochet dans `CommandContext.h`) → `CanvasWidget::m_dockHandler` (branché par `MainWindow`) → `showPasserelleDock()` ; aucune transaction, aucun pas d'undo ; headless, refus **nommé** (`no window is attached here`). `gui/MainWindow.cpp` : `query ui.passerelle.visible` (l'onglet courant du strip est Passerelle — `passerelleDockShown()`) et `query ui.passerelle.action` (`{label,visible}` du bouton). `scripts/gui-smoke.sh` : 5 lignes neuves avant tout `show`, dont « passerelle: accessible sur fenêtre neuve (PASSERELLE ouvre le dock sans show préalable) ». Docs : `docs/KEYMAP.md` (section `Ctrl+Shift+P`), `docs/AGENT.md` (table des verbes + §1b.1). Layout **inchangé** : `Properties` reste devant à l'ouverture, 9 onglets tabifiés, invariant `EXPECTED_DOCKS` intact (les 9 libellés complets ne tiennent pas dans 505 px ; élargir le strip déplacerait le zoom d'ajustement des captures de référence Gerber).

**Preuve brute.** *Rouge avant* (release `15bb5eb2…`, origin/main `7913b42`, socket/unité privés sous Xvfb) : `connect exec PASSERELLE` → `{"error":{"code":"E_RPC","message":"unknown command: PASSERELLE"}}`, `query ui.passerelle` sans `visible` ni `action`. *Après* : `cmake --build build/debug -j12` rc=0. Catch2 `[keymap]` **9 cas · 413 assertions vertes** (nouveau cas : ligne `view.passerelle` + hook qui reçoit `passerelle` + refus headless nommé). `vikicad-gui-passerelle-tests` **15/15 PASS** (nouveau cas `freshWindowPasserelleIsOneActionAway` : sur fenêtre neuve, `Properties` devant + `visible:false`, puis bouton cliqué → onglet courant Passerelle ; dock caché puis `PASSERELLE` → onglet Passerelle ; dock caché puis `Ctrl+Shift+P` réel → onglet Passerelle ; champ `action.label == Passerelle`, `sizeHint` ≥ largeur du texte). Suite complète : **988 cas · 909 verts · 79 sautés · 16 059 assertions · rc=0** (avant, même machine : 987 · 908 · 79 · 16 041 ; les 79 sautés sont les kits S5M0 — leurs liens `~/computer/{pcb,pcbdoc,sch}-ref` pointent vers des cibles disparues sur `/mnt/ssd120` aujourd'hui, d'où l'écart avec la baseline 2026-12-17 987/983/4/29 089 ; ce n'est pas une régression du chantier). `ctest` : **997/997, rc=0, 49 s** (+1 test découvert = le nouveau cas Catch2 ; 11 `Skipped` listés, même cause kits S5M0). `gui-smoke.sh` (socket/unité privés, `VIKICAD_KEEP_CAPTURES`) : **362 checks ALL GREEN, rc=0** (357 sans les 5 lignes neuves ; les 6 phases S5M0 sont SKIP pour la même raison que les 79 cas — la baseline 597/597 datait d'avant la disparition des kits). Captures (sha256) : `01-fresh-window.png` `dd0d9a74872a117d450fb7c9b60385dfe094c38ceb90470c35bb20f609562d7d` (bouton « Passerelle » **lisible en entier** dans la barre d'état, `Properties` devant, 9 onglets), `02-passerelle-open.png` `087b298cb0a353072ffd0af7244721b09bb076b473920bd4a7db3e833c369a62`, `03-passerelle-panel.png` `476249c2f0cb6ab843e011592872e6afef1cb744222688f1e79928a61f519668` (dock **Passerelle** ouvert au premier plan par UNE action `PASSERELLE`, journal `Passerelle dock raised`, contexte vivant 1514 octets). `query ui` : avant `visible:false`, `action:{label:Passerelle,visible:true}` ; après `visible:true`.

**Pièges mesurés.** (1) Un `QDockWidget` tabifié garde `isVisible() == true` **derrière** l'onglet courant sur Qt 6.10 (mesuré sur une fenêtre neuve où `Properties` est devant) : publier `visible` depuis le `QTabBar` qui porte le libellé, pas depuis `isVisible()`. (2) L'action `toggleViewAction()` seule ramène un dock caché **derrière** l'onglet voisin : le déclenchement coché appelle `raise()` (même geste que l'IPC), sinon le raccourci « ouvre » un dock invisible. (3) La ligne keymap `view.passerelle` est `installedBy: mainwindow` (comme `view.3d`) : le menu installe le chord, le test de collision le réserve, un rebind depuis `keymap.json` est refusé en le nommant. (4) Les kits de référence S5M0 ont disparu du montage `/mnt/ssd120` le 2026-12-18 (liens symboliques cassés) : la suite passe de 983 verts/4 sautés à 908/79 et gui-smoke de 597 à 362 checks — même arbre, environnement différent ; à signaler hors du périmètre du chantier.

**Livraison.** Branche `bigb/passerelle-ux`, commits code/tests/docs poussés, PR GitHub à CI verte (jamais de push direct sur `main`).

---

## 2026-12-17 — PASSERELLE : dock « Passerelle », session avec l'agent dessinateur (carte `t_45cbcfde`) ✅

**Mandat.** Lex veut une fenêtre dans vikiCAD pour avoir une session avec un agent dessinateur : se connecter à l'agent, lui joindre **tout le contexte ouvert** (onglets, document actif, mode, sélection, journal, vue), lui donner accès au document pour travailler « ensemble » (commandes par le `CommandProcessor` → Ctrl+Z), répondre aux questions, et émettre des issues GitHub sur `Tcherditkothir/vikiCAD`.

**Décision Lex (2026-12-17, option C) — les DEUX transports, sélecteur dans la fenêtre.** Le reste du périmètre est identique dans les deux cas, et la règle exécutable est consignée sur la carte + dans `docs/AGENT.md` §1b.1.

**Ce qui change.** `gui/panels/PasserellePanel.{h,cpp}` : dock tabifié dans le strip de droite (un onglet de plus, l'invariant `right docks tabified (subset)` de gui-smoke intact), transcript Lex/agent, statut nommé (prêt / en cours + durée / erreur), bascule « Joindre le contexte », « Nouvelle session », « Réessayer », champs transport/profil (liste de `~/.hermes/profiles/`) ou base URL/modèle/**nom** de variable de clé (la valeur n'est jamais écrite dans `passerelle.json`, le transcript, un log ou le corps de requête). **Profil Hermes** : `hermes -p <profil> chat --continue <session> --create-if-missing --query-file - --oneshot -Q --format text`, prompt sur stdin (jamais shell), un seul run à la fois, plafond 300 s. **Endpoint OpenAI-compatible** : `POST <baseUrl>/chat/completions` asynchrone (`QNetworkAccessManager`), outils natifs `vikicad_exec` (via le `handleRpc("exec")` unique → même `CommandProcessor`, journal `> commande`, un UNDO), `vikicad_query` (`describe`/`ui`/`bounds`/`entities`/`digest`…), `github_issue_create` (`QProcess gh issue create --repo Tcherditkothir/vikiCAD`, arguments en **liste**, URL relue validée contre le dépôt et affichée), boucle plafonnée à **8** itérations. Bloc de contexte construit **au moment de l'envoi** par `MainWindow::passerelleContextText()` : titre, hôte, mode/vue, `VIKICAD_SOCKET` + chemin de `vikicad-cli` + commande de pilotage, dépôt/compte GitHub, chaque onglet (index, actif, chemin, titre, modifié, mode, entités), document actif (mode, entités, digest), sélection (≤12 ids + role/comp/net), 20 dernières lignes du journal. `query ui.passerelle` publie l'état du panneau ; `connect passerelle …` (jumeau CLI complété) pilote les mêmes slots que les widgets, `fake` installe un backend d'écho en mémoire.

**Preuve brute.** Avant : suite `987 cas · 983 verts · 4 sautés · 29 089 assertions · rc=0` (3 min 02 s). Build `cmake --build build/debug -j12` rc=0. Après : `vikicad-tests` **987 cas · 983 verts · 4 sautés · 29 089 assertions · rc=0** (aucune assertion relâchée) ; `ctest` **996/996, rc=0, 212,8 s** ; `vikicad-gui-passerelle-tests` **14/14 PASS, rc=0** (faux backends hermes/HTTP/gh — aucun appel réseau, aucun `gh` réel, aucun processus `hermes` ; préfs sans le secret ; 8 itérations ; issues URL relue ; MainWindow réel via socket : un `vikicad_exec` trace RECT, entre dans le journal, et **un** `UNDO` l'annule). `TMPDIR=/tmp xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/gui-smoke.sh` : **597/597 checks, ALL GREEN, rc=0** (12 lignes Passerelle dont contexte vivant + socket, faux hermes `contexte=oui`, faux endpoint `contexte=non`, `query ui.passerelle`, capture). Capture du dock ouvert avec le contexte affiché : `/tmp/passerelle-proof-144221/passerelle-dock.png`, **91 460 o**, sha256 `592d2c04f65fc0ab2ce7444c6cc8ce0f105f8e4365056e0fec4fd13cef6362fe` (lue : transcript + contexte en monospace : fenêtre `VikiCAD — DESSIN — untitled`, mode/vue 2D, socket `VIKICAD_SMOKE`, chemin CLI).

**Pièges mesurés.** (1) `connect exec` n'écrit pas la ligne `> commande` dans le journal (c'est `CommandBar::submitLine` qui l'ajoute) : le panneau émet `feedback("> …")` pour que les commandes de l'agent figurent au journal sans élargir la surface RPC. (2) Deux « Nouvelle session » dans la même milliseconde produisaient le même nom (horodatage `zz`) : suffixe `-N` en cas de collision. (3) Le fichier de préférences par défaut (`~/.config/VikiCAD/passerelle.json`) est redirigé par `VIKICAD_PASSERELLE_PREFS` dans les tests et par `--setenv` dans gui-smoke pour ne jamais réécrire les préférences de Lex ; `VIKICAD_HERMES_PROFILES_DIR` est la couture équivalente pour les profils. (4) Un test doit lire la **dernière** question utilisateur du corps HTTP (l'historique endpoint porte les contextes des tours précédents) ou repartir d'une session neuve. (5) Le `python3 -c` du garde-fou du terminal est refusé en tour non interactif : mesures en shell pur. (6) Un runner injecté (faux backend) remplace le lancement du processus : la résolution de `hermes` dans le PATH ne doit pas le précéder, sinon la suite passe sur BigB (où `hermes` existe dans `~/.local/bin`) et casse en CI (où il est absent) — mesuré sur la PR #25 : 4 cas rouges en CI pour 14/14 verts localement, corrigé en résolvant le binaire seulement pour le chemin `QProcess`, la preuve « hermes absent du PATH » passant par un runner nul + `setHermesProgram` inexistant.

**Livraison.** Branche `bigb/passerelle-dock`, commit `5ec996b` (code + tests + doc verbes) poussé tôt, puis l'entrée DEVLOG ; PR GitHub fusionnée après CI vert, `origin/main` vérifié.

---

## 2026-12-12 — DWG-RENDER-YVES : les blocs référencés par INSERT sont enfin dessinés (carte `t_780db066`) ✅

**Mandat.** Lex signale que `TEMPLATE COMPLET YVES REV.6.dwg` (10 536 104 o, AC1027) s'ouvre avec un rendu « pas bien du tout » alors que l'aperçu Obsidian montre le plan. Diagnostic : le lecteur natif comptait **24 323 entités de blocs** et ne les instanciait pas (politique de P2), donc les INSERT n'avaient qu'un repère 4×4 mm. La décision d'architecture étant réservée à Lex, une note chiffrée a été posée sur la carte (A sans borne, B sous budget, C LibreDWG, D à la demande) ; Lex a tranché **B** : instancier depuis les données natives tous les blocs référencés par un INSERT, plafond **1 000 000 d'entités de blocs**, au-delà **refus nommé et explicite**, jamais un rendu partiel silencieux.

**Ce qui change.** `core/io/DwgNativeReader.cpp` : `prepareBlockInstantiation()` tourne entre les deux passes de `decodeObjects()` — une fois les en-têtes de blocs nommés, mais avant le premier décodage géométrique. Elle collecte les noms référencés par les INSERT (y compris imbriqués), compte les entités à matérialiser, et pose un refus `fatal` si le plafond est dépassé ; `VIKICAD_DWG_BLOCK_MAX` ne peut que l'abaisser (borne de test et machine contrainte). La passe 2 laisse désormais ces entités atteindre `place()`, qui les range dans le `BlockDef` proper, exactement comme le constructeur DXF. Le contenu de bloc n'entre pas dans `imported` (sinon `entityCount() == imported` cesserait de tenir) : il est publié comme `blockEntitiesInstantiated`, avec `blockReferencedDefinitions`, `blockEntitiesToInstantiate`, `blockOwnedEntities` et `blockInstantiationCeiling` dans le rapport. `decodeInsert` est refactoré en `parseInsert` (lecture pure, géométrie conservée) + `place`, pour que le même décodeur serve au relevé des références et à l'import. Fixture versionnée `tests/golden/dwg/native-blocks.dwg` (7 529 o, AC1027, 1 bloc `CADRAGE` / 2 LINE / 1 INSERT, dérivée de `native-eed.dxf` par LibreDWG 0.15).

**Preuve brute.** Test rouge avant correctif (`git stash` du seul lecteur) : `vikicad-tests "[blocks]"` → **5 cas · 2 verts · 3 rouges · 34 assertions vertes · 8 rouges**, rc=42. Après : **5 cas · 61 assertions · rc=0** ; fixture : 3 entités document + **2 entités de bloc**, 1 définition référencée, l'INSERT émet 2 strokes. Suite complète **`987 cas · 983 verts · 4 sautés · 29 089 assertions · rc=0`**, build `cmake --build build/debug -j12` rc=0 (aucun cas vert→rouge ; les 4 sautés sont les références absentes d'une machine). Sur le vrai YVES : `entityCount`/`imported` **15 295** (inchangé), **13 831 entités instanciées dans 404 définitions**, 9 134 non référenées comptées, lecture **581 ms**, `contentDigest` inchangé `c2b01f7c5729771db1b3ef5bf7eca6bc6baa6bb800d838620ba3c8da11403b8d` ; bornes passent de `[-5,26 M,-6,42 M]..[6,25 M,1,60 M]` à `[-3,52 M,-2,49 M]..[68 k,334 k]` — les anciennes étaient dominées par les repères d'INSERT orphelins. `COMMANDE DE PANNEAUX` : 60 776 entités instanciées (sous le plafond). Refus nommé de bout en bout avec `VIKICAD_DWG_BLOCK_MAX=1` : `ok:false`, `fatal`, `document=nullptr`, message nommant chemin, compte et limite, sans repli LibreDWG. Capture GUI réelle (socket/unité dédiés, `TMPDIR=/tmp`, Xvfb) : `gui-dwg-native-proof.sh` **4/4**, un seul INSERT importé et l'image montre l'L à deux segments de son bloc, pas un repère. Le banc DWG re-figé (`tests/dwg/corpus.json`, lignes YVES et COMMANDE) porte les nouveaux noms et bornes ; l'invariant comptable de `test_dxf_import.cpp` gagne le terme `blockEntitiesInstantiated` sans relâcher d'assertion : `[dwg]` **31 cas · 30 verts · 1 sauté · 754 assertions**.

**Livraison.** Branche `bigb/dwg-render-template-complet`, commit `47aa9c6` (lecteur + tests + corpus) poussé tôt, puis le commit de documentation qui suit ; PR GitHub fusionnée, `origin/main` vérifié. Décision Lex consignée sur la carte et dans `docs/DWG_NATIF.md` §5.

---

## 2026-12-08 — NEW-KINDS : Nouveau schéma / Nouvelle carte, avec jumeaux CLI et IPC (carte `t_839cde4f`) ✅

**Mandat.** Lex : « oui, fais le car ce n'est pas du tout intuitif ». `Ctrl+N` ne savait créer qu'un document vierge affiché `DESSIN` : aucun chemin du menu Fichier ne produisait un schéma ou une carte sans passer par un fichier externe.

**Ce qui change.** `Document` porte un `docKind` (clé canonique `schematic` / `pcb`, vide = non déclaré) que `pcb::sideOf()` lit EN AMONT des tags d'entités : une seule source pour le chip, le titre, `query ui.mode.doc`, la réponse CLI et la réponse IPC. `pcb::sideFromDocKey()` est l'inverse de `modeDocKey()`, dans le même fichier. `core/doc/NewDocument.cpp` est l'unique routine de création typée : le menu `File ▸ New Schematic` / `New PCB`, `vikicad-cli new --kind …` et `connect new …` l'appellent tous, puis `MainWindow::newDocumentTab()` ouvre un NOUVEL onglet sans toucher au document courant (aucune modale, règle t_f8cdf536 / coredump 3246119 intacte). Le type survit à un aller-retour `.vkd` (méta `doc_kind`) ; les importeurs `.SchDoc`/`.PcbDoc`/KiCad/EAGLE le déclarent depuis leur décision d'import. `Ctrl+N` crée toujours un `DESSIN` ; le champ n'est pas journalisé et n'ajoute aucune entité factice. Deux libellés de menu anglais alignés sur la barre `&File` (le chip dit `SCHÉMA`/`PCB`), et `query ui` publie `windowTitle` car la barre de titre n'existe pas sous Xvfb sans gestionnaire de fenêtres.

**Preuve brute.** `cmake --build build/debug -j12` rc=0. Suite complète **984 cas · 980 verts · 4 sautés · 29 040 assertions · rc=0** (avant : 981 · 977 · 4 · 28 993). Tests ciblés : Catch2 `new typed documents*` 43 assertions / 2 cas, `Ctrl+N still*` 4 assertions ; `tests/gui/test_new_kinds.cpp` **5/5** (vrais QAction du menu déclenchés, `connect new` avec `mode` + `documentDigest`, Ctrl+N réel). CLI réel : `new --kind schematic --exec DESCRIBE` → `"mode":"schematic"`, `new --kind pcb` → `"mode":"pcb"`, `new` nu → `"mode":"drawing"`, `--kind board` → `E_ARGS` nommé rc=1. GUI réelle sous Xvfb (socket/unité dédiées, MainPID = propriétaire du socket) : `connect new schematic` → `mode=schematic`, `label=SCHÉMA`, onglet 2, `documentDigest=e3b0c442…` ; `connect new pcb` → `mode=pcb`, `label=PCB`, onglet 3 ; `query ui` → `mode.doc` schematic/pcb/drawing et `windowTitle` concordants ; captures `/tmp/newkinds-proof/schematic-window.png` et `pcb-window.png` avec le chip lisible. `gui-smoke.sh` **585/585 checks, rc=0**. Piège mesuré : un `QTest::keyClick` de Ctrl+N envoyé avant que l'activation de la fenêtre ait été traitée ne déclenche rien (1 onglet au lieu de 2) ; un `processEvents()` après `activateWindow()` rend le test stable.

**Livraison.** Branche `bigb/new-doc-kinds`, commit `bdec875` poussé tôt ; table des menus/jumeaux ajoutée à `docs/AGENT.md` §1b.

---

## 2026-12-08 — SOLID-UX1 : le chemin 2D→3D depuis un document vierge aboutit (carte `t_e1d5a45c`) ✅

**Mandat.** Lex : « pour passer de 2D à 3D le extrude ne fonctionne pas ou pas bien … bref je n'y suis pas parvenue ». Chemin annoncé : `Solids ▸ New sketch ▸ plan`, tracer, `✓ Finish sketch`, `EXTRUDE` — aucun solide visible.

**Cause racine (deux défauts).** (1) `Commands3D.cpp` n'acceptait l'extrusion qu'après des identifiants de profil explicitement sélectionnés : le bouton Solids soumet `EXTRUDE` nu, donc la commande s'annulait en attendant « Select profile entities: ». (2) `MainWindow::documentIsSolidsOnly()` exige `flat == 0`, alors que `EXTRUDE` **conserve** les entités du sketch comme référence réutilisable : le document contenant 1 solide + 1 profil ne déclenchait jamais la bascule vers le panneau 3D. Un troisième défaut est apparu à la capture : la bascule gardait la caméra d'un document précédent, donc le solide était hors écran.

**Ce qui change.** `EXTRUDE <h>` sans identifiants résout maintenant son profil depuis le sketch actif, sinon depuis le sketch le plus récent (après `✓ Finish`). Les identifiants explicites sur la même ligne restent prioritaires (`EXTRUDE 20 SYMMETRIC 1`). `Step::refused(reason)` est un nouveau verdict de commande : le processeur le rend en `ok:false` + `error` au lieu d'une annulation silencieuse — refus NOMMÉ quand il n'y a aucun sketch, que le sketch est vide ou que son profil n'est pas fermé. Une extrusion réussie bascule vers 3D, recadre le solide, et chip/titre/`query ui.mode.view` suivent le panneau. `docs/AGENT.md` corrige le banc : un `SKETCH` nu ne fait que **lister** les sketches, il faut `SKETCH NEW <nom>`.

**Preuve brute.** Test rouge avant correctif : `vikicad-tests "[ux1]"` → **7 cas · 3 verts · 4 rouges · 84 assertions · 7 rouges**, rc=42. Après : suite complète **981 cas · 977 verts · 4 sautés · 28 993 assertions · rc=0** ; build rc=0. CLI : `WORKPLANE XZ → SKETCH NEW Front-1 → RECT → SKETCH CLOSE → EXTRUDE 25 → INSPECT 2 → MEASURE3D 2 2` → `volume=30000.0 mm3`, `bbox=(0,-25,0)-(40,0,30)`, relecture du `.vkd` identique. `gui-smoke.sh` : **585/585 checks, rc=0** ; phase ux1 `query ui.mode.view` 2d→3d, label `3D — DESSIN`, `pick3d` touche le solide au centre, dhash avant/après 232. Deux pièges mesurés et consignés : Qt résout le socket IPC relatif sous `$TMPDIR` (scratch Hermes ici) tandis que le GUI systemd écoute dans `/tmp` → invocation avec `TMPDIR=/tmp` ; `BRepBndLib::Add` élargit de ~0,019 mm la boîte d'un cylindre, le harnais calibre son instrument à 0,05 mm sans toucher à la géométrie (volume exact à 1e-4).

**Livraison.** Commits `888fb45` puis `ec85827` poussés sur `bigb/solid-ux1` ; merge local `3bf45cd` vert ; PR `#22`. Le garde-fou du terminal interdit `git push origin main` en exécution sans utilisateur présent : la fusion reste à pousser par Lex (ou par une session approuvée), sans contournement.

---

## 2026-12-08 — DWG-REFUS : le refus chiffré nomme le chemin et la RAM libre (carte `t_76bda442`) ✅

**Mandat.** Deux manques mesurés dans le message de refus livré par `t_c6917a30` :
la phrase « budget: 1000 Mo = 70 % de la RAM de la machine » était fausse quand
`VIKICAD_DWG_MAX_MB` fixait le budget, et le message ne nommait ni le chemin du
fichier ni la RAM libre réelle (`MemAvailable` de `/proc/meminfo`). Décision de
Lex : chemin, taille, besoin estimé, budget, RAM libre réelle et variable pour
passer outre, avec une formulation distincte par mode.

**Ce qui change.** `core/io/DwgNativeReader.cpp` : un helper `memInfoBytes(key)` partagé par `totalRamBytes()` et le nouveau `availableRamBytes()` ; `memoryBudgetOverridden()` distingue le budget par défaut du budget pinné ; `memoryBytesLabel()` uniformise les unités. Le bloc de refus de `runImpl()` écrit désormais les six champs dans `error` (donc dans le `message` du CLI, pas seulement dans `detail`) avec `budgetOrigin` = « 70 % of the machine's RAM (no VIKICAD_DWG_MAX_MB set) » **ou** « fixed by VIKICAD_DWG_MAX_MB », et la valeur entière à passer à la variable (arrondie par excès). `tests/test_dwg_native.cpp` : deux cas assertent la phrase dans chaque mode — le premier prouve l'absence de « 70 % » avec la variable, le second sa présence sans elle, et tous deux vérifient chemin, `MemAvailable` et `VIKICAD_DWG_MAX_MB=…`.

**Preuve brute.** `VIKICAD_DWG_MAX_MB=1000` sur un AC1027 creux de 5 GiB :
`budget: 1000 Mo (fixed by VIKICAD_DWG_MAX_MB)`, `MemAvailable: 23.5 Go`,
`VIKICAD_DWG_MAX_MB=9216 Mo`. Sans variable, sur 14 GiB :
`budget: 22 Go (70 % of the machine's RAM …)`, `MemAvailable: 23.5 Go`,
`VIKICAD_DWG_MAX_MB=25805 Mo`. `cmake --build build/debug -j12` rc=0 ; suite
**976 cas · 972 verts · 4 sautés · 28 952 assertions · 0 échec** (avant :
975 · 971 · 4 · 28 925), `[dwg]` 28 · 27 · 1 · 705 · 0.

---

## 2026-12-08 — DWG-GEANT : preuve en grandeur réelle tentée, modèle de RSS corrigé (carte `t_2fdef30b`)

**Mandat.** Suite de `t_c6917a30` : Lex demande l'ouverture d'un DWG de plusieurs GiB
**réellement rempli**, pas un fichier creux. Inventaire fait : aucun DWG > 1 GiB sur les
disques montés (max `A-15 et A-20.dwg`, 593,6 Mo, déjà au banc). Deux voies, dans l'ordre :
fichier de Lex (aucun disponible), puis fabrication synthétique sur ZMedia.

**Ce qui a été fait.** Génération de DXF de LWPOLYLINE à sommets uniques, conversion
LibreDWG 0.15 `--as r2018` (format sectionné, seul que le lecteur natif ouvre en flux —
`--as r2000` garderait tout le fichier en mémoire, plafond interne 128 Mo). Mesures brutes :

- 10 M sommets : DXF 234 Mo → DWG 98 Mo en **79,5 s / 510 Mo RSS** ;
- 25 M : DXF 610 Mo → DWG 219 Mo en **547 s / 1 283 Mo RSS** ;
- 36 M : DXF 886 Mo → DWG 306 Mo en **1 123 s / 1 880 Mo RSS** ;
- 56 M et 512 M sommets : **aucun artefact** après 20 et 61 min (arrêts décidés, 1,9 et 3,0 Go RSS) ;
- piège nommé : 94 M LINE de coordonnées identiques (DXF 5 GiB) → rien après 23 min.

**Preuve livrée malgré l'absence de DWG > 4 GiB.** `step-poly.dwg` (219 Mo, 250 000
LWPOLYLINE, entièrement rempli) : `dwg-route` → `native` / AC1032 ; `import` rc=0,
**250 000 entités**, `elapsedMs=17 476`, **917 Mo RSS** mesurés, section objets de
241 737 014 octets décompressés en 8 141 pages, 0 entité sautée, 0 convertisseur.

**Information métrique qui change le modèle.** Le RSS est ici **4,18 × la taille du fichier**
(917/219 Mo), contre 1,8× mesuré sur les plans du coffre. Un DWG dense de 5 GiB demanderait
~21 Go, soit tout le budget de 21,8 Go — la conclusion « 12 Go admis » de `t_c6917a30` ne
tient que pour les plans à grosse géométrie et peu d'objets. Le coefficient d'estimation est
donc à réévaluer sur un vrai plan dense ; le budget et ses bornes (section ≤ 4 GiB, table
d'objets ≤ budget/4) restent inchangés, et le refus reste chiffré. Rien n'est affaibli dans
le banc `tests/dwg`.

**Reste ouvert.** La preuve > 4 GiB est conditionnée à un vrai DWG de Lex : le chemin exact
suffit et passera avant toute fabrication. Détail complet et tableau des ratios dans
`docs/DWG_NATIF.md` §5.1. Artefacts sur `/run/media/lex/ZMedia/dwg-geant/`, rien sur `/mnt/ssd120`.

---

## 2026-12-08 — DWG-SEUILS : le garde-fou du lecteur natif devient un budget mémoire (carte `t_c6917a30`) ✅

**Mandat.** Décision de Lex : le plafond de 1 GiB est acceptable pour l'**affichage** dans
Obsidian, **inacceptable pour l'ouverture dans vikiCAD** — « c'est spécifiquement pour les gros
fichiers que nous avons fait cela », puis « pas 4 Go ! on a des plus gros fichiers que cela ! ».

**Ce qui change** (`core/io/DwgNativeReader.cpp`) :
1. **Plus de plafond en taille de fichier.** Le garde-fou est un **budget mémoire** : 70 % de la RAM
   (`/proc/meminfo`) comparé au coût estimé `1,8 × taille` (modèle mesuré : 496 Mo → 821 Mo RSS,
   594 Mo → 1 087 Mo). Sur cette machine : 31,2 Go de RAM → budget **21,8 Go**, donc un DWG de
   ~12 Go est admis.
2. `VIKICAD_DWG_MAX_MB` devient un **budget absolu** (même grandeur que le défaut), plus un plafond
   de fichier.
3. **Les bornes internes suivent la machine** : une section décompressée ≤ moitié du budget (plafond
   dur 4 GiB), table d'objets ≤ quart du budget — au lieu des 900 Mo et 4 M entrées figés.
4. **Refus chiffré** : taille du fichier, coût estimé, budget, et la valeur à donner à
   `VIKICAD_DWG_MAX_MB` pour forcer l'ouverture.
5. **Deux politiques séparées** écrites dans `docs/DWG.md` : budget mémoire du lecteur vikiCAD ≠
   budget d'affichage du plugin Obsidian (inchangé).

**Preuves (2026-12-08, binaire debug)**
- `[dwg]` : 27 cas · 26 verts · 1 sauté · 678 assertions · 0 échec, dont le cas neuf « the guard is
  a memory budget, not a file-size ceiling » (5 GiB creux avec budget 16 Go → **pas** de refus
  budget ; 4 GiB creux avec le budget par défaut → **pas** de refus budget).
- Suite complète : 975 cas · 971 verts · 4 sautés · **28 925 assertions** · 0 échec (179,8 s).
- CLI sur `geant.dwg` (DWG creux de 5 GiB) : budget par défaut → plus de refus de taille (l'erreur
  porte sur le conteneur, pas sur le budget) ; `VIKICAD_DWG_MAX_MB=1000` → refus nommé « 5120,0 Mo ;
  coûte 9,0 Go ; budget 1000 Mo ; passez au-dessus de 9216 Mo » ; `vikicad-cli dwg-route` → `native`.
- RAM/budget constatés : `MemTotal 31,2 Go → budget 70 % = 21,8 Go`.

**Ce qui n'est pas prouvé, et pourquoi.** Aucun DWG réel de plus de 1 GiB n'existe sur la machine (le
plus gros du corpus fait 594 Mo) : la preuve porte sur la **politique** (fichiers creux de 4 et
5 GiB admis par le garde-fou, refus chiffré quand le budget est forcé à la baisse) et sur la
non-régression du corpus. Un DWG réel de plusieurs GiB demanderait un DXF de ~15-20 Go pour être
fabriqué ; c'est une carte séparée si Lex veut la preuve en grandeur réelle.



## 2026-12-08 — DWG-C5 : le banc de non-régression du corpus, et la clôture du chantier DWG (carte `t_10e37acc`) ✅

**Mandat.** Dernière carte du chantier (c) : le banc qui empêche la régression (un DWG versionné par
génération lue + les fichiers réellement problématiques du coffre référencés par chemin/taille/sha256,
importés puis décrits), les juges externes, et la clôture — entrée DEVLOG, `REPRISE`, et le paragraphe
« ce qui reste hors de portée » pour que personne ne le découvre en production.

**Livré.**

1. **Le banc** (`tests/dwg/corpus.json`, `tests/dwg/README.md`, `tests/test_dwg_corpus.cpp`). Pour
   chaque fichier : `import` par la route unique, `--save-as`, puis `query --describe` sur le `.vkd`
   **relu**. Sept familles d'assertions — identité (taille + `sha256`), route, compteurs (entités,
   nommés par type, comptes par type, calques), provenance (`container`/`format`), `unknownObjects`,
   bornes mm, `contentDigest` — plus un cas de **parité** (les quatre générations natives du même DXF
   doivent rendre un seul document) et un cas de **refus** (AC1018 refusé par nom, jamais lu à
   moitié). **5,3 s · 397 assertions**, très en dessous du budget de 30 s ; les quatre gros plans
   (75/496/545/594 Mo) sont un cas caché `[.big]`, gardé par `VIKICAD_DWG_BIG=1` (un `--tags` de
   Catch2 sélectionne un cas caché, mesuré).
2. **Le corpus versionné** : six DWG (AC1015, AC1018, AC1021, AC1024, AC1027, AC1032, ~56 Ko) écrits
   par `dxf2dwg --as rNNNN` (LibreDWG 0.15) depuis **le même** DXF écrit à la main — donc le même
   dessin dans six conteneurs. Le coffre de Lex n'est **pas** copié (privé, disque à 97 %) : quatre
   plans réels (1,4/8,5/10/35 Mo) sont référencés par chemin relatif + taille + `sha256`, sautés si
   absents (autre machine) et sautés **en nommant les deux sha** si le fichier a changé.
3. **Le corpus complet rejoué** (`scripts/dwg-corpus-replay.py`, nouveau) : **451/451 fichiers lus
   nativement**, 5 653 089 entités, **0 refus, 0 `ok:true` avec 0 entité**, 4 014 objets nommés avec
   leur population dans 13 fichiers. C'est le critère transverse de §5 (« le silence n'est plus un
   verdict ») tenu sur le corpus entier, pas sur des témoins.
4. **Les juges externes** (`scripts/dwg-c5-judge.sh`, nouveau). Le DXF d'AutoCAD n'existe pas dans le
   coffre : mesuré sur l'arbre entier, **451 DWG, 896 DXF, 0 paire de même racine** (431 partagent un
   préfixe). Le juge est donc LibreDWG 0.15 (`dwg2dxf` → notre lecteur DXF, indépendant du lecteur
   DWG) : les écarts mesurés sur les dix fichiers (3 à 505 par fichier) sont **classés** et consignés
   dans `docs/DWG_NATIF.md` §6.4 — objets nommés vs matérialisés, politique de blocs, unités, bord de
   `HATCH`, `ATTDEF` absent du lecteur DXF.
5. **La clôture** : `docs/DWG_NATIF.md` §6 (banc, rejeu, juges, **§6.5 ce qui reste hors de portée**),
   §5 mis à jour (le rejeu du corpus n'est plus « à faire »), `docs/DWG.md` (le banc dans la chaîne
   livrée), et cette entrée.

**Trois défauts trouvés par le banc, corrigés à la racine** (détaillés en §6.3) :

- `DwgReader::readTU` gardait le NUL terminal que certains écrivains comptent dans la longueur : sur
  un AC1024/AC1027/AC1032 écrit par LibreDWG, **quatre tables de calques et les deux `BLOCK_HEADER`
  disparaissaient en silence** (entités rabattues sur le calque `0`, « 0 named blocks »). Corrigé ;
  c'est ce qui rend les six fixtures comparables.
- Même défaut côté libdxfrw (`get8bitStr`) : le document portait `0` **et** `0\0`, SQLite les compare
  égaux, et `import --save-as` d'un AC1018 mourait en `E_SAVE: UNIQUE constraint failed:
  layers.name`. Patch **0007** (`third_party/libdxfrw/patches/0007-dwg-t-string-nul-terminator.md`).
- Le rapport d'import n'était attaché au document que par `FileOpen` : **`vikicad-cli import --save-as`
  perdait `unknownObjects` au premier enregistrement**. Attaché une seule fois, dans `importDwg`, là
  où il est produit ; les deux appelants ne le recopient plus.

**Mesures (debug, 2026-12-08).** Suite complète **974 cas · 970 verts · 4 sautés · 28 917 assertions
· 0 échec** (avant : 970/966/4/28 520 — les 4 cas et 397 assertions du banc) ;
`[corpus]` **4 verts + 1 sauté, 397 assertions, 5,3 s** ; `ctest` **100 % (981 tests, 0 échec,
199,89 s)** ; `[.big]` avec `VIKICAD_DWG_BIG=1` **21 assertions, 1 cas vert** (`montreal` 1 654 971 + 56, `Natacha` 1 701, `Update 1` 828, `A-15` 334 287,
tous conformes aux chiffres C4). Rejeu du corpus : 451/451 natifs, 5 653 089 entités, 0 échec
(plus lents : `A-15` 28,5 s, `montreal` 21,1 s, `Natacha` 19,8 s, `Update 1` 19,8 s). Juge 0.15 sur
dix fichiers : parité exacte sur AC1018, écarts classés ailleurs (max 505 sur `COMMANDE`).

**Reste ouvert, nommé (§6.5)** : 4 014 objets non décodés (dont 1 409 `DIMENSION_LINEAR`, 1 370
`LEADER`, 724 `HATCH_UNDECODED`), `ATTDEF` multiligne de R2018, AC1018 sans lecteur natif ni fichier
réel, politique de blocs (décision de Lex), `$INSUNITS` non décodé (papineau/COMMANDE déclarent le
pouce), R13/R14 sans lecteur natif, écriture DWG toujours `dxf2dwg r2000`, `montreal` à 21,1 s contre
le seuil de 15 s de §5, et `ATTDEF` non mappé par notre lecteur DXF.

**Livraison.** Branche `bigb/dwg-c5-corpus-bench`, deux commits (`269781c` le banc et les trois
correctifs, `430198b` les juges, le rejeu et la clôture), fusion **`--no-ff` → `main` = `c0a5015`**,
poussée et vérifiée par `git log --oneline -1 origin/main`. `docs/REPRISE.md` mis à jour **localement**
seulement (le fichier est gitignoré dans ce dépôt, comme avant). `/tmp` nettoyé, aucun GUI orphelin.

## 2026-12-08 — DWG-C4 : le lecteur natif entre dans le produit — un seul aiguillage, messages, plafond, banc (carte `t_d9cd5e9e`) ✅

**Mandat.** Palier d'intégration du chantier DWG : faire entrer la lecture native dans le produit et
**retirer la dépendance obligatoire à LibreDWG** — un seul point qui décide `natif | convertisseur`,
des messages qui nomment la version et les compteurs (et refusent un document vide), un plafond qui
refuse au lieu de figer, des temps et une RSS publiés par fichier du corpus.

**Livré.**

1. **L'aiguillage unique** (`core/io/DwgRoute.{h,cpp}`). La table des versions existait en trois
   endroits — la liste de support du lecteur natif, les libellés de génération de `DxfImporter`, et,
   hors de l'arbre, le choix du convertisseur dans le plugin Obsidian. Elle n'existe plus qu'une
   fois : `dwgRoute()` lit les six octets de signature et rend `natif`, `convertisseur` (avec la
   raison mesurée du refus natif, AC1018 nommé) ou `refus` (pas de signature DWG, remède fourni).
   `importDwg` la consulte, `DwgReader::run()` ne tient plus sa propre liste, `dwgFormatLabel`
   délègue, et le CLI expose la décision par un verbe dédié : `vikicad-cli dwg-route FILE.dwg`
   (six octets, aucun import). C'est ce que le plugin appelle désormais (`src/dwgRoute.ts`, dépôt
   `vikicad-obsidian`) au lieu de décider lui-même.
2. **Les messages** (`dxfImportSummary`, une seule copie). La phrase de succès sert le CLI (`open`,
   `import`), la barre de commandes de la GUI et la réponse IPC `open` : « Imported 1 654 971
   entities from `…/Fond de plan montreal.dwg` — AC1027 (2013) read by the native reader in
   15.13 s ». Les champs `dwgVersion`, `reader` et `elapsedMs` sont publiés en JSON par `open` et
   `import`. Un DWG dont **aucun** objet n'est mappé est un **refus** nommant les types (jamais un
   `ok:true` avec 0 entité) ; un dessin réellement vide le dit. Le refus réordonne les remèdes :
   **réexport DXF depuis AutoCAD d'abord** (le `.dxf` voisin est nommé quand il existe — mesuré
   0/896 dans le corpus), un LibreDWG plus récent ensuite.
3. **Le plafond** : le lecteur natif refuse **par nom, avant de lire une page**, tout fichier
   au-delà de 1 GiB (`VIKICAD_DWG_MAX_MB` pour l'ajuster), et le refus est **final**
   (`DwgNativeResult::fatal`) : la chaîne convertisseurs n'est pas retentée (10 Go de plus mesurés
   sur 520 Mo, pas moins). Le temps de lecture est publié dans le rapport (`elapsedMs`).
4. **Le banc** `scripts/dwg-c4-bench.sh` (un fichier à la fois, `/usr/bin/time -f '%e %M'`) et la
   preuve GUI `scripts/dwg-gui-open.sh` (fenêtre réelle sur socket d'instance, `xvfb-run`).

**Mesures (debug, 2026-12-08).** Les trois fichiers du coffre de Lex s'ouvrent **nativement** :

| Fichier | Taille | Entités | Nommées | Import | Mur | RSS | GUI |
|---|---|---|---|---|---|---|---|
| `Fond de plan montreal.dwg` | 72,0 Mo | 1 654 971 | 56 | 15,13 s | 25,37 s | 452 Mo | **19 s** |
| `Fond de plan montreal Natacha.dwg` | 496,3 Mo | 1 701 | 0 | 20,36 s | 20,43 s | 821 Mo | **41 s** |
| `… Natacha - Update 1.dwg` | 545,4 Mo | 828 | 0 | 19,67 s | 19,74 s | 887 Mo | **33 s** |

Contrôles de non-régression : `A-15 et A-20.dwg` (593,6 Mo) **334 287 entités, 0 nommée**, 25,31 s /
1 087 Mo (référence 0.15) ; `papineau` 68 671 ; `info_index` 1 792 ; `TEMPLATE COMPLET YVES` 15 295 +
887 ; `COMMANDE DE PANNEAUX` 2 586 + 78 (avant C4 : **0 entité, `ok:true`**). Le seuil de temps de
§5 pour `montreal` (≤ 15 s) n'est pas tenu — 25,4 s — et reste nommé comme le seul critère ouvert.

**Suite** : 970 cas · 966 verts · 4 sautés · **28 520 assertions** · 0 échec — `ctest` **977/977,
0 échec** (4 sautés : kits absents) (5 cas neufs : la décision d'aiguillage par signature, le résumé
qui ne tait pas un dessin vide, le plafond refusé par nom, la publication version/lecteur/temps, et
le message de refus avec `.dxf` voisin).

## 2026-12-08 — DWG-C3 : conteneur R2007 (pages Reed-Solomon), handles 64 bits, rapport d'objets inconnus (carte `t_c3acd69a`) ✅

**Mandat.** Palier P3 de `docs/DWG_NATIF.md` : lire nativement R2007 (AC1021-AC1023), dont le
conteneur en **pages Reed-Solomon** que la note C0 avait identifié sans fichier client ; couvrir les
objets à taille variable de R2010+ (handles 64 bits, flux de chaînes) ; **sauter proprement** tout
objet inconnu et le **compter dans un rapport `unknownObjects` publié par `query --describe`**.

**La mesure a de nouveau corrigé le corps de carte, mais autrement qu'en P2.** Le corpus du coffre
n'a **aucun** AC1021 (435 AC1027, 16 AC1032, §2.1) : le jeu d'acceptation de P3 est donc **dérivé**,
comme la note C0 l'avait pronostiqué — quatre plans réels réécrits en R2007 par
`dwgrewrite --as r2007` (LibreDWG 0.15) puis relus par le lecteur natif, plus un petit témoin dans
l'arbre (`tests/golden/dwg/native-r2007.dwg`, le DXF de `native-eed` écrit en AC1021). Le contrôle
n'est pas un compte absolu mais la **parité type par type avec le même plan lu dans son propre
conteneur** : même dessin, deux conteneurs, donc une différence serait la faute du conteneur.

**Livré.**

1. **Le conteneur R2007** (`core/io/DwgNativeReader.cpp`) : en-tête de fichier à `0x80` en trois
   mots de code (255,239) — 32 octets de cadrage, puis l'en-tête de 272 octets (34 `int64`)
   décompressé ; **page map** et **section map** lues comme pages système (255,239) ; puis chaque
   section nommée page par page (255,251), dé-interlacée, **corrigée par la parité** et décompressée
   dans un tampon de la taille déclarée. Le décodeur de Reed-Solomon est écrit dans l'arbre
   (syndromes, Berlekamp-Massey, Chien, Forney, GF(2^8), polynômes `0x169`/`0x11d`), et les
   réparations sont **publiées** (« N bytes repaired by the Reed-Solomon parity »), jamais
   silencieuses.
2. **Le compresseur R2007** (`R2007Inflate`) : même famille LZ77 que R2004, sauf deux points
   mesurés — un flux peut **s'ouvrir sur une référence arrière** (`0x20..0x2f`) et les **runs
   littéraux sont stockés permutés** (spec 5.0 p.30 : inversions de 2 et 3 octets, échange des
   demi-blocs de 16).
3. **L'en-tête d'objet R2007** : `MS size`, type `BS` (pas de `BOT`), puis `bitsize` (RL) en tête de
   la partie données, handle propre, EED (**avance en octets en gardant le décalage sous-octet**,
   `dwg_decode_eed`), flux de chaînes UTF-16 en queue (`[données][RS longueur][B has_strings]`), pas
   de `handlestream_size` (le flux de handles va de `bitsize` à la taille de l'objet). Les champs
   versionnés suivent : taille d'aperçu en `RL` (et non `BLL`), pas de bits de styles visuels,
   `LWPOLYLINE`/`VERTEX_2D` sans ids de sommets, `SPLINE` sans les deux champs de 2013.
4. **La section `CLASSES` de R2007** : pas de `handle size`, `bitsize` en tête, cinq `BL` en fin
   d'enregistrement, flux de chaînes à `bitsize + 159` (2010+ : `+191`).
5. **Les enregistrements de table, corrigés pour toute la famille sectionnée.** Le préfixe commun
   d'objet (`num_reactors`, `is_xdic_missing`, `has_ds_data` + owner/xdic/reactors dans le flux de
   handles) manquait, et `BLOCK_HEADER` lisait `is_xref_ref`/`is_xref_dep` comme deux bits qui
   n'existent plus depuis R2004 : chaque nom de bloc et chaque point de base étaient lus quatre bits
   à côté. Rétabli d'après `spec.h` (`COMMON_TABLE_FLAGS`) et `dwg.spec` : **les blocs se nomment,
   les `INSERT` se résolvent, l'espace papier se classe**. Effet mesuré : `INSERT_WITHOUT_BLOCK`
   **10 → 0** sur `A-30` (AC1032), **237 → 0** sur `Natacha` (496 Mo), **1 181 → 0** sur `A-15`
   (622 Mo) ; l'en-tête d'espace objet est retrouvé (`31`) et l'espace papier recompté (508 / 578).
6. **Le rapport `unknownObjects`, de bout en bout.** `DwgNativeResult::report` (conteneur, taille de
   la carte d'objets, objets placés par type, objets laissés de côté **avec leur population**)
   → `DxfImportResult::importReport` → `Document::setImportReport` → clé `import_report` du `.vkd`
   → `queryjson::describeJson` publie **`unknownObjects`** (et `import`, le rapport entier) → la
   commande `DESCRIBE` imprime la même liste en une ligne. Le compte est **exact** : placés + nommés
   + possédés par un bloc + sans géométrie + enregistrements de table + fusionnés = **taille de la
   carte d'objets**, vérifié à 0 près sur `YVES` (41 892), `A-30` (28 854), le banc R2007 (11 449)
   et `papineau` (121 180) — c'est l'assertion que porte la suite.

**Preuves (sorties brutes, binaire debug, `scripts/dwg-r2007-bench.sh`).** Le banc dérive chaque
AC1021 d'un plan réel, lit le fichier **et** sa source, et compare les deux rapports :

| Plan (source) | Taille | AC1021 : entités | nommées | temps | RSS | parité vs source |
|---|---|---|---|---|---|---|
| `31H05-010-3436_2017-2019.dwg` (AC1027) | 2,1 Mo | **9 882** | **0** | 0,39 s | 66 Mo | **IDENTICAL** |
| `papineau -marie-anne.dwg` (AC1027) | 8,5 Mo | **68 671** | **0** | 1,42 s | 79 Mo | **IDENTICAL** |
| `TEMPLATE COMPLET YVES REV.6.dwg` (AC1027) | 10,5 Mo | **15 297** | 900 | 0,60 s | 70 Mo | **IDENTICAL** |
| `COMMANDE DE PANNEAUX.dwg` (AC1027) | 34,6 Mo | **2 586** | 94 | 1,45 s | 102 Mo | **IDENTICAL** |

La référence du banc 31H05 est le DXF de `dwg2dxf` 0.15 : `LWPOLYLINE` 5 817, `LINE` 2 801, `MTEXT`
895, `CIRCLE` 331, `INSERT` 32, `POINT` 6 = **9 882** ; le lecteur natif rend les **mêmes comptes,
type par type**, et libdxfrw en perdait 1 141 sans le dire (le défaut de fond de la note C0).
La réparation par parité est **prouvée par construction** dans la suite : un octet retourné dans une
page de données (offset `0x1400`) rend les **mêmes 2 entités** et le lecteur annonce
« 1 bytes repaired by the Reed-Solomon parity ». Non-régression R2004/R2000 après la correction des
tables : `A-15 et A-20.dwg` **334 287 entités, 0 nommée** (référence 0.15 : 334 287) en 29,3 s /
1 113 Mo ; `Natacha` 496 Mo : **1 701, 0 nommée**, 19,9 s / 841 Mo ; `papineau` **68 671**,
`info_index` **1 792**, `montreal` **1 654 971 + 56 `POLYLINE_3D`** inchangés. Build
`cmake --build build/debug -j12` rc=0 ; suite **966 cas · 962 verts · 4 sautés · 28 450
assertions · 0 échec** (4 cas neufs : lecture AC1021, réparation par parité, refus nommé d'un
fichier tronqué, aller-retour du rapport; 2 cas dont le contrat a changé — A-30 5 728 → **5 738**
et `YVES` 14 881 → **15 295** — tous deux vers le haut, avec la nouvelle assertion de comptabilité).

**Pièges mesurés, tous payés une fois.**
- **Les littéraux R2007 sont permutés, et l'erreur est crédible.** Sans la permutation, l'en-tête de
  fichier sort avec ses octets échangés deux à deux : `pages_map_size_comp` = 6944656592455356417 au
  lieu de 336 — des valeurs plausibles (grands entiers) mais fausses. Le juge qui a tranché est un
  petit programme liant `rs_decode_data_block` + `decompress_r2007` de LibreDWG et comparant une page
  entière octet par octet (`/tmp`, hors dépôt) : 29 391 octets d'écart au premier essai.
- **`while (length >= 32) { copy16(); copy16(); src += 32; }` avec `src` capturé par valeur** : la
  queue du run littéral se recopiait depuis le début, donc 32 octets répétés à l'identique — une page
  qui se décompresse « sans erreur » et un plan qui perd 80 % de ses entités. La capture doit être
  par référence.
- **Une note construite à l'ouverture du conteneur ment sur la parité** : les pages ne passent au
  décodeur RS que dans `readSection`, donc le compte « 0 bytes repaired » était vrai *au moment* de
  l'écrire et faux pour le fichier. Le verdict est maintenant produit après la lecture des sections.
- **Le préfixe commun d'objet n'est pas optionnel** : sans `num_reactors`/`is_xdic_missing`/
  `has_ds_data`, un `BLOCK_HEADER` se décode « à peu près » — nom plausible, point de base faux — et
  c'est exactement pour ça que 63 blocs d'un plan réel restaient anonymes pendant que la lecture
  semblait saine. Une heuristique qui réussit sur un champ ne vaut pas une disposition lue.
- **Le flux de chaînes commence où finissent les données** (`bitsize - 1 - gap - data_size`) : borner
  la fenêtre de données à `handleStart` laisse le décodeur lire dans les chaînes et « ne referme
  pas » sur le flux de handles ; borner à `s.pos()` est ce qui rend la fermeture exacte.
- **La carte d'objets R2007 est celle de R2004** (« same code as read_2004_section_handles ») : les
  deltas UMC/MC repartent de zéro à chaque page, et les handles 64 bits étaient déjà lus par `umc()`
  — rien à ajouter, et c'est la mesure qui l'a confirmé (11 449 objets sur le banc, 315 916 sur
  `COMMANDE`).

**Ce qui reste nommé.** `HATCH` sur le chemin sectionné (19 sur `A-30`, 83 sur `YVES` :
`HATCH_UNDECODED` — le bloc gradient est lu, le reste de l'enregistrement 2013+ ne referme pas) ;
`DIMENSION`, `LEADER`, `SOLID`, `REGION`, `VIEWPORT`, `OLE2FRAME` : types nommés et comptés.
`AC1018` (R2004) reste **refusé par nom** : même conteneur, ni l'en-tête d'objet R2007 ni celui de
2010, et toujours aucun fichier de test. Le corpus complet (451 fichiers) reste à rejouer fichier par
fichier dans une carte de clôture ; les deux options de la politique de blocs (instancier / exposer
à la demande) restent à Lex.

## 2026-12-07 — DWG-C2 : le conteneur R2004 se lit dans l'arbre, les 520 Mo compris (carte `t_1f178994`) ✅

**Mandat.** Palier P2 de `docs/DWG_NATIF.md` : lire nativement les DWG R2010-R2018 du corpus
(`Fond de plan montreal.dwg` 75,5 Mo, `Natacha` 496 Mo, `Natacha - Update 1` 545 Mo), sans convertir,
sans charger le fichier en RAM, et sans jamais perdre d'objet en silence.

**La mesure a corrigé la prémisse du corps de carte.** Le corps annonçait « R2004 (AC1018) : Section
Page Map, sections compressées ». Exact — et ce **sont** les fichiers du corpus : LibreDWG route
`SINCE (R_2010b)` vers `decode_R2004` (`src/decode.c:275-282`), et l'en-tête à `0x80` de `montreal`
déchiffre en `AcFssFcAJMB` suivi d'une Section Page Map `0x41630e3b`. Le conteneur **Reed-Solomon**
(AC1021-AC1023) décrit au palier P3 n'apparaît dans aucun fichier client. C'est la note C0 qui avait
raison sur le fond (« P3 : aucun fichier client ») mais elle plaçait le corpus entier en P3 ; il est
en P2. Ce que la carte ne peut pas couvrir : **AC1018 (R2004)** — même conteneur, en-tête d'objet
différent (pas de `handlestream_size`, pas de type `BOT`, chaînes en codepage) — n'a **aucun fichier
de test** ; il est donc **refusé par nom**, comme la note l'exige, et non lu au hasard.

**Livré.**

1. `core/io/DwgNativeReader.cpp` — le conteneur sectionné : en-tête `0x80` déchiffré (XOR du flux
   `rand()` MSVC), **Section Page Map** et **Section Info** décompressées et leur checksum Adler-32
   vérifié, puis chaque page **lue depuis le fichier** et décompressée dans le tampon de la section.
   Le fichier compressé n'est jamais tenu en mémoire ; le **CRC Adler-32 de chaque page de données**
   est vérifié (mesuré : `data_crc` = Adler-32 du payload compressé, vérifié sur les 15 sections de
   `montreal`) — un désaccord est un refus nommé, pas un demi-décodage.
2. Les objets : carte `AcDb:Handles` avec **deltas UMC/MC relatifs à chaque page** (et la règle de
   resynchronisation d'un octet de LibreDWG), en-tête 2010+ (`MS size`, `UMC handlestream_size`,
   type `BOT`), **flux de chaînes UTF-16 séparé** en queue d'objet (`[données][RS longueur][B
   has_strings]`, formule `obj_string_stream`), données communes d'entité R2013 (couleur **ENC**,
   matériau, ombre, styles visuels, `has_ds_data`) et les deltas de types : `LWPOLYLINE` (vertex ids
   2010b), `VERTEX_2D` (id), `POLYLINE_2D/3D` (`num_owned`), `INSERT` (`num_owned` + attributs),
   `MTEXT` (hauteur de rectangle 2007, fond 2004, bloc annotatif **2018**), et **`SPLINE`** (nœuds +
   points de contrôle : `SplineEntity` existait déjà dans le modèle, aucun code d'approximation).
3. **Politique de blocs de P2, appliquée et publiée** : une entité possédée par un `BLOCK_HEADER`
   est **comptée par type et non instanciée** (8 392 753 objets sur `Natacha`, 8 733 445 sur
   `A-15`), l'espace objet **et l'espace papier** sont placés (le chemin DXF montre les deux). Les
   deux options chiffrées (instancier, ou exposer les blocs à la demande) restaient à Lex —
   **arbitrage le 2026-12-12 (option B)**, voir l'entrée DWG-RENDER-YVES ci-dessus.
4. Le **détail du lecteur remonte enfin à l'utilisateur** : `FileOpen.cpp` et `cli/main.cpp`
   publiaient les compteurs et jetaient la diagnose. Chaque import dit maintenant le conteneur lu, le
   nombre d'objets de la carte, les types nommés **avec leur population**, et le compte de blocs
   laissés non instanciés. `VIKICAD_DWG_TRACE=1` imprime le refus du lecteur avant que la chaîne de
   secours ne réponde.
5. `scripts/dwg-r2004-bench.sh` — le banc rejouable : temps, RSS, compteurs, types nommés et les
   lignes de détail, fichier par fichier ; `--parity` construit la référence par `dwg2dxf` + lecteur
   DXF et diffe les deux documents avec l'instrument de C1.

**Preuves (sorties brutes, binaire debug, un fichier à la fois).** `Fond de plan montreal.dwg`
(75,5 Mo, AC1027) : **1 654 971 entités, 56 `POLYLINE_3D` nommées, 57 calques, 25,2 s / 464 Mo**
(la note P2 visait ≤ 15 s et ≤ 1,8 Go : le RSS tient, le temps dépasse — la chaîne 0.15 met 10,3 s
mais rend un DXF de 421 Mo qu'aucune fenêtre n'affiche). `Fond de plan montreal Natacha.dwg`
(496 Mo, AC1032) : **1 464 entités + 237 nommées, 65 calques, 19,7 s / 841 Mo**, sans gel.
`… Natacha - Update 1.dwg` (545 Mo) : **819 + 9, 130 calques, 19,9 s / 908 Mo**. `A-15 et A-20.dwg`
(622 Mo) : **333 106 + 1 181, 130 calques, 29,3 s / 1 113 Mo** — la référence 0.15 en compte
334 287, l'écart est **exactement** les 1 181 nommés. `COMMANDE DE PANNEAUX.dwg` (36,3 Mo) : **2 405
+ 259**, 312 102 objets de blocs comptés — le fichier qui rendait « 0 entité, `ok:true` » rend
maintenant son contenu. `TEMPLATE COMPLET YVES REV.6.dwg` (10,5 Mo), qui tuait les deux chaînes
(**11 Go de RSS, tué à 91 s**) : **14 881 entités, 0,4 s / 71 Mo**. Non-régression : `papineau
-marie-anne.dwg` **68 671** et `info_index_carto_1000-1.dwg` **1 792**, identiques à avant. Parité
type par type sur `A-30 ET RTE 116.dwg` (AC1032) contre le DXF de `dwg2dxf` 0.15 : **exacte** pour
les 7 types mappés (`LINE` 2 972, `LWPOLYLINE` 1 571, `ARC` 30, `CIRCLE` 2, `SPLINE` 323, `TEXT`
113, `MTEXT` 29). Build `cmake --build build/debug -j12` rc=0 ; suite **962 cas · 958 verts ·
4 sautés · 28 391 assertions · 0 échec** (1 cas neuf, 2 cas dont le contrat a changé), mesurée sur
`main` après fusion de `bigb/dwg-natif-c1b` (C1b, carte `t_5b790a79`) — les comptes R2004 sont
identiques avant et après cette fusion (A-30 5 728, `YVES` 14 881, `montreal` 1 654 971).

**Pièges mesurés, tous payés une fois.**
- **La borne du décompresseur n'est pas la taille de section** : une page de 1 055 o produit
  29 696 o et la section `CLASSES` n'en garde que 1 232 ; borner à 1 817 faisait échouer la
  décompression sur un fichier sain. C'est `num_pages × max_decomp_size` (LibreDWG), pas `size`.
- **Les deltas de la carte d'objets repartent de zéro à chaque page** : accumuler sur tout le flux
  donne des adresses jusqu'à 93 Go (mesuré) et 1 objet sur 10 décodable.
- **Le payload d'EED garde son décalage sous-octet** : aligner au byte suivant (ce que fait le
  lecteur R2000, validé en P1) décalait tous les champs d'après — **3 838 objets d'un plan réel en
  `*_UNDECODED`**, ramenés à 1 416 par le seul changement.
- **`color.flag & 0x40` et `& 0x80` sont exclusifs** : lire le RGB *et* le handle de couleur
  ajoutait un long et décalait tout ce qui suit (129 `VERTEX_2D` perdus, mesuré).
- **`SPLINE` écrit encore `scenario` en 2013**, *avant* `splineflags`/`knotparam` : l'oublier coûtait
  684 splines sur un plan (scenario 1, knotparam 15, degree 3, 10 nœuds, 6 points de contrôle).
- **`MTEXT` 2018 ajoute un bloc annotatif** (`is_not_annotative`, `class_version`, appid, colonnes) :
  sans lui, 29 `MTEXT` perdus sur un AC1032.

**Ce qui reste nommé, et qui ne l'est plus en silence.** `HATCH` (carte `t_5b790a79`), `DIMENSION`,
`LEADER`, `SOLID`, `REGION`, `VIEWPORT`, `OLE2FRAME` : types nommés et comptés. Sur `YVES`,
159 `ATTRIB` et 41 `VERTEX_2D` ne referment pas (population mesurée, `*_UNDECODED`) ; sur les gros
plans, 237 / 9 / 1 181 `INSERT` nomment un bloc absent de la carte (`INSERT_WITHOUT_BLOCK`) — leurs
entités d'espace objet sont toutes comptées, placées ou nommées. `AC1018`/`AC1021` : refus par nom.
Le corpus complet (451 fichiers) reste à rejouer fichier par fichier dans une carte de clôture.
## 2026-12-07 — DWG-C1b : HATCH et ATTDEF rentrent sur les bandes de 10,7 et 28,1 Mo (carte `t_5b790a79`) ✅

**Mandat.** Le seul point où C1 ne tenait pas sa promesse fonctionnelle : sur les bandes 03 (10,7 Mo) et 04 (28,1 Mo) du banc C0, `HATCH` et `ATTDEF` sortaient en `HATCH_UNDECODED`/`ATTDEF_UNDECODED` (143/1 130, 0/662, 138/1 207, 0/602) alors que la même bande décodait d'autres objets des mêmes types. Preuve attendue : ≥ 1 100 `HATCH` et ≥ 600 `ATTDEF` décodés, aucun `*_UNDECODED`, bandes 01/02 inchangées.

**Ce que la mesure a corrigé dans la piste de la carte.** La carte supposait le `bitsize` mal lu (donc le début de données faux). Faux, et démontré : sur les 28 855 objets de la bande 03, le `size`, le `type` et le `bitsize` lus par notre lecteur sont **identiques objet par objet** à ceux du JSON de LibreDWG 0.15 (0 écart) — le `bitsize` n'a jamais été en cause. Le `-v4` de LibreDWG (positions de champs) donne pour l'objet 13073 `bitsize=106296`, `common_size=432` : les données d'entité commencent à `bitsize_pos + 432`, soit 344 bits d'`EED` + données communes. Deux défauts de notre côté, tous les deux dans le préfixe :

1. **`skipEed` ne sautait qu'un bloc** et **alignait le payload sur l'octet**. L'EED d'un objet est une *liste* de blocs `[BS taille][H appid][taille*8 bits]` terminée par un `BS 0`, et le payload est un **courant de bits**, pas d'octets : sur l'objet 13073 les trois blocs (3, 3 et 25 octets) mesurent 344 bits exactement (10+24+24) + (10+24+24) + (10+16+200) + 2, sans un seul bit de remplissage. Notre saut s'arrêtait au premier bloc, 314 bits trop tôt : le début de données tombait dans l'EED et le flux de handles ne recevait plus que 6 bits.
2. **`decodeAttrib` sautait le `default_value` de l'ATTDEF** (`FIELD_T`, juste avant `generation`). Chaque champ suivant était décalé : l'ATTDEF ne pouvait pas refermer sur son flux de handles, d'où 0/662 alors que les `ATTRIB` (qui ont leur valeur au même endroit) passaient.

**Livré.** `core/io/DwgNativeReader.cpp` — `skipEed` boucle sur la liste (64 blocs au plus), saute `taille*8` bits sans alignement, refuse un payload qui sortirait de l'objet (`d.fail()`, jamais de dépassement) et consomme le `BS 0` terminal ; `decodeAttrib` lit le texte pour `ATTRIB` **et** `ATTDEF`, et le `default_value` est porté dans l'`AttDefEntity` (le champ existait, il était vide) ; `entityPrologue` met `eedEnd` en tête des candidats d'alignement (l'exact d'abord, la fenêtre ±6 bits restant en filet). Fixture neuve `tests/golden/dwg/native-eed.dwg` (5 410 o, AC1015) + son source `native-eed.dxf`, produits par `dxf2dwg` 0.15 depuis un DXF ezdxf : une `HATCH` à `EED` **à deux blocs** (3 et 12 octets) avec contour lignes+arc et motif `ANSI31` échelle 25, un `ATTDEF` avec valeur par défaut `A-01` et prompt. Cas `[dwg][native]` neuf : 26 assertions (comptes, calques `HACHURE`/`CART`, motif, échelle, anneau > 10 points, tag, valeur par défaut, hauteur, position).

**Preuves (sorties brutes, binaire debug de la branche).** `vikicad-cli import` sur les bandes du banc C0, avant → après : **01 1,1 Mo** 4 043 entités / 0 sauté / 25 `HATCH` → **identique** (0,37 s, 64,4 Mo RSS) ; **02 2,3 Mo** 11 429 / 0 / 25 → **identique** (0,70 s, 67,8 Mo) ; **03 10,7 Mo** 23 441 entités / 2 588 sautés / 143 `HATCH` / 0 `ATTDEF` → **25 090 / 939 / 1 130 `HATCH` / 662 `ATTDEF`** (1,69 s, 87,1 Mo), `skippedTypes` sans aucun `*_UNDECODED` ; **04 28,1 Mo** 255 138 / 3 451 / 138 / 0 → **256 809 / 1 780 / 1 207 `HATCH` / 602 `ATTDEF`** (7,36 s, 145,7 Mo). Sur la fixture : code C1 → `imported 0, skipped 2, [HATCH_UNDECODED, ATTDEF_UNDECODED]` ; code de cette entrée → `imported 2, skipped 0, {ATTDEF:1, HATCH:1}`, motif et échelle relus (`ANSI31`, 25), anneau de 21 points (l'arc est parcouru), `REPERE`/`A-01`. Build `cmake --build build/debug -j12` rc=0 ; suite **961 cas · 957 verts · 4 sautés · 28 370 assertions · 0 échec** (+1 cas, +26 assertions).

**Ce qui n'est pas résolu, et qui est nommé.** Les 939 et 1 780 sautés qui restent sur 03 et 04 sont les types hors P1, tous nommés (`SPLINE`, `WIPEOUT`, `IMAGE`, `SOLID`, `REGION`, `OLE2FRAME`, `VIEWPORT`, `DIMENSION_ALIGNED`, `EXTRUDEDSURFACE`) : la carte ne les demandait pas et C1 les avait déjà listés. Le désaccord de comptes avec la chaîne DXF (830 `SPLINE` + 9 `DIMENSION` chez elle) reste celui de C1, inchangé. `$INSUNITS` n'est toujours pas décodé. Les bandes 618/674 Mo restent refusées en mémoire (streaming = P2, carte `t_1f178994`).

---

## 2026-12-07 — DWG-C1 : un DWG R2000 se lit dans l'arbre, sans convertisseur (carte `t_db0b02ca`) ✅

**Mandat.** Palier P1 de `docs/DWG_NATIF.md` : décoder soi-même l'AC1015 (le format que `exportDwg` écrit) plutôt que d'appeler LibreDWG, et prouver la parité avec la chaîne DXF sur le banc C0 — sans supprimer le secours existant, sans jamais perdre d'entité en silence.

**Livré.**

1. `core/io/DwgNativeReader.{h,cpp}` (2 161 lignes) — lecteur complet dans l'arbre : signature + en-tête, `CLASSES`, sections 0-5, **carte d'objets** (pages `RS_BE`, deltas UMC/MC, CRC), puis les objets bit-packés. Décodeurs d'entités `LINE`, `POINT`, `CIRCLE`, `ARC`, `ELLIPSE`, `LWPOLYLINE`, `POLYLINE_2D`(+`VERTEX_2D`/`SEQEND`), `TEXT`, `MTEXT`, `INSERT`, `ATTRIB`, `ATTDEF`, `HATCH` (contours), `XLINE`/`RAY` ; tables `LAYER`, `BLOCK_HEADER`, `STYLE`, `LTYPE` ; `EED` sauté ; **handles relatifs (codes 6-13) résolus** en absolus — c'est ce qui fait rentrer le contenu des blocs dans leur définition au lieu du modèle.
2. `core/io/DxfImporter.{h,cpp}` — `importDwg` devient **natif d'abord** (`dwgNativeHandles`), puis libdxfrw, puis `dwg2dxf` : un échec natif n'est jamais fatal, sa diagnose est conservée dans `detail`. `DxfImportResult` porte `typeCounts` ; `cli/main.cpp` publie `typeCounts` dans le JSON d'import pour juger palier par palier.
3. Politique de silence, tenue par construction : tout type non mappé est **nommé et compté** (`skippedTypes`/`skippedCounts`), et un objet dont le décodage ne referme pas sur le flux de handles sort en `TYPE_UNDECODED`, jamais en perte muette. Au-delà de **128 Mo** le lecteur **refuse par un message nommé** au lieu d'allouer (618,5 Mo coûtait 8,2 Go de RSS) : la lecture en flux est P2.
4. `tests/test_dwg_native.cpp` + `tests/golden/dwg/native-mini.dwg` (1 204 o, AC1015, 8 entités sur 3 calques, produit par `dxf2dwg`) : 4 cas — décodage réel, dispatch natif, refus nommé d'un AC1027, fichier tronqué borné. **44 assertions.**

**Preuves (sorties brutes).** Banc C0 rejoué (`dwgrewrite --as r2000` de plans réels, binaire livré) : **01 1,1 Mo — 0,20 s / 63,0 Mo RSS / 4 043 entités / 0 sauté / 26 calques** ; **02 2,3 Mo — 0,43 s / 65,8 Mo / 11 429 / 0 / 45** ; 03 10,7 Mo — 1,43 s / 69,8 Mo / 23 441 / 2 588 nommés / 79 ; 04 28,1 Mo — 7,29 s / 124,8 Mo / 255 138 / 3 451 / 114 ; 05 98,8 Mo — 28,52 s / 450,0 Mo / 1 666 852 / 352 (`POLYLINE_3D`, `VERTEX_3D`) / 57 ; 06 618,5 Mo et 07 674,3 Mo — **refus natif nommé** (>128 Mo). **Parité avec la chaîne DXF** (`dwg2dxf` 0.15 + lecteur DXF, même machine) : bandes 01 et 02 **exactes** — 3 005/3 005 et 10 362/10 362 entités en espace objet, 26/26 et 45/45 calques avec les mêmes comptes par type, 8/8 et 19/19 blocs, bornes identiques à la dernière décimale, unités mm ; bandes 03 et 04 — 5 217/5 760 et 14 948/15 324 entités objet, **79/79 et 114/114 calques, 469/469 et 485/485 blocs** (l'écart vient des types que chaque chaîne compte : 830 `SPLINE` et 9 `DIMENSION` chez l'une, 1 083 `SOLID` étendus en entités chez l'autre). **Aller-retour** `01-1Mo.vkd → exportDwg → import` : 3 005 entités, 26 calques, 8 blocs, bornes `[288075.4243542452, 5035094.21217569, 289264.4243542452, 5035935.21217569]` **identiques au dernier chiffre**, `cartouche` 721 et `AnonymousCell` 220 préservés. **GUI** (binaire debug, socket privé, `xvfb-run` + `xcb`) : `connect open 01-1Mo.dwg` → « Imported 4043 entities from /tmp/dwg-c1-bench/01-1Mo.dwg », statut « 3005 entities — 0 selected », capture `/tmp/dwg-gui-proof/plan-01.png` ; le témoin versionné donne 8 entités. Build `cmake --build build/debug -j12` rc=0 ; suite **960 cas · 956 verts · 4 sautés · 28 344 assertions · 0 échec** (4 cas neufs).

**Ce qui n'est pas résolu, et qui est nommé.** (a) `HATCH` et `ATTDEF` échouent en masse sur les bandes 10,7 et 28,1 Mo (987/1 130 et 662/662) alors que 143 `HATCH` et 0 `ATTDEF` passent sur la même bande : aucun des 7 alignements candidats ne referme, et le `bitsize` mesuré ne laisse parfois que 6 bits de flux de handles — piste à instruire : la longueur d'`EED` de ces enregistrements sort de la fenêtre de sonde (carte fille `t_5b790a79`, DWG-C1b). (b) Les bandes 618/674 Mo ne sont pas lisibles en mémoire : refus nommé, streaming = P2. (c) `$INSUNITS` n'est pas décodé (millimètres par défaut, comme le chemin DXF). (d) À l'export, `MTEXT` revient en `TEXT` (662 = 204 + 458, comptes préservés) et 73 `LINE` de blocs disparaissent : c'est la chaîne d'écriture, pas le lecteur — même résultat en passant par le DXF.

**Instruments repliés dans le dépôt** (annexe A.2 de `docs/DWG_NATIF.md` le demandait pour C1). `scripts/dwg-native-bench.sh` fabrique les bandes depuis l'index du corpus (`docs/dwg-corpus-2026-12-07.csv`, un plan réel par classe de taille, `dwgrewrite --as r2000`), mesure temps et RSS, publie les types nommés et, avec `--parity`, reconstruit la référence par la chaîne DXF puis diffe les deux documents. `scripts/dwg-native-parity.py` fait le diff champ par champ (entités en espace objet, calques avec leurs comptes par type, blocs, bornes, unités) et sort en code 1 dès la première divergence. Rejoué sur deux plans **différents** de ceux du banc manuel (choisis automatiquement par l'index) : `01-1Mo` 3 927/3 927 entités, 30/30 calques, 11/11 blocs et `02-2Mo` 15 157/15 157, 32/32, 85/85 — **parité exacte** dans les deux cas. La preuve GUI a son harnais : `scripts/gui-dwg-native-proof.sh` (socket privé, `xvfb-run` + `xcb`, ouverture par IPC, compteur d'entités lu dans la fenêtre, capture `ffmpeg`) — rejoué sur `01-1Mo.dwg` : `entities=3005`, capture `/tmp/dwg-gui-proof/01-1Mo.png`.

---

## 2026-12-07 — Un DWG illisible est refusé en 2,6 s au lieu de figer vikiCAD (carte `t_e1b70394`) ✅

**Mandat.** Signalement de Lex : ouvrir « Fond de plan montreal.dwg » ne l'affiche jamais et gèle Obsidian, « même chose dans vikiCAD ». Deux chaînes à séparer : le plugin Obsidian (dépôt `vikicad-obsidian`, livré le même jour) et vikiCAD.

**Le gel, mesuré côté vikiCAD.** `TEMPLATE COMPLET YVES REV.6.dwg` (10,5 Mo, AC1027) sur le binaire d'`origin/main` : **100 % de CPU, RSS plat à 68 528 kB, aucun retour en 120 s** (timeout), et le même processus sous `ulimit -v 6 Go` ne meurt pas — ce n'est pas une allocation, c'est une boucle de lecture dans libdxfrw. C'est exactement ce que Lex appelait « ça gèle sans message ».

**Livré.**

1. `third_party/libdxfrw/src/intern/drw_reserve.h` — `plausibleCount()` : un compte lu dans un flux abîmé ne peut pas dépasser les **bits restants** du tampon de l'enregistrement. Appliqué aux comptes de `LWPolyline` (sommets, bulges, largeurs), de `HATCH` (boucles, segments, splines, points de départ, objets de frontière) et de `SPLINE` (nœuds, points de contrôle, points d'ajustement). Même fichier : **2,6 s** et refus nommé. La borne est UN BIT par élément, délibérément la plus faible vraie : une première version supposait 8 octets par sommet et **refusait un plan sain** (`papineau -marie-anne.dwg`, 68 671 entités) parce que DWG 2010+ écrit les coordonnées en bits compactés. Un garde-fou qui ferme un gel en refusant un bon dessin n'est pas un correctif.
2. `core/io/DxfImporter.{h,cpp}` — une seule phrase actionnable pour tout DWG illisible, dans tous les canaux (CLI `import`/`open`, File ▸ Open) : génération lue dans la signature (`AC1027 (2013)`), convertisseur nommé avec sa version (`LibreDWG 0.13.3`), cause tirée du journal (première ligne `ERROR:`, sinon `Warning:`), et **remèdes dans l'ordre décidé le 2026-12-07** : un LibreDWG plus récent d'abord, un réexport DXF ensuite. Le journal brut ne devient jamais la phrase : il va dans `error.detail` (digest : 12 premières lignes `ERROR:` + fin du journal, 4 000 o de budget) et, côté GUI, sur le journal du processus (`qWarning`), la barre de commandes ne gardant qu'une ligne.
3. **Pas de test « marqueur EOF final ».** Une version intermédiaire refusait les DXF de dwg2dxf sans `0/EOF` ; mesuré faux : `papineau` (sain, 1 059 978 o) finit sur `0/ENDSEC` alors que le MÊME convertisseur écrit `0/EOF` sur `info_index_carto_1000-1.dwg`. C'est le lecteur qui doit consommer le DXF qui juge, pas un motif d'octets — le refus est donc celui d'`importDxf`, et `dwg2dxf` garde son rôle de convertisseur.

**Preuves (sorties brutes).** Table mesurée sur les cinq DWG réels du dossier (`origin/main` → après) : `A-30 ET RTE 116` ok 5 760 entités 2,7 s → idem ; `papineau -marie-anne` ok 68 671 2,3 s → idem ; `info_index_carto_1000-1` ok 1 792 0,5 s → idem ; `TEMPLATE COMPLET YVES REV.6` **gel > 120 s** → refus 2,6 s, 92 Mo RSS ; `Fond de plan montreal` refus 0,25 s (LibreDWG, `read_R2004_section_info out of range`) → refus 0,25 s, message nommé ; `Fond de plan montreal Natacha` (520 Mo) refus 0,20 s → idem ; `A-15 et A-20` (622 Mo) refus 1,4 s → idem. Build `cmake --build build/debug -j12` rc=0 ; suite **956 cas · 952 passés · 4 sautés · 28 300 assertions · 0 échec** (5 cas neufs, dont le garde anti-faux-refus `papineau` 68 671 et le refus borné de TEMPLATE). Commits `c781f90` (correctif + tests) et celui de cette entrée, branche `bigb/dwg-bounded-import` fusionnée ; côté plugin, `origin/main` = `9e74b82`, bundle déployé sha256 `06688d83…`.

**Ce qui n'est pas résolu, et qui est nommé.** LibreDWG **0.15** (carte `t_1bc451c7` du même jour,
`~/vikicad-deps/install-0.15`, chemin déjà pointé par `data.json`) convertit le plan de 75 Mo en un DXF de **420 801 629 caractères** en 9,8 s : la chaîne vikiCAD lit désormais le DWG, mais le plugin refuse d'analyser un DXF de 421 Mo sur le fil d'une fenêtre (panneau « DXF trop volumineux »). L'affichage de ce plan demande une analyse par flux de bout en bout — carte fille ouverte. `docs/DWG.md` documente la chaîne DWG de vikiCAD et ses limites mesurées.
---

## 2026-12-07 — DWG-C0 : état des lieux et cible de la lecture DWG native (carte `t_0909009e`) ✅

**Mandat.** Première carte du chantier (c) « lecture DWG maison » : inventorier le corpus réel, chiffrer les trois voies (LibreDWG plus récent, lecteur maison, autre lecteur libre) et fixer les paliers et les critères que C1..C4 devront tenir. Livrable : `docs/DWG_NATIF.md` + l'annexe de données `docs/dwg-corpus-2026-12-07.csv`. Aucun code de production.

**Ce que la mesure a corrigé dans la prémisse.** La carte supposait un corpus AC1015/AC1018/AC1021/AC1024/AC1032 et situait « nos trois fichiers » en R2004. Mesuré sur les 451 DWG de `/mnt/ssd120/ConceptsVariables` (2,54 Go, en-tête de chaque fichier) : **435 AC1027 (R2013) et 16 AC1032 (R2018), aucun AC1015/1018/1021/1024**. Les trois plans en difficulté sont un AC1027 de 75,5 Mo et deux AC1032 de 496 et 545 Mo — le message de LibreDWG « R2004 Section Page Map » nomme le conteneur, pas la version. Les 896 DXF du coffre (2,24 Go) ne portent **aucun** nom de DWG : le « réexporte en DXF » du message de refus n'est pas une ressource disponible.

**Ce que les trois lecteurs font du corpus** (mêmes fichiers, même machine, instrument rejouable) :
- **0.13.3** : 445/448 convertis avec `EOF` (435 à l'identique), **2 troncatures silencieuses** (`TEMPLATE COMPLET YVES REV.6.dwg`, `papineau -marie-anne.dwg`, rc=0 sans `EOF`), 1 refus (`montreal`, 75,5 Mo), et les 3 fichiers de plus de 100 Mo refusés. Le défaut grave n'est pas le refus, c'est le succès incomplet.
- **0.15** : **448/448** avec `EOF`, aucune régression sur les 435 comptes identiques ; les 3 gros plans passent aussi (montreal 10,3 s / 1,57 Go, Natacha 69,1 s / 9,99 Go, Update 1 68,2 s / 10,28 Go, `A-15 et A-20` 69,3 s / 10,66 Go, DXF de 2,4 à 2,9 Go).
- **vikiCAD (CLI de `origin/main`)** : 446/448 ouverts, dont **441 sans perte** ; **5 imports en sous-compte qui répondent `ok:true`** (dont `COMMANDE DE PANNEAUX.dwg` : 0 entité importée contre 2 695 + 312 091 dans les blocs), 1 tué à **11 Go de RSS** (`TEMPLATE COMPLET YVES`, 91 s), 1 refusé. Le chemin natif libdxfrw n'échoue que sur 2 des 435 AC1027 ; les 13 AC1032 mesurés passent par le convertisseur.

**Défaut de fond du lecteur lié, démontré.** Banc par version (`dwgrewrite --as rNNNN` d'un plan réel, 9 882 entités) : libdxfrw rend **8 741 entités sur un R2007 (‑1 141, ‑11,5 %) sans un mot** ; 0.13.3 tronque le même fichier (rc=0, sans `EOF`). `--as r2004` produit une coquille de 8 192 octets illisible : le banc AC1018 n'est pas fabricable.

**Périmètre utile d'un lecteur maison.** 41 types DXF sur le corpus, **7 types = 90,6 %** des 7 173 706 entités (5 321 855 dans `ENTITIES`, 1 851 851 dans `BLOCKS`), 24 types ≈ 99,8 % — contre 1 151 types déclarés par LibreDWG (132 297 lignes de C hors tables de codepages).

**Cible retenue (contrat des cartes C1..C4).** Trois paliers, calés sur le dispatcher de LibreDWG (`src/decode.c:262-283`) : **P1 R2000/AC1015** (le format que nous écrivons, testable par aller-retour), **P2 conteneur R2004 étendu** (AC1018 + AC1024/1027/1032 → **les 451 fichiers du corpus**), **P3 R2007/AC1021** (pages Reed-Solomon, aucun fichier client, banc §2.7). Critères mesurables par palier (fichiers, comptes par type, temps, RSS) + un critère transverse : plus jamais `ok:true` sur 0 entité, sur un DXF tronqué, sur des types sautés non listés, ni sans plafond mémoire.

**Piège d'instrument, à ne pas refaire.** Un compteur DXF naïf (« ligne de code puis ligne de valeur ») se décale d'une paire quand `dwg2dxf` enveloppe une valeur longue à 254 octets (patch libdxfrw 0004) : il a déclaré **7 fichiers « convertis avec 0 entité »** qui en contenaient 16 288 à 21 082. Le compteur correct saute toute ligne qui n'est pas un entier quand il attend un code de groupe, et les deux scans ont été rejoués après correction. Corollaire : un total d'entités n'est pas une unité de comparaison entre deux chemins (libdxfrw présente les sommets de `POLYLINE` et les `ATTRIB` séparément) — la comparaison se fait **type par type**.

**Portée du commit.** `docs/DWG_NATIF.md` (nouveau), `docs/dwg-corpus-2026-12-07.csv` (nouveau, 451 lignes : version, taille, verdicts 0.13.3 / 0.15 / vikiCAD par fichier) et cette entrée. Aucun fichier C++ ni de build touché : la suite n'est pas rejouée (état inchangé depuis `5590308`). L'arbre partagé `/home/lex/projects/vikiCAD` porte les 9 fichiers modifiés d'une autre carte (`bigb/dwg-bounded-import`), laissés intacts.

---

## 2026-12-07 — DWG-B1 : LibreDWG 0.15 (release épinglée) lit les quatre DWG que 0.13.3 refusait (carte `t_1bc451c7`) ✅

**Mandat.** Voie (b) retenue par Lex comme secours temporaire avant le chantier natif (c) : construire une version plus récente de LibreDWG **en parallèle** du 0.13.3 système, la passer sur le corpus réel, et ne la garder que si elle change quelque chose. Timebox : si elle ne règle rien, la carte se ferme avec la preuve.

**Build (rejouable).** Source `git clone https://github.com/LibreDWG/libredwg.git` ; worktree `/home/lex/vikicad-deps/libredwg-0.15` sur le **tag `0.15`, commit `a8f182c48` « Release 0.15 »** ; préfixe dédié, rien d'écrasé :
```
./configure --prefix=/home/lex/vikicad-deps/install-0.15 --enable-silent-rules \
  --disable-docs --disable-bindings --disable-python --disable-shared \
  --enable-static --disable-werror
make -j12 && make install
```
`/home/lex/vikicad-deps/install-0.15/bin/dwg2dxf` — sha256 `93c6eecefb729af6a5c420d827f8153f5649ce2485944779f199555cdf11daa2`, `--version` = **0.15**, licence **GPLv3** (`COPYING`), compatible avec la GPLv3 de vikiCAD. Le 0.13.3 système reste intact (`/home/lex/.local/bin/dwg2dxf`, sha256 `3d37392ebbc7c26439a3aa8871602d75b035ff47a98ced878e48e98b82555188`, `--version` = 0.13.3) : les deux binaires cohabitent, le nouveau n'est atteignable que par son chemin absolu.

**Corpus (même mesure, deux binaires)** — les 6 DWG du dossier `Fond de plan MTL` (5 du lot + `info_index_carto_1000-1.dwg`), mesurés par `scripts/dwg-corpus-measure.py` (nouveau, rejouable) : rc, temps, RSS, taille DXF, `0/EOF` final, entités ENTITIES et BLOCKS.

| fichier (DWG) | taille | 0.13.3 système | **0.15** |
|---|---|---|---|
| `Fond de plan montreal.dwg` AC1027 | 75 523 770 o | rc=1, 0,36 s — `read_R2004_section_info out of range`, CRC mismatch | **rc=0**, DXF 420 802 298 o, **EOF**, 1 655 379 ent., 10,28 s, RSS 1,53 Go |
| `Fond de plan montreal Natacha.dwg` AC1032 | 520 413 108 o | rc=1, 1,07 s — CRC mismatch, `Failed to read R2004 Section Page Map` | **rc=0**, DXF 2 407 673 602 o, **EOF**, 1 701 ent. + 8 392 758 ent. de BLOCS, 72,28 s, RSS 9,76 Go |
| `… Natacha - Update 1.dwg` AC1032 | 571 845 861 o | rc=1, 1,17 s — idem | **rc=0**, DXF 2 672 653 060 o, **EOF**, 828 ent. + 8 733 450 ent. de BLOCS, 67,69 s, RSS 10,04 Go |
| `TEMPLATE COMPLET YVES REV.6.dwg` | 10 536 104 o | rc=0 mais **DXF tronqué** : 30 526 172 o, **0 entité**, pas d'EOF | **rc=0**, DXF 47 516 240 o, **EOF**, 16 318 ent. + 24 208 ent. de BLOCS, 0,92 s |
| `papineau -marie-anne.dwg` (contrôle) | 8 902 103 o | rc=0 mais **DXF tronqué** : 1 059 978 o, **0 entité**, pas d'EOF | **rc=0**, DXF 41 245 039 o, **EOF**, 68 671 ent. + 52 271 ent. de BLOCS, 0,87 s |
| `info_index_carto_1000-1.dwg` | 1 382 903 o | rc=0, DXF 5 272 052 o, EOF, 1 793 ent. + 9 blocs | rc=0, DXF 5 290 111 o, EOF, **1 793 ent.** + 9 blocs, 0,16 s |

**Le « contrôle positif » du matin n'en était pas un, et le défaut a une frontière.** Le DXF 0.13.3 de `papineau` ne contient que `HEADER`, `CLASSES`, `TABLES`, `BLOCKS` : le fichier s'arrête au milieu d'une entité, sans section `ENTITIES` ni `EOF`, **avec rc=0**. Même chose pour `TEMPLATE COMPLET YVES REV.6.dwg`. Sur les cinq fichiers du lot, 0.13.3 ne produit donc aucun DXF exploitable — c'est la cause racine du « DXF tronqué » qui gelait la vue. En revanche le corpus contient un petit DWG (`info_index_carto_1000-1.dwg`, 1,38 Mo) que 0.13.3 convertit **correctement** (1 793 entités, EOF) : le défaut n'est pas systématique, il frappe les plans du lot (R2004/R2007 volumineux, objets imbriqués), et 0.15 rend exactement les mêmes 1 793 entités sur ce fichier — aucune régression.

**vikiCAD lit le résultat.** `vikicad-cli import` du DXF 0.15 de `montreal` : rc=0, **1 654 971 entités importées**, 55 calques, 56 ignorées (`3d-polyline/mesh`), 36,28 s, RSS 327 Mo → `montreal.vkd` 353 882 112 o ; `query --bounds` = `[266647.002, 5028978.486, 301870.052, 5040002.626]` mm (coordonnées de projet cohérentes, ~269 km / 5 030 km). Le fichier qui était illisible il y a une heure est entièrement dans le document.

**Plugin Obsidian : la chaîne DWG → DXF → vue marche avec 0.15.** Preuve faite sur une copie **octet pour octet** du plugin déployé (`main.js` sha256 `6894ef06a4059d72c7659d42df644887c560d7a0eff567f5bae560e06bd57918`), dans un coffre de test (lancer une instance headless sur le coffre vivant écraserait `workspace.json` de Lex) : `dwg2dxfPath` → 0.15, ouverture de `TEMPLATE COMPLET YVES REV.6.dwg` → vue `vikicad-dwg-view`, 1 canvas, plan affiché (titre, cadres de tableau, symboles en couleurs ; captures `/tmp/dwg-b1/preuve/obs-yves.png` et `obs-yves-zoom2.png`). Le DXF du cache du plugin est **identique au bit près** à la sortie directe de 0.15 (sha256 `91ff3448225692f2e655ab5e39ba9eb97daf076b5cf7be579e33dafd4343ae32`, 47 516 240 o) — donc c'est bien le nouveau binaire qui a tourné, pas le 0.13.3. Le réglage `dwg2dxfPath` du coffre vivant `/mnt/ssd120/ConceptsVariables/.obsidian/plugins/vikicad-viewer/data.json` est passé de `/home/lex/.local/bin/dwg2dxf` à `/home/lex/vikicad-deps/install-0.15/bin/dwg2dxf` (réversible en une ligne ; le 0.13.3 reste installé).

**Limites mesurées, non masquées.** (1) Les deux plans de 520 et 571 Mo demandent **~10 Go de RSS** et 68–72 s : c'est le plafond à surveiller sur une machine plus petite que BigB (31 Go). (2) Leur contenu est presque entièrement **dans les BLOCS** (8,39 M et 8,73 M entités de blocs, contre 1 701 et 828 inserts dans `ENTITIES`) : la lecture est correcte, mais un import vikiCAD de ces deux fichiers devra expanser les blocs. (3) La version 0.15 est un **secours**, pas la cible : le chantier (c) reste la voie de fond, la carte `DWG-C0` doit chiffrer les trois voies avec ces mesures.

**Portée du commit.** Aucun fichier de source C++ ni de build touché : `scripts/dwg-corpus-measure.py` (instrument de mesure) et cette entrée. La suite n'est donc pas rejouée ; l'arbre partagé `/home/lex/projects/vikiCAD` porte par ailleurs 9 fichiers modifiés d'une autre carte (`bigb/dwg-bounded-import`), laissés intacts et non commités ici.

---

## 2026-12-06 — LIB-15 : contenu `share/` enrichi de trois composants réels et jugé contre les sources (carte `t_dc67b7bb`) ✅

**Mandat.** Suite de LIB-13 : le navigateur natif livré affichait 5 symboles et 2 empreintes, un minimum de démonstration. Enrichir le contenu livré avec le trio de composants réels que Lex utilise, EN PASSANT par les passerelles livrées, et vérifier chaque entrée contre la bibliothèque source par un juge tiers — pas seulement « importé sans erreur ». Aucun code du panneau ne doit changer.

**Livré.** `scripts/share-content-gen.sh` (nouveau) : appelle `IMPORTLIB` sur les trois paquets réels de `~/computer/importlib-ref`, puis aplatit le résultat dans la structure plate que les deux scanners et le navigateur lisent déjà (`share/symbols/*.vkd`, `share/footprints/*.vkd`, `share/3d/*.stp`). Les générateurs `symbolc`/`footprintc` tournent dans un dossier SCRATCH pour fournir la baseline 5+2 sans réécrire les `.vkd` déjà commités (une réécriture SQLite change les octets sans changer le contenu). Les index sont reconstruits depuis les entrées que `IMPORTLIB` a RELUES de ses propres `.vkd` : le document reste la source de vérité, l'index en est dérivé. Deux passes consécutives donnent des sha256 identiques sur tous les fichiers de `share/`.

**Contenu avant → après.** Symboles 5 → **7** (`524265-E`, `B2B-XH-AM_LF__SN_` ajoutés) ; empreintes 2 → **5** (`524265E`, `B2BXHAMLFSN`, `SM02B-SRSS-TB_LF__SN_`) ; modèles 2 → **5** (3 fichiers STEP réels, 1 404 475 octets). `query ui.library` dans un GUI xvfb à socket privé publie `count=12`, 7 symboles, 5 empreintes, 5 modèles, et les trois trios par nom.

**Juges tiers rejouables** (`scripts/share-content-proof.py`, nouveau) :
- `kicad-cli 9.0.8` : `sym upgrade --force` et `sym export svg` réussis sur les deux `.kicad_sym` vendeurs (2 et 10 broches tracées). Piège : `-o` nomme un FICHIER, pas un dossier, et refuse d'écraser une sortie existante.
- `altium_monkey` (venv `~/.venvs/altium-monkey`) : lit les deux `.SchLib` binaires — 2 broches (`1`,`2`) et 10 (`1..6`,`MP1..MP4`). Piège : lancer depuis `/tmp` casse l'import (`bisect.py` fantôme).
- Digests de pastilles source ↔ natif, égaux dans les trois cas : b2b `8e4482ccc06a4411` (`1,2,MH1`), div `90ddf0f2bf4695bf` (`1..12`), sm02b `2a434ff107ef5d75` (`1..4`).

**Divergences NOMMÉES, pas masquées.**
- Les jumeaux Altium/KiCad de deux paquets divergent sur la taille des pastilles (b2b 0,65 vs 1,30 mm pour `MH1` ; div 0,80 vs 1,60 mm pour `11`/`12`). L'Altium reste la source prioritaire (arbitrage LIB-7), l'écart est imprimé par `IMPORTLIB`.
- Pour `524265-E`, KiCad et `altium_monkey` prennent `name` comme identifiant de broche (`1..6`, `MP1..MP4`) alors que `SchLibIo` prend `designator` (`1..10`) : le compte (10) est égal, la convention d'identité diffère. Le juge l'imprime au lieu de le confondre avec une régression.
- `FOOTCHECK` REFUSE les trois entrées importées pour des raisons réelles : hauteur non déclarée (b2b 5,75 mm, div 11,20 mm, sm02b 2,95 mm mesurés sur le STEP) et courtyard `F.CrtYd` de SM02B laissant deux pastilles dehors. Les deux entrées générées restent acceptées, 0 échec. Le test épingle désormais `2 accepted, 3 REFUSED` et les causes — un refus est une information sur les données vendeur, jamais un défaut à réparer en silence.
- Le paquet SnapEDA ne contient aucun symbole : l'entrée reste footprint-only, le nom est signalé, aucun symbole n'est fabriqué.

**Contrats mis à jour sans affaiblissement.** `tests/test_library_index.cpp` `[share]` épingle 7/5, les 3 trios et la présence des STEP (22 assertions vertes) ; `tests/test_footprint.cpp` cherche le trio R par nom au lieu de supposer `trio[0]`, et nomme la seule entrée sans symbole ; `tests/gui/test_library.cpp` passe à count 12 / 7 / 5 / 5 ; `tests/test_footcheck.cpp` épingle les refus et leurs causes.

**Preuves (sorties brutes).** build `cmake --build build/debug -j12` rc=0 (383 cibles) ; suite core **951 cas · 942 passés · 9 sautés · 27 994 assertions · 0 échec**, rc=0 ; `ctest` **100 % (957 tests, 0 échec, 191,50 s)**, rc=0 ; juge tiers **TOUT VERT**, rc=0. Sur `origin/main` fusionné : build rc=0, core **951/942/9/27 994/0**, `ctest` **100 % (958 tests, 0 échec, 191,85 s)**, juge tiers TOUT VERT. Commits poussés `d4bf204` (contenu + scripts) et `8013001` (contrats + preuves), fusion **`origin/main` = 9c27cd4** vérifiée par `git log --oneline -1 origin/main`. Le checkout partagé `/home/lex/projects/vikiCAD` n'a pas été touché (fusion faite en worktree). Aucune modale, aucun GUI orphelin de ce run (le GUI antérieur de Lex, démarré le 29 novembre, n'a pas été touché).

## 2026-12-06 — GUI bibliothèque : glisser une entrée du panneau vers le canevas (carte `t_5a6651a6`) ✅

**Mandat.** Suite de LIB-13 : le panneau `LibraryPanel` sait voir et poser par bouton/commande, mais pas glisser une entrée sur le canevas. Lex veut glisser un symbole sur une feuille, une empreinte sur une planche, en produisant **une** commande `SYMBOL`/`FOOTPRINT` au point de dépôt — une transaction, un undo, zéro chemin de mutation en doublon.

**Livré.**
- `gui/panels/LibraryPanel.{h,cpp}` — `LibraryTreeWidget` (sous-classe de `QTreeWidget`) est la source du glisser : `mimeData()` porte `kind\nname` sous `application/x-vikicad-library` (constante unique dans `core/io/ClipboardIo.h`), et **seules** les lignes symbole/empreinte sont transportées ; une racine ou un modèle 3D ne produisent aucun payload, donc aucun dépôt n'est accepté. Le payload réel est publié dans `query ui.library.lastDrag`.
- `gui/MainWindow.{h,cpp}` — `dropLibraryAt()` reçoit la position **globale** du relâchement, la convertit en point monde par `CanvasWidget::globalToWorld()` (une seule conversion, partagée), vérifie que la cible est le canevas éditable (jamais le volet compagnon en lecture seule), puis appelle `placeLibraryRow()`. Les trois handlers `dragEnterEvent`/`dragMoveEvent`/`dropEvent` acceptent le MIME bibliothèque sur le canevas avant la route fichier existante — la table d'extensions de `t_59a9787d` reste intacte pour les dépôts de fichiers.
- **`placeLibraryRow()` est l'unique point où une entrée devient une commande** : bouton Place, dépôt souris et verbe IPC passent par le même `CommandProcessor::submit()` — une transaction, un undo, les mêmes messages que la ligne de commande. Le verbe `drop library KIND NAME X Y` et `query ui.lastDrop` rendent le geste prouvable headless ; `cli/main.cpp` le câble.
- `gui/canvas/CanvasWidget.h` — `globalToWorld()` : une conversion globale→monde, read-only, partagée par la souris et le verbe.

**Preuves (sorties brutes).**
- Test GUI `tests/gui/test_library_drag.cpp` : **7/7 PASS** (~978 ms, `offscreen`) — vrais événements `QDragEnter`/`QDrop` postés avec le MIME produit par l'arbre lui-même : **+1 insert exact, 1 UNDO** sur feuille ; **+entités, 1 UNDO** sur planche ; dépôt hors canevas **refusé, 0 écrit** ; `query ui.library.lastDrag = "symbol\nLED"` et `lastDrop` nomment **le même point** que la ligne `SYMBOL` du journal ; verbe IPC `drop library symbol R 30 40` → +1 insert au point nommé, 1 UNDO.
- Harnais `scripts/library-drag-proof.sh` : **11/11 TOUT VERT** sous `xvfb-run -a env QT_QPA_PLATFORM=xcb`, socket privé + unité systemd par PID. Capture `/tmp/library-drag-proof-final/library-drag-panel.png` (620×464) vérifiée à l'œil : arbre `Symbols(5) C/CONN2/LED/R/REG3`, `Footprints(2) R_0603/SOT23`, `3D models(2) R_0603_3D/SOT23_3D (file missing)`, « Document courant : board · aucune sélection », boutons Placer/FOOTCHECK lisibles.
- `ctest` debug : **100 % (958 tests, 0 échec, 194,06 s)** ; le nouveau `vikicad-gui-library-drag-tests` 958/958 Passed en 0,96 s.
- Build debug et **release** rc=0 (`-j12`) ; non-régression suite core **951 cas · 942 verts · 9 sautés · 27 852 assertions · 0 échec** (9 sautés = GL/vault absents, normal).
- Commits poussés : `e06dfb4` (geste), `c05055e` (retrait d'un script parasite de la carte LIB-15 avalé par `git add -A`), `bd32c76` (preuve GUI + IPC) sur `bigb/library-drag-to-canvas`.

**Pièges vaincus.**
- `QTreeWidget` porte `mimeData()`, pas le `QWidget` du panneau : la sous-classe est nécessaire ; `supportedDragActions()` n'est pas virtuel, seul `mimeData()` est surchargé.
- `mimeData()` est `const` mais doit enregistrer le payload : membre `mutable` sur l'arbre, lu par `query ui.library`.
- Un `git add -A` sur un checkout partagé a avalé le script scratch de la carte parallèle LIB-15 ; retiré par un commit de suivi (jamais de réécriture d'une branche poussée).
- Ne jamais supposer la coordonnée d'un dépôt : le test lit le point dans le journal du geste et le compare à la ligne `drop`, les deux issus du même funnel — une prédiction de pixel sous `offscreen` donnait un écart de 36 mm et ne prouvait rien.
- `findChild<T>()` et `qobject_cast<T>()` exigent `Q_OBJECT` sur la sous-classe ; ajouté.

**Hors périmètre.** Édition d'une entrée dans le GUI, enrichissement du contenu `share/` (carte `t_dc67b7bb`).

---

## 2026-12-06 — GUI bibliothèque : navigateur natif (symbole↔empreinte↔3D) et pose par commande (carte `t_9033f8ed`) ✅

**Mandat.** Lex : « on en est où, du chantier de librairies/composantes ? » Constat mesuré : le socle natif et les passerelles sont livrés (`SYMBOL`, `SYMBLIB`, `FOOTPRINT`, `FOOTPRINT3D`, `FOOTCHECK`, imports Altium/KiCad/UltraLibrarian), mais **aucun panneau de bibliothèque n'existe dans le GUI** — la bibliothèque ne s'utilise qu'en tapant des commandes, et `share/` ne contient que 5 symboles et 2 empreintes.

**Livré — tranche 1 « voir et poser ».**
- `core/io/LibraryIndex.{h,cpp}` (nouveau) : modèle PUR du navigateur — snapshot des deux scanners (`sch::scanSymbolLibrary`, `pcb::scanFootprintLibrary`), comptage, filtre incrémental (nom/description/prefix/valeur, insensible à la casse, ordre source préservé), résolution du trio **par nom canonique** dans les deux sens (symbole→empreinte retrouvée même quand le symbole ne déclare pas son lien, comme le `R` livré ; empreinte→symbole et→modèle), et `stateJson`. Un leg manquant est **nommé**, jamais inventé. Décision : `complete()` porte sur les trois legs + les deux liens bibliothèque ; l'absence du fichier STEP est signalée dans `missing` mais ne rend pas le lien incomplet (les deux modèles livrés n'ont pas de fichier — état normal).
- `gui/panels/LibraryPanel.{h,cpp}` (nouveau) : dock `Library`, tabifié avec les sept autres, suivant l'onglet actif. Arbre symboles / empreintes / modèles 3D, recherche, volet trio avec broches, pastilles, hauteur, `FOOTCHECK` en un bouton, et ligne ciblant clairement ce que « Placer » fera (feuille ou planche). **Aucune mutation dans le panneau** : `placeRequested` est traduit par `MainWindow` en `CommandProcessor::submit("SYMBOL …"/"FOOTPRINT …")` — une transaction, un undo, le même code que la ligne de commande, zéro chemin de mutation en doublon.
- `query ui.library` publie `{count,symbols,footprints,models,visible,filter,selected,trio,target,placeable,warnings}` ; verbe IPC `library [show] [filter TEXT] [select K N] [expand true|false] [place] [footcheck] [refresh] [capture PATH]`, câblé dans `cli/main.cpp`. Le verbe appelle les **mêmes slots** que les boutons.
- `scripts/library-proof.sh` (nouveau) : harnais xvfb à socket privé, 11 vérifications + capture lisible du panneau.

**Hors périmètre (cartes suivantes).** Glisser depuis le panneau vers le canevas (dépend du geste schéma `t_c6b2fa73`), édition d'une entrée dans le GUI, enrichissement du contenu de `share/` (5+2) — mérite sa propre carte de vérification contre les bibliothèques réelles de Lex.

**Pièges vaincus.**
- `buildLibraryIndex` doit **trier lui-même** les deux halves : les scanners livrent déjà triés, mais un appelant qui passe des vecteurs façonnés à la main (les tests) doit recevoir le même contrat.
- `QJsonObject::unite` n'existe pas dans ce Qt 6.10 : utiliser `insert()`. Un `.arg()` variadique ne mélange pas `size_t` et `QString` : convertir en `QString::number`.
- Un nouveau `.cpp` de la bibliothèque statique GUI peut rester **hors de l'archive** après un simple `cmake --build` incrémental : forcer le reconfigure CMake, sinon `undefined reference` à l'édition de liens de tous les tests GUI.

**Preuves (sorties brutes).**
- Catch2 `tests/test_library_index.cpp` : **6 cas / 49 assertions, tous verts** (`[lib][index]`), dont le cas `[share]` qui épingle 5 symboles + 2 empreintes et le lien R↔R_0603.
- Test GUI `tests/gui/test_library.cpp` : **8/8 PASS** (6 cas + init/cleanup, 795 ms) sous `offscreen` : population 5/2/2, filtre `sot` → 1 ligne, **Placer R sur feuille = +1 insert exactement, 1 UNDO le retire**, **Placer R_0603 sur planche = +8 entités, 1 UNDO les retire**, `query ui.library` (target/placeable/trio), empreinte sur feuille **refusée** (0 écrit).
- Harnais `scripts/library-proof.sh` : **11/11 TOUT VERT** sous `xvfb-run -a env QT_QPA_PLATFORM=xcb`. Capture `/tmp/library-proof-final/library-panel.png` (620×464), vérifiée à l'œil : arbre `Symbols(5) C/CONN2/LED/R/REG3`, `Footprints(2) R_0603/SOT23`, `3D models(2) R_0603_3D/SOT23_3D`, trio `pads 2 · height 0.5 / pins 2 · R · 10k / model3d ✗ file missing`, « Manquant: 3D model 'R_0603_3D' file missing », `Document courant: Board · Placer disponible`, boutons Placer/FOOTCHECK.
- Non-régression : suite core **951 cas · 942 verts · 9 sautés · 27 852 assertions · 0 échec** (9 sautés = kits/vault et GL absents, normal) ; `ctest` **100 % (957 tests, 0 échec, 193,67 s)** ; `gui-smoke.sh` **ALL GREEN (562 checks)** sous `xvfb-run -a env QT_QPA_PLATFORM=xcb`, rc=0.

**Fichiers.** `core/io/LibraryIndex.{h,cpp}`, `core/CMakeLists.txt`, `gui/panels/LibraryPanel.{h,cpp}`, `gui/MainWindow.{h,cpp}`, `gui/CMakeLists.txt`, `cli/main.cpp`, `tests/test_library_index.cpp`, `tests/CMakeLists.txt`, `tests/gui/test_library.cpp`, `tests/gui/CMakeLists.txt`, `scripts/library-proof.sh`, `docs/DEVLOG.md`.

---

## 2026-12-06 — GUI : File > Open recent (récents + fréquents), magasin `recent.json` (carte `t_1e902acf`) ✅

**Mandat.** Lex : « dans le menu ouvrir, ce serait sympa qu'il y ait une petite liste recently used et/ou freq use ». Constat mesuré : aucune trace de fichiers récents, `File > Open` ouvrait un sélecteur sans mémoire entre deux sessions.

**Livré.**
- `core/io/RecentFiles.{h,cpp}` (nouveau) : magasin `{path,count,lastUsed}` dans `~/.config/VikiCAD/recent.json`. Même famille que `keymap.json`/`prefs.json`, **GenericConfigLocation** (comme `Keymap::activePath`) pour que GUI et CLI partagent LE MÊME fichier — `AppConfigLocation` donnerait `~/.config/vikicad-cli` au CLI et `~/.config/VikiCAD` à la GUI, donc deux vérités. `$VIKICAD_RECENT` surcharge le chemin (tests). `touch()` incrémente `count`, estampe `lastUsed` (monotone strict, deux ouvertures dans la même ms restent ordonnées), place l'entrée en tête, évince au-delà de **15**. `save()` par `QSaveFile` (atomique), `load()` re-trie et re-borne même un fichier édité à la main. Un fichier disparu est **jamais retiré** : `pathExists()` est calculé AU TEMPS DE LECTURE (fichier OU dossier = kit Gerber), donc `query recent`/menu disent `(introuvable)` sans toucher au magasin. `frequent()` = copie triée `count` DESC puis `lastUsed` DESC.
- `MainWindow` : charge le magasin au démarrage ; sous-menu `File > Open recent` reconstruit à `aboutToShow` — entrées en ordre du DERNIER USAGE, **1..9** pour l'accès clavier, séparateur, `Frequently used` (3 par `count` décroissant), entrée morte **GRISÉE** « (introuvable) » (jamais retirée), et `Clear list` (remise à zéro, rebuild différé par `QTimer::singleShot` pour ne pas détruire l'action pendant son propre `triggered`). `query recent` publie la liste brute (count/lastUsed/exists) ; `query ui.recentMenu` publie les lignes RÉELLES du menu (label/enabled/path). Verbes IPC `recent [list|show|hide|clear|shot PATH]` : `show` POP le sous-menu par `QMenu::popup` (**non-modal**, jamais `exec()`), `shot` le `grab()` en PNG lisible.
- **Alimentation, une seule définition de « réellement ouvert ».** `recordRecentOpen(path)` est appelé à CHAQUE adoption réussie : `loadFile()` (le lambda `handOff`, donc .vkd/DXF/STEP/IGES/STL/EAGLE/PcbDoc/SchDoc), `loadGerberKit()` (répertoire / fab isolé), `loadGerberKitFiles()` (kit multi-fichiers, nommé par le dossier partagé), `dropPaths()` 1-fichier (compagnon via `adoptCompanion` + remplacement), les imports directs DXF/EAGLE du menu. « Réouverture par un onglet » = `recordActiveTabUse()` aux **trois** points d'activation utilisateur (clic `QTabBar::currentChanged`, Ctrl+Tab/Shift via `runWindowAction`, `tab activate` IPC) — et PAS dans `activateTab()` lui-même, sinon un `closeTab` (qui appelle `activateTab` en interne) gonflerait un compteur. Une sélection refusée ou un picker annulé n'atteint jamais `handOff` : elle n'entre pas dans la liste. `insertstep` (pose d'un composant DANS le document courant) n'est pas une ouverture : hors périmètre, non compté.

**Pièges vaincus.**
- **L'override-redirect d'un `QMenu` n'est pas composité dans `xwd -root` sous Xvfb** : la capture racine montrait le sous-menu comme un rectangle NOIR (les items peints dans une fenêtre X séparée, pas dans le backing store de la racine). La preuve « sous-menu ouvert » tient quand même par une **différence de 53 788 pixels** entre menu caché et menu `show` (quelque chose est bien peint à l'écran), et la capture **lisible** vient d'un `grab()` du widget du menu (`recent shot`), 226×238, vérifiée à l'œil : `1 alpha.vkd · 2 charlie.vkd (introuvable) grisé · 3 bravo.vkd · Frequently used · alpha.vkd (2) · charlie.vkd (1) (introuvable) grisé · bravo.vkd (1) · Clear list`.
- **Deux fenêtres qui écrivent le même fichier** : le harnais isole `VIKICAD_RECENT` et le socket (`vikicad-recent-$$`, unité systemd par PID), donc ni `~/.config` de Lex ni la GUI d'une autre carte ne sont touchés.
- **Compter un onglet, pas le fermer** : voir ci-dessus, `recordActiveTabUse` aux points utilisateur seulement.

**Preuves (sorties brutes).**
- Catch2 `tests/test_recent_files.cpp` : **10 cas / 148 assertions, tous verts** avec `QTemporaryDir` (ajout, incrément, ordre strict, refus de sélection, éviction du 16e, persistance save+restart, fichier disparu conservé+marqué, `frequent` avec départage, `clear`, corrompu refusé par nom, fichier hand-grown re-borné, `$VIKICAD_RECENT`).
- Test GUI `tests/gui/test_recent_files.cpp` : **6/6 PASS** (init + 4 cas + cleanup) — 3 ouverts + réouverture (front/count 2), **restart** = un 2e `MainWindow` relit le même fichier, fichier disparu conservé+grisé, forme du menu. `VIKICAD_RECENT` temporaire.
- Harnais `scripts/recent-proof.sh` (nouveau) : **22/22 TOUT VERT** sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` — vrais .vkd, `query recent` (3 entrées, alpha en tête count 2, ordre, lastUsed ISO), `exists:false`, `recentMenu` grisé, sous-menu POP + 53 788 px de différence, capture lisible, `recent clear` -> 0 sur disque. Captures : `/tmp/recent-proof-final/01-menu-hidden.png`, `02-sous-menu-ouvert.png`, `03-fenetre.png`, `04-sous-menu-lisible.png`.
- Non-régression : suite core **945 cas · 936 verts · 9 sautés · 27 803 assertions · 0 échec** ; `ctest` **100 % (950 tests, 9 sautés = kits/GL absents, normal)** ; `gui-smoke.sh` **ALL GREEN (562 checks)**.

**Fichiers.** `core/io/RecentFiles.{h,cpp}`, `core/CMakeLists.txt`, `gui/MainWindow.{h,cpp}`, `cli/main.cpp`, `tests/test_recent_files.cpp`, `tests/CMakeLists.txt`, `tests/gui/test_recent_files.cpp`, `tests/gui/CMakeLists.txt`, `scripts/recent-proof.sh`, `docs/DEVLOG.md`.

**Livraison.** Branche `bigb/recent-files` (deux commits : `2fabb5f` cœur, `9ff0c88` GUI/preuves), fusion `f6fac28` poussée sur `origin/main` et vérifiée, `DEVLOG` `0ccfd49`. Build + suite rejoués VERT sur `main` après fusion (945/936/9/27 803/0). CI GitHub **success** sur les deux pushes `main` (`gh run 47708250100` = fusion, `47708631125` = DEVLOG).

---

## 2026-12-06 — GUI schéma : glisser un composant (fil, label) à la souris, un seul undo (carte `t_c6b2fa73`) ✅

**Mandat.** Correction de Lex : « pour le drag and drop, je parlais de la sélection d'une composante
puis de cliquer pour le glisser (pour le déplacer) ». La carte `t_59a9787d` avait livré le dépôt de
FICHIER, ce n'était pas la demande. Constat mesuré sur `d1d6a87` : le glisser n'existait QUE pour la
carte PCB (`core/pcb/Drag.*`, `CanvasWidget` lignes 200-237) et aucun `core/sch/Drag.*` n'existait ;
la commande `MOVE`/`COPY` translatait déjà les objets, c'est le GESTE qui manquait.

**Livré — la doctrine de PCB-A3 reprise telle quelle, sur la feuille.**

- `core/sch/Drag.{h,cpp}` (nouveau) : `sheetDragTargetAt` (priorité au clic **symbole > fil >
  extrémité de fil > label/port > jonction**, lue sur `hittest::pickStack` + les cibles ponctuelles
  électriques), `planSheetDrag` **PUR et CONST** (produit `SheetDragItem{id, polyline}` sans muter),
  `applySheetDrag` qui écrit dans une transaction **OUVERTE par l'appelant** (un glisser = une
  transaction = un seul Ctrl+Z) et décale les tags `sch.connx/conny` d'un label avec lui,
  `performSheetDrag` pour un appelant qui possède sa transaction. Rubber-band : un symbole déplacé
  emmène les sommets de fil posés sur la pointe de ses broches (le fil S'ÉTIRE, il ne se détache pas) ;
  un fil déplacé emmène ses deux extrémités ; une extrémité n'en déplace qu'une.
- Le verdict électrique est **calculé sans écrire** : une `ConductorSet` VIRTUELLE reçoit EXACTEMENT la
  liste d'items du plan, puis `sch::netlistFromSet` la signe. La signature compare les **GROUPES de
  broches** (et le nom des nets NOMMÉS), jamais les noms auto `NetC<n>` qui dépendent de l'ordre de
  parcours — sinon une pure translation aurait été refusée à tort. Un conflit est un **refus NOMMÉ**
  (`changedPins` cite `R1/2 · R2/1`, zéro item écrit, document intact).
- `CanvasWidget` choisit le module par `pcb::sideOf(*m_doc)` : feuille → `sch/Drag.h`, carte →
  `pcb/Drag.h` **inchangé**. Un SEUL cycle press/move/release (`m_drag.sheet`), la preview est peinte
  depuis le MÊME plan que le relâchement écrit (`drawSchDragPreview`), `snapQuery` s'applique au point
  d'arrivée avant la grille comme pour un clic. `query ui` publie `schDrag` (geste en cours) et
  `lastSchDrag` (`{kind,target,delta,refused}`, `transactions:1`, `undo:"SCHDRAG"`) ; `drag2d` IPC
  pilote le même geste headless.

**Piège vaincu (le seul qui ait coûté une itération).** Un déplacement naïf du set virtuel « par
position » déplaçait AUSSI les broches des composants immobiles qui partageaient un nœud, ce qui
faisait répondre « aucun changement » à un drag qui cassait un net. La bonne mesure est d'appliquer au
set virtuel **exactement les `SheetDragItem`s du plan** (par id d'entité) : c'est aussi ce qui garantit
structurellement « preview = résultat ». Corollaire de cible : un label/jonction posé SUR un fil perd
le clic au profit du fil (priorité de la carte) — les tests les posent donc isolés.

**Preuves (sorties brutes).**
- Catch2 `test_sch_drag.cpp` : **7 cas / 92 assertions, tous verts** — symbole de 5,08 mm (toutes ses
  entités bougent, le fil connecté suit, netlist inchangée, 1 undo), refus nommé, label (tag conny
  suit), fil (segment = translate, extrémité = 1 sommet étiré), jonction, refus hors transaction,
  signature structurelle.
- Suite core : **935 cas · 926 verts · 9 sautés · 27 655 assertions · 0 échec** ; `ctest` 100 %
  (938 tests, 9 sautés = kits/GL absents, normal sur BigB).
- Test GUI `tests/gui/test_sch_drag.cpp` : **3 cas / 5 verts** — press/move/release sur une feuille
  réelle (créée par `WIRE`+`SYMBOL`), bornes décalées de 5,08 mm, `UNDO` restaure tout, `query ui`
  publie le geste, et un conflit de net refuse sans rien écrire.
- Harnais `scripts/sch-drag-proof.sh` (nouveau) : **31/31 TOUT VERT** sous `xvfb-run` avec de VRAIS
  mouvements X11 — `schDrag.active` pendant, `preview.entities>0`, `transaction.open=false` avant
  relâchement, delta 5,06 mm mesuré sur les bornes, `transactions:1`, digest restauré par UNDO, et
  **12 219 pixels** d'aperçu peint (seuil 12 niveaux entre la capture PENDANT et la scène après undo).
  Captures : `/tmp/sch-drag-proof-final/01-avant.png`, `02-pendant.png`, `03-apres.png`, `04-undo.png`.
- Non-régression : `gui-smoke.sh` **ALL GREEN (562 checks)** ; `scripts/pcb-drag-proof.sh` **49/50** —
  le seul FAIL (« le refus est nommé ») est **préexistant sur `origin/main`** et hors de ce chantier :
  il appelle la COMMANDE `PCBDRAG SEGMENT`, dont `core/cmd/CommandsPcbDrag.cpp` et `core/pcb/Drag.cpp`
  sont **octet pour octet identiques** entre `origin/main` et cette branche (blob `67880ac…`). Le message
  obtenu est l'arbitrage de cible livré par `04fa5ff` (PCB-20), pas un `refused:`. Les 3 gestes souris
  PCB, l'undo unique, le digest et PCBDRC restent verts.

**Fichiers.** `core/sch/Drag.{h,cpp}`, `core/CMakeLists.txt`, `gui/canvas/CanvasWidget.{h,cpp}`,
`gui/MainWindow.cpp`, `tests/test_sch_drag.cpp`, `tests/CMakeLists.txt`,
`tests/gui/test_sch_drag.cpp`, `tests/gui/CMakeLists.txt`, `scripts/sch-drag-proof.sh`.

**Livraison.** Branche `bigb/sch-drag` (`a03c4a2` cœur + `3aa27fb` GUI/preuves), fusion `e396d93`
poussée et vérifiée sur `origin/main` ; CI GitHub `gh run 47703440023` = **success**.

---

## 2026-12-06 — GUI : File>Open de deux documents = deux onglets, et le SIGSEGV au refus (coredump 3246119) (carte `t_bd5a0302`) ✅

**Mandat.** Lex : « pour l'ouverture des fichiers, je ne peux toujours pas en ouvrir deux en même temps…
pire si j'essaie le logiciel se ferme ». Les onglets de `t_f8cdf536` étaient livrés : le défaut n'était
donc pas la barre d'onglets mais **le routage de l'ouverture multiple**, qui envoyait deux DOCUMENTS à
l'importeur de kit Gerber.

**Preuve du crash (coredump réel, pas une hypothèse).** `coredumpctl info 3246119` — SIGSEGV le
2026-12-06 14:53:12, binaire `build/release/gui/vikicad`, pile : `KJob::kill(KillVerbosity)`
(`libKF6CoreAddons` +0x87808) ← `libKF6KIOGui` +0x49d7f ← `QTimerInfoList::activateTimers` →
`QDialog::exec` ← `MainWindow::loadGerberKitFiles` ← `MainWindow::openFile` ← `QAction::triggered`.

**Cause racine, double, et les deux moitiés étaient dans NOTRE code.**

1. `MainWindow::openPaths` routait par **cardinalité** : `paths.size() > 1` → `loadGerberKitFiles`, sans
   regarder ce que les fichiers SONT. Une sélection de deux documents (un `.vkd` + un `.SchDoc`) partait
   donc à l'importeur de kit, qui la refusait.
2. Le refus était une `QMessageBox::warning` levée **immédiatement après la fermeture du sélecteur de
   fichiers natif** (thème KDE/KIO). La boucle d'événements de la boîte faisait tourner un job KIO encore
   en vol dont le propriétaire (le `QFileDialog`, détruit juste avant) avait disparu → `KJob::kill` sur
   mémoire libérée → SIGSEGV. La faute est dans le plugin KIO ; c'est notre enchaînement
   « dialogue natif puis modale synchrone » qui la déclenche.

**Livré.**

- **Routage par CONTENU, jamais par cardinalité** (`gui/MainWindow.cpp`). `openPaths()` consulte
  `isFabSelection()` : une sélection dont **chaque** membre est un dossier ou **renifle** Gerber/Excellon
  (`looksLikeGerberOrExcellon`, le sniff que passe déjà un fichier seul) est **UN kit**, une couche par
  fichier — comportement conservé. Toute autre sélection prend `openDocumentsAsTabs()` : **un onglet par
  document, dans l'ordre de la sélection**, et un membre illisible est **refusé par son nom** dans la
  barre de commandes pendant que les autres s'ouvrent. Un refus ne corrige plus l'ensemble : c'est
  exactement ce que la modale jetait, puis ce qui tuait le processus. Le suffixe **n'est pas** la porte :
  un `.txt` qui n'est pas un perçage ne transforme plus une sélection Gerber en kit (preuve dédiée).
- **Plus de sélecteur natif** : `QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true)` dans
  `gui/main.cpp` (avant `QApplication`, comme le veut Qt) **et** en tête du constructeur de `MainWindow`
  — ce second point est délibéré : les binaires de test GUI construisent la fenêtre **sans** compiler
  `main.cpp`, et la preuve exigée est une assertion sur l'attribut au démarrage. Le `QFileDialog` de Qt
  n'a aucun job KIO : le chemin du crash n'existe plus. Les **8** `QFileDialog` de l'application passent
  tous par cette implémentation (6 dans `gui/MainWindow.cpp` — ouvrir/ouvrir l'autre côté/importer DXF/
  importer EAGLE/insérer STEP/save — et 2 dans `gui/panels/TimelinePanel.cpp`), et le test GUI l'épingle
  (`QApplication::testAttribute(Qt::AA_DontUseNativeDialogs)` vrai dès que la fenêtre existe).
- **Aucune modale synchrone dans la pile d'un sélecteur de fichiers.** `loadFile`, `loadGerberKit`,
  `loadGerberKitFiles`, les imports DXF/EAGLE, `Insert STEP/STL` et « Ouvrir l'autre côté du lien »
  rapportent désormais en **ligne** : barre de commandes (`! <raison>`, qui nomme le fichier) **et** barre
  d'état (`statusBar()->showMessage`, via `m_lastOpenError`/`m_lastOpenMessage`). La modale reste
  réservée aux gestes **destructeurs** (save, close), qui ne tournent jamais sous un sélecteur.
  `loadGerberKit` gagne au passage le `m_lastOpenError` qu'il ne posait pas du tout : la réponse IPC
  `open` d'un kit refusé rendait un message générique au lieu de la raison de l'importeur.
- **Le paramètre `interactive` disparaît** de `openPaths`/`loadFile`/`loadGerberKit(File)`. Il ne
  choisissait qu'entre « modale » et « ligne » : garder un drapeau dont les deux branches font la même
  chose aurait été un mensonge dans la signature. `openPaths(paths, mode)` ne prend plus que le mode.
- **Surface headless** : `query ui` → `tabs[{index,active,path,title,modified,entities,mode}]` gagne
  **`entities`** — « aucun document remplacé » et « le membre refusé n'a rien ajouté » se lisent sur ce
  nombre, pas sur le seul compte d'onglets. La ligne de commande du glisser-déposer cite ce que
  `openPaths()` a **fait** (`drop: N fichier(s) → un seul kit (une couche par fichier)` ou
  `→ N onglet(s), M refusé(s) — voir la barre de commandes`) au lieu de promettre « un seul kit » pour
  une sélection de documents.
- **Doc** : `docs/AGENT.md` §1b (verbes `open` et `drop`) et la table « Dialogs et leurs jumeaux »
  décrivent le routage par contenu et la règle « un refus est une ligne, jamais une modale ».

**Preuves brutes.**

- Build `build/debug` **rc=0** (16 cibles), `build/release` **rc=0** — le binaire que lance le lanceur du
  bureau est reconstruit : `build/release/gui/vikicad` **2026-12-06 15:13**, 11 326 240 octets.
- Suite core **928 cas · 924 verts · 4 sautés · 27 843 assertions · 0 échec** (le binaire `vikicad-tests`
  n'est pas relinké par ce diff : aucun fichier de `core/` n'est touché) ; `ctest --test-dir build/debug`
  → **931/931 tests passés, 0 échec** (4 sautés nommés : kits réels absents).
- Suite GUI `ctest` : **`vikicad-gui-open-multi-tests` 8/8**, `vikicad-gui-tests` 7/7,
  `vikicad-gui-tabs-tests` 8/8 — 0 échec. Le nouveau `tests/gui/test_open_multi.cpp` prouve : attribut
  natif vrai au démarrage ; `openPaths([board.vkd, S5M0PCBA1.SchDoc])` → **2 onglets**, aucun remplacé
  (entités de l'onglet d'origine intactes) ; `openPaths([3 Gerber])` → **1 onglet, 3 couches** (inchangé) ;
  `openPaths([board.vkd, notes.xyz])` → **1 onglet ouvert + refus nommé**, aucune modale
  (`activeModalWidget()==nullptr`), document en cours intact ; et un `.txt` non-perçage ne force pas le
  kit. Le cas `SchDoc` réel est un `QSKIP` nommé quand le vault n'est pas monté (donc vert en CI).
- **`scripts/gui-smoke.sh` : 562 vérifications, ALL GREEN.** Son bloc `gerber-multi` épinglait l'ANCIEN
  contrat (« une sélection mixte est refusée en bloc ») ; il est mis à jour, et l'assertion est **plus
  forte** (4 vérifications au lieu de 3) : le membre fab **s'ouvre** (son propre onglet), le membre non-fab
  est **nommé dans la barre de commandes**, le refus **n'ajoute aucun onglet**, et le document qui était
  devant garde ses **4 entités** — aucun test relâché.
- **`scripts/gui-open-multi-proof.sh` (nouveau) : 9/9 sur le binaire de RELEASE**, le geste exact dans un
  seul appel `connect open <PcbDoc> <SchDoc>` : `tabs=3, actif=2`, onglet `pcb` **1519 entités**, onglet
  `schematic` **1062 entités** ; puis `connect open <PcbDoc> <notes.xyz>` → `tabs 3 → 4` (le refus
  n'ajoute rien) et la barre de commandes porte `! unsupported file type: …/notes.xyz` ; **MainPID
  inchangé, unité `active`, ping OK** — le geste ne tue plus le processus. Capture de la fenêtre entière
  avec la barre d'onglets : `/tmp/open-multi-proof/two-tabs.png`. `scripts/gui-tabs-proof.sh` (le harnais
  de la carte précédente) reste **15/15** : aucune régression des onglets.

**Livraison.** Branche `bigb/open-multi-by-content`, commit `a4c213f` (11 fichiers, +890/−89), fusion
`--no-ff` sur `main` → **`2a506ea`** poussé, `git log --oneline -1 origin/main` vérifié. Le binaire de
release a été reconstruit APRÈS le correctif (`build/release/gui/vikicad`, 2026-12-06 15:13) : c'est celui
que lance `~/.local/bin/vikicad`.

**Pour Lex.** Le correctif est dans `build/release` : **fermer puis relancer VikiCAD** — la fenêtre
ouverte continue de faire tourner l'ancienne image, c'est pour ça qu'un correctif compilé « ne change
rien » tant que le processus n'est pas relancé. Ensuite File > Open, deux fichiers sélectionnés : deux
onglets, et un fichier illisible est nommé dans la barre de commandes au lieu de fermer le logiciel.

**Ce qui reste ouvert (hors périmètre).** Le glisser-déposer d'une sélection de documents garde le
contrat du dépôt (« le premier remplace, les suivants s'ajoutent ») ; le geste de LEX (glisser une
composante de schéma à la souris) est la carte `t_c6b2fa73`, chaînée derrière celle-ci.

---

## 2026-12-02 — GUI : plusieurs documents ouverts, en onglets (schéma + PCB côte à côte, Ctrl+Tab) (carte `t_f8cdf536`) ✅

**Mandat.** Lex : « je ne peux pas ouvrir deux fichiers en même temps (un schéma et son PCB associé par
exemple), sauf gerbers ». **Arbitrage de Lex (2026-12-02) : option A — onglets de documents.** Le corps de
la carte mesurait l'existant : un seul emplacement `std::unique_ptr<Document> m_doc`, **162 références**
dans `gui/MainWindow.cpp`, toutes les écritures passant déjà par `adoptDocument()` (1 canevas, 1 vue OCCT,
7 panneaux, 1 `CommandContext` + 1 `CommandProcessor`) ; l'état de session porté par la FENÊTRE
(`m_selection`, `m_ctx`, `m_processor`, `m_savedStateId`, `m_docSourcePath`) et le cadrage privé dans
`CanvasWidget`.

**Livré.**

- **`MainWindow::DocumentTab` + `m_tabs`** : `m_doc` / `m_selection` / `m_ctx` / `m_processor` /
  `m_savedStateId` / `m_docSourcePath` **restent le document ACTIF** — les 162 références n'ont pas bougé.
  Chaque onglet PARQUE sa copie de cet état (document, sélection, contexte, processeur, état d'undo, chemin
  source) **et son cadrage** (centre, échelle, miroir). Bascule = `parkActiveTab()` → `pullTabState()` →
  `installActiveSession()` (le corps d'`adoptDocument`, extrait) : 1 canevas, 1 vue OCCT, les 7 panneaux,
  le masque, le pont de lien. Un onglet neuf (`openDocumentTab`) refait `markLoaded()`, donc **un Ctrl+Z
  après ouverture n'efface pas le document** — la règle de `t_f8ea33cf` est préservée par onglet.
- **La barre est un `QTabBar`, pas un `QTabWidget`** — et c'est mesuré, pas un raccourci : un `QTabWidget`
  exige **un widget par page**, or les documents PARTAGENT le même canevas et le même stack OCCT (c'est ce
  qui garde les panneaux et les références uniques). Mêmes signaux (`currentChanged`,
  `tabCloseRequested`), même surface au-dessus de `m_viewStack` ; le commentaire du champ et cette entrée
  disent pourquoi. La barre est **masquée tant qu'un seul document est ouvert** (rien à naviguer, et toutes
  les captures mono-document — refdiff Gerber, preuves existantes — gardent leur géométrie validée) ; elle
  apparaît avec le deuxième document.
- **Navigation** : `Ctrl+Tab` / `Ctrl+Shift+Tab` / `Ctrl+F4` viennent de la **table `core/cmd/Keymap.cpp`**
  (nouvelles lignes `doc.tab.next|prev|close`, `installedBy="window"` : la table possède la combinaison et
  la rend rebindable, la fenêtre installe le `QShortcut`). Les combinaisons sont **lues** dans la page
  Altium « Shortcuts » (pas inventées) : « Ctrl+Tab — Cycle forward to the next open tabbed document »,
  « Shift+Ctrl+Tab — Cycle backward… », « Ctrl+F4 — Close the active document ». **Écart assumé et nommé** :
  la carte suggérait aussi Ctrl+PgUp/PgDn ; la page PCB d'Altium les donne à « 400% magnification » et
  « display all design objects » — ce sont des touches de VUE documentées, les lier aux onglets les volerait.
- **Ouverture en onglet** : `File > Open`, `Ctrl+N`, le verbe IPC `open`, les imports (DXF/EAGLE/STEP/
  IGES/STL, kit Gerber dossier ou sélection) passent par `openDocumentTab()` (`OpenMode::NewTab`). **Le
  glisser-déposer garde son contrat livré** (`t_59a9787d`) : `OpenMode::ReplaceActive` — un dépôt remplace
  le document actif derrière la même garde, et les 18 cas de `gui-drop-proof.sh` restent verts. Le panneau
  **compagnon** sch↔pcb reste tel quel (la vue côte à côte) ; le split par onglet est hors périmètre.
- **Fermeture** : par onglet (le X de la barre, `Ctrl+F4`, ou `tab close`) derrière la **même garde** que
  File>Open (`maybeSaveBeforeDiscard`) ; en IPC la garde **ne dialogue pas** : la fermeture est REFUSÉE avec
  `tab N (nom) has unsaved changes`. Fermer le dernier onglet laisse un document vide neuf (la fenêtre ne
  vit pas sans document). **Fermer la FENÊTRE demande tous les onglets** en un seul dialogue
  (Save/Discard/Cancel), plus seulement celui qui est devant.
- **Surface headless** : `query ui` publie `tabs:[{index,active,path,title,modified,mode}]`, `activeTab`,
  `tabBarVisible` et `tabKeys` (les combinaisons lues dans la table) ; verbes IPC `tab open FILE` /
  `tab activate N` / `tab close [N]` / `tab list` (`cli/main.cpp`), où `activate` répond avec la
  **sélection** et la **caméra** de l'onglet restauré — une restitution est une mesure, pas une affirmation.
- **Tests** : `tests/gui/test_tabs.cpp` (nouvel exécutable `vikicad-gui-tabs-tests`, Qt6::Test, QPA
  offscreen, **8 cas**) construit la vraie fenêtre : 2 documents → 2 onglets (le premier toujours ouvert),
  aller-retour qui rend **sélection ET cadrage** (centre + px/mm identiques), fermeture d'un onglet modifié
  refusée en IPC puis acceptée après `save`, dernier onglet → document vide neuf, et **Ctrl+Tab /
  Ctrl+Shift+Tab réellement tapés** (`QTest::keyClick`) qui changent d'onglet.
- **Preuves** : build rc=0 ; suite **928 cas · 919 verts · 9 sautés · 27 563 assertions · 0 échec**
  (`+18` assertions = les 3 nouvelles lignes de keymap, chacune vérifiée) ; `ctest` GUI **2/2** ;
  `scripts/gui-smoke.sh` **561/561 ALL GREEN** ; `scripts/gerber-ref-diff.sh` **ALL GREEN (32 couches)** —
  la géométrie mono-document est intacte ; `scripts/gui-tabs-proof.sh` (nouveau, xvfb) **15/15** sur
  la **vraie paire** S5M0PCBA1 (`board.vkd` + `S5M0PCBA1.SchDoc`) : 2 onglets, modes pcb/schematic,
  aller-retour cadrage `7.802285113 | 136.437636700 | 33.056050728` identique, fermeture refusée
  « unsaved changes », barre masquée à un document ; capture `/tmp/tabs-proof/two-tabs.png`
  (sha256 `3089ec47a69da6739c075e3d7a74f9654f921eb2d750cf9079c5fe5735ddae91`).
  **Fusion** : `7fb8c75` (branche `bigb/gui-tabs`) → `main` = **`3246d78`** (`merge --no-ff`), poussé.

**Pièges mesurés.**

- **`Document::addChangeListener` ne se retire pas** : adopter deux fois le même document (partir, revenir)
  posait un SECOND listener, donc deux rafraîchissements de chaque panneau par changement. Le listener est
  installé **une fois par objet `Document`** (`m_watchedDocs`), et il ignore les changements d'un document
  qui n'est pas le document actif.
- **Le `CommandContext` lie `SelectionSet&` — celui de la FENÊTRE** (c'est ce qui permet aux panneaux et au
  canevas de lire `m_selection` sans bouger). Un onglet parqué doit donc **copier le CONTENU** de la
  sélection, pas garder une référence : à la restauration, le contexte retrouve le même objet, rempli.
- **`QTabBar::removeTab` émet `currentChanged`** : fermer un onglet actif peut rappeler `activateTab()`
  pendant qu'on détruit son état. La fermeture bloque les signaux de la barre et détruit dans l'ordre
  **processeur → contexte → document** (le contexte porte une référence au document).
- **La géométrie d'une capture dépend du cadre** : ajouter une barre toujours visible aurait changé la
  hauteur du canevas et donc le zoom d'ajustement de **toutes** les captures mono-document (le refdiff
  Gerber est sensible : 55 px de largeur avaient déjà fait bouger un dhash de 219 à 266). La barre masquée
  à un document garde ces preuves intactes ; `updateTabBar()` applique la nouvelle géométrie
  (`layout()->activate()`) AVANT qu'un cadrage neuf ne lise `size()`.

---

## 2026-12-02 — GUI : le glisser-déposer d'un fichier sur la fenêtre (schéma, PCB, `.vkd`, DXF, STEP, kit Gerber) (carte `t_59a9787d`) ✅

**Mandat.** Lex : « le drag-drop en sch… ça marche juste pas ». Constat mesuré : `grep -rn
"setAcceptDrops|dropEvent|dragEnterEvent|QDropEvent" gui/ core/` → **0 résultat**. Qt n'était jamais mis
en position d'accepter un dépôt, donc **aucun** format ne marchait — pas seulement le schéma, et pas un
bug de sélection : il n'y avait pas de code du tout.

**Livré.**

- **`setAcceptDrops(true)`** sur `MainWindow` + `dragEnterEvent` / `dragMoveEvent` / `dropEvent`. La
  **porte** du drag est la table d'extensions de `loadFile()` (`.vkd .dxf .dwg .step .stp .igs .iges
  .stl .brd .sch .lbr .pcbdoc .schdoc`, les sorties fab `.gtl … .tap`, un dossier = kit) plus le sniff de
  contenu (`looksLikeGerberOrExcellon`) qui attrape un Gerber renommé. Un payload **sans rien d'ouvrable
  est ignoré** (le curseur dit « non ») au lieu de promettre un chargement qui finirait en « unsupported
  file type ».
- **`dropPaths(QStringList, interactive)`** : le **seul** entonnoir, appelé par `dropEvent` **et** par le
  nouveau verbe IPC **`drop`** (`connect drop PATH...`), donc un agent prouve sans souris ce qu'un geste
  fait. Règle du compagnon : **un seul** fichier dont le côté (`pcb::sideOf`, lu sur les tags `sch.*`/
  `pcb.*`) est **l'opposé** du document ouvert ouvre le **panneau compagnon** au lieu de remplacer la
  planche ; tout le reste **remplace** le document via `openPaths()` derrière la garde
  `maybeSaveBeforeDiscard` déjà en place. Le fichier n'est lu qu'**une fois** : `adoptCompanion()` a été
  extrait d'`openCompanion()` pour adopter un document déjà lu (une planche de 100 Mo ne se parse pas
  deux fois pour être jetée).
- **Retour toujours visible** : `drop: N fichier(s) → …`, `→ refusé — <raison>` ou `→ annulé — …` dans
  la barre de commandes, et le **même texte** dans le champ `message` de la réponse IPC. En IPC, un
  document modifié est **refusé avec sa raison**, jamais un dialogue (règle déjà posée pour `open`).
- **Harnais de test GUI** : les sources de `gui/` passent dans une bibliothèque statique **`vikicad_gui`**
  (`vikicad` = `main.cpp` + la lib, une seule définition de la fenêtre), et `tests/gui/test_drop.cpp`
  (Qt6::Test, QPA `offscreen`) construit la **vraie** fenêtre et poste de vrais `QDragEnterEvent`/
  `QDropEvent` avec des URLs locales : feuille sur planche → compagnon ; `.vkd` → remplacement ; 3 Gerber
  → **un** document 3 couches ; fichier inouvrable → refus à la porte **et** raison nommée sur un payload
  mixte ; plus le verbe IPC `drop`. `ctest` le ramasse (`vikicad-gui-tests`, test n° 929). Si Qt6Test
  manque, le test est sauté avec un avertissement — un module de test absent ne casse pas le produit.
- **`docs/AGENT.md`** : le verbe `drop` dans la table des méthodes (règle du compagnon, garde, champ
  `message`) et une ligne « Drag a file … from the file manager » dans le tableau des jumeaux headless.

**Pièges mesurés, et ce qu'ils ont changé.**

- **Un `QDropEvent` posté sans le `DragEnter` qui le précède n'arrive jamais au widget** — mesuré : les
  trois cas qui n'envoyaient que le `Drop` échouaient sur `drop.isAccepted()`, celui qui envoyait
  `DragEnter` puis `Drop` passait. La cause est dans Qt 6.10 (`qwidgetwindow.cpp`, lu) :
  `handleDropEvent` ignore le dépôt quand `m_dragTarget` est nul, et `m_dragTarget` n'est posé que par
  `handleDragEnterEvent`. Un harnais de drop doit donc rejouer les **deux moitiés** du geste — c'est
  aussi ce que fait un vrai glisser.
- **La fenêtre n'a pas besoin d'un `setAcceptDrops` par enfant** : `findDnDTarget()` (même fichier)
  remonte du widget sous le curseur jusqu'au premier ancêtre qui accepte — un dépôt sur le canevas, un
  panneau ou la barre d'état arrive donc à `MainWindow`.
- **La règle du compagnon force une lecture avant de décider** : savoir si le fichier déposé est « l'autre
  côté » demande de l'avoir lu. Sans le découpage d'`adoptCompanion()`, ou bien on lisait deux fois, ou
  bien on remplaçait le document avant de savoir qu'il fallait l'ouvrir à côté. Le compagnon garde sa
  règle existante (même côté refusé, côté `None` refusé) : un `.vkd` de dessin déposé remplace, il
  n'ouvre pas un panneau.
- **Un document importé est « modifié » par construction** (`markNeverSaved`) : la preuve IPC ouvre donc
  un `.vkd` avant les dépôts de remplacement — et le refus sur le kit fraîchement importé
  (`the open document has unsaved changes`) est précisément la garde qui fonctionne, pas un défaut.

**Preuve.** `vikicad-gui-tests` : **7 passés / 0 échec** (init + 5 cas + cleanup, 561 ms). Suite cœur :
**928 cas · 919 verts · 9 sautés · 27 545 assertions · 0 échec, rc=0** — identique à la baseline, le
split CMake ne casse rien. `scripts/gui-drop-proof.sh` (Xvfb 1600×1000, socket privé, PID de l'unité
vérifié) : **18 pass / 0 fail** — planche `.vkd` réelle (1519 entités) ouverte, `drop` du vrai
`S5M0PCBA1.SchDoc` → `mode.companion{open:true, side:"sheet", path:…}` et titre `VikiCAD — PCB —
board.vkd` lu dans X ; `drop` d'un `.vkd` → `mode.doc=drawing` + titre `VikiCAD — DESSIN —
drawing.vkd` ; `drop` de `GTL+GBL+GTS` réels → `query layers = 3` et `Gerber kit: 3 file(s)` ; `.xyz` →
erreur nommée + ligne `refusé` ; document modifié → `annulé — modifications non enregistrées` et le kit
reste ouvert (3 couches). Capture `~/computer/captures/gui-drop/companion-two-panes.png`
(sha256 `021c2630…c2efc8fd`) : les deux panneaux côte à côte et la ligne `drop: 1 fichier → compagnon
(sheet) — S5M0PCBA1.SchDoc` dans la barre de commandes. `scripts/gui-smoke.sh` : **ALL GREEN, 561
vérifications** — la fenêtre lancée reste celle d'avant le split.


## 2026-12-02 — GUI : le chip de mode (2D / SCHÉMA / PCB / 3D) et la navigation entre les vues (carte `t_dbb9537f`) ✅

**Mandat.** Lex : « je ne vois pas comment savoir dans quel mode je suis (2D, schéma, PCB, 3D), ni
comment naviguer d'un à l'autre ». Constat mesuré sur `0079bbb` : la barre d'état ne portait que
coordonnées, survol, sketche, SNAP/GRID/ORTHO/POLAR, le bouton `3D` et les unités — **aucun libellé de
mode** ; le titre ne disait que le chemin ; et le panneau compagnon sch↔pcb (E5) n'était atteignable que
par *View ▸ Open the other side of the link…*.

**Livré.**

- **`pcb::modeLabel(DocSide, bool is3d)`** (`core/pcb/CrossSelect`, à côté de `sideOf`/`sideName`), avec
  `modeDocKey()` : une **fonction pure**, donc le chip, le titre, la légende du canevas et `query ui`
  lisent le même mot au lieu de trois ternaires qui divergent. `DESSIN` / `SCHÉMA` / `PCB`, préfixés
  `3D — ` quand le panneau 3D est celui qu'on voit.
- **Le chip** (`modeChip`, un `QToolButton` à menu, dans la barre d'état **avant SNAP**) : son texte EST
  le mode, et son menu est le hub de navigation — `2D`, `3D` (grisé avec sa raison quand le document n'a
  rien de 3D), `Ouvrir l'autre côté du lien…`, `Fermer le panneau compagnon`, et le **nom des deux
  fichiers** quand le lien est ouvert. `View ▸ Open the other side…` appelle la **même** routine
  (`openCompanionDialog`), il n'y a pas deux surfaces qui peuvent diverger.
- **Titre** : `VikiCAD — <MODE> — <fichier> *`. La version quitte le titre : elle répondait à une question
  que personne ne pose en dessinant, le mode est celle qu'on se pose.
- **`query ui`** publie `mode{doc:"drawing|schematic|pcb", view:"2d|3d", label, companion{open,side,path}}`
  et `modeChipRect` (le chip est cliquable par un pilote — sous Xvfb un raccourci ne part pas, un clic si).
  `view` est lu sur la **pile de vues** (`m_viewStack->currentWidget() == m_occtView`), pas sur l'état du
  bouton : c'est le panneau que le lecteur voit.
- **Keymap** (`core/cmd/Keymap.cpp`, section *Viewing the Board* de la doc Altium, lue le 2026-12-02) :
  `view.2d` = `2`, `view.2d.keep` = `Ctrl+Alt+2`, `view.3d` = `Ctrl+Alt+3` — toutes **lues**, aucune
  inventée. Le `3` nu d'Altium est un **écart nommé** (`view.3d.plain`) : pendant `PCBROUTE` c'est déjà la
  source de largeur (`pcb.route.width.mode`), et une table à un seul espace de noms ne peut pas porter deux
  actions sur une combinaison (aucune ne partirait). `docs/KEYMAP.md` porte l'écart et la source.

**Pièges mesurés, et ce qu'ils ont changé.**

- **« untitled » sur un document importé** : le titre prenait `Document::filePath()`, vide pour un
  `.SchDoc`/`.dxf` (jamais réécrits) — le titre disait donc « untitled » d'un fichier qu'on venait
  d'ouvrir par son nom. `m_docSourcePath` (déjà tenu pour les légendes) le nomme maintenant ; mesuré par
  `xdotool getwindowname` : `VikiCAD — SCHÉMA — S5M0PCBA1.SchDoc *`.
- **La légende du canevas appelait « PCB » tout ce qui n'était pas une feuille** : un `.dxf` s'annonçait
  comme une planche. Elle lit `modeLabel` aussi — c'est le même mot partout, ou ce n'est pas un repère.
- **`3D` grisé sur une planche sans corps 3D** : la première règle (« des solides » = des entités `solid`)
  grisait le panneau sur `S5M0PCBA1` — 1519 entités importées, **zéro** `solid`, alors que `PCB3D` extrude
  la planche elle-même (LIB-8/11/12). Une planche `DocSide::Board` qualifie donc toujours ; un dessin a
  besoin d'un vrai solide ; une feuille n'a ni l'un ni l'autre.

**Preuve.** `vikicad-tests` : **928 cas · 919 verts · 9 sautés · 27 545 assertions · 0 échec, rc=0**
(les 24 sautés de la baseline documentée sont les kits PCB ; ils sont **présents** sur BigB, d'où la
population plus grande — le cas `[mode]` en compte 13 à lui seul). `scripts/gui-mode-chip-proof.sh`
(Xvfb 1600×1000, socket privé, PID de l'unité vérifié) : **17 pass / 0 fail** — `query ui` conforme sur
planche `.vkd`, feuille `.SchDoc`, dessin `.dxf` et planche en 3D, **titres lus dans X** pour les quatre,
retour 3D → 2D, chip **cliqué**, captures `statusbar.png` (chip `PCB ▾` avant SNAP, POLAR/3D/mm visibles)
et `mode-menu-crop.png` (le menu : `✓ 2D`, `3D`, `Ouvrir l'autre côté du lien…`, `Fermer le panneau
compagnon` grisé). `scripts/gui-smoke.sh` : **ALL GREEN, 561 vérifications** (552 + les **9** du chip
ajoutées au harnais permanent — `mode.doc/label/view/companion` sur le document neuf, sur la planche
S5M0PCBA1 et après `view3d on`, plus le rectangle cliquable du chip).

**Fichiers.** `core/pcb/CrossSelect.{h,cpp}` · `core/cmd/Keymap.cpp` · `core/cmd/CommandsKeys.cpp`
(le rapport `KEYS` distingue « installé par la fenêtre » de « nourri au geste ») · `gui/MainWindow.{h,cpp}` ·
`tests/test_crossselect.cpp` · `docs/KEYMAP.md` · `docs/AGENT.md` · `scripts/gui-mode-chip-proof.sh`.

---

## 2026-12-02 — LIB-12 : le perçage dans le modèle (Pads6/Vias6) — le cuivre de PCB3D cesse d'être une borne haute (carte `t_f3ee8c9f`) ✅

**Mandat.** LIB-11 (`t_831754cf`, fusionnée `92112f1`) extrudait le cuivre du board et butait sur un fait
mesuré : le `.vkd` ne portait **aucun perçage** (202 pastilles et 113 vias sans `pcb.drill` sur
S5M0PCBA1), donc le cuivre était extrudé **plein** — une borne haute là où il y a un trou. Le chemin de
soustraction existait déjà (`Copper3d`, testé) ; il attendait la donnée. Cette carte la lui donne, à
l'import, et la fait suivre au writer.

**Les offsets, MESURÉS.** Pads6 sous-record 5 : le trou est à **+45** (i32 × 2.54e-5 mm, entre `botsize`
+37 et `topshape` +49). Vias6 : à **+25** (entre le diamètre +21 et les octets de couche +29/+30). Deux
recoupements concordants, et c'est ce qui fait la preuve :

- le parseur de **KiCad 9** (`altium_parser_pcb.cpp`, `APAD6` / `AVIA6`) lit exactement ces champs-là ;
- le **rapport NC du kit** (`S5M0PCBA1.DRR`, `S5M0PCBB1.DRR`, écrit par le même outil que le board) tombe
  **outil par outil** sur l'histogramme lu aux deux offsets, sur les deux cartes :
  `A1 0.3×64 0.3048×49 0.7×4 0.78×36 0.9×18 1.02×3 2.3×4 2.4×2 (NPTH) 4.5×2 = Totals 182` (= 69
  pastilles percées + 113 vias) ; `B1 0.3×58 0.3048×220 1.0×4 1.02×30 1.5×6 2.0×4 2.3×4 3.0×4 = Totals
  330` (= 52 + 278). Le `.TXT` ASCII du même kit ne liste que 176 / 281 lignes — il perd des coups ; le
  `.DRR` est le tableau qui colle au document, objet pour objet.

**Livré.**

- **Import (`io/PcbDocIo.cpp`)** : `pcb.drill` (mm) posé sur la pastille et sur le via qui énoncent un
  trou — **69 + 113** sur S5M0PCBA1, **52 + 278** sur S5M0PCBB1 ; une pastille SMD (133 / 171) n'énonce
  rien et ne porte pas la clé. Deux avertissements nomment les comptes (et ceux qui n'énoncent rien).
  Limite dite : le trou est porté comme un **diamètre rond** — les deux cartes n'énoncent que des trous
  ronds, leur `.DRR` le dit outil par outil ; un trou oblong (forme en sous-record 6) n'est pas distingué.
- **Writer (`io/PcbDocWriter.cpp`)** : les **mêmes** octets sont patchés (Pads6 +45, Vias6 +25). Un
  aller-retour sans édition ne réécrit **aucun** record et rend les flux **identiques** ; un via créé par
  l'éditeur — bâti par **clone** d'un donneur — écrit le trou qu'il **reçoit**, pas celui du donneur ; et
  un trou que le document perdrait est **nommé** (« written as 0, and the export says so »), jamais
  silencieux.
- **`pcb/Copper3d.cpp`** : le perçage est soustrait **deux fois** — le barillet perd le cylindre sur tout
  son z-span, et **chaque film perd le disque** (coupe OCCT de la face par le même cylindre). Sans le
  second, les films ne bougeaient pas d'un mm³ et l'aire restait la borne haute que la carte devait
  terminer. Nouveaux compteurs par couche (`drilled`, `drillArea`) et au total (`drillVolume`,
  `consumedByDrill` + détail nommé), exposés en JSON.
- **Cas mesuré, nommé** : **2 pastilles** — les NPTH 2.4 mm de `to_BB1`, dessinées 2.4 mm rond — ont un
  perçage **aussi large que leur cuivre**. La coupe ne laisse rien : aucun solide n'est ajouté (739 au
  lieu de 741), elles sont comptées et nommées, et leur couche **continue de les compter** — le Gerber
  les flashe aussi, donc le contrôle indépendant 297 / 200 tient.

**Mesures (S5M0PCBA1, `PCB3D COPPER`, perçage retiré).**

| | LIB-11 (plein) | LIB-12 (percé) | écart |
|---|---|---|---|
| film TOP (union) | 125.0841 mm³ | **122.1324 mm³** | −2.9517 |
| film BOTTOM (union) | 123.9347 mm³ | **120.8968 mm³** | −3.0379 |
| aire TOP / BOTTOM | 3517.551 / 3485.229 mm² | **3434.544 / 3399.797 mm²** | −83.0067 / −85.4325 |
| solides mesurés | 341.4970 mm³ | **294.0966 mm³** | **−47.4003** = Σ(π r² × 0.4826) |
| objets extrudés / solides | 741 / 741 | **739 / 739** | −2 (perçage = cuivre) |

`drillVolume` = **47.4003 mm³** (Σ π r² × portée), `drillArea` = **98.2187 mm²** par couche (Σ π r² des
182 trous). L'union ne perd pas 98.2187 mais **83.0067 / 85.4325 mm²** : le reste des disques tombe là
où un autre objet ferme déjà le cuivre — c'est la fusion qui tranche, et l'écart est cité plutôt que
lissé. Second board (S5M0PCBB1) : **330** trous, `drillVolume` 193.8000 mm³, films **157.5724 →
154.3769** et **152.0665 → 148.8471 mm³**, **888** solides (4 pastilles NPTH 3.0 mm de `U1_ESP32-V1`
sont consommées par leur perçage, comptées et nommées) — et son propre Gerber tombe juste : 140 + 278 =
**418** flashes `.GTL`, 135 + 278 = **413** `.GBL`.

**Conséquence assumée : le digest d'import bouge.** `882dc44f…c5d0906` → **`9e7a4b0c…a0fda37`**, par
**tags seulement** : 182 entités gagnent la clé `pcb.drill`, la géométrie et le nombre d'entités (1519)
ne bougent pas, et les compteurs du DRC non plus. L'épingle `tests/test_pcb_padstack.cpp` est **mise à
jour** (pas supprimée) avec la raison écrite à côté ; les citations antérieures de `882dc44f…` (DEVLOG
daté, § ECO/UNDO/DRAG d'`AGENT.md`) sont les valeurs d'alors et sont annotées comme telles.

**Preuves.** `scripts/pcb3d-proof.sh` en **release**, fenêtre comprise : **97 vérifications TOUT VERT**
(80 hors fenêtre), dont deux contrôles indépendants — le `.DRR` du kit (`Totals 182` = `holesKnown`) et
les flashes Gerber (297 / 200 = pastilles + vias par couche) — et la capture TOP qui passe au rouge de la
couche 1 (`140.0/96.2/94.4`, le perçage compris) ; suite debug **927 cas · 918 verts · 9 sautés ·
27 508 assertions · 0 échec** ; builds `build/debug` et `build/release` rc=0. Cas de test ajoutés :
import (comptes + histogramme des 9 outils), writer (aller-retour sans édition, un trou édité de chaque
sorte, un via créé qui écrit **son** trou, et un trou que le document ne connaît pas qui est **porté** au
lieu d'être effacé), copper (le film perd le disque ; sur le board réel : 182 trous, films et solides
ci-dessus).

---

## 2026-12-01 — LIB-11 : le board en 3D, niveau 2 — le cuivre extrudé (pistes, pastilles, vias, plans) (carte `t_831754cf`) ✅

**Mandat.** LIB-8 (carte `t_7b7fd867`) avait livré le niveau 1 — substrate extrudé depuis `Board6`,
composants placés — et **nommé le cuivre hors carte** comme niveau 2. Cette carte le ferme : `PCB3D
COPPER` extrude le cuivre du board « sur la bonne face et la bonne cote ».

**Livré.**

- **`pcb/Copper3d.{h,cpp}`** : le cuivre se lit **sur les objets du board**, pas sur une image. Chaque
  `pcb.role` a sa géométrie, et chacune vient de la fonction que le projet emploie déjà ailleurs :

  | rôle | ce qui est extrudé | d'où |
  |---|---|---|
  | `track` / `arc` | la largeur balayée ronde (l'ouverture ronde du Gerber) : un **stade** exact par segment (2 lignes + 2 demi-cercles) — pas de booléen pour une piste à 2 sommets | `PolylineEntity::width` + sommets ; arcs déjà aplatis en 16 segments |
  | `pad` | sa **vraie forme sur CETTE couche** (rect / octogone / ovale / cercle), table `pcb.padstack` respectée | `pcb::padGeometry` — **la fonction du DRC** |
  | `via` | barillet sur la portée de `pcb.via_layers` | rayon + portée du fichier |
  | `fill` | le rectangle fermé | 4 sommets |
  | `region` | l'îlot **moins les `region_hole` qu'il contient** | anneau + containment (règle du writer) |

- **Où les films se posent (décision écrite)** : le substrat est `z ∈ [−t, 0]` et le `.vkd` porte le
  board comme **une** épaisseur (masque compris), sans interface cuivre/masque — un cuivre enterré serait
  invisible, or c'est l'objet de la couche. Donc cuivre de dessus **posé** sur `z ∈ [0, +t_cu]`, cuivre de
  dessous sous `z = −t`, couche interne **à la place que l'empilage énonce** (enterrée, dite). `t_cu` =
  l'épaisseur de cuivre de l'empilage (1.4 mil = **0.035560 mm**), défaut 0.035 mm nommé. Une pastille sur
  le code 74 et **tout** via sont **un seul solide** d'un film à l'autre : le cuivre passe l'épaisseur.
- **La règle des couches atteintes est sortie de `Drc.cpp`** vers `pcb/LayerTable.h` (`copperLayersFor`) :
  un code cuivre = sa couche, le code 74 = toutes les couches cuivre du board. Le DRC, le CAM et le 3D
  répondent désormais la même chose. Effet mesuré : les **12 pistes tracées sur le code 74** du board de
  référence existent sur **les deux** couches (la 2D ne le montre pas).
- **Couleur** = la palette CAM (`pcbLayerInfo`), donc rouge pour la 1, bleu pour la 32, distincts du
  substrat vert et des corps gris ; **nom STEP** `CU_TOP/TRACK`, `CU_BOTTOM/PAD`, `CU_TOP/VIA`,
  `CU_TOP/REGION`…
- **Refus nommés** : objet à rôle cuivre sur une couche non cuivre (compté par rôle **et** par couche),
  polyligne ouverte de largeur 0, anneau non fermé, évidement orphelin, polyligne à arcs `bulge` (refusée,
  pas dessinée en cordes).
- **`PCB3D … COPPER`** (`cmd/CommandsPcb3d.cpp`), rapport texte **et** JSON (par couche : familles,
  évidements, brut, union, aire, z, placement ; au total : solides mesurés, recouvrement, boîte). Sans le
  mot `COPPER`, la commande rend **exactement** le modèle de LIB-8 — et c'est un cas de test.
- **`tests/test_pcb3d.cpp`** : 4 cas, 152 assertions (une planche synthétique dont chaque volume est
  calculable à la main, un perçage énoncé, une table par couche, le board réel, et « sans COPPER = LIB-8 »).
  **`scripts/pcb3d-proof.sh`** : 35 → **84 vérifications**. `docs/AGENT.md` § LIB-11, `CHANGELOG.md`.

**Preuves mesurées** (`S5M0PCBA1.PcbDoc`, sha256 `54c49d8b…add0e9` inchangé, digest du `.vkd` importé
`882dc44f…c5d0906` **identique avant/après**, hors session et dans la fenêtre).

- **Objets** : 1147 à rôle cuivre (pistes 790 dont 12 sur le code 74, arcs 23, pastilles 202, vias 113,
  îlots de plan 19, évidements 274) → **741 extrudés en 741 solides**, **0 refusé**, **406** dessins sur
  couches non cuivre **nommés** (`track on layer 33: 46`, `… 69: 158`, `… 71: 152`, `… 34: 22`, arcs 7/4/11/1,
  régions 4/1).
- **Par couche** : TOP 239 pistes, 184 pastilles (69 traversantes), 113 vias, 3 îlots, 171 évidements ;
  BOTTOM 185 / 87 (69) / 113 / 11 / 103.
- **Volumes** : film brut TOP **128.0529 mm³** → **union 125.0841 mm³** (aire **3517.551 mm²**),
  recouvrement 2.9688 ; BOTTOM **125.4014** → **123.9347 mm³** (aire **3485.229 mm²**), recouvrement
  1.4667. Total films **249.0188 mm³** ; **solides mesurés 341.4970 mm³** (les 69 pastilles traversantes
  et les 113 vias remplissent les 0.41148 mm entre les films). L'union est mesurée sur les profils
  **fusionnés** (un booléen par couche) et chaque objet est confronté à **aire × épaisseur** : **aucun**
  des 741 ne s'en écarte (sinon la ligne serait nommée).
- **Contrôle indépendant** : les flashes `D03` du Gerber de référence — **297** (`.GTL`) / **200** (`.GBL`)
  — tombent **exactement** sur pastilles + vias par couche (184 + 113 ; 87 + 113).
- **Boîte** : cuivre `90.0254 × 50.0254 × 0.4826`, `z ∈ [−0.447040, +0.035560]` — le board **plus
  0.0127 mm de chaque côté** (demi-largeur d'une piste de 1 mil tracée sur l'arête) ; le substrat reste
  **90.000 × 50.000**. **Correction de LIB-8** : son `90.0877 × 50.0254` prenait aussi un **dessin de
  couche mécanique** ; sur les couches de cuivre c'est `90.0254 × 50.0254` (dit dans AGENT § LIB-8).
- **Second board** (`S5M0PCBB1`, sha256 `a93fb7e9…74ba`, 1.601440 mm, 4 arcs de contour) : 1341 objets,
  **892 solides**, 449 dessins nommés, **4 arcs de cuivre par couche**, films **157.5724 / 152.0665 mm³**,
  boîte `98.0254 × 53.0254`, `z ∈ [−1.6370, +0.0356]`, STEP 45 MB (noms vérifiés).
- **Les limites, nommées** : le document **ne porte aucun perçage** (`query --entities` : `pcb.role`,
  `pcb.layer`, `pcb.net`, `pcb.padstack`, `pcb.via_layers` sur les 202 pastilles et 113 vias, **pas de
  trou**) → pastilles et vias extrudés **pleins**, cuivre = borne haute, et le chemin `pcb.drill` est
  implémenté (soustraction) pour le jour où la donnée arrivera — la porter est une **carte à part** (cela
  change le digest d'import épinglé par `test_pcb_padstack.cpp`).
- **Quatre défauts mesurés en l'écrivant** : profils construits à `zMin` **puis** translatés encore (tout
  solide un `span` trop bas : `−0.89408` au lieu de `−0.44704`) ; évidement OCCT **enroulé comme son îlot**
  = **face supplémentaire** (5 mm² au lieu de 3 pour un îlot 2 × 2 avec un trou 1 × 1 — sens forcé +
  contrôle d'aire) ; `BRepPrimAPI_MakeCylinder::IsDone()` **faux** sur un cylindre qui se construit (le
  perçage énoncé était gardé — la bonne question est `Shape().IsNull()`) ; les 12 pistes du code 74.
- **Harnais** : `scripts/pcb3d-proof.sh --target release` **84/84 TOUT VERT** (rc=0), fenêtre comprise :
  STEP relu **770** solides (1 substrat + 28 corps + 741 cuivre), et la capture TOP qui passe du vert du
  substrat (moyenne R/G/B **78.5/114.8/99.1**) au **rouge de la couche 1** (**141.5/95.8/94.3**),
  **338 503** pixels hors fond, `CLEAR` 5 062.
- **Suite** : 920 → **924 cas · 915 verts · 9 sautés · 27 244 assertions · 0 échec** ; `build/debug` et
  `build/release` rc=0.

## 2026-12-01 — LIB-8 : le board en 3D — substrat extrudé + composants placés, le cuivre nommé hors carte (carte `t_7b7fd867`) ✅

**Mandat.** Second point soulevé par Lex le 2026-12-01 : « tout comme l'ensemble du board pour générer
un rendu 3D ». Mesuré avant d'écrire : aucune commande ne construisait un board — `EXTRUDE`,
`MESH2SOLID`, `MOVE3D`, `ROTATE3D` sont de la 3D mécanique, `occview` affiche des formes OCCT, `StepIo`
exporte. Et le lecteur `.PcbDoc` **sautait `Board6` par son nom** (« les pours de Regions6 délimitent le
board ») : ni contour ni épaisseur n'existaient dans le modèle.

**Livré.**

- **`Board6` est lu** (`core/io/altium/Board6Io.{h,cpp}`) : un record `u32 longueur` + propriétés
  `|CLÉ=VALEUR|`, dont l'objet polygone imbriqué porte les sommets (`KINDn`/`VXn`/`VYn` en mil) et, pour
  un coin arrondi, centre/rayon/angles (`CXn`/`CYn`/`Rn`/`SAn`/`EAn`). Le même flux énonce l'**empilage**
  (`V9_STACK_LAYER<n>_{COPTHICK,DIELHEIGHT,DIELMATERIAL,DIELTYPE}`, l'ancien writer en `LAYER_V8_<n>_*`).
  Un arc n'est aplati (16 segments, la convention du lecteur) qu'après vérification que son centre est à
  `R` de ses deux extrémités et que `SAn`/`EAn` tombent sur leurs angles ; sinon **refus nommé**.
- **Le board est porté par le document** comme objet de design `pcb_board` (`version/outline/stack`),
  journalisé (`Change::Kind::Design`) et persisté dans le `.vkd` : un `.vkd` déplacé garde son contour et
  son épaisseur. Aucune entité ajoutée — dessiner un contour ferait bouger tous les digests.
- **`pcb/Placement3d.{h,cpp}`** : la composition 3D en UN endroit — `M_fp = T(offset)·Rz·Ry·Rx·S` et
  `M_board = T(origine)·Rz(rotation)` et, **face inférieure**, `·Rx(180°)`. `Footprint3d.cpp` l'emploie
  désormais (le `M4` dupliqué disparaît) : la limite que LIB-5 nommait (« la convention du miroir n'est
  pas mesurée ») est **mesurée et appliquée** — voir ci-dessous.
- **`pcb/Board3d.{h,cpp}`** : le substrat (face du contour à `z = 0`, extrudée vers le bas par
  l'épaisseur) + un corps par composant placé, chacun `SolidEntity` tagué `pcb.body3d`/`pcb.comp`/
  `pcb.side`, dans un **document jetable** ; mesures (aire, boîte, volume OCCT **et** aire × épaisseur),
  comptes et listes, corps qui entrent dans le board ou flottent (mm), export STEP optionnel.
- **`PCB3D [<fichier.step>] [THICK <mm>] [CLEAR] [JSON]`** (`cmd/CommandsPcb3d.cpp`) : compose et
  affiche ; capture le **digest avant/après** et refuse de dire `ok` si le document a bougé.
- **La vue** : `cmd/Pcb3dView.h` (crochet, nul en headless) implémenté par la fenêtre et
  `OcctViewWidget` — l'assemblage est un **overlay** (matériau mat : une face vue de face sortait blanche
  avec le matériau OCCT par défaut, mesuré sur la première capture), re-affiché après chaque
  `refreshFrom`, retiré par `PCB3D CLEAR`. Un nouveau document jette l'overlay.
- **`scripts/pcb3d-proof.sh`** (35 vérifications, CLI **et** fenêtre), `tests/test_pcb3d.cpp` (9 cas),
  `docs/AGENT.md` (§ LIB-8), `CHANGELOG.md`.

**Preuves mesurées** (`S5M0PCBA1.PcbDoc`, sha256 `54c49d8b…0e9` inchangé, bibliothèque du harnais :
`R_0603` 1.6×0.8×0.5 mm et `LED_1655` 1.0×2.0×0.6 mm, deux STEP fabriqués par le binaire lui-même).

- **Contour** : `Board6` → 13 sommets dont le 13ᵉ referme le 12ᵉ ⇒ **12**, 0 arc, layer `TOP`,
  **90.000 × 50.000 mm**, aire **3756.000 mm²** (le T étagé : 90×24 + 86×6 + 54×20 — pas sa boîte).
  `S5M0PCBB1` (second board du kit) porte **4 arcs** (19 segments + 4 × 16 + fermeture = **82 sommets**),
  tous acceptés par le contrôle centre/rayon/angles (mesuré : centre à R des deux extrémités à 1e-4 mm,
  angles à 1e-3°) et il compose : **98.000 × 53.000 mm**, aire 4806.960 mm², épaisseur **1.601440 mm**
  (une carte 1.6 mm réelle, noyau FR-4 de 1.51 mm — l'autre référence est une carte fine de 0.41 mm).
- **Épaisseur** : empilage du fichier = 1.4 mil cuivre + 12.6 mil FR-4 + 1.4 mil cuivre + 2 × 0.4 mil
  résine = **16.2 mil = 0.411480 mm**, ventilé couche par couche dans la sortie.
- **Substrat** : volume OCCT **1545.5191 mm³** = aire × épaisseur **1545.5191 mm³** (accord à 1e-6
  relatif), `z [−0.411480, 0]`.
- **Deux mesures du board, et l'écart** : contour **90.000 × 50.000** ; cuivre (pastilles + pistes +
  arcs + vias + régions) **90.0877 × 50.0254** ⇒ **+0.0877 / +0.0254 mm** — le cuivre déborde l'arête
  (une piste de 0.0254 mm posée SUR le contour dépasse de sa demi-largeur). La boîte de l'assemblage est
  **90.0000 × 50.0000 mm** : elle suit le contour, pas le cuivre.
- **Composants** : 49 — **28 placés** (25 `R_0603` + 3 `LED_1655`), **21 sans empreinte dans la
  bibliothèque** (nommés : `VREG_5V, U-A2-Accel, PicKit, VREG-3V3, C8, C3, C102, D10, L_AVG, L_AVD,
  PIC24F, to_BB1, MH1..MH6, TOF_AVG/AVD/AVC`), 0 sans modèle (le harnais n'en fournit qu'avec modèle),
  0 illisible, **4 sur la face inférieure** (`L_AVG, L_AVD, D9, D8`), **0 corps entrant dans le board**.
  Assemblage : `x [85,175] y [10,60] z [−0.600, +0.600]` = 90.0000 × 50.0000 × 1.2000 mm.
- **Le retournement est mesuré sur le board, pas supposé** : `LED_1655` y est trois fois — D7 dessus
  (180°), D8 et D9 dessous (90°). Dé-rotées dans le repère de l'empreinte, les quatre pastilles du
  dessous sont celles du dessus avec **Y nié** (pastille 1 : (−2.45,+1.60) → (−2.45,−1.60)), soit un
  **demi-tour autour de X** ; D8 et D9 donnent le même repère (donc ce n'est pas un accident de pièce).
  L'assertion vit dans `test_pcb3d.cpp` (elle relit les pastilles du document) et se voit dans la capture
  BOTTOM : seuls D8 et D9 dépassent sous le board.
- **Digest** : `882dc44fda37…c5d0906` avant = après, calculé **hors session** (`query --digest` sur le
  `.vkd`) et **dans la fenêtre** (IPC `query digest`), y compris après `PCB3D CLEAR`.
- **STEP** : `519360` octets, **29 solides** relus (substrat + 28 corps), union
  `x [85.000,175.000] y [10.000,60.000] z [−0.600,+0.600]`.
- **La vue** : capture ISO = **153 432** pixels hors fond (board vert + corps gris, 323 teintes) ;
  capture BOTTOM = **342 754** ; après `PCB3D CLEAR`, **5 094** (cube de vue + axes seuls) — la vue
  s'ajoute et se retire, le document ne bouge pas.
- **Suite** : base `origin/main` (`c80c45c`, sans affichage) **907 cas / 898 verts / 9 sautés /
  26 814 assertions** → avec cette carte **917 / 908 / 9 / 26 999** (+10 cas, +185 assertions, 0 échec) ;
  après fusion de LIB-10 (`dd48c89`) **920 / 911 / 9 / 27 092**, 0 échec.
  `scripts/gui-smoke.sh` : **552 vérifications, ALL GREEN**. `build/debug` et `build/release`
  reconstruits ; `scripts/pcb3d-proof.sh --target release` : **35/35**.

**Limites nommées.**

- **Le cuivre extrudé (pistes, vias, plans) est HORS CARTE** : c'est le niveau 2, à ouvrir en carte fille
  quand le niveau 1 est mesuré. Rien n'est bâclé ici.
- Un `.vkd` importé **avant** LIB-8 ne porte pas `pcb_board` : `PCB3D` le **refuse par son nom**
  (« re-import the .PcbDoc ») plutôt que d'inventer un rectangle.
- Un board dont `Board6` énonce un arc incohérent (centre/rayon/angles qui ne tombent pas sur ses
  extrémités) voit son contour **refusé**, pas approximé.
- La bibliothèque du harnais est **synthétique** (deux empreintes aux noms du board) : aucune
  bibliothèque vendeur ne fournit les empreintes de S5M0PCBA1 sur cette machine, et le compte « 21 sans
  empreinte » le dit. Les corps sont donc des boîtes — c'est le **lien** empreinte → modèle → placement
  qui est prouvé, pas la fidélité d'un modèle vendeur.
- `V3d_View::Dump` écrit un **PPM** quelle que soit l'extension : le harnais convertit en PNG (le
  fichier de preuve est bien l'image qu'on ouvre) et le nomme.

## 2026-12-01 — LIB-10 : le courtyard se **lit** sur la couche où le vendeur l'a dessiné, et le rapport la nomme (carte `t_d6156248`) ✅

**Mandat.** LIB-9 avait mesuré sans corriger — décision de convention, pas un bug à réparer d'office :
chez UltraLibrarian la **Mechanical 15 porte le CORPS** et la **Mechanical 16 le COURTYARD**, alors
que `PcbLibFootprint::courtyard()` lisait la 15 par convention. `FOOTCHECK` refusait donc deux bons
paquets réels au titre de leur propre corps (`QFP50P2200X2200X160-144N` : 144 pastilles sur 144 hors
du rectangle ; `524265E` : 10 sur 12). La carte fille portait quatre options chiffrées ; la décision
prise est **C** — lire 15 **et** 16, choisir celui qui contient les pastilles, **nommer** la couche
retenue et celle qu'un repli a écartée — la seule qui réponde juste sur les deux conventions réelles
**et** qui rende le repli auditable.

**La mesure corrige la carte, sur deux points.** Lecture directe des `.PcbLib` (extents des pistes
par couche) et des jumeaux `.kicad_mod` (lignes `F.Fab`/`F.CrtYd`), tous réels :

| Paquet | pastilles | M15 (centre de trait) | M16 | KiCad `F.Fab` | KiCad `F.CrtYd` |
|---|---|---|---|---|---|
| `QFP50P2200X2200X160-144N` | ±11,476 | ±10,000 (5 traits, 0,1) | ±11,725 (4 traits, 0,05) | ±10,000 | ±11,725 |
| `524265E` | x ±21,550 · y ±3,800 | x ±20,900 · y ±2,500 | x ±22,550 · y ±4,800 | identique à M15 | identique à M16 |
| `B2BXHAMLFSN` | x[-3,288;1,925] y[-0,788;2,325] | x[-4,950;2,450] y[-2,350;3,400] | x[-5,950;3,450] y[-3,350;4,400] | identique à M15 | identique à M16 (y retourné) |
| `LDL1117S50R_.IntLib` / `SOT230P700X180-4N` | x ±4,005 · y ±2,765 | x ±4,255 · y ±3,500 | **absente** | — | — |

1. La carte disait la Mechanical 16 « non dessinée » pour `524265E` et `B2BXHAMLFSN` : **faux**, les
   deux la dessinent, et c'est exactement le `F.CrtYd` du jumeau KiCad. C'est ce qui rend l'option
   cohérente : sans 16 dessinée, un repli n'aurait rien à lire.
2. La correspondance est **exacte au centre de trait** (20,000 = `F.Fab`, 23,450 = `F.CrtYd`) ; les
   « 20,10 / 23,50 » de la carte ajoutaient la largeur du trait. Notre `addDrawn` lit les centres de
   trait, ce qui est aussi la convention de KiCad : rien à corriger là.

**Livré.** `PcbLibCourtyard PcbLibFootprint::courtyardRect()` (`io/altium/PcbLibIo.{h,cpp}`) rend le
rectangle **et** sa provenance : `Mechanical 15` (code 71) quand son rectangle contient les pastilles
— la convention d'Altium lui-même — sinon `Mechanical 16` (code 72) quand c'est là que le vendeur l'a
dessiné, `rejectedLayer` nommant alors la 15 écartée ; si aucun des deux ne contient les pastilles,
la 15 est rendue (le défaut documenté) pour que le contrôle **échoue sur un rectangle que le vendeur
a réellement dessiné**, jamais sur une couche choisie par nous. `courtyard()` reste l'ancienne
réponse, réduite au rectangle. Le nom voyage : `courtyard.layer` / `courtyard.rejected_layer` dans
le bloc (`PcbLibBlock.cpp`), `F.CrtYd`/`B.CrtYd` côté KiCad (`KicadModBlock.cpp` — le seul format qui
ÉNONCE son courtyard), deux champs dans le modèle (`FootprintEntry::courtyardLayer`,
`courtyardRejectedLayer`), lus par le bloc, par `index.json` et par `loadFootprint`, publiés par
`FOOTLIB`/`FOOTPRINT`, et rendus par `FOOTCHECK` : `Mechanical 16, x[…] … read on Mechanical 16
(Mechanical 15 does not contain the pads)`.

**Preuves (BigB, 2026-12-01, `CLEARANCE 0.15`, avant = `main` `c80c45c`, après = cette carte).**

| Paquet | avant | après |
|---|---|---|
| `QFP50P2200X2200X160-144N` | `courtyard FAIL 144 of 144 pad(s) outside the courtyard x[-10.000,10.000] …` | `courtyard pass Mechanical 16, x[-11.725,11.725] … tightest margin 0.250 mm; read on Mechanical 16 (Mechanical 15 does not contain the pads)` |
| `524265E` | `courtyard FAIL 10 of 12 pad(s) outside … x[-20.900,20.900] …` | `courtyard pass Mechanical 16, x[-22.550,22.550] y[-4.800,4.800] … margin 1.000 mm; …` |
| `B2BXHAMLFSN` | `courtyard pass x[…] y[…] … margin 0.525 mm` | identique, **plus** `Mechanical 15` nommée, aucun repli |
| `LDL1117S50R_.IntLib` / `SOT230P700X180-4N` | `courtyard pass … margin 0.250 mm` (4/0/1, `ACCEPTED`) | identique, **plus** `Mechanical 15` nommée (4/0/1, `ACCEPTED`) |

Le seul échec qui reste sur les trois paquets UltraLibrarian est `height` (le vendeur n'énonce aucune
hauteur) : fait antérieur, hors périmètre de cette carte, nommé tel quel. `scripts/importlib-proof.sh`
gagne la **section 8** (11 vérifications : les trois paquets, le repli nommé, le rectangle qui contient
les pastilles jamais remplacé, le round-trip par notre écrivain, et l'IntLib Altium qui reste sur 15) ;
le cycle entier rend **59 PASS / 0 FAIL — ALL CHECKS PASSED**. Suite complète :
**910 cas / 901 verts / 9 sautés / 26 907 assertions / 0 échec** (base 907 / 898 / 9 / 26 814 :
+3 cas, +93 assertions — la règle à trois branches, les trois paquets réels, les trois formes de
rapport et le passage par `index.json`).

**Limites nommées.** Un vendeur qui dessinerait autre chose que le courtyard sur 72 serait lu comme
un courtyard : le rapport le dit (couche + marge) mais ne peut pas le deviner — c'est le prix de
l'option C face à l'option D (lire le jumeau KiCad, inutile pour un `.PcbLib` seul). Un `.vkd`
antérieur n'énonce pas la couche : le rapport ne prétend alors rien. `PcbLibWriter` ne dessine aucun
courtyard : il réécrit les traits tels quels (la 16 reste une piste sur 72), donc un export se relit
avec la même réponse — mesuré : `EXPORTPCBLIB` puis ré-import du QFP rend encore `pass Mechanical 16`
(marge 0,250).

**Fichiers.** `core/io/altium/PcbLibIo.{h,cpp}`, `core/io/altium/PcbLibBlock.cpp`,
`core/io/kicad/KicadModBlock.cpp`, `core/io/ComponentLibrary.cpp`, `core/pcb/FootprintLib.{h,cpp}`,
`core/pcb/Footcheck.cpp`, `core/cmd/CommandsFootprint.cpp`, `tests/test_pcblib.cpp`,
`tests/test_footcheck.cpp`, `tests/test_kicadmod.cpp`, `tests/test_importlib.cpp`,
`scripts/importlib-proof.sh`, `docs/AGENT.md`, `CHANGELOG.md`.

## 2026-12-01 — LIB-9 : un trou nu n'est pas un trou plaqué — `pcb.plated` dans le modèle et dans `FOOTCHECK` (carte `t_1fe55f00`) ✅

**Mandat.** LIB-7 avait mesuré le fait sur deux vraies archives UltraLibrarian et l'avait nommé sans le
corriger : la pastille d'un trou de fixation **nu** y est énoncée `0,800 mm` avec un perçage de `1,600`
(resp. `0,650` / `1,300`), et `FOOTCHECK` refusait ces deux bonnes empreintes pour « pas d'anneau de
cuivre » — exactement ce qu'un contrôle ne doit pas faire. Le fait manquait au modèle : le lecteur
`.PcbLib` lisait `PcbLibPad::plated` et le pont le jetait, le lecteur `.kicad_mod` lisait
`KicadPadKind::NpThroughHole` et le pont le jetait aussi.

**Livré.**

- **Le fait est porté par le modèle** : tag `pcb.plated` (`"1"`/`"0"`) sur l'entité pastille, écrit par
  les deux ponts depuis **leur propre vocabulaire** — `PcbLibBlock.cpp` recopie le flag du fichier
  Altium (mesuré : 0 sur les pastilles de surface ET sur les trous nus, 1 sur les traversants
  plaqués), `KicadModBlock.cpp` écrit 0 pour `np_thru_hole` et 1 pour `thru_hole`/`smd`/`connect`.
  `FootprintPad::plated` le relit (`pcb::padPlatedFromTag`), **absent = plaqué** : tout `.vkd`
  antérieur se lit exactement comme avant. `PcbLibWriter` le réécrit (défaut plaqué) et le nomme
  (« N drilled pad(s) are written NON-PLATED ») — sans quoi un export Altium rendrait le trou nu
  plaqué, donc avec un cuivre qui n'existe pas.
- **`FOOTCHECK` distingue les deux cas** (`pcb/Footcheck.cpp`, contrôle `hole`) : un trou plaqué est
  jugé et refusé comme avant ; un trou nu est **nommé** et n'est pas jugé ; si tous les trous sont nus,
  le contrôle rend `n/a` (jamais `pass`, qui prétendrait avoir vérifié un anneau inexistant). La ligne
  dit lequel des deux cas elle a vu.
- **Tests** : `tests/AltiumLibFixture.h` gagne `holeMm`/`plated` (défauts inchangés → fixtures
  identiques au bit près) ; `test_pcblib.cpp` suit le flag lecteur → pont → `FootprintPad` → writer →
  lecteur (digest égal) ; `test_kicadmod.cpp` prouve `np_thru_hole` → `pcb.plated "0"` ;
  `test_footcheck.cpp` couvre mixte / tout-nu / plaqué-encore-refusé.
- `scripts/importlib-proof.sh` : section 7 — les deux paquets réels, et le **round-trip** natif →
  `.PcbLib` → natif (si le writer perdait le flag, le ré-import refuserait le trou).
- `docs/AGENT.md` (les deux vocabulaires, la règle `n/a`), `CHANGELOG.md`.

**Preuves mesurées.**

- `524265E` (archive `div/`), avant : `hole FAIL 2 of 2 … width than their copper` ; après :
  `hole      n/a  2 non-plated hole(s) '11', '12': no annular ring is expected — nothing to judge`.
  Les deux autres refus du même paquet (`courtyard` 10/12, `height` aucune hauteur déclarée) sont
  **antérieurs et inchangés** — voir le point non corrigé ci-dessous pour le courtyard.
- `B2BXHAMLFSN` (archive `b2b/`), avant : `hole FAIL 1 of 3` ; après :
  `hole      pass 2 through-hole pad(s): every hole fits inside its pad (margin 0.000 mm); 1
  non-plated hole(s) 'MH1': no annular ring is expected`.
- Round-trip : `EXPORTPCBLIB` du natif → `1 drilled pad(s) are written NON-PLATED (pcb.plated = "0")`,
  puis ré-import du `.PcbLib` écrit → `hole pass …; 1 non-plated hole(s) 'MH1'` et **ACCEPTED**.
- `scripts/importlib-proof.sh` : **ALL CHECKS PASSED** sur les quatre paquets réels (+ b2b), section 7
  comprise (9 vérifications de plus).
- Suite complète : **907 cas / 898 verts / 9 sautés / 26 814 assertions / 0 échec** (base : 904 / 895 /
  9 / 26 752 → +3 cas, +62 assertions).

**Sources (paquets réels, aucune octet vendeur n'est committé).** STM32 et 524265-E : voir l'entrée
LIB-7 (URL et sha256 par fichier). Paquet ajouté par cette carte, même dépôt
`github.com/OpenVVVF/Hardware` @ `14a6a1a3fd1138271f955fa604095d248758a510`, dossier
`PartsLib/Lib/LIB_B2B-XH-AM_LF__SN_/B2B-XH-AM_LF__SN_/` :

| Fichier | sha256 | octets |
|---|---|---|
| `Altium/B2BXHAMLFSN.PcbLib` | `a8de8518ebc75d71b61f3d371eb929ed4b3e756cc44157ba08ae447863ff93ee` | 108 544 |
| `Altium/B2B-XH-AM_LF__SN_.SchLib` | `c3eea1a65c486e73ff27045b362cae92464a468f613a3d93fc33f21784bf710a` | 5 632 |
| `KiCad/B2BXHAMLFSN.kicad_mod` | `e6de3a8f0e76b7709abe8461fa1acfd83948ca56159ba8d27c81ea0aaf477726` | 3 010 |
| `KiCad/B2B-XH-AM_LF__SN_.kicad_sym` | `39333392aae76897c577c2ea746fea7db07f985f797dab7dcf980ae58b962968` | 2 135 |
| `3D/B2B-XH-AM_LF__SN_.stp` | `2e6059257190969d0b402abe1ac8b91e5d9105351ea456b1593a579750676a21` | 785 849 |

**Ce que la carte a trouvé et n'a PAS corrigé (carte fille `t_d6156248`, décision de Lex).** Le
courtyard d'UltraLibrarian **n'est pas sur Mechanical 15** : sur les trois paquets mesurés, la
Mechanical 15 porte exactement le **`F.Fab`** du jumeau KiCad (corps) et la Mechanical 16 son
**`F.CrtYd`** (STM32 : 20,00 mm sur 71 contre 23,45 sur 72, pastilles à ±11,476 ; 524265-E :
x[-20,90;20,90] sur 71 contre x[-22,55;22,55] sur 72). Notre `courtyard()` lit la 15 par convention
(juste pour l'IntLib Altium `LDL1117S50R_`, dont la 15 EST le courtyard) et attrape donc le corps.
La prémisse de la carte LIB-9 (« le jumeau KiCad n'a aucun `F.CrtYd` ») est **fausse** : le
`QFP50P2200X2200X160-144N.kicad_mod` en a un, lignes 14-17. Quatre options chiffrées (statu quo /
repli 15→16 / choix nommé par couche / lecture du jumeau KiCad) sont dans la carte fille ; rien n'a
été changé ici.

**Limites nommées.** Un `.vkd` antérieur ne porte pas `pcb.plated` : il se lit **plaqué**, et c'est
nommé dans `FootprintLib.h` (c'est la seule hypothèse compatible avec les fichiers déjà écrits). Un
pad de surface dont le fichier Altium dit `plated = 0` porte le tag `"0"` sans que cela ne juge quoi
que ce soit : le contrôle perçage ne regarde que les pastilles qui ont un trou. `KicadModWriter`
n'écrit pas encore de pastille traversante (il refuse la couche 74 sans perçage, limite de LIB-4) :
le flag n'a donc pas de chemin d'export KiCad, ce qui est dit plutôt que laissé croire.

**Fichiers.** `core/pcb/FootprintLib.{h,cpp}`, `core/pcb/Footcheck.{h,cpp}`,
`core/io/altium/PcbLibBlock.cpp`, `core/io/altium/PcbLibWriter.cpp`, `core/io/kicad/KicadModBlock.cpp`,
`tests/AltiumLibFixture.h`, `tests/test_pcblib.cpp`, `tests/test_kicadmod.cpp`,
`tests/test_footcheck.cpp`, `scripts/importlib-proof.sh`, `docs/AGENT.md`, `CHANGELOG.md`.

**Livré sur `origin/main`** : commit `eb47c69` (code, tests, script), puis cette entrée ; fusion
`--no-ff` de `bigb/pad-plated` dans `main`.

## 2026-12-01 — LIB-7 : `IMPORTLIB`, une vraie archive de composant entre dans la bibliothèque (carte `t_5e1cd85e`) ✅

**Mandat.** Le cas d'usage réel, celui qui justifie tout le chantier LIB : UltraLibrarian et SnapEDA ne
livrent pas un fichier mais **une archive ZIP multi-format** pour UN composant (Altium, KiCad, EAGLE,
PADS, CADSTAR…), plus un STEP et un PDF. Un utilisateur qui téléchargeait un composant n'avait aucun
chemin pour l'ouvrir. `IMPORTLIB <archive.zip|dossier> [<bibliothèque>]` fait l'inventaire, **choisit**
la source selon une priorité écrite, **compare** les formats quand les deux sont là, produit l'entrée
native (empreinte + symbole + 3D, liés dans l'index du trio) et passe `FOOTCHECK` dessus.

**Livré.**

- `core/io/ZipArchive.{h,cpp}` — la porte ZIP : répertoire central, **stored + deflate**, **CRC32
  vérifié** (une archive abîmée est refusée par son nom, pas servie en octets), refus nommés du ZIP64,
  du multi-disque et du chiffrement, et refus d'une entrée qui sortirait du dossier d'extraction (`..`,
  chemin absolu, lettre de lecteur).
- `core/io/ComponentArchive.{h,cpp}` — l'inventaire par format (extension → format, ce qui n'est pas
  classé est **compté**), le **plan** (priorité Altium → KiCad, symbole `.SchLib` → `.kicad_sym`, STEP,
  PDF, et les absences nommées), la lecture des sources par les ponts existants (`PcbLibBlock`,
  `KicadModBlock`, `SymbolBridge`), et la **comparaison** de deux empreintes par **désignateur** —
  nombre, position, et **étendue** de chaque pastille (l'étendue, pas la paire brute : une pastille
  ovale verticale est portée tournée de 90°, et comparer la paire brute fabriquait un faux écart de
  1,25 mm sur deux pastilles identiques — mesuré sur la fixture avant correction).
- `core/io/ComponentLibrary.{h,cpp}` — l'écriture de l'entrée : `<bibliothèque>/footprints/<N>.vkd`,
  `<bibliothèque>/symbols/<N>.vkd`, `<bibliothèque>/3d/<fichier>`, `<bibliothèque>/index.json`
  **fusionné** (les composants déjà présents restent) et **dérivé des `.vkd` relus**. Les sous-dossiers
  sont une nécessité, pas un goût : chaque lecteur de bibliothèque charge **tous** les `*.vkd` de sa
  racine, donc à plat chacun avertirait sur les blocs de l'autre. La référence 3D est relative au
  `.vkd`, d'où `../3d/<fichier>`.
- `core/cmd/CommandsImportLib.cpp` — `IMPORTLIB` dans le `CommandProcessor` unique (CLI, IPC, GUI) avec
  `TOL`, `CLEARANCE`, `MARGIN`, `HEIGHTTOL` ; `docs/AGENT.md` porte la grammaire et les limites.
- Un correctif de lecture trouvé par la carte : `scanFootprintLibrary` **ne lisait pas** l'objet
  `model` d'une entrée d'index (il le recevait de `footprintc` et le jetait), donc une bibliothèque
  indexée répondait « pas de modèle » là où son bloc en portait un. Il le lit maintenant, par le même
  `footprintModelFromMeta` que le bloc.
- `scripts/importlib-proof.sh` — la preuve reproductible : inventaire, choix, comparaison (accord **et**
  désaccord), entrée complète, entrée incomplète nommée, ZIP réel, refus nommé, FOOTCHECK ; plus la
  résolution du trio **de l'extérieur** par `FOOTLIB` et `SYMBLIB` sur le dossier écrit.

**Où sont les composants, et pourquoi ceux-là.** Les deux vendeurs demandent un compte pour
télécharger : mesuré le 2026-12-01, `https://app.ultralibrarian.com/Search?queryText=LM358` redirige
vers `sso.ultralibrarian.com`, et `https://www.snapeda.com/api/v1/parts/search?q=LM358` répond
`{"hits": 0, "error": "not logged in"}` (la page d'un composant rend 403 à `curl`, 200 avec l'agent
d'un navigateur mais sans lien de téléchargement anonyme). Les composants viennent donc de dépôts
publics qui **versionnent la sortie des vendeurs**, épinglés par commit, et chaque fichier est cité par
son URL exacte et son sha256 ; les deux archives SamacSys sont de **vraies archives vendeur** déjà
présentes dans le coffre de Lex (téléchargées en 2018-2019 depuis componentsearchengine.com, compte
requis — pas d'URL publique, le sha256 fait foi).

| Composant | Source (URL exacte) | Fichiers / sha256 |
|---|---|---|
| STM32H723ZGT6 (UltraLibrarian) | `https://github.com/OpenVVVF/Hardware` @ `14a6a1a3`, dossier `PartsLib/Lib/LIB_STM32H723ZGT6/STM32H723ZGT6/` | `Altium/QFP50P2200X2200X160-144N.PcbLib` `c45392f7…c466c244` · `Altium/STM32H723ZGT6.SchLib` `05d376fb…9657099b` · `KiCad/QFP50P2200X2200X160-144N.kicad_mod` `c878d6f8…f28d9acbb` · `KiCad/STM32H723ZGT6.kicad_sym` `c4c1faf3…111ff5eb` · `3D/STM32H723ZGT6.stp` `fe8f6ea7…68d010c9` · `How_To_Use_Models.pdf` `1d99f3b2…67d018b7` |
| 524265-E (UltraLibrarian, formats **divergents**) | même dépôt, même commit, `…/LIB_524265-E/524265-E/` | `Altium/524265E.PcbLib` `88afabf5…7de6370` · `Altium/524265-E.SchLib` `e53d1e90…76694814` · `KiCad/524265E.kicad_mod` `b74414c5…f557cf89` · `KiCad/524265-E.kicad_sym` `660c7716…d546d4b0a4` · `3D/524265-E.stp` `dd19238e…8115d3ce8` |
| SM02B-SRSS-TB (SnapEDA, **sans `.PcbLib`**) | `https://github.com/49bitcat/nileswan` @ `290e4cc8963fd199b38e9deb83bb4a97b4bcecac`, `legacy/pcb/snapeda/` | `footprints/SM02B-SRSS-TB_LF__SN_.kicad_mod` `92f827b0…d678e26a` · `models/SM02B-SRSS-TB_LF__SN_.step` `7cd9aa29…32c334b3` |
| BH1680FVC-TR (SamacSys, **ZIP réel**) | coffre Lex : `/mnt/ssd120/LSB/_3_Ressources/25-PCB_Desing/Library_and_schematic/ALTIUM/SAMSEC/LIB_BH1680FVC-TR.zip` | `c2b9279c…43aa8f0` (63 fichiers : KiCad `.kicad_mod`, EAGLE, PADS, PDF — **aucun** `.PcbLib`) |
| TCA9534APWR (SamacSys, **ZIP réel sans source d'empreinte**) | même dossier, `LIB_TCA9534APWR.zip` | `a8831c44…0983f7db` (64 fichiers : EAGLE, PADS, CADSTAR, STEP/STL/WRL, PDF — ni Altium ni KiCad) |

**Preuves mesurées (BigB, 2026-12-01).**

- **STM32H723ZGT6** : inventaire 6 fichiers / 8 903 836 octets, formats `pcblib · schlib · kicad_mod ·
  kicad_sym · step · pdf` ; Altium choisi, **144 pastilles** ; le jumeau KiCad est lu et comparé —
  **144 vs 144, 144 désignateurs communs, écart max de centre 0,0000 mm, d'étendue 0,0000 mm → agree**
  (les deux formats du vendeur disent la même géométrie) ; symbole **144 broches** ; STEP de
  6 830 674 octets lié par convention (l'empreinte Altium n'énonce aucun modèle) ; entrée **complete** ;
  trio résolu **de l'extérieur** (`FOOTLIB` rend `symbol=STM32H723ZGT6`, `SYMBLIB` rend
  `footprint=QFP50P2200X2200X160-144N`).
- **524265-E — le cas divergent réel** : 12 pastilles des deux côtés, **`DISAGREE`**, pastille `11` :
  **0,800 × 0,800 mm (pcblib) contre 1,600 × 1,600 mm (kicad_mod)**, centres à 0,000 mm — un vrai
  désaccord du vendeur, nommé et non corrigé ; l'Altium garde l'entrée (la priorité est écrite).
  L'autre cas de la campagne de mesure (14 composants à deux formats, voir plus bas) : `B2B-XH` pastille
  `MH1` **0,650 vs 1,300 mm**.
- **SM02B (SnapEDA)** : KiCad seul — **aucun `.PcbLib`**, et c'est **nommé** dans le rapport, pas
  glissé en silence ; 4 pastilles ; la référence 3D que le fichier énonce
  (`${KIPRJMOD}/snapeda/models/…`) est **liée au STEP livré** avec cette provenance ; entrée
  **INCOMPLETE** (`symbol NO`), datasheet absente nommée.
- **BH1680FVC-TR (vrai ZIP)** : 63 fichiers inventoriés, KiCad choisi (5 pastilles, `WSOF-5`), document
  natif écrit, `INCOMPLETE` (`symbol NO`, `3D model NO`).
- **TCA9534APWR (vrai ZIP, aucune source d'empreinte)** : `REFUSED — the package carries no footprint
  source this build reads (…) ; nothing was written`, avec la liste des formats qu'il contient ;
  **rien n'est écrit** (pas d'`index.json`).
- **Campagne de mesure** : 14 composants UltraLibrarian à deux formats comparés ; **12 `agree`** à
  0,0000 mm, **2 `DISAGREE`** (524265-E, B2B-XH-AM) — la comparaison n'est donc pas un tampon.
- **FOOTCHECK sur ce qui a été importé** (seuil `CLEARANCE 0.15`) : STM32H723ZGT6 → **10 296 paires
  mesurées, plus petit écart 0,200 mm**, courtyard refusé (le rectangle Mechanical 15 du vendeur fait
  **20,000 × 20,000 mm** alors que ses pastilles atteignent **±11,476 mm**), hauteur refusée (aucune
  hauteur déclarée contre un corps qui mesure **1,600 mm**) ; 524265-E → perçage refusé sur 2 trous de
  fixation (pastille 0,800 < perçage 1,600) ; SM02B → courtyard refusé sur 2 des 4 pastilles (le
  rectangle s'arrête à `y = 2,000 mm`, les pastilles atteignent `2,750 mm`).
- Suite complète sous `xvfb-run` : **904 cas / 900 verts / 4 sautés / 27 032 assertions / 0 échec**
  (base LIB-6 : 894 / 890 / 4 / 26 877 → **+10 cas, +155 assertions**, dont 10 cas `[importlib]`).
- `scripts/importlib-proof.sh` : **toutes les vérifications PASS** (inventaire, choix, accord,
  désaccord, entrée complète, incomplète nommée, ZIP réel, refus nommé sans écriture, trio résolu par
  `FOOTLIB`/`SYMBLIB`, FOOTCHECK).

**Ce que la carte a trouvé et n'a PAS corrigé (nommé, pour une carte fille).**

- **Le caractère non-plaqué d'un trou n'est porté par rien.** `PcbLibPad::plated` est lu par le lecteur
  `.PcbLib` puis **jeté** par le pont, et le contrôle perçage ne connaît que « le trou tient dans le
  cuivre ». Sur deux archives réelles, la pastille de trou de fixation est un **trou nu** : Altium
  l'énonce `0,800 mm` avec un perçage de `1,600` (resp. `0,650` / `1,300`), KiCad l'énonce `1,600` avec
  le même perçage — les deux disent « pas d'anneau de cuivre », et `FOOTCHECK` refuse l'Altium à juste
  titre **selon le modèle actuel**. La comparaison des deux formats est ce qui a rendu le fait visible.
- **Le courtyard du STM32H723ZGT6** : 20,000 × 20,000 mm sur Mechanical 15 pour des pastilles à
  ±11,476 mm. Soit le vendeur y a dessiné le corps au lieu du courtyard, soit notre dérivation
  (Mechanical 15, LIB-6) attrape le mauvais rectangle. Non tranché ici : `FOOTCHECK` le rapporte.
- **Le lecteur `.PcbLib` lit les tailles dessinées « dessus »** de la pastille (`topSize`) ; le pont
  les porte telles quelles. C'est cohérent pour les pastilles simples (les 4 pastilles traversantes du
  connecteur 22-04-1041 s'accordent à 0,0000 mm avec KiCad) mais l'écart sur les trous de fixation
  ci-dessus porte exactement sur ce nombre : à confronter à un lecteur Altium indépendant.

**Limites nommées.** Une hauteur qu'un `.kicad_mod` n'énonce pas (le format n'a pas de champ) reste
`0,000 mm` : le contrôle `height` refuse dès qu'un STEP est lié — c'est le contrat de LIB-6, et la
hauteur mesurée est dans le rapport. Plusieurs STEP et aucune référence énoncée = **aucun** modèle lié
(on ne choisit pas à la place du vendeur). `.mod`/`.lib` KiCad 5 et le contenu EAGLE sont **comptés et
nommés** mais non lus. Un `.zip` de plus de 4 Gio ou chiffré est refusé par son nom (ZIP64 non lu).

---

## 2026-12-01 — LIB-6 : `FOOTCHECK` — valider une empreinte avant usage (carte `t_337ef45f`) ✅

**Mandat.** Une bibliothèque qui n'applique aucune règle à ses propres empreintes fabrique des cartes
fausses en série : pastilles trop proches, trou plus large que la pastille, courtyard absent, pastille
n°1 mal repérée, hauteur déclarée que le corps 3D contredit. Le livrable est un **contrôle**, pas un
détail de finition : `FOOTCHECK [<empreinte>]` sur une empreinte ou sur toute la bibliothèque.

**Livré.**

- `core/pcb/Footcheck.{h,cpp}` — cinq contrôles **nommés**, chacun avec son verdict (`pass` / `FAIL` /
  `n/a`), ses compteurs et ses lignes : `clearance`, `hole`, `courtyard`, `pad1`, `height`. Chaque
  échec nomme l'empreinte, la pastille, la valeur mesurée et le seuil. Aucun « OK » global : les
  compteurs par verdict sont dans l'en-tête et les `n/a` sont comptés à part.
- **La clearance est LUE, jamais adoucie** : `CLEARANCE <mm>` explicite, sinon
  `ctx.doc().pcbDesign()` + `pcb::requiredClearance` — la chaîne exacte de `PCBDRC` (règle Clearance →
  priorité de set → matrice), citée avec le nom de la règle qui a répondu — sinon le **défaut Altium
  10 mil (0,254 mm)**, cité *comme un défaut*. La comparaison emploie `pcb::kDrcToleranceMm` : un
  écart que le DRC du board accepterait n'est pas refusé par la bibliothèque.
- **Le perçage manquait au modèle** — c'est le fait mesuré de la carte : `PcbLibBlock.cpp` jetait
  `pad.holeSize` et `KicadModBlock.cpp` jetait `(drill …)` (« the drill is not carried here »). Le
  contrôle perçage exigeait donc de le porter : `pcb.hole` (mm) sur l'entité pastille dans les deux
  ponts, `FootprintPad::holeMm` pour le relire, et `PcbLibWriter` (le sens inverse) le réécrit — sans
  quoi un traversant ressortait en pastille de surface. Rien d'autre ne lit ce tag : le DRC mesure
  toujours des frontières et ne modélise pas les trous.
- **Géométrie mesurée, pas approchée** : distances pastille↔pastille par `padGeometry` (le même
  constructeur que le lecteur `.PcbDoc` et le DRC), segments/cercle et polygones convexes
  (recouvrement et inclusion détectés, pas seulement le bord le plus proche).
- **Deux faits trouvés en passant le contrôle sur de VRAIES empreintes**, et corrigés dans le modèle :
  (1) `74` (« toutes les couches cuivre ») n'est pas une couche cuivre pour `isCopperLayer` — un
  prédicat qui ne demande que lui met **toutes** les pastilles traversantes hors du cuivre et le
  contrôle de clearance ne mesure plus rien (mesuré : « 2 pad(s) off the copper layers » sur un
  `PinHeader_1x02`) ; (2) le bloc ne portait que `w`/`h` de courtyard, **sans origine**, alors que le
  courtyard d'une empreinte KiCad n'est presque jamais centré sur l'ancre (celle du `PinHeader_1x02`
  est `y[-4.320,1.770]` pour une ancre sur la pastille 1). Les deux ponts écrivent donc maintenant le
  **coin min** `x`/`y` avec `w`/`h` ; un bloc qui n'énonce que `w`/`h` — les deux empreintes livrées,
  et tout `.vkd` antérieur — reste lu centré sur l'ancre, et le rapport **dit** lequel des deux il a
  fait. Sans ces deux corrections, le contrôle refusait une bonne empreinte : c'est exactement ce
  qu'un contrôle ne doit pas faire, et c'est la mesure qui l'a dit, pas la relecture.
- `FOOTCHECK` est dans le `CommandProcessor` unique (CLI, IPC, GUI) avec `CLEARANCE`, `MARGIN` et
  `TOL` ; `docs/AGENT.md` porte la grammaire et les limites nommées.

**Preuves mesurées.**

- `FOOTCHECK R_0603` : 3 pass / 0 fail / 2 n/a, plus petit écart **0,850 mm** (1,65 − 0,80), courtyard
  3,100 × 1,600 contenant les 2 pastilles (marge 0,325), pastille 1 une fois ; perçage et hauteur
  `n/a` (pastilles de surface, pas de modèle 3D).
- `FOOTCHECK SOT23` : plus petit écart **1,200 mm**, courtyard 2,800 × 2,600 = **exactement** l'emprise
  des pastilles (marge 0,000 : c'est la tolérance de mesure 1 nm qui tranche).
- **Le seuil vient bien de la carte** : `vikicad-cli open S5M0PCBA1.PcbDoc --exec "FOOTCHECK SOT23"`
  → `>= 0.1016 mm (by rule 'Clearance' of set 'altium-import' (pad/pad))` — la règle `GAP=4mil` que
  `PCBDRC` résout, pas un nombre inventé. `FOOTCHECK R_0603 CLEARANCE 0.9` → **REFUSED** (0,850 <
  0,900).
- Fixture fautive : cinq variantes à **un seul** défaut, chacune refusée par **son** contrôle et par
  lui seul ; une sixième portant les cinq défauts échoue les cinq (test `[footcheck]`, 7 cas /
  180 assertions). Le perçage est prouvé par un vrai `.vkd` relu (`pcb.hole` → 0,8 mm jugé, puis
  refusé avec `MARGIN 0.9`).
- **Empreintes réelles** : `IMPORTKICADMOD PinHeader_1x02_P2.54mm_Vertical.kicad_mod` puis
  `FOOTCHECK` → 4 pass / 0 fail / 1 n/a (clearance 0,840 mm, perçage 1,000 mm dans 1,700 mm,
  courtyard `x[-1.770,1.770] y[-4.320,1.770]` marge 0,920) ; `IMPORTPCBLIB LDL1117S50R_.IntLib`
  puis `FOOTCHECK SOT230P700X180-4N` → 4 pass / 0 fail / 1 n/a, 6 paires, plus petit écart
  **1,370 mm**, courtyard `x[-4.255,4.255] y[-3.500,3.500]` (8,510 × 7,000 mm, marge 0,250) et
  **hauteur 1,800 mm confrontée au STEP embarqué** (delta 0,000) — la chaîne LIB-5 complète.
- Reproductibilité : deux exécutions de la fonction **et** de la commande → mêmes lignes, même ordre.
- Suite complète sous `xvfb-run` : **894 cas / 890 verts / 4 sautés / 26 857 assertions / 0 échec**
  (base LIB-5 : 887 / 883 / 4 / 26 689 → +7 cas, +188 assertions = 180 du fichier `[footcheck]`,
  +6 dans les deux ponts — le perçage relu par `readBlockPads` et par l'export — et +2 du registre
  d'alias, qui parcourt les commandes).

**Limites nommées.** Un bloc antérieur à cette carte ne porte que `w`/`h` de courtyard : le contrôle
le suppose alors centré sur l'ancre et **le dit dans la ligne**, au lieu de prétendre le savoir. Un
modèle 3D énoncé dont le chemin énonce une variable que ce build ne résout pas laisse le contrôle
`n/a` avec la raison (le refus nommé est celui de `FOOTPRINT3D`). Une empreinte sans pastille
traverse le contrôle : `pad1` la refuse, `courtyard` et `clearance` répondent `n/a` faute de sujet.

**Fichiers.** `core/pcb/Footcheck.{h,cpp}` (nouveaux), `core/pcb/FootprintLib.{h,cpp}` (perçage porté,
origine du courtyard), `core/io/altium/PcbLibBlock.cpp`, `core/io/altium/PcbLibWriter.cpp`,
`core/io/kicad/KicadModBlock.cpp`, `core/cmd/CommandsFootprint.cpp`, `core/CMakeLists.txt`,
`tests/test_footcheck.cpp` (nouveau), `tests/test_kicadmod.cpp`, `tests/test_pcblib.cpp`,
`tests/CMakeLists.txt`, `docs/AGENT.md`, `CHANGELOG.md`.

**Livré sur `origin/main`** : commit `5ed76c1` (code, tests et docs), fusion `de9bf2e` — l'arbre
fusionné est **identique** à l'arbre testé (`5ed76c1`), vérifié avant le push.

---

## 2026-12-01 — LIB-5 : le corps 3D d'une empreinte — lire la référence, la porter, charger et placer (carte `t_86a5916b`) ✅

**Mandat.** Point soulevé par Lex le 2026-12-01 : « les composantes nécessitent aussi un body 3D…
tout comme l'ensemble du board pour générer un rendu 3D ». Mesuré : `StepIo`/`StlIo`/`ObjIo` et le
module 3D existaient, mais **rien ne reliait une empreinte à un modèle 3D** — et aucun des deux
formats d'empreinte ne porte de géométrie : ils portent une **référence** (un chemin) et un
**placement**. Le livrable est le LIEN, pas le rendu du board (carte suivante).

**Livré.**

- `pcb/FootprintModelRef` (`core/pcb/FootprintLib.h`) — la forme natale UNIQUE de la référence :
  `path`, `scale`, `offset`, `rotation`, plus la provenance Altium (`rotation2d`, `model_type`,
  `checksum`, `id`, `embedded`). Persistée dans `BlockDef::meta["footprint"]["model"]`, écrite et
  relue par `footprintModelMeta`/`footprintModelFromMeta` (un seul écrivain, un seul lecteur) ;
  **distincte** de `model3d`, qui est le NOM canonique du trio. Un bloc sans modèle n'écrit pas la
  clé — un `.vkd` antérieur s'ouvre comme avant.
- Les **quatre ponts** la portent : `PcbLibBlock` et `KicadModBlock` à l'entrée, `PcbLibWriter` et
  `KicadModWriter` à la sortie. Altium n'a pas d'échelle (1/1/1, pas une invention), `MODEL.2D.X/Y`
  + `DZ` deviennent l'offset, `ROTX/Y/Z` la rotation ; KiCad donne les trois triples tels quels.
- `IMPORTPCBLIB <f.PcbLib|f.IntLib> [dossier|<out.vkd>]` — le sens Altium→natif qui **manquait**
  (LIB-3 n'avait que la sortie, et l'ECO ne versait qu'une pièce). Un `.vkd` par empreinte, relu
  avant de dire qu'il a réussi ; le **corps zlib embarqué est gonflé** vers
  `dossier/3d/<empreinte>_<modèle>` (ou copié depuis le `.STEP` posé à côté de l'`.IntLib`) pour que
  la référence résolve. `inflatePcbLibModelBody` garde la trame zlib dans un seul fichier.
- `FOOTPRINT3D <empreinte> [MEASURE] [JSON] [TOL <mm>]` (`core/pcb/Footprint3d.{h,cpp}`) : charge le
  STEP, applique `M = T(offset) · Rz · Ry · Rx · S` dans le repère de l'empreinte, mesure la boîte
  englobante en mm, **confronte la hauteur** déclarée à l'étendue Z (tolérance écrite
  `kModelHeightToleranceMm` = 0,25 mm, citée et réglable), et place un `SolidEntity` par solide du
  modèle à la position/rotation de **chaque** composant dont le PATTERN Components6 nomme
  l'empreinte. Les corps sont tagués `pcb.body3d` + `pcb.comp` et **pas** `pcb.role` : le cuivre
  (Connectivity, DRC, NetIndex, Gerber) ne les voit pas. Poser deux fois **remplace**, dans une
  seule transaction.
- `FOOTLIB JSON` publie `model` (l'objet complet), `model_resolved` et `model_present` — `null` et
  `false` quand l'empreinte n'énonce rien ; `share/footprints/index.json` est **régénéré** par
  `footprintc` avec les deux clés (4 lignes, les `.vkd` sortent identiques).
- `tests/test_footprint3d.cpp` — 7 cas / 109 assertions.

**Preuves (BigB, 2026-12-01).** Sur la vraie bibliothèque `LDL1117S50R_.IntLib`
(sha256 `7299eeea…c55`) :

```
$ vikicad-cli new --exec "IMPORTPCBLIB …/LDL1117S50R_.IntLib /tmp/lib5"
IMPORTPCBLIB: … — 1 footprint(s), 4 pad(s), 1 model(s), 1 inflated stream(s)
  SOT230P700X180-4N: 3D body 'step_temp.STEP' -> 3d/SOT230P700X180-4N_step_temp.STEP (162298 byte(s))
  SOT230P700X180-4N.vkd: 20 entity/ies, 4 pad(s) — re-read identical, 3D reference '3d/…'
$ VIKICAD_FOOTPRINTS=/tmp/lib5 vikicad-cli new --exec "FOOTPRINT3D SOT230P700X180-4N"
FOOTPRINT3D SOT230P700X180-4N: model '3d/SOT230P700X180-4N_step_temp.STEP' (pcblib) — 162298 byte(s), 6 solid(s)
  bbox (footprint frame) x[-3.499,3.499] y[-3.250,3.250] z[-0.000,1.800] = 6.998 x 6.500 x 1.800 mm
  height: declared 1.800 mm, model 1.800 mm, delta 0.000 mm (tolerance 0.250 mm) — within tolerance
```

- **Le corps est bien celui du vendeur** : 162 298 octets gonflés, commençant par `ISO-10303-21`
  (vérifié dans le test) ; **6 solides** ; boîte `6.998 × 6.500 × 1.800 mm` dans le repère de
  l'empreinte (rotation X 90° appliquée) ; la hauteur déclarée par Altium (`HEIGHT=70.8661mil` =
  1,799999 mm) et la hauteur mesurée du STEP **coïncident à 1,26 µm** — l'écart est donc nul, pas
  « dans la tolérance par hasard ».
- **Placement réel** : `S5M0PCBA1.PcbDoc` + `FOOTPRINT SOT230P700X180-4N 100,50 90 NONE U99` puis
  `FOOTPRINT3D` → `placed U99 at (100.000,50.000) rot 90.00 deg layer 1 — 6 solid(s), world bbox
  6.500 x 6.998 x 1.800 mm` (les deux dimensions échangées par la rotation, exactement). Deuxième
  passe : `6 replaced`, la carte garde 1546 entités ; `UNDO` ×2 → 0 corps et le compte de départ
  (asserté par le test).
- **Boîte attendue calculée à la main** (test) : boîte 2×3×1, échelle 2, rotZ 90, offset (10,20) →
  `x[4,10] y[20,24] z[0,2]` mesuré à 1e-6.
- **Refus nommés** : fichier absent → `REFUSED — the model file '…' (from the reference '…') does not
  exist` ; `${KIPRJMOD}/…` du vrai `.kicad_mod` SnapEDA → `REFUSED — … states a variable, and this
  build resolves no variable path` ; `R_0603` → `no model` sur `Step::done` (l'empreinte reste
  versable : `FOOTPRINT R_0603` et `FOOTLIB` inchangés).
- **Gateway dans les deux sens** : `EXPORTKICADMOD` réémet le bloc `(model "${KIPRJMOD}/…"
  (offset …) (scale …) (rotate …))` et son fixed point d'octets passe ; `EXPORTPCBLIB` écrit le
  modèle en `EMBED=FALSE` (nom + GUID + rotation, corps hors du fichier), l'écrivain vérifie son fixed
  point, et `IMPORTPCBLIB` relu retrouve `rot 90/0/0`, le même GUID et le même nom.
- **Suite complète verte** : **887 cas · 883 verts · 4 sautés · 26 689 assertions · 0 échec**, rc=0
  (base 880/876/4/26 576 : +7 cas, +113 assertions — 109 du fichier de test, +4 du registre de
  commandes). Les 4 sautés sont les kits absents, comme avant. `build/release` reconstruit (rc=0) et
  le binaire **release** rend la même boîte que le debug.

**Décisions et limites, nommées.**

- L'ordre de composition est **celui des deux formats** : échelle, puis rotation (X d'abord :
  `Rz·Ry·Rx`), puis offset. C'est l'ordre du viewer KiCad, et la boîte mesurée et le solide placé
  passent par la MÊME matrice — ils ne peuvent pas se contredire.
- Un composant **côté bas** est posé avec son origine et sa rotation mais **sans le miroir** : la
  convention n'est pas mesurée ici, et le rapport le dit à chaque fois plutôt que de l'inventer (la
  carte de rendu la tranchera).
- `MODEL.2D.ROTATION` d'Altium est porté en provenance et **pas composé** dans le placement (ROTZ est
  ce que le viewer 3D applique) ; non nul, il est nommé dans le rapport.
- Une référence qui énonce une variable KiCad est portée **verbatim** et refusée au chargement : un
  chemin deviné n'est pas le modèle.
- `.PcbLib` n'a pas de champ chemin : l'export réduit le chemin au **nom** du fichier (nommé dans les
  notes) et écrit `EMBED=FALSE` ; les octets du corps ne sont pas dans le bloc.
- Plusieurs modèles sur une empreinte : le natif en porte **un** et nomme les autres.

**Fichiers.** `core/pcb/FootprintLib.{h,cpp}`, `core/pcb/Footprint3d.{h,cpp}` (nouveau),
`core/io/altium/PcbLibBlock.cpp`, `core/io/altium/PcbLibWriter.cpp`, `core/io/altium/PcbLibIo.{h,cpp}`,
`core/io/kicad/KicadModBlock.cpp`, `core/io/kicad/KicadModWriter.cpp`,
`core/cmd/CommandsFootprint.cpp`, `core/CMakeLists.txt`, `tests/test_footprint3d.cpp` (nouveau),
`tests/CMakeLists.txt`, `tools/footprints-gen.cpp`, `share/footprints/index.json`, `docs/AGENT.md`,
`CHANGELOG.md`.

**Livré sur `origin/main`** : commit `065456c` (code + tests), `c2e3099` (ce journal), fusion
`890f5c0` — l'arbre fusionné est **identique** à l'arbre testé (`f9c5e79c`), vérifié avant le push.

---

## 2026-12-01 — LIB-4b : la bibliothèque de SYMBOLES, `.SchLib` et `.kicad_sym` lus ET écrits (carte `t_14e71310`) ✅

**Mandat.** Trou identifié en écrivant le plan, pas dans l'inventaire initial : la décision de Lex
(« les deux en échange, natif à nous ») était tenue pour l'**empreinte** (`.PcbLib` dans les deux
sens, `t_b68ad103`/`t_fef5ce0b` ; `.kicad_mod` dans les deux sens, `t_7a563ae5`) et pour le 3D
(`t_86a5916b`), mais **pas pour le symbole** — alors qu'un composant est un trio et qu'une archive
UltraLibrarian/SnapEDA livre le `.SchLib` **et** le `.kicad_sym` à côté du `.PcbLib`. La carte LIB-7
(`t_5e1cd85e`) supposait déjà de savoir le faire (« si présent, symbole »).

**Livré.**

- `core/io/altium/SchLibIo.{h,cpp}` — lecteur/écrivain de `.SchLib` : conteneur OLE2 (le lecteur
  CFB partagé), **une trame à deux formats** (`u32` dont les 24 bits bas sont la longueur et
  l'octet haut le format : 0 texte, 1 binaire), un stockage **par symbole**
  (`<LIBREFERENCE>/Data`), l'en-tête-index (`COMPCOUNT`, `LIBREF0..`, table de polices
  `SIZE1..SIZE7`), les records 1/41/34/13/14/6/7/12/8/9/10/11/5/4, la liste d'implémentation
  44/45/46/48 (dont `MODELTYPE=PCBLIB` → le nom d'empreinte, `PCB3D` → le modèle 3D) et les
  **broches binaires** (code 0x02 : structure compacte + cinq chaînes Pascal).
- `core/io/kicad/KicadSymIo.{h,cpp}` — lecteur/écrivain de `.kicad_sym` : `(kicad_symbol_lib
  (version N) …)`, plusieurs symboles par fichier, sous-symboles `<NOM>_<unité>_<style>`,
  propriétés (Reference/Value/Footprint/Description), `rectangle`/`polyline`/`circle`/`arc`/`text`,
  broches typées, `extends`, `pin_names hide`, `power` ; versions connues **20211014, 20220914,
  20231120, 20241209** (la 20241209 est celle que `kicad-cli 9.0.8` écrit quand il met à jour une
  bibliothèque — mesuré).
- `core/io/SymbolBridge.{h,cpp}` — le pont **unique** vers le modèle natif : broches en
  `PolylineEntity` taguées `sch.role="pin"`/`sch.pinnumber`/`sch.pinname`/`sch.elec`/`sch.pindir`/
  `sch.pinlen`, corps en polylignes/arcs/ellipses/textes, `DESIGNATOR`/`VALUE`/`FOOTPRINT` en
  `ATTDEF`, métadonnées dans `BlockDef::meta["symbol"]`. Les deux vocabulaires du fichier y sont
  traduits une seule fois, donc les deux passerelles ne peuvent pas diverger.
- Quatre verbes dans le `CommandProcessor` unique (CLI, IPC, GUI) : `IMPORTSCHLIB`,
  `IMPORTKICADSYM`, `EXPORTSCHLIB`, `EXPORTKICADSYM` (`core/cmd/CommandsSymbolGateways.cpp`).
- `sch::PinRole` passe de **six à huit** valeurs (`open_collector`, `open_emitter`) : Altium et
  KiCad les portent tous les deux, et le corpus de référence en contient 7 et 9 — les replier sur
  `output` rendrait le round-trip menteur.
- Le **trio** : `sch::SymbolEntry::footprint` (lu dans l'`ATTDEF FOOTPRINT` du bloc, ou dans
  l'index), affiché par `SYMBLIB`, publié par `SYMBLIB JSON` avec `footprintInLibrary`.
- `tests/test_schlib.cpp` (12 cas, 139 assertions) et `scripts/symbol-gateway-proof.sh` (la preuve
  rejouable de bout en bout, y compris les juges tiers quand ils sont installés).

**Preuve (BigB, 2026-12-01).** Fichiers de référence : **une seule archive UltraLibrarian**, celle
de `STM32H723ZGT6` — dépôt `github.com/OpenVVVF/Hardware` @`14a6a1a3`, dossier
`PartsLib/Lib/LIB_STM32H723ZGT6/STM32H723ZGT6/` :

| Fichier | URL brute | sha256 | taille |
|---|---|---|---|
| `Altium/STM32H723ZGT6.SchLib` | `https://raw.githubusercontent.com/OpenVVVF/Hardware/14a6a1a3fd1138271f955fa604095d248758a510/PartsLib/Lib/LIB_STM32H723ZGT6/STM32H723ZGT6/Altium/STM32H723ZGT6.SchLib` | `05d376fbefcd81e5311fd320457d40a3d5bb0771dc17911d1fb624bf9657099b` | 12 288 |
| `KiCad/STM32H723ZGT6.kicad_sym` | `…/14a6a1a3/…/KiCad/STM32H723ZGT6.kicad_sym` | `c4c1faf38ccc058d932c75058db8c513233d3b511824d5ce3871f7fc111ff5eb` | 27 030 |
| `KiCad/QFP50P2200X2200X160-144N.kicad_mod` | `…/14a6a1a3/…/KiCad/QFP50P2200X2200X160-144N.kicad_mod` | `c878d6f876cd6dd3f052a04745b71292915b2b57f172509edb375d4f28d9acbb` | 14 295 |

- **Les deux formats donnent la MÊME table de broches** : 144/144, mêmes numéros, mêmes noms,
  mêmes directions, écart de position **0,000000 mm** après centrage, et le **même digest**
  `9184502e94d4` (`IMPORTSCHLIB` et `IMPORTKICADSYM` sur la même archive). C'est l'assertion qui
  vaut : elle ne peut passer que si la trame binaire de l'un et la convention de broche de l'autre
  sont justes toutes les deux. Le `.SchLib` et le `.kicad_sym` annoncent tous deux l'empreinte
  `QFP50P2200X2200X160-144N`.
- **Round-trip natif → format → natif** : les deux imports écrivent un `.vkd` dont la table de
  broches est identique avant/après (`digest … (same before and after the write)`) ; les deux
  exports relisent leurs octets, retrouvent chaque symbole identique et réécrivent **les mêmes
  octets** (`byte fixed point`) — 11 264 octets pour le `.SchLib` (144 broches, 2 formes), 29 593
  pour le `.kicad_sym`. Un aller-retour par le FORMAT est exact (`schLibSymbolDigest` identique sur
  le vrai fichier) ; un aller-retour par le BLOC ne l'est que pour les broches, et c'est dit.
- **Juges tiers.** `kicad-cli 9.0.8` fait `sym upgrade --force` de notre `.kicad_sym` (KiCad le
  parse, le ré-émet en 20241209, **144/144 broches conservées**) et le trace en SVG (618 087
  octets). `altium_monkey` (implémentation Python **indépendante**, installée dans un venv) lit
  notre `.SchLib` : **1 symbole, 144 broches**, broche 1 = `PE2`, implémentation
  `QFP50P2200X2200X160-144N` (PCBLIB). Le `.SchLib` de référence se relit d'ailleurs avec **0
  record non modélisé** (`skipped = 0`).
- **Le trio, de bout en bout sur la même archive** : le `.kicad_mod` de l'archive versé dans une
  bibliothèque d'empreintes (`IMPORTKICADMOD`), puis `SYMBLIB JSON STM32H723ZGT6` →
  `footprint = "QFP50P2200X2200X160-144N"`, `footprintInLibrary = true`.
- **Aucun schéma existant n'est modifié** : les quatre verbes ne prennent **aucun `Document`**
  (signatures : des chemins), et le cas `[schlib]` « reading a symbol library never touches an open
  schematic » charge la feuille de référence et vérifie ses compteurs avant/après une passe de
  lecture de toute la bibliothèque. Les trois fichiers de référence sont intacts (sha256 ci-dessus
  inchangés après la passe).
- **Refus nommés, testés** : version Altium non couverte (`Version 6.0` → refus qui cite la 5.x),
  `.SchDoc` passé au lecteur de symboles (renvoyé vers le lecteur de feuilles), version KiCad
  inconnue (`20990101`), liste racine qui n'est pas `kicad_symbol_lib`, `extends` dont la base
  manque, nom de symbole > 31 caractères (limite d'un stockage MS-CFB).
- **Suite complète verte** sous `xvfb-run` : **880 cas · 876 verts · 4 sautés · 26 576 assertions ·
  0 échec** (base LIB-4 : 868/864/4/26 429 ; +12 cas, +139 assertions, +8 assertions de registre
  pour les quatre commandes).

**Décisions prises sans Lex** (toutes mesurées, aucune ne change une fonctionnalité demandée) :

1. **Le type électrique a huit valeurs, pas six.** `open_collector` et `open_emitter` existent dans
   les deux formats et dans le corpus ; les replier sur `output` aurait rendu le round-trip « type
   électrique identique » faux pour 16 broches du corpus.
2. **Les clés de propriétés se lisent en majuscules.** Altium n'est pas constant d'un writer à
   l'autre (`COMPCOUNT` en 5.0, `CompCount` en 5.3) ; une lecture sensible à la casse répond « pas
   de COMPCOUNT » sur une bibliothèque saine — mesuré sur le fichier de référence.
3. **Une taille de texte non représentable est légalisée PUIS nommée.** Un `SIZE_n` est un entier
   de 1/100 pouce × 0,875 : 0,900 mm devient 0,889 mm, et le rapport le dit. L'alternative (refuser)
   aurait rejeté nos propres symboles de `share/symbols`.
4. **Le pont n'invente pas de géométrie.** Ce que le bloc ne peut pas porter (rectangle → polygone,
   arc elliptique, Bézier, tarte, rectangle arrondi) est approché **et nommé** ; le round-trip par
   le format, lui, reste exact.
5. **Les flux annexes ne sont pas réécrits.** `PinPackageLength`, `PinTextData`, etc. sont lus,
   comptés, listés — le `.vkd` ne les recrée pas ; Altium les dérive.

**Pièges consignés** (pour la prochaine passerelle binaire) : l'en-tête `u32` à drapeau de format
(16 Mo au lieu de 38 octets) ; les clés de propriétés à casse variable ; `altium_monkey` importé
depuis `/tmp` casse sur `bisect` (le dossier du script est dans `sys.path`) ; `QString::arg` n'a pas
de `%s` ; un texte n'a **ni** largeur de trait **ni** taille propre dans `.SchLib` (FONTID + table).

Commit : `51c0e9c` sur `bigb/schlib-reader`, fusionné dans `main`.

---

## 2026-12-01 — LIB-4 : la seconde passerelle, `.kicad_mod` lu ET écrit (carte `t_7a563ae5`) ✅

**Mandat.** La décision du 2026-12-01 (« le modèle est natif, Altium et KiCad sont des passerelles
qu'on lit ET qu'on écrit ») n'était tenue que pour Altium : `.PcbLib` entre (`t_b68ad103` →
`t_184903a6`) et sort (`t_fef5ce0b`), mais rien ne lisait ni n'écrivait un `.kicad_mod` — le format
**texte**, celui des archives UltraLibrarian/SnapEDA, et la passerelle de secours quand un `.PcbLib`
est d'une version non couverte. LIB-4 est cette passerelle, dans les deux sens.

**Livré.**

- `core/io/kicad/KicadModIo.{h,cpp}` — lecteur/écrivain de `.kicad_mod` : **deux générations** de
  syntaxe (`(module …)` KiCad 5, `(footprint … (version N))` KiCad 6+), pastilles (`smd`,
  `thru_hole`, `np_thru_hole`, `connect` × `circle|rect|oval|roundrect|trapezoid`) avec taille,
  position, rotation, **foret** (rond ou ovale, avec offset), couches nommées, `roundrect_rratio`,
  `rect_delta` ; graphismes `fp_line`, `fp_arc` (les deux formes), `fp_circle`, `fp_rect`,
  `fp_poly` (anneau, remplissage) ; textes `fp_text` **et** la forme `(property "Reference" …)` de
  KiCad 9 ; le lien 3D (`model` + échelle/offset/rotation) ; `attr`, `descr`, `tags`, hauteur.
- `core/io/kicad/KicadModBlock.{h,cpp}` — le pont vers le **modèle natif** : mêmes entités que le
  lecteur `.PcbDoc` (`pcb::padGeometry`, polylignes `pcb.role`, 16 segments pour un arc), mêmes
  tags, et les métadonnées dans `BlockDef::meta` (hauteur, description, couche de référence,
  courtyard — KiCad est le format qui l'ÉNONCE, sur `F.CrtYd`).
- `core/io/kicad/KicadModWriter.{h,cpp}` — le sens inverse : `kicadModFootprintFromBlock` (pastilles
  par `pcb::padFrame`, jamais une copie privée des nombres) et l'écrivain qui **relit et réécrit**
  ce qu'il vient d'écrire ; octets identiques + digest identique, sinon refus et aucun fichier.
- `IMPORTKICADMOD <f> [out.vkd]` et `EXPORTKICADMOD <fichier|dossier> [nom …]` dans la famille
  `FOOTPRINT`/`FOOTLIB`, donc par le `CommandProcessor` unique (CLI, IPC, GUI).
- `core/io/SexpRead.{h,cpp}` — le lecteur s-expression extrait de `io/KicadSchIo.cpp` et **partagé** :
  une seule définition de la grammaire KiCad, deux lecteurs (schéma, empreinte), qui ne peuvent plus
  diverger sur ce qu'ils acceptent.

**Preuve (BigB, 2026-12-01).**

- **Fichier de référence réel (SnapEDA)**, téléchargé et haché : `SOP65P490X110-8N.kicad_mod`,
  dossier `legacy/pcb/snapeda/footprints` du dépôt `49bitcat/nileswan` @`290e4cc`,
  https://raw.githubusercontent.com/49bitcat/nileswan/290e4cc8963fd199b38e9deb83bb4a97b4bcecac/legacy/pcb/snapeda/footprints/SOP65P490X110-8N.kicad_mod
  — **sha256 `8a638d02d39729ce21fd5c4ffac616381193269d6f58209b7c5de012d9746832`** (3 968 B),
  syntaxe `(footprint … (version 20221018))`, **8 pastilles `roundrect`** 1,47 × 0,48 (rratio 0,06)
  + `(model "${KIPRJMOD}/snapeda/models/TPS3619-50DGK.step" (rotate (xyz -90 0 0)))`.
  Second fichier, autre génération : `HRS_DF40HC(3.0)-100DS-0.4V(58-snapeda).kicad_mod`
  (`luxonis/oak-hardware` @`0df22b2`, **sha256 `e0f7e605…75d0`**, 24 276 B), syntaxe **legacy
  `(module … (tedit …))`** : **100 pastilles** et 107 graphismes, dont 100 `fp_poly` sur
  `Dwgs.User` — lu sans un seul élément non modélisé.
- **Juge tiers — KiCad 9.0.8 lui-même** : `kicad-cli fp upgrade <lib.pretty> -o out --force` ré-émet
  le fichier dans sa syntaxe courante (donc KiCad le PARSE et annonce sa propre lecture), et
  `kicad-cli fp export svg <lib.pretty> -l F.Cu` le trace. Comparaison pastille par pastille entre
  la réémission de KiCad et notre rapport (`/tmp/kicad-judge/compare.py`, aucune ligne de code
  commune) : SnapEDA SOP **8/8, écart max 0,000000000 mm** sur x, y (retournement de Y compris) et
  taille ; `R_0603` **2/2** et `SOT23` **3/3**, écart nul. Les trois fichiers sont aussi tracés en
  SVG par KiCad — un fichier « valide pour notre lecteur » mais refusé par KiCad ne passerait pas.
- **Round-trip natif** : `R_0603` de `share/footprints` → `.kicad_mod` → relu → **même digest** et
  mêmes 2 pastilles (centre, taille, forme, couche) à 1 µm ; la **hauteur** (0,5 mm) voyage par
  `(property "Height" "0.5")`, que KiCad 9 conserve verbatim (mesuré), et le bloc relu la retrouve.
  Sur le vrai SOP SnapEDA : lire → écrire → relire = **même digest** (`ea729227…5a7d`), fichier
  fixed point.
- **`IMPORTKICADMOD` écrit un document natif et le relit** : `/tmp/kicad-proof/SOP65.vkd`
  (22 entités, 8 pastilles) → relu : **les mêmes 8 pastilles**, positions à 1 nm.
- **Refus nommés, tous couverts par un test** : version inconnue, `(footprint …)` sans version,
  anneau de `fp_poly` qui revient sur son premier sommet avant de fermer, point qui n'est pas un
  `(xy …)`, valeur qui n'est pas un nombre en mm (« aucune unité ne peut être supposée »), pastille
  `custom`, empreinte placée hors de son origine, pastille `trapezoid` côté pont, ratio
  `roundrect` hors de (0, 0,5], pastille traversante sans foret côté écrivain.
- Suite debug **868 cas · 864 verts · 4 sautés · 26 429 assertions · 0 échec** (sous
  `xvfb-run`, rc=0) — soit la base 860/856/4/26 177 **plus** 8 cas neufs (248 assertions) et +4
  assertions de registre pour les deux commandes. Sans `xvfb-run`, 5 cas de rendu hors écran
  sautent (pas de contexte GL dans cette session) : c'est l'environnement, pas une régression.
- `PCBDRC` sur `S5M0PCBA1` (sha256 `54c49d8b…0e9`, **inchangé**) : width 400 objets / 0 violation
  (plus fin 0,2000 mm), clearance 1 110 objets / 259 066 paires / 0 violation.

**Décisions, et pièges.**

- **La génération de syntaxe n'est pas l'identité d'une empreinte** : le digest ne replie ni
  `version`, ni `generator`, ni le fait qu'un arc ait été lu sous la forme legacy. Sans ça,
  `read(legacy) → write → read` ne peut pas donner le même digest, et la preuve « le fichier est un
  fixed point » devient impossible à énoncer.
- **Y se retourne, les angles non.** Mesuré contre le tracé SVG de KiCad 9 : `(at 0 0 30)` dessine
  l'axe long à 30° anti-horaire à l'écran. Retourner aussi l'angle aurait mirroré silencieusement
  toutes les pastilles tournées — le genre d'erreur qu'aucune pastille symétrique ne révèle.
- **La hauteur n'a pas de champ dans le format** : on ne l'invente pas, on la porte en
  `(property "Height" …)`. Vérifié : KiCad 9 la parse, la conserve à la réémission, ne la perd pas.
- **`roundrect` → rectangle est une décision du MODÈLE, pas du pont** : `PcbDocIo` applique déjà
  cette règle aux pastilles arrondies d'Altium ; le pont la nomme au lieu d'inventer une cinquième
  forme de pastille. Corollaire mesuré : quand le rayon vaut la demi-largeur, c'est un **stade** et
  l'ovale est exact — le pont le fait, sans note.
- **Un `.kicad_mod` de bibliothèque n'a pas de placement** : son ancre EST l'origine. Un fichier qui
  énonce `(at 10 20)` est une empreinte levée d'une carte, et la lire comme une empreinte de
  bibliothèque déplacerait toutes ses pastilles en silence → refus nommé.
- **L'entité texte du document ne porte qu'une hauteur** : un texte KiCad dont la police énonce
  `size w != h` est donc nommé à l'import, pas aplati en silence.
- **Un courtyard ÉNONCÉ mais non DESSINÉ ne s'écrit pas** : `R_0603` porte 3,1 × 1,6 mm en
  métadonnée et ne dessine rien sur la couche 71 ; un courtyard KiCad est une géométrie sur
  `F.CrtYd` et la métadonnée n'énonce aucun centre. L'export le dit — placer un rectangle au centre
  serait deviner (l'écrivain `.PcbLib` a la même limite, pour la même raison).

**Limites nommées (dites à chaque appel, jamais silencieuses) :** le foret d'une pastille
traversante n'entre pas dans le modèle de document (contour seulement) ; une pastille `trapezoid`
est refusée ; une pastille `custom` est refusée ; le modèle 3D reste une RÉFÉRENCE (carte LIB-5 pour
le champ natif) ; les champs de pastille non modélisés (`solder_mask_margin`, `tstamp`…) sont
**comptés et nommés** (`16 element(s) this reader does not model` sur le fichier SnapEDA).

## 2026-12-01 — LIB-3 : écrire un `.PcbLib` — l'écrivain, et le round-trip prouvé au digest (carte `t_fef5ce0b`) ✅

**Mandat.** La décision du 2026-12-01 (« le modèle est natif, Altium et KiCad sont des passerelles
qu'on lit ET qu'on écrit ») n'était tenue qu'à moitié : le lecteur `.PcbLib`/`.IntLib` livré par
`t_b68ad103` → `t_184903a6` faisait ENTRER les empreintes, rien ne les faisait SORTIR. LIB-3 est le
sens inverse : `EXPORTPCBLIB` produit une bibliothèque Altium depuis les blocs natifs, et l'écrivain
est l'inverse **exact** du lecteur — pas un renderer « à peu près ».

**Livré.**

- `core/io/altium/PcbLibWriter.{h,cpp}` : l'encodeur du conteneur (un stockage racine par empreinte
  avec `Data`/`Parameters`/`Header`, `Library/{Header,Data,EmbeddedFonts}`, et
  `Library/Models/{Data,Header,<n>}` quand un corps 3D voyage), plus le pont INVERSE
  `pcbLibFootprintFromBlock` (pastilles par `pcb::padFrame` — l'inverse de `padGeometry`, jamais une
  copie privée des nombres ; pistes une par segment ; arcs **reconstruits** depuis leur polyligne 16
  segments ; fills et régions depuis leurs anneaux ; textes depuis l'entité).
- Chaque record a **exactement la longueur que le lecteur décode** : arc 45 octets, piste 33, texte
  35, fill 37, pastille 110 — ou 120 quand elle énonce une rotation de trou et une plage de couches
  (les deux champs du lecteur partagent les mêmes huit octets) —, région 22 + anneau, modèle 22 +
  propriétés. Les octets que le lecteur ne décode pas sont **zéro** : rien n'est inventé.
- **Refus NOMMÉS**, et aucun fichier écrit : région qui énonce des trous (le lecteur en compte le
  nombre, pas les anneaux), corps 3D `EMBED` sans ses octets, pastille sans désignateur ou sans
  taille, texte sans chaîne, nom non Latin-1 / en double / > 31 caractères / porteur de `|`, ancre
  non nulle (le format n'a pas de champ d'ancre : l'origine **est** le repère), bulle sur une piste
  (un segment d'arc ne peut pas être écrit droit), bibliothèque vide.
- `EXPORTPCBLIB <out.PcbLib> [nom …]` — ou un dossier, une `<NOM>.PcbLib` par empreinte — dans la
  famille `FOOTPRINT`/`FOOTLIB`, donc par le `CommandProcessor` unique (CLI, IPC, GUI).
- `io/altium/PcbLibIo` : `PcbLibModel::body` porte les octets du corps 3D (un `.PcbLib` recopié ne
  perd plus le STEP du constructeur), `pcbLibFootprintDigest` énonce l'identité d'une empreinte à la
  résolution du format (1 nm, 1e-4°) et `pcbLibFootprintDigestLines` dit quel champ a bougé.
- `altium::cfbNameCompare` exposé : la règle de recherche du répertoire MS-CFB a désormais **une**
  définition, et l'écrivain trie les empreintes avec elle — c'est ce qui rend
  `write(read(fichier)) == fichier` vrai quel que soit l'ordre demandé.

**Preuve (BigB, 2026-12-01).**

- **Round-trip du vrai fichier** : `SOT230P700X180-4N` lu depuis `LDL1117S50R_.IntLib` (sha256
  `7299eeea…c55`), écrit dans un `.PcbLib` neuf, relu → **même digest**
  `a8929543cdc873075ba4c997e869facbfb4f87f4f3b36892fe726c79ec5bf57b` ; 4 pastilles aux positions du
  fichier à 1 nm (ordre 4,3,2,1), tailles 1,98 × 0,93 et 1,98 × 3,23, couche 1, `holeSize` 0,
  hauteur 1,79999894 mm, courtyard ±4,255 / ±3,5, 14 pistes + 2 arcs plein cercle, et le corps 3D
  **octet pour octet** (24 685 octets zlib, `streamBytes` et `streamCompressed` identiques). Le
  `.PcbLib` produit ne déclenche **aucun** warning du lecteur (Header, PATTERN et framing
  concordent) — c'est le « lisible sans tolérance spéciale » de la carte.
- **Pont natif** : `R_0603` (2 pastilles, 5 traits) et `SOT23` (3 pastilles, 5 traits) exportés
  depuis `share/footprints`, chacun `verified` (fixed point) ; un fichier de **deux** empreintes fait
  5 632 octets, sha256 `20b82386…6e36`, 2 empreintes / 5 pastilles / 10 traits, et 7-Zip lit le
  conteneur (10 flux).
- **Le digest est un fixed point du pont** : lire → bloc → empreinte → digest identique
  (`1a473ce1…41c9`) ; `RICH-1` — toutes les familles de records, pastille traversante, rect, ovale,
  piste, arc plein, fill, région, texte — `08a8129e…347` inchangé.
- Suite debug `860 cas · 856 verts · 4 sautés · 26 177 assertions · 0 échec` ; `ctest` release
  `860/860` (0 échec). `PCBDRC` sur `S5M0PCBA1` (sha256 `54c49d8b…0e9`) inchangé : width 400 objets /
  0 violation (plus fin 0,2000 mm), clearance 1 110 objets / 259 066 paires / 0 violation — et le
  diff ne touche ni `core/pcb` ni `Drc.cpp`, donc aucun board existant n'est dans le chemin.

**Pièges mesurés.**

- **Les records du vrai fichier sont plus longs que ce que le lecteur lit** : sous-record 5 d'une
  pastille = **180** octets (le lecteur s'arrête à la plage de couches), sous-record 6 = **651**
  octets de table par couche, arc = **60**, piste = **49**. Recopier ces octets serait inventer :
  l'écrivain écrit la longueur que le lecteur énonce et le dit.
- **`toLayer`/`fromLayer` et la rotation de trou se recouvrent** (f64 à 110..117, octets à 114 et
  117). L'écrivain écrit le double PUIS les deux octets : quand les valeurs viennent du fichier, les
  huit octets sont reproduits exactement. Une pastille qui énonce une rotation sans plage est
  refusée.
- **L'ordre des empreintes est l'ordre du conteneur** (nom le plus court d'abord, puis majuscules).
  Écrire dans l'ordre demandé faisait échouer le fixed point sur une bibliothèque de **deux**
  empreintes — trouvé par le contrôle `verified`, pas par relecture.
- **Un digest à 6 décimales doit arrondir AVANT de formater** : un pont qui moyenne des sommets rend
  `-1e-17`, que `QString::number` imprime `-0.000000` — deux digestes différents pour le même point.
  Corollaire côté test : une valeur non multiple de l'unité (1,0 mm) ne revient pas au même endroit,
  donc les fixtures du test prennent des multiples entiers de 1/10 000 mil.
- **Un corps 3D est adressé par index de flux** (`Library/Models/<index dans l'empreinte>`) : une
  bibliothèque ne peut porter qu'UN corps embarqué ; deux sont refusés nommément plutôt que d'écrire
  deux fois le même chemin.
- **Le fichier est relu APRÈS écriture** : `writePcbLibFile` ne rend `ok` que si le fichier se relit
  et se réécrit à l'identique ; un refus supprime le fichier (aucun export raté ne laisse de fichier).

**Limites nommées et dites à chaque écriture** : `Library/Data` ne porte que KIND / VERSION /
MASTERSTACK_NAME (un vrai fichier en porte 91 ko de `V9_MASTERSTACK_*`, que notre lecteur ignore) ;
la table de cuivre par couche d'une pastille (sous-record 6) n'est pas écrite ; les champs d'en-tête
non décodés sont zéro. Un fichier produit est lisible par **notre** lecteur sans tolérance spéciale
(le contrat de la carte) et son conteneur est valide pour 7-Zip ; qu'Altium Designer l'ouvre n'est
pas prouvé, et c'est écrit ici plutôt que supposé.

Branche `bigb/pcblib-writer`, commit `ef8cbad` (+ cette entrée), fusion dans `main` dans la foulée.

---

## 2026-12-01 — PCB-ECO3 clos / le lecteur d'empreinte `.PcbLib`/`.IntLib` branché dans l'ECO : `comp.add:VREG-5V` appliqué, DRC 0/0, UNDO propre (carte `t_184903a6`) ✅

**Mandat, et la question qui l'a ouvert.** Carte `t_184903a6`, issue de PCB-ECO2 : `comp.add` était le
seul type d'entrée ECO jamais applicable, et la mesure disait exactement ce qu'il coûtait — **une**
entrée (`comp.add:VREG-5V`, empreinte `SOT230P700X180-4N`, 4 pastilles) en face d'un lecteur de format
estimé à 600–900 lignes. La carte a donc été créée **bloquée** (`needs_input`) plutôt que d'ouvrir une
brique de format par effet de bord. L'arbitrage est tombé le 2026-12-01 : **« les deux en échange, natif
à nous »** (décision de Lex, consignée par `t_b68ad103` et `t_133fd31e`) — le modèle reste le nôtre,
Altium et KiCad sont des passerelles qu'on **lit** et qu'on **écrit**.

**Livré, en quatre cartes dont celle-ci est la clôture.**

- `t_b68ad103` (`7ad1e4a`, fusion `cc35bbf`) — **le lecteur** : `core/io/altium/PcbLibIo.{h,cpp}` lit le
  conteneur `Cfb` existant, inflate les flux `PCBLib/*.pcblib` d'un `.IntLib` (octet de préfixe + zlib)
  et rend, par empreinte, les pastilles (taille, position, couche, forme, trou), les traits, arcs,
  fills, régions et textes, la hauteur, le courtyard et la couche de référence **dérivés et nommés**,
  le modèle 3D comme référence. Deux prémisses de la carte corrigées par la mesure : `Library/Data`
  n'est pas la table des empreintes, et l'ordre des records de pastilles n'est pas un contrat (4,3,2,1).
- `t_133fd31e` (`a9bdd03`, fusion `583d0cd`) — **le socle natif** : `share/footprints/*.vkd` +
  `index.json` (index DÉRIVÉ, relu après écriture), `BlockDef::meta`, commandes `FOOTPRINT`/`FOOTLIB`.
- `t_c96a1e1b` (`88d12d6`, fusion `af7b643`) — **la fixture** : un `.PcbLib` écrit **à l'exécution** par
  notre `CfbWriter` (`QUAD-TEST`, 4 pastilles inventées, tailles distinctes, motif hors-centre), donc
  aucun octet constructeur livré, et un test qui juge la géométrie (désignateurs, tailles des trois
  piles, formes, écarts relatifs, ancre (0,0), `padBounds`).
- `t_b2749249` (`6f69658`, fusion `9df4fbe`) — **l'application** : `ECODIFF <sch> LIB
  <f.PcbLib|.IntLib> [AT x,y [ROT deg]]`, `comp.add` versé par le **même** `pourBlock()` qu'une
  empreinte native (`PcbLibBlock` → `BlockDef`), noms de pastilles comparés aux broches **avant** tout
  versement, une transaction, un UNDO.

**Preuve sur `main`, refaite aujourd'hui sur une copie `/tmp` des deux fichiers** — le `.PcbDoc` du
vault n'est jamais réécrit. Bibliothèque : `LDL1117S50R_.IntLib`, sha256
`7299eeead8ef04f3c222a92ae461d88a58e2fb8a318e59c80ac2298cab107c55`, qui porte **une** empreinte
(`SOT230P700X180-4N`). Binaire release `build/release/cli/vikicad-cli` (sha256 `0723543e…3a7f`) ; le
binaire debug rend les mêmes chiffres.

    ECODIFF S5M0PCBA1.SchDoc          : 26 applicables · 46 en attente (inchangé, sans LIB/AT)
    ECODIFF … LIB <intlib> AT 88,78   : 27 applicables · 46 en attente
    PCBDRC (avant)                    : width 400 objets 0 violation · clearance 1110 objets /
                                        259 066 paires 0 violation
    ECO APPLY comp.add:VREG-5V        : 1 appliquée · 0 refusée · 45 en attente
      'VREG-5V' poured from 'SOT230P700X180-4N' … at (88.000,78.000) rot 0.0
      : 4 pad(s), 21 entities, ONE transaction
    PCBINSPECT COMPONENT VREG-5V      : footprint SOT230P700X180-4N · pads 1 2 3 4 ·
                                        layer PCB_Cu_Top · x=88 y=78 rotation=0 · 21 ids
    PCBDRC (après)                    : 400 objets / 1110 objets / 259 066 paires, 0 violation
    UNDO                              : undid ECO comp.add VREG-5V
    ECODIFF (recalcul) + ré-apply     : 27 applicables de nouveau, la même entrée s'applique
                                        encore → la pièce avait bien disparu

Les quatre pastilles tombent sur l'ancre **plus** les offsets de la bibliothèque, mesurés sur les
`bounds` des objets versés : pad 1 `(84.985, 80.300)`, pad 2 `(84.985, 78.000)`, pad 3
`(84.985, 75.700)`, pad 4 `(91.015, 78.000)` — 1.98 × 0.93 mm pour 1–3, 1.98 × 3.23 mm pour le tab,
soit `(88,78) + (-3.015, +2.3 / 0 / -2.3)` et `(88,78) + (3.015, 0)`. La rotation est prouvée à part
par le cas `[compadd]` : 90° envoie les pastilles en `(100.000, 47.460)`, `(100.000, 52.540)`,
`(97.460, 53.810)` pour une pose en `(100,50)`.

**Ce que la clôture ne prétend pas.** (1) Le lecteur ne débloque **qu'une** entrée : la bibliothèque
citée ne porte qu'`SOT230P700X180-4N`, et depuis ce chantier les autres `comp.add` refusent en
**nommant** l'empreinte manquante et la liste de ce que la bibliothèque porte — un refus plus utile,
pas une application. (2) `fp.chg` reste refusé : renommer un motif sur une pièce existante est un autre
geste. (3) Le DRC **ne mesure pas** une pastille sans net (`Drc.cpp` : `pcb.net` vide ⇒ `continue`),
donc le 0/0 dit que le versement n'a rien cassé d'autre, pas que le placement est propre : celui-ci a
été jugé séparément, nets attachés, dans un processus jetable — **1122 objets / 266 147 paires /
0 violation** (contre 1110 / 259 066 avant : les 12 objets neufs sont bien mesurés).

**Compteurs.** debug : **856 cas · 852 verts · 4 sautés · 25 983 assertions · 0 échec** ; le cas
`[compadd][ref]` (la vraie paire et la vraie bibliothèque) **joue** sur BigB — 1 cas, 29 assertions —,
et `[pcblib]` reste à 6 cas / 236 assertions. Release reconstruit (151 cibles), chemin de la CI :
**100% tests passed, 0 tests failed out of 856 (78,06 s)**.

**Le coût réel, en face de l'estimation.** Le lecteur seul fait **1 314 lignes** (`PcbLibIo.h` 281 +
`PcbLibIo.cpp` 1 033) contre 600–900 estimées pour l'ensemble ; le pont `PcbLibBlock` 247 lignes, la
fixture et son cas 166, la charpente `AltiumLibFixture.h` 146 — et **quatre** cartes au lieu de 2–3,
parce que le socle natif et la fixture ont été découpés pour rester prouvables séparément. L'estimation
était basse d'un facteur ~2 sur le lecteur ; le découpage, lui, a tenu.

**Reste, nommé et déjà porté par une carte.** `t_fef5ce0b` (LIB-3) : l'écrivain `.PcbLib`, le sens
inverse, sans lequel on importe sans jamais rien produire. Hors périmètre et non ouvert : que le DRC
mesure le cuivre sans net, et `fp.chg` par comparaison de géométries.

**Livraison.** Branche `bigb/eco3-close` (la branche `bigb/pcblib-reader` de la carte est déjà fusionnée
en `cc35bbf` : repartir d'elle aurait réécrit une branche poussée) ; le sha du commit et celui de la
fusion sont consignés dans le résultat de la carte `t_184903a6`.

## 2026-12-01 — PCB-ECO3-applique / `comp.add:VREG-5V` versé depuis le `.PcbLib`, DRC 0/0 et UNDO propre (carte `t_b2749249`) ✅

**Mandat.** Carte `t_b2749249`, troisième fille de PCB-ECO3 (`t_184903a6`) : brancher le lecteur
`.PcbLib` dans le **chemin ECO**, pour que l'entrée `comp.add:VREG-5V` de `S5M0PCBA1.SchDoc` ↔
`.PcbDoc` trouve la géométrie de `SOT230P700X180-4N` dans `LDL1117S50R_.IntLib` et **l'applique**.
Preuves exigées : (1) `ECO APPLY comp.add:VREG-5V` pose pads et contour au bon endroit (rotation et
point d'ancrage de l'empreinte respectés) et `UNDO` la défait proprement ; (2) `PCBDRC` 0 violation
avant **et** après ; (3) `ECODIFF` passe de 26 applicables / 0 appliquée à 1 appliquée.

**Ce qui manquait, exactement.** Le lecteur (`t_b68ad103`, `cc35bbf`) rendait la géométrie, le socle
natif (`t_133fd31e`, `583d0cd`) savait poser une empreinte, la fixture (`t_c96a1e1b`, `af7b643`)
jugeait la lecture — mais rien ne reliait les deux : `pcb/Eco.cpp` refusait `comp.add` sur un motif
fixe (« its pads come from the footprint '…' (.PcbLib), which no document here carries ») et
`applyEcoEntry` n'avait pas de branche pour ce type.

**Livré.**

1. `io/altium/PcbLibBlock.{h,cpp}` — le **pont** : un `PcbLibFootprint` (résultat de lecture) devient
   un `BlockDef` (le modèle d'empreinte du dépôt, LIB-1). Les pastilles passent par
   `pcb::padGeometry` — c'est-à-dire l'outline exact des pads du `.PcbDoc`, pas une seconde
   géométrie ; les traits sont des polylignes à la largeur du record, les arcs une polyligne à
   16 segments (l'approximation déclarée de `PcbDocIo::addArc`), les fills/regions des polylignes
   fermées, les textes des `TextEntity`. La métadonnée du bloc (nom, hauteur, courtyard, côté) est
   celle que le lecteur a **dérivée**, jamais une valeur plausible inventée.
2. `pcb::padShapeFromAltium` dans `PadStack` — la règle « code 1 = cercle (ovale si les côtés
   diffèrent), 2 = rect, 3 = octogone » était un `static` de `PcbDocIo.cpp` ; elle est maintenant
   partagée par le lecteur `.PcbDoc`, les ouvertures de masque et le pont, donc les trois ne peuvent
   plus diverger.
3. `pcb/FootprintLib` : `pourBlock()` extrait de `insertFootprint`, et `insertPcbLibFootprint()` —
   **le même versement** pour les deux sources d'empreinte (`.vkd` de `share/footprints` et
   `.PcbLib`), mêmes tags `pcb.comp`/`pcb.pad`/`pcb.net=""`, même ligne `Components6`, une seule
   transaction.
4. `pcb/Eco` : `EcoGeometry` (bibliothèque lue **une fois** par session) et `EcoPlacement` ;
   `comp.add` est applicable quand la feuille énonce l'empreinte **et** qu'une bibliothèque nommée la
   porte **et** que les noms de pastilles concordent **et** qu'une position est énoncée. Le motif est
   **re-résolu à l'apply** (le diff est un instantané).
5. Grammaire : `ECODIFF <sch> [LIB <f.PcbLib|.IntLib>] [AT <x>,<y> [ROT <deg>]]`, bibliothèque et
   point conservés en session (`docs/AGENT.md`).

**La seule décision de conception, et pourquoi elle est là.** Une pièce ajoutée n'a **aucune**
coordonnée de carte : le schéma n'en porte pas. `AT` est donc obligatoire, et son absence est un
**refus nommé** — pas de pièce déposée à l'origine « en attendant ». Conséquence voulue : sans
`LIB`/`AT`, les compteurs d'avant sont préservés à l'identique (46 entrées, **26 applicables**),
donc cette carte ne change rien pour qui n'a pas de bibliothèque à nommer.

**Preuve, sortie brute.** Fichiers : le `.PcbDoc` du vault est copié dans `/tmp` et **jamais**
réécrit; la bibliothèque est le vrai fichier
`/mnt/ssd120/LSB/_3_Ressources/25-PCB_Desing/Library_and_schematic/ALTIUM/Composantes_Telecharges/LDL1117S50R_.IntLib`
(sha256 `7299eeead8ef04f3c222a92ae461d88a58e2fb8a318e59c80ac2298cab107c55`).

    ECODIFF … LIB <intlib>                 : 46 entrées · 26 applicables · 1 comp.add refusé
    ECODIFF … LIB <intlib> AT 88,78        : 46 entrées · 27 applicables · comp.add:VREG-5V applicable
    ECO APPLY comp.add:VREG-5V             : 1 applied · 0 refused · 45 still pending
      entities sha256 882dc44fda37dbfa → 7e0759f34a3705b6 · design inchangé
      'VREG-5V' poured from 'SOT230P700X180-4N' … 4 pad(s), 21 entities
    PCBINSPECT COMPONENT VREG-5V           : x=88 · y=78 · rotation=0 · footprint SOT230P700X180-4N
                                             · pads 1 2 3 4 · layer PCB_Cu_Top
    PCBDRC                                 : width 400 objets 0 violation · clearance 1110 objets,
                                             259 066 paires, 0 violation
    UNDO                                   : undid ECO comp.add VREG-5V
    ECODIFF (recalcul) + ré-apply          : 882dc44fda37dbfa de retour, la même entrée s'applique
                                             encore (donc la pièce avait disparu)

Les quatre pastilles tombent exactement sur l'ancre **plus** les offsets de la bibliothèque —
(84.985, 80.300), (84.985, 78.000), (84.985, 75.700), (91.015, 78.000) pour une pose en (88,78) —
et un second essai en rotation 90° les envoie en (100.000, 47.460), (100.000, 52.540),
(97.460, 53.810) pour une pose en (100,50) : c'est la rotation de l'empreinte autour de son point
d'ancrage, mesurée et non supposée (cas `[compadd]`).

**LA LIMITE QUE LA CARTE NE DIT PAS, ET QUI CHANGE CE QUE LE 0/0 PROUVE.** `PCBDRC` **ne mesure pas**
une pastille sans net : `Drc.cpp` `collectObjects` fait `if (net.isEmpty()) continue;`. Une pièce
fraîchement versée porte `pcb.net=""` (les nets sont l'affaire des entrées `net.add`/`net.chg`, pas du
versement), donc « 0 violation avant / 0 après » est **vrai mais ne juge pas le placement**. Le
placement a donc été jugé **séparément**, dans un processus jetable : verser la pièce, **re-diffuser**
(ses pads existent maintenant), appliquer `ALL` — les `net.add`/`net.chg` qui lui donnent ses nets
deviennent applicables — puis `PCBDRC` : **1122 objets mesurés · 266 147 paires · 0 violation**
(contre 1110 / 259 066 avant : les 12 objets neufs sont bien mesurés). C'est ce chiffre qui dit que
`(88,78)` est propre ; le 0/0 de la preuve d'acceptation dit seulement que le versement n'a rien cassé
d'autre. À ouvrir comme carte si l'on veut que le DRC voie le cuivre sans net (le même angle mort que
le DRC a sur les pours sans net, déjà nommé dans son rapport).

**Pièges.**

- **Un motif dont les pastilles ne sont pas les broches de la feuille est refusé avant le
  versement** : sinon on place une pièce inconnectable et le DRC ne le verra pas (pastilles sans
  net). La comparaison se fait sur les noms, normalisés comme partout (`normPad`), pas sur l'ordre —
  l'ordre des records d'une bibliothèque Altium n'est pas un contrat (mesuré 4,3,2,1).
- **`AT` est une position d'ANCRE, pas un barycentre** : le pont ne recale rien. La fixture du test
  `[compadd]` est volontairement hors centre — pastilles en (-2.54, 0), (2.54, 0) et (3.81, 2.54),
  donc un barycentre en (1.27, 0.847) et pas à l'origine — pour qu'une ancre devinée échoue.
- **Le `.PcbDoc` du vault ne doit jamais être le document de travail** : la preuve tourne sur une
  copie dans `/tmp`, non sauvée. `open … --save` sur un fichier importé écrirait un `.vkd`, pas le
  `.PcbDoc` — mais on ne le tente pas.

**Compteurs.** debug : **856 cas · 852 verts · 4 sautés · 25 983 assertions · 0 échec** (base sur
`main` : 853 / 849 / 4 / 25 887 — +3 cas, +96 assertions, tous dans `tests/test_pcb_eco.cpp`) ;
release reconstruit : **856 / 852 / 4 / 25 983 / 0** sous `xvfb-run`, et le **chemin de la CI**
(`ctest --test-dir build/release`) : **100% tests passed, 0 tests failed out of 856 (82,58 s)**.
`[pcblib]` reste à **6 cas · 236 assertions** après extraction de la charpente de fixture dans
`tests/AltiumLibFixture.h` (une seule définition des records Altium pour les deux fichiers de test).
Contrôle de mutation sur le pont : décaler les pastilles de 1 mm (`p.position.x + 1.0`) fait tomber
**2 cas sur 3** (65/67 assertions), puis le fichier est restauré octet pour octet.

**Livraison.** Branche `bigb/eco-compadd` (la branche `bigb/pcblib-reader` de la carte est déjà
fusionnée dans `main` en `cc35bbf` : repartir d'elle aurait obligé à la réécrire, ce qui est interdit
sur une branche poussée) — commit `6f69658`, fusion `6e0d324` sur `main`. `[pcblib]` rejoué après
extraction : identique, la charpente de fixture n'a rien changé au lecteur ni à ses assertions.

## 2026-12-01 — IO-PCBLIB-fixture / la fixture `.PcbLib` générée et le test qui juge la géométrie (carte `t_c96a1e1b`) ✅

**Mandat.** Carte `t_c96a1e1b`, fille de PCB-ECO3 (`t_184903a6`) : une fixture `.PcbLib` **écrite par
notre `CfbWriter`** (empreinte simple à quatre pastilles, tailles et positions connues) et un test
unitaire qui compare la **géométrie lue** — noms, nombre de pastilles, tailles, **positions
relatives**, ancrage — aux valeurs de la fixture, « pas seulement les noms », **sans livrer aucun
octet constructeur**. Acceptation : vert en CI/build release, reproductible sans fichier propriétaire.

**Ce qui existait déjà, et ce que cette carte ajoute.** Le lecteur (`t_b68ad103`, `cc35bbf`) avait
livré une bibliothèque synthétique `SOT-TEST` — quatre pastilles qui recopiaient les valeurs mesurées
du fichier réel — plus son emballage `.IntLib`, et le cas d'acceptation réel (lu sur le vault,
`SKIP` ailleurs). Trois choses manquaient au contrat de cette carte, et ce sont elles qui sont
livrées dans `tests/test_pcblib.cpp` :

| ajout | ce qu'il empêche |
|---|---|
| fixture `QUAD-TEST`, valeurs **inventées** (multiples de 25 mil : 2.54 × 1.27, 1.905 × 0.635, 1.27 × 2.54, 3.81 × 2.54) | qu'on puisse dire que la « géométrie attendue » est une copie de celle du constructeur — il n'y a plus rien de SOT-23 dans la fixture |
| motif **asymétrique et hors centre** (centroïde (5.08, 3.81), pas l'origine) | qu'un lecteur qui « devine » l'ancre au barycentre des pastilles, ou qui recentre sur la boîte englobante, passe le test par symétrie |
| assertions de **positions relatives** (pas de colonne 5.08, pas de ligne 5.08, mêmes colonnes/lignes), de **forme** (rect 2 / ovale 1), de la pile top/mid/bot, et de la **reproductibilité** de la fixture (deux écritures du même helper → octets identiques) | qu'un lecteur qui rend quatre pastilles plausibles dans le mauvais repère, ou qui échange deux offsets de sous-record, passe |

La fixture n'est **jamais stockée** : `syntheticQuadLib()` l'écrit à l'exécution à chaque run, donc
aucun octet — constructeur ou non — n'entre dans le dépôt, et la CI, qui n'a pas le vault, la rejoue
à l'identique. Les assertions nomment la pastille par son **désignateur**, jamais par son index
(l'ordre des records d'une bibliothèque n'est pas un contrat — mesuré 4,3,2,1 sur le fichier réel).

**Preuve, sortie brute.** Aucun fichier propriétaire n'est requis : la CI
(`.github/workflows/ci.yml`, Release + `ctest`) n'a pas le vault, et le cas `[ref]` y est `SKIP`.

    debug  (xvfb-run, QT_QPA_PLATFORM=xcb) : 853 cas · 849 verts · 4 sautés · 25 887 assertions · 0 échec
           base sur main, même binaire          852 cas · 848 verts · 4 sautés · 25 809 assertions   (+1 cas, +78 assertions)
    release (même suite)                     : 853 cas · 849 verts · 4 sautés · 25 887 assertions · 0 échec
    release, tag [pcblib]                    : 6 cas · 236 assertions (158 avant ce cas)
    release, chemin de la CI                 : ctest -> 100% tests passed, 0 tests failed out of 853 (81.94 s)

**Les pièges.** (1) **Mutation de contrôle** : inverser deux offsets de taille dans le lecteur
(`topSize` lu en 25/21 au lieu de 21/25, patch local non commité) fait tomber **3 cas sur 6** et
**32 assertions**, dont le cas neuf — le test mord, il n'est pas décoratif ; le lecteur a ensuite été
remis à l'identique (`git diff` ne porte que le test). (2) Dans **Catch2**, un nom de cas qui contient
une **virgule** est découpé en deux filtres (« No test cases matched ») : filtrer par tag, ou échapper
la virgule — mesuré ici. (3) Le compteur du flux `Header` doit égaler pastilles + traits + arcs +
fills + régions + textes + modèles + records sautés, sinon le lecteur émet un avertissement : la
fixture écrit **4**, et le cas asserte `lib.warnings.isEmpty()` (cadrage exact, `PATTERN` concordant).

**Ce que cette carte ne fait pas.** Elle ne branche rien dans l'ECO : `comp.add:VREG-5V` reste la
carte `t_b2749249`. Elle n'ajoute aucune lecture de format ni aucun modèle d'empreinte : c'est un
test, et la fixture est un moyen de le construire.

---

## 2026-12-01 — LIB-1 / le socle natif des empreintes : `share/footprints`, l'index du trio, `FOOTPRINT` et `FOOTLIB` (carte `t_133fd31e`) ✅

**Mandat.** Carte `t_133fd31e`, avec la décision de Lex du 2026-12-01 en tête : « **les deux en
échange, natif à nous** ». Autrement dit le modèle d'empreinte reste le NÔTRE (l'arbitrage A intact),
Altium et KiCad seront des passerelles lues puis écrites — mais le socle natif n'existait pas. La
moitié « symbole » du problème était déjà résolue (`share/symbols`, `symbolc`, `SYMBOL`/`SYMBLIB`,
`sch/SymbolLib.cpp`) et servait de gabarit à copier ; cette carte livre son pendant « carte ».

**Ce qui a changé.**

| fichier | rôle |
|---|---|
| `core/pcb/FootprintLib.{h,cpp}` (neuf) | la bibliothèque native : racines, `index.json` + repli sur chaque `*.vkd`, pads lus par `pcb::padFrame`, définition d'empreinte, insertion à plat, vues texte |
| `tools/footprints-gen.cpp` (neuf, binaire `footprintc`) | génère `share/footprints/*.vkd` et `index.json` sur le modèle de `symbolc` |
| `core/cmd/CommandsFootprint.cpp` (neuf) | `FOOTPRINT` et `FOOTLIB`, enregistrées par `registerPcbCommands` |
| `core/doc/Block.h` + `core/io/NativeStore.cpp` | `BlockDef::meta` : le **sac de tags du bloc**, colonne `meta` de la table `blocks` (ALTER + lecture dégradée en deux paliers) |
| `share/footprints/` (neuf) | `R_0603.vkd`, `SOT23.vkd`, `index.json` |
| `tests/test_footprint.cpp` (neuf) | 14 cas, 233 assertions |
| `docs/AGENT.md`, `CHANGELOG.md` | la grammaire et l'entrée de journal |

**Les décisions, et ce qui les a mesurées.**

1. **Aucun second modèle de géométrie.** Une empreinte est un `BlockDef` ; ses pastilles sont les
   entités que le lecteur `.PcbDoc` écrit déjà (`pcb.role="pad"`, `pcb.pad`, `pcb.layer`), construites
   par `pcb::padGeometry` — la fonction que l'importeur ET le DRC appellent. Le générateur ne dessine
   donc aucune forme à la main : il passe par le même constructeur, et une pastille de bibliothèque ne
   peut pas être une forme différente de la même pastille sur une carte.
2. **Les métadonnées vivent dans le `.vkd`, pas dans l'index.** La carte demandait « les tags du
   bloc » ; `BlockDef` n'en avait pas. Ajout d'un `QJsonObject meta`, persisté dans une colonne `meta`
   ajoutée par `ALTER TABLE` (même mécanisme que les colonnes de pile de couches) et relue par une
   SELECT à deux paliers, donc **un `.vkd` écrit avant cette colonne s'ouvre encore** — et un bloc
   sans métadonnées s'écrit exactement comme avant (colonne vide).
3. **L'index est DÉRIVÉ, et la dérivation est exécutée.** `footprintc` n'écrit pas l'index depuis ses
   specs : après avoir sauvé chaque `.vkd`, il le **relit** (`NativeStore::load` + `footprintMeta` +
   `readBlockPads`) et bâtit l'entrée depuis le document. Un index qui contredirait les fichiers est
   impossible à produire, et le test `the index agrees with the .vkd files it describes` vérifie
   l'accord nom par nom, pastille par pastille.
4. **Le lien du trio, qui n'existait nulle part.** Chaque entrée porte `symbol` et `model3d` par **nom
   canonique**, et l'index publie la table `trio` complète. Le test ne se contente pas de comparer des
   chaînes : il **résout** le nom dans `share/symbols` (`sch::findSymbol`) — un nom qui ne résout
   nulle part serait un commentaire, pas un lien.
5. **Une pièce posée est un ENSEMBLE d'entités plates** taguées `pcb.comp`, pas un `InsertEntity` :
   c'est la définition de M3 (`pcb/CrossSelect.h`), et c'est ce que lisent `Connectivity`, `NetIndex`,
   le DRC et le writer Gerber. Un `InsertEntity` aurait posé une référence que **personne** de la
   chaîne cuivre ne voit. Une seule transaction couvre tout le versement (pastilles + sérigraphie +
   refdes), donc **un seul `UNDO`**.

**Preuve, sorties brutes.**

```
$ vikicad-cli new --exec "FOOTPRINT R_0603 100,50" --exec "FOOTPRINT SOT23 120,50 90 X Q3" --save-as /tmp/fp-demo.vkd
FOOTPRINT R_0603 at (100.000,50.000) rot=0.0 mirror=none designator=R1 pads=2 entities=8
  pad 1 at (99.175,50.000) size=0.800x0.950 shape=rect layer=TOP
  pad 2 at (100.825,50.000) size=0.800x0.950 shape=rect layer=TOP
FOOTPRINT SOT23 at (120.000,50.000) rot=90.0 mirror=X designator=Q3 pads=3 entities=9
  pad 1 at (120.950,48.900) size=0.600x0.700 shape=rect layer=TOP
  pad 2 at (119.050,48.900) size=0.600x0.700 shape=rect layer=TOP
  pad 3 at (120.000,51.100) size=0.600x0.700 shape=rect layer=TOP

$ vikicad-cli open /tmp/fp-demo.vkd --exec "DESCRIBE"
document: units=mm entities=17 layers=3
layer 'PCB_Cu_Top': 2d=5 polyline=5
layer 'PCB_Overlay_Top': 2d=12 polyline=10 text=2
```

L'écart pastille-pastille de `R_0603` posé à `(100,50)` est **1.650 mm** (`99.175` ↔ `100.825`),
mesuré sur la carte après versement, pas lu dans un commentaire. `FOOTLIB JSON` rend les deux
empreintes avec leurs pastilles, leur hauteur, leur courtyard et le trio :
`trio R_0603: symbol=R footprint=R_0603 model3d=R_0603_3D`.

Suite complète (Debug, `xvfb-run -a env QT_QPA_PLATFORM=xcb`), **même binaire** : base `main` =
`838 cas · 834 verts · 4 sautés · 25 572 assertions · 0 échec` ; avec = **`852 cas · 848 verts ·
4 sautés · 25 809 assertions · 0 échec`** (+14 cas, +237 assertions). Aucune assertion existante
touchée. `build/release` reconstruit, et les 14 cas y passent aussi.

**Déterminisme, mesuré et non supposé.** Deux exécutions consécutives de `footprintc` sur
`share/footprints` : `sha256sum -c` **OK sur les trois fichiers** (`R_0603.vkd`
`64aa8cbb…6884`, `SOT23.vkd` `5f47726a…421e`, `index.json` `acf5ad83…4250`), et les binaires Debug
et Release produisent les mêmes octets. Ça n'a pas été vrai du premier coup, et c'est le piège :
SQLite **réécrit ses pages en place**, donc sauver par-dessus un fichier existant donne le même
*contenu* avec des octets différents — `git status` se salissait à chaque régénération. L'outil
supprime désormais le `.vkd` (et ses `-wal`/`-shm`) avant de le sauver ; « généré » veut dire
reproductible, sinon la bibliothèque livrée n'est pas la bibliothèque produite.

**Les pièges.** (1) `pcb::padFrame` **reconstruit** la taille depuis les sommets : un côté de 0,80 mm
revient à `0.8000000000000003`. Le modèle garde le double ; seul l'index dérivé arrondit au micromètre
(`round6`), sinon le fichier « à lire et à differ » imprimait du bruit de flottant à chaque exécution.
(2) Une colonne ajoutée à `blocks` casse la lecture des `.vkd` existants si on ne dégrade pas : la
SELECT essaie les deux formes, comme le fait déjà la lecture des couches. (3) Un test qui aurait
cherché la bibliothèque par `QCoreApplication::applicationDirPath()` ne l'aurait pas trouvée (les
tests n'ont pas d'instance d'application) : `VIKICAD_FOOTPRINT_DIR` est compilé dans `vikicore`, sur
la règle exacte de `VIKICAD_SYMBOL_DIR`. (4) `TextEntity` n'est pas dans `doc/Entities.h` mais dans
`doc/Annotations.h` — l'erreur de compilation est un « template argument 1 is invalid », pas un
« unknown type ».

**Ce que cette carte ne fait pas — et qui reste ouvert.** Aucun format tiers n'est lu ni écrit ici
(consigne de la carte) : verser un `PcbLibFootprint` dans le même `BlockDef` est le sujet de
`t_184903a6`/`t_b2749249`, et la connexion du lien du trio à l'ECO (`comp.add`) suivra. Le miroir est
**géométrique** et ne bascule pas la pièce côté bas (`pcb.layer` reste celle du bloc) ; l'insertion ne
crée pas de table `Components6` sur un document qui n'en porte pas, et le dit dans ses `notes`. La
bibliothèque ne contient que les deux empreintes d'exemple de la carte : elle est faite pour grossir
par `footprintc`, pas par un éditeur de pastilles (qui n'existe pas encore).

---

## 2026-12-01 — IO-PCBLIB / le lecteur d'empreinte `.PcbLib` / `.IntLib` (carte `t_b68ad103`) ✅

**Mandat.** Carte `t_b68ad103`, fille de PCB-ECO3 (`t_184903a6`). `comp.add:VREG-5V` est refusé depuis
PCB-ECO2 avec une raison nommée : « its pads come from the footprint `SOT230P700X180-4N` (`.PcbLib`),
which no document here carries ». Cette carte ouvre la brique qui répond à cette phrase : lire une
bibliothèque d'empreintes Altium et rendre, pour chaque empreinte, son **nom**, ses **pastilles**
(taille, position relative), son **contour** et son **point d'ancrage**. Elle ne branche rien : le
chemin ECO est la carte `t_b2749249`, la fixture `CfbWriter` la carte `t_c96a1e1b`.

**La prémisse de la carte était fausse, et c'est la première mesure.** La carte annonçait
« `Library/Data` (table des empreintes) » : sur le fichier réel, `Library/Data` est **un seul** record
de propriétés de 91 166 octets (`KIND=Protel_Advanced_PCB_Library`, `V9_MASTERSTACK_*`, la pile de
couches entière), pas une table. **La liste des empreintes est l'arbre de répertoires** : un stockage
racine par empreinte (`SOT230P700X180-4N/{Data,Parameters,Header}`), et `Parameters` porte
`PATTERN`, `HEIGHT`, `DESCRIPTION` dans le même cadrage `u32 longueur + |K=V|…` que `Nets6`. Un
lecteur qui aurait cherché une table dans `Library/Data` aurait trouvé une pile de couches.

**Ce qui a changé.** `core/io/altium/PcbLibIo.{h,cpp}` (neuf) : lecture d'un `.PcbLib` (CFB) et d'un
`.IntLib` (`PCBLib/<n>.pcblib` = 1 octet de préfixe + zlib → un `.PcbLib` complet ; le préfixe n'est
pas supposé, les décalages 0/1/2 sont essayés et celui qui rend une signature MS-CFB gagne) ;
`core/CMakeLists.txt` : `find_package(ZLIB REQUIRED)` et `ZLIB::ZLIB` en PRIVATE, plus la source.
Cadrage repris du lecteur `.PcbDoc` : en-tête `u32 longueur + type 0x11 + nom`, puis un record par
primitive (`u8 type` + sous-records préfixés par leur longueur), codes de `altium_parser_pcb.h`
(KiCad 9) : 1 arc, 2 pad (6 sous-records), 3 via, 4 track, 5 text (2), 6 fill, 11 region, 12 model.
L'API expose `PcbLibPad` (désignateur, position, tailles top/mid/bot, trou, forme, rotation, couche,
expansions pâte/masque, couches to/from), `PcbLibTrack`/`Arc`/`Fill`/`Region`/`Text`, l'**ancre**
(`(0,0)`, le repère de la bibliothèque — jamais un barycentre inventé) et `padBounds()`.

**Cadrage de sortie (consigne de Lex du 2026-12-01 : « les deux en échange, natif à nous »).** Le
lecteur ne pose **aucun** modèle d'empreinte : c'est un **résultat de lecture**, comme
`PcbDocImportResult` l'est pour une carte, et tout ce qu'un `BlockDef` demande est là pour qu'une
passerelle le verse sans convertir une forme — nom, pastilles (forme/taille/position/couche),
traits/arcs/fills/régions, hauteur, **encombrement**, **couche de référence**, et la **référence du
modèle 3D**. Deux de ces champs ne sont pas dans le format, et chacun le dit au lieu de rester vide :
(1) `PcbLibFootprint::courtyard()` lit la **Mechanical 15** (code 71), la couche du gabarit Altium par
défaut — la carte `t_133fd31e` (LIB-1) reçoit à côté `layerExtents()`, l'extent brut **par couche**
(33 : 6 traits, 69 : 4, 71 : 4 sur l'empreinte mesurée), et rend `false` plutôt qu'un encombrement
nul quand rien n'est dessiné là ; (2) `referenceLayer()` est **dérivée des pastilles** (1 ou 32, les
pastilles traversantes en 74 ne votent pas), parce qu'aucune couche d'empreinte n'est écrite dans le
fichier. Le modèle 3D, lui, est bien une **référence** : `PcbLibModel` porte `MODEL.NAME`
(`step_temp.STEP`), `MODELID` (`{AF933E17-…}`), `MODEL.EMBED`, la somme de contrôle, les rotations
2D/3D et le décalage Z, plus le flux qui porte le corps (`Library/Models/0`, 24 685 octets, zlib) —
les octets du STEP ne sont **pas** analysés, le format range un nom, pas une géométrie.
`tests/test_pcblib.cpp` (neuf) : bibliothèque synthétique écrite par notre `CfbWriter` (4 pastilles,
1 piste), la même emballée en `.IntLib` (préfixe + zlib, prouvé sans livrer d'octet constructeur),
le refus d'un `.PcbDoc` par son nom, `looksLikePcbLib` sur fichier, et le cas d'acceptation réel.

**Preuve, sortie brute.** Fichier réel `LDL1117S50R_.IntLib`, sha256
`7299eeead8ef04f3c222a92ae461d88a58e2fb8a318e59c80ac2298cab107c55` : `PCBLib/0.pcblib` 42 760 octets
→ **134 144 octets** de `.PcbLib`, empreinte `SOT230P700X180-4N` :

    PcbLib: the real SOT230P700X180-4N library answers with its full geometry
      4 pastilles   "1" (-3.015, 2.300) 1.98x0.93   "2" (-3.015, 0.000) 1.98x0.93
                    "3" (-3.015,-2.300) 1.98x0.93   "4" ( 3.015, 0.000) 1.98x3.23
      14 pistes (33 : 6, 69 : 4, 71 : 4) · 2 arcs r=0.1 à (-5.005, 2.300) 0..360ᵒ · 1 modèle 3D
      contour 71 (courtyard) = x [-4.255, 4.255], y [-3.5, 3.5] · padBounds = ±4.005 x ±2.765
      ancre (0, 0) · PATTERN = SOT230P700X180-4N · HEIGHT = 1.8 mm · zéro avertissement de cadrage

Suite complète (Debug, `xvfb-run`), **même binaire** : base sans les cas neufs = `833 cas · 829 verts ·
4 sautés · 25 414 assertions · 0 échec` ; avec = `838 cas · 834 verts · 4 sautés · 25 572 assertions ·
0 échec` (+5 cas, +158 assertions). Aucune assertion existante touchée. `build/release` reconstruit
(39/39) et les 5 cas y passent aussi (158 assertions).

**Les pièges.** (1) L'ordre des records de pastilles du fichier est **4, 3, 2, 1** — un test qui
asserte par index mesure l'ordre de stockage d'Altium, pas la géométrie : les assertions nomment le
désignateur. (2) Une chaîne littérale `"P\x00C\x00B\x00 \x00L\x00i\x00b"` ne teste **pas** le
marqueur UTF-16 : `\x00B` est une **échappement hexadécimal** qui avale le `B` (valeur 0x0B) ; le
marqueur est écrit en tableau de `char`. (3) Une pastille de bibliothèque qui déclare la forme 1
(« cercle ») avec deux côtés différents est un **stade** (ovale), pas un cercle — la même règle que le
lecteur `.PcbDoc` ; `LibPad::isOval()` la nomme.

**Ce que cette carte ne fait pas — et qui reste ouvert.** L'empreinte est lue, elle n'est pas
**placée** : `comp.add:VREG-5V` reste refusé tant que `t_b2749249` n'a pas branché ce lecteur dans le
chemin ECO et prouvé `ECO APPLY` + `UNDO` + `PCBDRC 0 avant / 0 après`. L'arbitrage de Lex sur
l'ouverture de cette brique est tombé le 2026-12-01 (« les deux en échange, natif à nous » : Altium et
KiCad sont des passerelles, le modèle interne reste le nôtre) — la carte `t_133fd31e` (LIB-1) pose ce
socle natif juste après, et c'est pourquoi ce lecteur est **fusionné dans `main`** : une passerelle qui
resterait sur une branche ne pourrait pas être versée dans un `BlockDef`.

---

## 2026-12-01 — PCB-J2b / le jalon J2 était clos sans son entrée : la PR #21 est restée morte ouverte, l'entrée et un réglage d'instrument récupérés (carte `t_0648ef52`)

**Mandat.** Carte `t_0648ef52`, ouverte sur une anomalie trouvée par la **veille**, pas par moi :
`PCB-J2` (`t_ff124dc5`) était `done` alors que `origin/bigb/pcb-j2-milestone` portait encore `479205b`,
un commit absent de `main` — l'entrée de jalon (+150 lignes de ce journal), un recalibrage de
`gui-smoke.sh` et deux lignes dans `pcb-export-pour-proof.sh`. Un jalon clos dont la trace n'est pas
dans l'histoire partagée.

**Ce qui a été mesuré avant de fusionner quoi que ce soit.**

| contrôle | sortie brute |
|---|---|
| `git branch -r --contains 479205b` | `origin/bigb/pcb-j2-milestone` **seule** |
| `git rev-list --count main..origin/bigb/pcb-j2-milestone` | **1** (merge-base `d728657`) |
| `grep -c PCB-J2 docs/DEVLOG.md` sur `main` | **0** — l'entrée manquait réellement |
| `gh pr list --head bigb/pcb-j2-milestone` | **#21, state OPEN**, `mergedAt: null` |

**Le commit relu, pas présumé bon — ses trois fichiers n'ont pas le même sort.**

- `docs/DEVLOG.md` (+150) : **valable et toujours absent**. Réinséré tel quel, à sa place
  antichronologique (09:06, entre l'entrée PCB-20 et l'entrée UX4).
- `scripts/gui-smoke.sh` : **périmé, et plus faible que `main`**. Entre-temps `34dcdc2` a repinné le
  même contrat **plus fort** — message `nothing to undo`, `digest` intact, puis une VRAIE édition d'un
  pas défaite par un `Ctrl+Z`. La version d'`479205b` n'asservissait que le **compte** d'entités : la
  fusionner aurait **affaibli** le harnais. **Version de `main` gardée**, conflit tranché dans ce sens.
- `scripts/pcb-export-pour-proof.sh` : **valable, absent de `main`** — `main` portait encore
  `CLI="$ROOT/build/debug/cli/vikicad-cli"`. Les deux lignes sont retenues.

Preuve du réglage d'instrument, dans les deux sens : `CLI=/tmp/no-such-vikicad-cli
scripts/pcb-export-pour-proof.sh` → `missing /tmp/no-such-vikicad-cli (build first)`, rc=1 (avant, la
variable était ignorée et le binaire debug tournait) ; puis la même sonde sans variable → **ALL GREEN**
(GTL 80,78 % d'encre contre 80,70 %, G36 3+171 îlots, PCBDRC 0 violation), rc=0.

**La cause, pas seulement la réparation.** La carte J2 a fait ce que ses rails lui disaient : « fusion
directe seulement si tout est vert » — or elle nommait elle-même **deux rouges**. Elle a donc ouvert la
**PR #21** et s'est fermée `done` avec la PR ouverte. Les deux rouges ont ensuite été corrigés et
fusionnés séparément (`PCB-POURS-D` `t_9cd05c8d`, `PCB-RT1b` `t_7dc7febb`), donc la condition « tout
est vert » était devenue vraie — mais **plus aucune carte n'était ouverte pour rouvrir la PR**, et une
PR ne se rattrape pas toute seule. La veille l'a trouvée sept heures plus tard. Le défaut n'est pas
dans le travail : il est dans la **définition de `done`** d'une carte de clôture, qui doit nommer un
état du **dépôt partagé**, pas un état de la carte.

**Contrat de clôture qui en découle.** Une carte de clôture — jalon, vérif, publication — ne se ferme
pas `done` avant que son commit de DEVLOG soit sur `origin/main` (`git log --oneline -1 origin/main`
doit être ce commit, ou l'historique doit le contenir). Si la fusion est empêchée, la carte reste
`blocked` en nommant la PR, son numéro et son état — elle ne se ferme pas sur une branche. « Travail
fait sur une branche » n'est pas un livrable.

**Vérification sur l'arbre fusionné** (branche `bigb/j2-milestone-merge`) : `cmake --build build/debug
-j12` **rc=0** ; suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` → **833 cas · 829 verts ·
4 sautés · 25 414 assertions · 25 414 passées · 0 échec**, rc=0 (les 824/820 de l'entrée J2, plus les
cas ajoutés par les cartes depuis). Aucune assertion affaiblie : le seul fichier de code touché ici est
un script d'instrument, et sa modification **retire** une valeur en dur au lieu d'en ajouter une.

**Ménage.** `bigb/pcb-j2-milestone` supprimée, locale et distante, après **triage fichier par fichier**
prouvé et non après un `rev-list --count` nul — il vaut **1** pour cette branche, et c'est normal :
`479205b` lui-même n'est pas un ancêtre de `main`, son contenu y est arrivé réécrit. Ce qui est prouvé
à la place : le bloc de 149 lignes de l'entrée J2 est **verbatim** dans `main` (`blk in main` = True),
`scripts/pcb-export-pour-proof.sh` n'a **plus aucune différence** avec la branche, et `scripts/gui-smoke.sh`
en a une — dans le seul sens où `main` est plus fort (les quatre assertions `nothing to undo` que la
branche retirait y sont toujours). **PR #21 fermée** en la renvoyant à cette fusion : son contenu utile
est dans `main`, son contenu périmé est refusé nommément ci-dessus.

---

## 2026-12-01 — PCB-POURS-EXPORT / une découpe de pour survit au `.PcbDoc`, et le GLOSS découpe à son tour (carte `t_2eb75b4c`) ✅

**Mandat.** Carte `t_2eb75b4c`, fille de POURS-D. Le writer `.PcbDoc` portait `Regions6` **tel quel**
et le disait ; une piste ou un barillet qui traversait un pour le découpait dans le document, mais
l'export rendait le fill **du fichier**. Mesuré en POURS-D : un `PCBGLOSS` qui découpait un pour, puis
`EXPORTPCBDOC` et relecture, donnaient **1394 objets relus contre 1425** dans le document (−31). Le DRC
ne voit pas cette différence — il mesure un pour sur sa **frontière**, donc le cuivre qui revient
*à l'intérieur* du fill est un court-circuit qu'aucun contrôle ne nomme.

**La question tranchée par la mesure : le format peut-il porter un fill recalculé ?** Oui, et les trois
faits qui le décident ont été lus sur `S5M0PCBA1` : (1) le record d'une région est un en-tête de 22
octets (couche, net, **index Polygons6 en +5**, nombre de trous en +14, longueur du bloc propriétés en
+18), un bloc ASCII `clé=valeur` (`SUBPOLYINDEX`, `UNIONINDEX`, `ARCRESOLUTION`, `ISSHAPEBASED`,
`CAVITYHEIGHT`) puis `1 + trous` anneaux de `f64` par 10 000ᵉ de mil ; (2) l'index en +5 range les 19
records du fichier en **3 îlots pour `Z1`** (0/0/171 trous) et **11 pour `Z2`** (103 trous) ; (3) un
trou appartient à l'îlot qui le **contient** (mesuré : les 171 trous de `Z1` sont tous dans l'anneau
extérieur du troisième îlot). Le bloc de propriétés, lui, n'est pas modélisé : il est **cloné** depuis
un record du même pour, jamais reconstruit — la règle du writer pour tout octet qu'il ne comprend pas.

**Ce qui a changé.** `core/io/PcbDocWriter.cpp` : un pour dont le fill a changé est **réécrit depuis le
document** — un record par îlot, chacun gardant **son propre** bloc de propriétés ; un morceau que la
découpe a **créé** clone le premier record du pour, et l'export dit lesquels de ses octets sont ceux du
fichier. Le pour est apparié à la zone du document par son **contour ET sa couche** (les deux pours GND
de `S5M0PCBA1` sont la même forme coulée deux fois : le contour seul ne nomme pas un pour), jamais par
son nom, qui est la numérotation de ce lecteur. Un pour dont le fill n'a pas changé est porté **octet
pour octet** (le round trip d'une carte intacte ne bouge pas : 107/107 flux identiques). L'en-tête de
stockage `Regions6/Header` suit le compte. Deux refus **nommés** et sans fichier écrit : un pour que le
fichier porte et que le document n'a plus (« a DELETED pour would come back as copper »), une zone dont
le fichier n'a pas d'`Polygons6` (« it does not create one »).
`core/pcb/Polygon.cpp` : `writeFill` garde `pcb.zone.imported` (sans lui, un `REBUILD` recalculerait le
fill depuis le contour et **effacerait la découpe**) et ne pose `pcb.zone.contour` que sur le **premier**
îlot — la convention du lecteur, sans quoi la carte découpée ne relit pas avec les mêmes étiquettes.
`core/pcb/Gloss.{h,cpp}` : la garde `crossedPour` tombe. Une corde qui entre dans un pour **découpe**,
comme une piste routée : la garde de clearance est demandée **objet par objet** (`pcb::blockingCopper`,
la même chaîne que le routeur) et un pour `pourCanBeCarved` n'est plus un obstacle. Si la découpe
échoue, la **jambe est remise** (les deux extrémités d'avant) avant tout refus — le document ne porte
jamais de cuivre dans un fill que rien n'a découpé. Compteurs neufs : `carvedPour`, `carvedArea`,
`carveNotes`, imprimés par `glossToText`.

**Les chiffres, sortie brute.** Suite complète, arbre isolé sur `main` = `a70187a` :
`832 cas · 828 verts · 4 sautés · 25 399 assertions · 0 échec` (base : 829 / 825 / 4 / 25 353).
Et sur la base **fusionnée** (`main` = `d3f9b40`, le travail de `t_7dc7febb` inclus, tout reconstruit et
rejoué là) : `833 cas · 829 verts · 4 sautés · 25 414 assertions · 0 échec`, sonde **84 PASS / 0 FAIL**.
Le cas neuf qui porte la carte, sur la carte réelle :

    pcbdoc write on S5M0PCBA1: a carved pour is written from the document and reads back
    ... gridDigest relu == gridDigest du document · entityCount égal · 174 objets de pour
    ... Regions6/Header == stats.regions · DRC 0 sur la carte relue

    carve: carved 0.6239 mm² out of pour Z1 (GND, TOP) ... 3 island(s), 171 hole(s)
    Regions6/Data: pour Z1 (GND, top): 3 island(s), 3 record(s) → 3  (REWRITTEN)

Et la conséquence sur `scripts/pcb-activeroute-proof.sh`, **84 PASS / 0 FAIL rc=0** : le paquet LED
passe de **7 segments, 12.4254 mm, 2 refus du gloss** à **6 segments, 12.2026 mm, 0 refus** — les trois
virages se redressent. Le fill perd **3.0619 mm²** au lieu de 2.8177 : les 0.2442 mm² de la corde que
le gloss refusait. `scripts/pcbdoc-write-proof.sh` : **42 PASS**, `gerber-ref-diff` 32/32 couches.

**Le piège.** Le DRC tolère `kEps = 2,54e-5 mm` et la carte est posée **exactement** sur sa règle
(0,1015978 mm pour 0,1016 demandé) : la réécriture arrondit chaque sommet à l'unité du fichier
(2,54 nm, donc ≤ 1,27 nm d'erreur), très en dessous de cette tolérance — c'est ce qui fait que la
carte relue passe encore son propre DRC. Un writer qui écrirait des millimètres ronds au lieu d'unités
ferait échouer ce test pour un nanomètre.
## 2026-12-01 — PCB-RT1b / CROSS franchit le hop du CLI : le fill n'est pas un mur pour la NÉGOCIATION non plus, et le rapport dit enfin la découpe (carte `t_7dc7febb`)

**Mandat.** Carte `t_7dc7febb`, fille de la vérification de jalon `t_ff124dc5`. Le jalon avait mesuré,
**avec les deux binaires**, que la commande documentée de PCB-RT1 ne reproduisait pas par le CLI ce que
`tests/test_pcb_cross.cpp` affirme sur la même carte et les mêmes points :

    $ vikicad-cli open S5M0PCBA1.PcbDoc \
        --exec "PCBROUTE CONFLICT CROSS NET NetPIC24F_4 LAYER 1 WIDTH 0.2 ANGLE 90 170.05,43.3 162.375,45.15"
      written    0 segment(s), 1 corner(s), 0 via(s)
      refused    1 segment(s) — … refused: no lateral offset clears the copper (the nearest side is
                 15.9038 mm out, past the 25.0000 mm limit, …); no layer change clears it either:
                 the two barrels would not fit inside a 7.6750 mm hop

alors que le cas unitaire affichait le **même hop franchi** (vias 1-32 à `165.902, 43.300` et
`164.498, 43.300`). La carte laissait deux lectures à trancher par la mesure, (A) un état laissé par les
trois refus précédents du même cas, (B) une `RouteRequest` différente entre le CLI et le test.

**Les deux lectures sont écartées par la mesure, et la vraie variable est une troisième.** Un cas ajouté
(`CROSS on S5M0PCBA1 with the file's own pours…`, tag `[pours]`) rejoue CROSS **en premier**, sur un
import frais, avec la **requête exacte du cas qui passe** (`{a,0},{b,0}`, layer 1, width 0.2, angle 90) :
il refusait avec le message du CLI mot pour mot. Donc ni l'état, ni la requête : la différence est que
`BoardSite::open` du fichier de test **retire les pours** (`PcbPourFixture.h`, PCB-POURS-B) avant de
router, alors que le CLI route le document tel qu'importé, `Z1`/`Z2` compris (293 entités de fill).

**La cause.** `placeSegmentInMode` (PCB-POURS-D) ne traitait le fill comme découpable que dans le cas
« **tous** les obstacles sont des pours carveables » (`poursOnly`) ; sur un ensemble **mixte** — le fill
*et* une piste — le fill restait dans `inTheWay`, donc dans l'enveloppe latérale et dans l'extension
`u` lue par CROSS : 15,9038 mm d'enveloppe pour un obstacle réel de 0,2 mm, et zéro place pour un barillet
sur un hop de 7,675 mm que la carte sans fill traverse avec deux barillets à 1,404 mm l'un de l'autre.

**Le correctif, une seule règle.** La négociation lit maintenant **le tableau que l'écriture laissera** :
`isCarveablePour` + `NegotiationProbe` (`segmentForNegotiation` = capsule, `diskForNegotiation` = disque,
la question exacte que posent `placeSegment`/`placeVia`) écartent les pours carveables ; `inTheWay` est
filtré une fois, `plannedGeometryClears` (détour élargi, PUSHSHOVE) lit la même mesure, et la branche
« changement de couche » re-mesure le run et les deux barillets de la même façon. Les mots des refus sont
inchangés (`the run on layer 32 would leave … , 0.2000 mm required`), pour que les cas existants pincent
toujours la même chose. La découpe, elle, est **comptée** : `LaidSegment`/`RouteReport` portent
`carvedHops`/`carvedArea`, agrégés par hop, barillets compris.

**Second sujet — le rapport dit enfin la découpe, et ne confond plus marge et distance.**
`routeToText` n'imprimait **ni** la ligne `carved` (le détail du `SegmentPlacement` était jeté pour un hop
simplement posé, et `PCBPOLY SHOW Z1` lit la même chose avant et après une découpe : rien ne la montrait
depuis le CLI), **ni** ne distinguait `r.worstMargin` (une marge, négative) de la distance que `PCBDRC`
publie. Le rapport porte désormais `carved <mm²> …` (+ le message nommé « segment … carved: carved
0.6239 mm² out of pour Z1 (GND, TOP) … »), et la ligne `closest` publie la **distance** avec le minimum
de règle : `closest 0.1016 mm to net GND — 0.1016 mm required by the rules`, ce qui est le même nombre,
le même signe et la même grandeur que `PCBDRC` (`closest 0.1016 mm between +5V_reg / GND (track/fill
pair, layer 1)`). La marge publiée pour un hop découpé est celle du cuivre **écrit** (re-mesuré après la
découpe), plus celle du candidat bloqué par le fill.

**Les chiffres, sortie brute** (arbre de travail `bigb/pcb-rt1b`, `S5M0PCBA1`) :

    avant  refused 1 segment(s) … the two barrels would not fit inside a 7.6750 mm hop
    après  written    4 segment(s), 1 corner(s), 2 via(s); 9.525 mm of copper
           crossed    1 hop(s) went THROUGH by a layer change, 2 via(s): 1→32 by 2 vias
           carved     2.5197 mm² of pour fill removed under 1 hop(s) of this route
           · segment (170.050, 43.300) → (162.375, 43.300) crossed: via pair 1-32 at
             (165.902, 43.300) and (164.498, 43.300), the run laid on layer 32
    DRC    0 violation(s) avant → 0 après (1118 objets, 263 667 paires ; closest 0.1016 mm)
    suite  829 cas / 825 verts / 4 sautés / 25 353 assertions  →  830 / 826 / 4 / 25 368, 0 échec

**Les fichiers.** `core/pcb/Route.cpp` (négociation carve-aware, agrégation de la découpe, `routeToText`),
`core/pcb/Route.h` (`worstMarginRequired`, `carvedHops`, `carvedArea` du `RouteReport`),
`tests/test_pcb_cross.cpp` (`BoardSite::open(…, keepPours)`, un cas `[pours]` qui rejoue CROSS en premier
sur le document importé). Aucune assertion existante relâchée : les refus déjà pinnés le sont toujours,
et le nouveau cas pin les deux barillets (mêmes coordonnées au micron près que sur la carte sans fill) —
c'est la preuve que le fill n'a pas bougé la géométrie du franchissement.

**Limite nommée.** Le hop **mixte** (fill + piste) est désormais franchi par découpe **du fill** et
négociation sur la piste, mais PUSHSHOVE ne découpe que dans `placeSegment` : pousser une piste *et*
découper un fill dans le même mouvement reste hors périmètre (côté export : `PCB-POURS-EXPORT`, carte
`t_2eb75b4c`).

---

## 2026-12-01 — PCB-POURS-D / ACTIVEROUTE traverse de nouveau un pour : la voie DÉCOUPE le fill, dans tous les modes (carte `t_9cd05c8d`)

**Mandat.** Carte `t_9cd05c8d`, fille de la vérification de jalon `t_ff124dc5`. Le jalon avait trouvé
un rouge produit mesuré avec **les deux binaires** : `scripts/pcb-activeroute-proof.sh` rendait
**40 PASS / 40 FAIL, rc=40** sur `main` = `d728657`. Deux cartes vertes séparément — M8 (`t_463b3213`,
le paquet de voies) et POURS-B/C (`c7788ac`, `9d05239`, le pour est du cuivre et une piste le découpe) —
étaient rouges ensemble.

**La mesure, avant.** Le corridor de la sonde traverse le pour `Z1` (GND, TOP). Depuis POURS-B, la
sonde y lit `0.0000 mm to net GND (track/fill)` sur **6 hops des 9** du paquet ; `PUSHSHOVE` refuse un
fill **par contrat** (« a pour is copper, not a track to push »), et la découpe n'existait que dans le
chemin d'un routage simple (`pcb::placeSegment` → `pcb::carvePoursAround`). Résultat : `nets 3
requested · 0 routed`, `document 946751d204d9fdc9 → 946751d204d9fdc9 (unchanged)`, `journal 3 → 3`.

**La décision, tranchée par la mesure et non par l'intuition.** (1) *Découpe*, pas contournement : le
fill couvre tout le corridor et le guide EST le couloir demandé — un détour ne passerait qu'en quittant
le guide, c'est-à-dire en refusant le geste ; la découpe, elle, laisse exactement « ce qu'un
re-remplissage laisserait à cet endroit ». (2) **Dans tous les modes** : un pour n'est pas un mur, ni
pour une piste, ni pour un barillet. (3) Le paquet reste **mesuré avant écriture** : le pass MEASURE
compte les hops « à découper » (`pourHops`) sans les refuser, et un hop dont l'obstacle mêle un pour et
une piste reste un refus nommé (découper *et* pousser dans le même mouvement n'existe pas ici).

**Ce qui a changé (5 fichiers de produit, 2 de tests, 1 harnais).**
`core/pcb/Route.cpp` : `placeSegmentInMode` envoie un hop dont les seuls obstacles sont des pours
carveables droit sur `placeSegment` (qui découpe, re-mesure, et **restaure** via `restoreCarves` si le
cuivre ne survit pas) ; `placeVia` découpe aussi — un barillet est du cuivre sur **toutes** les couches
qu'il joint. `core/pcb/Polygon.cpp` : `carvePoursAround` ne regardait que `tool->layer`, donc un via
1-32 ne découpait que le fill de dessus et laissait son anneau de fond dans `Z2` — mesuré : **une**
violation, `via@NetD10_2 vs pour hole Z2 on layer 32` à 0,0000 mm ; il lit maintenant `pcb.via_layers`
(la même règle que le DRC et le projecteur Gerber). `core/pcb/Drc.{h,cpp}` : `blockingDisk`, jumeau de
`blockingCopper` pour un disque (le corps de la boucle est partagé, ils ne peuvent pas diverger).
`core/pcb/ActiveRoute.{h,cpp}` : compteurs `pourHops` / `pourVias` (mesure) et `carveHops` / `carveVias`
/ `carvedArea` (écriture), deux lignes de rapport qui n'apparaissent que s'il y a quelque chose à
découper.

**Les chiffres, sortie brute** (`S5M0PCBA1`, état 2 de la sonde, les deux binaires) :

    nets        3 requested · 3 routed · 0 skipped (already complete) · 0 refused
    corridor    3.3000 mm of guide · bundle 4.0100 mm wide · 9 hop(s) measured, 0 refused
    pour        6 hop(s) of this bundle cross a pour that can be carved — the fill stops at the
                clearance the rules ask, exactly as it does under one track
    carve       4 hop(s) cut the fill: 2.8177 mm² of copper taken out, 0 carve(s) refused
    after       7 track(s), 3 corner(s), 12.4254 mm on those nets
    DRC         0 violation(s) before → 0 after (width 0/0, clearance 0/0; closest 0.1016 mm)
    journal     3 → 4 step(s)

**Le coût de la découpe, comparé à une seule piste.** 2,8177 mm² pour les **6 hops mesurés** du paquet
(12,2 mm de piste à 0,2000 mm), soit **0,2309 mm² par millimètre de cuivre** ; la référence d'une
piste seule (`tests/test_pcb_route.cpp:1302`) est de **0,6239 mm²** pour son segment de 3 mm qui
traverse le **bord** de `Z1`, soit 0,2080 mm²/mm. Même ordre, l'écart venant des recouvrements de coin.
Quatre hops découpent et non six : la découpe d'un hop **voisin de la même voie** couvre déjà une
partie de la bande de l'autre — vérifié sur un paquet de deux voies (4 mesurés / 3 découpés).

**Ce que la carte a refusé de faire, et pourquoi (limite nommée).** Le GLOSS, lui, ne découpe pas : sa
corde qui couperait un coin à l'intérieur du fill reste **refusée par nom** (`crossedPour`,
`core/pcb/Gloss.cpp`). Ce n'est pas de la timidité : le writer `.PcbDoc` porte `Regions6` **tel quel**
(« a region / pour outline edit is not carried », `core/io/PcbDocWriter.cpp:1985`), donc un coin découpé
reviendrait **en cuivre à l'intérieur du pour** à la relecture suivante — un court-circuit que le DRC
ne voit pas, puisqu'il mesure un pour sur sa **frontière**. Mesuré : après un gloss qui découpait,
l'export relu rendait **1394 objets contre 1425** et `tests/test_pcb_doc_write` virait au rouge sur cette
seule différence. Conséquence assumée sur le paquet : **7 segments au lieu de 6** (la forme d'Altium à
0,16 mm près, `12.4254 ≤ 12.5731`), une corde refusée sur trois, dite dans le rapport (`gloss 0 merge(s),
2 straightening(s), 0.1582 mm saved, 2 refusal(s) (…, pour 2, …)`). Carte fille `t_2eb75b4c`
(PCB-POURS-EXPORT) : une découpe doit survivre à un `.PcbDoc`.

**Preuve.** `scripts/pcb-activeroute-proof.sh` **84 PASS / 0 FAIL, rc=0** avec le binaire **debug**
(90 s) *et* avec le binaire **release** (`e0cca5be…`), sur une sonde de 84 vérifications — les 80
d'origine, plus 4 mesures de découpe ajoutées ici (paquet + barillet). Quatre attendus de journal de la
sonde ont été **ré-épinglés** (4→5 devient 3→4, 2→2 devient 1→1, etc.) : ils étaient déjà faux sur
`main` avant cette carte — mesuré trois fois par `PCBTRACKDEL` puis `nothing to undo` au quatrième
`UNDO` ; `PCBRATSNEST` ne journalise pas (aucune `TransactionScope` dans son `.cpp`, un seul commit
d'origine). L'invariant épinglé (« ACTIVEROUTE ajoute exactement UN pas ») est intact, seul le compte
absolu était périmé. Suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **829 cas · 825 verts ·
4 sautés · 25 353 assertions · 0 échec**, rc=0 — dont les **3 cas neufs** de cette carte et **69
assertions** (826 cas / 25 284 assertions sans elle, par soustraction) : le paquet dans un pour, le refus
d'un hop pour+piste qui ne découpe **rien**, et la découpe du barillet sur les deux couches. `scripts/gui-smoke.sh` : **ALL GREEN, 552/552**, rc=0 (la base en porte 552 depuis PCB-UX2).

**Base de livraison.** `main` avait avancé pendant la carte (`34dcdc2`, PCB-UX2/gui-smoke) : la branche
est repartie de là, tout a été rebâti et re-mesuré sur cette base. Aucune assertion existante affaiblie :
les deux seules dont l'attendu changeait (le nombre de segments du paquet et le compte de journal) sont
ré-écrites au contrat mesuré, et la sonde gagne quatre vérifications de découpe.

## 2026-12-01 — PCB-20 : l'extrémité sous la pastille, arbitrée par la mesure (issue #20) ✅

**Mandat.** Issue #20, ouverte après PCB-UX2 : sur `S5M0PCBA1`, une presse sur une
extrémité de piste posée dans une pastille saisit la PIÈCE, pas la piste — donc
l'étirement du cuivre, livré et prouvé par UX2, est inatteignable là où il sert le
plus. L'issue proposait trois options et refusait de trancher : « c'est un choix
d'ergonomie qui engage le praticien ». Elle demandait une chose mesurable : le coût
de l'option 1 *« à mesurer sur les 202 pastilles du board »*.

**La mesure d'abord.** Deux chiffres manquaient, et ils décident :

| question, sur `S5M0PCBA1` | chiffre |
|---|---|
| pastilles dont le centre est à moins de la tolérance de clic d'une extrémité de net | **94 / 202** (46 %) |
| pièces qui perdraient TOUTE pastille saisissable si l'extrémité gagnait partout | **10 / 48** — R101-R104, R110, R112, R114-R116, U-A2-Accel |
| extrémités de net distinctes | **434** |
| … armables par une presse ordinaire | **71** (16 %) |
| … armables par `Shift` | **434** (100 %), **0** perdue |
| qui prend la presse à la place | une pastille ou la sérigraphie d'une pièce (259), un autre segment (41), rien (63) |

Conséquence : l'option 1 telle quelle **retire un feature mesuré** (le glisser d'une
pièce par sa pastille — et 10 pièces n'auraient plus AUCUNE pastille pour le faire),
ce que la règle « jamais retirer un feature pour corriger un bug » interdit. L'option 3
(priorité par distance) était déjà écartée par la mesure de l'issue (un texte de
sérigraphie à 0,05 mm d'une piste gagnerait le clic). Reste **l'option 2** — et elle
est la seule qui AJOUTE sans retirer.

**Ce qui est livré.** Les deux prétentions sont légitimes et tombent sur les mêmes
pixels : l'arbitrage est donc dit par le GESTE, pas par un rang caché.

- `pcb::DragIntent::Select` (défaut) : la réponse du clic, **inchangée au bit près**
  (mesuré : mêmes 71/434 qu'avant la modification) ;
- `pcb::DragIntent::StretchEnd` — `Shift`+glisser : l'extrémité de la piste droite sous
  le pointeur, quelle que soit la pastille ou le pour qui la couvre. Sans extrémité à
  portée, la presse retombe sur la réponse du clic ;
- l'autre prétention est **NOMMÉE** sur la cible (`DragTarget::stretch`), publiée dans
  `query ui` sous `drag.stretch`, et dite en clair : « net MCLR ends here at
  (164.925, 49.250): Shift+drag stretches it ». C'est le remède au vrai mal de
  l'issue : la main n'apprend plus le geste en déchirant le cuivre ;
- jumeaux headless : `PCBDRAG PICK <x,y> [STRETCH]`, et `PCBDRAG END`, qui demande
  désormais la même intention (il répondait « a pad covers the copper there » là où il
  fallait justement étirer).

**Vérifié, pas raconté.** `scripts/pcb-ux3-endpoint-under-pad.sh`, **43/43 vertes** en
vrais mouvements X11 : au cadrage ajusté la presse ordinaire arme ce que `PCBDRAG PICK`
annonce (et l'extrémité est nommée) ; au cadrage serré (35,5 px/mm, tol. 0,169 mm) la
même presse saisit `component R101`, la même avec `Shift` arme `endpoint MCLR`, écrit
`entities=2, followed=1, transactions=1, join{1→1}`, `PCBRATSNEST NET MCLR` → `edges=0`,
un `UNDO` ramène le digest `882dc44f…`. Suite : **822 cas · 813 verts · 9 sautés ·
24 380 assertions** ; `gui-smoke` 513 vérifications.

**Deux découvertes de côté, nommées et non corrigées (hors carte).**

1. Les trois lignes citées par l'issue ont été mesurées à une tolérance PLUS SERRÉE
   que celle du canevas : à 0,1 mm la pastille gagne, mais au cadrage ajusté
   (0,69 mm) la presse tombe sur un TEXTE de sérigraphie d'une autre pièce (rang 40,
   peint au-dessus du cuivre). C'est maintenant épinglé par un test, aux deux
   tolérances, au lieu d'être supposé.
2. L'accrochage d'objet (10 px) avale un geste plus court que 10 px : au cadrage serré
   un glissement de 0,2 mm mesure ZÉRO et écrit une transaction vide. Le harnais coupe
   `SNAP OFF` ; le comportement du canevas, lui, mérite sa propre carte.

**Question laissée au praticien, avec ses chiffres.** Le défaut (presse ordinaire =
pastille) n'a PAS été changé : c'est un choix d'ergonomie, et il coûte 94 pastilles et
10 pièces. Le code est à une intention de distance de l'autre réponse : si Lex veut
qu'Altium gagne (l'extrémité d'abord), c'est `DragIntent::StretchEnd` par défaut et une
modification de `CanvasWidget::beginObjectDrag` — un fil, pas un chantier.

---

## 2026-12-01 — PCB-J2 / Jalon « pours, routage et export » : vérif fraîche, release prouvé par ses chiffres, et **deux rouges nommés** (carte `t_ff124dc5`) ⚠

**Mandat.** Carte `t_ff124dc5`, clôture du jalon ouvert par `PCB-J1` (`t_74b93377`, fusion `4e56265`,
2026-11-30 10:53). Aucune ligne de code de fonctionnalité : vérifier **ensemble et sur un arbre frais**
ce que dix-neuf cartes ont livré séparément depuis J1, reconstruire le `build/release` que lance le
bureau, le prouver par ses **chiffres métier** (pas par `--version`), faire le ménage, et rendre le
jalon lisible. Ce qui suit est mesuré aujourd'hui sur `main`, pas repris des cartes.

**Vérification fraîche.** `git fetch` + `git status -sb` : `main` = `origin/main` = **`d728657`**
(« opening a file is not an edit »), arbre propre (seuls les deux scripts d'instrument de cette carte
modifiés).

| contrôle | sortie brute |
|---|---|
| `cmake --build build/debug -j12` | **rc=0** |
| suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` | **824 cas · 820 verts · 4 sautés · 25 205 assertions · 25 205 passées · 0 échec**, rc=0, 2 m 43 |
| `scripts/gui-smoke.sh` (socket `vikicad-smoke-$$`, unité `vikicad-gui-$$`, logs `/tmp/vikicad-smoke-logs-20261201-085415`) | **ALL GREEN, 549 vérifications sur 549**, rc=0, 0 sauté — refdiff 32/32, expdiff 31/31 compris |

Les **4 sautés** sont nommés par la sortie et ne viennent d'aucune carte du jalon : kit P-CAD **Aki3**,
**bibliothèque Eagle** du vault, **échantillons Eagle** du vault, **`.igs` réel** (chemins
`/home/lex/LSB_LexSecondBrain/…` absents de BigB). Les **5 cas de `test_offscreen_render.cpp`**, eux,
tournent sous Xvfb et sautent sans `$DISPLAY` : c'est tout l'écart avec un run sans affichage, et
l'écart 811 verts / 9 sautés de la carte précédente (`t_87f15fd5`) vient de là, pas d'un test perdu.

**Deux corrections d'instrument, faites ici et nommées.** (a) La fusion UX4 (`6246b07`, « ouvrir n'est
pas une édition ») a changé le contrat sans mettre le harnais à jour : quatre assertions de
`scripts/gui-smoke.sh` épinglaient encore l'ancien (« *one UNDO empties the document* »). Sur le
produit sain elles rendaient **4 FAIL / 549** (`kit: ONE undo empties the document` attendu 0 obtenu
2572 ; `gerber-multi: one undo = empty drawing` attendu 0 obtenu 4). Le produit est **juste** — un
`Ctrl+Z` après `File>Open` ne fait rien, c'est la définition d'Altium et le contrat écrit d'UX4 —,
c'est l'attendu qui ne l'était plus : les quatre lignes épinglent désormais le contrat **plus fort**
qu'avant (UNDO **et** REDO après ouverture laissent le dessin intact, et la capture doit être **égale**
à l'initiale au lieu d'en différer). (b) `scripts/pcb-export-pour-proof.sh` prend maintenant
`CLI=${CLI:-…}`, comme `pcb-activeroute-proof.sh` le faisait déjà : sans cela la sonde du pour ne
pouvait prouver que le binaire debug, jamais celui que le bureau exécute.

**Le binaire que le lanceur exécute.** `build/release` **reconstruit de zéro**
(`cmake --build build/release --clean-first -j12` : **313/313, rc=0**), sha256 des trois binaires, et
sha du board de référence (jamais l'original du vault) :

| binaire | sha256 |
|---|---|
| `build/release/cli/vikicad-cli` | `42433baf0eac097a9df7126f2552962dad866c7baf41565a7f52e4b94debdf62` |
| `build/release/gui/vikicad` | `a2d0bc989a3865a471844425fe487bc8ece870aa7631d0c0f40e2d1a75f964a2` |
| `build/release/tests/vikicad-tests` | `5e7a9f3199db0b195755bf5a46934ec1a61a16f28cb2348fc375014455ff2c08` |
| `~/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc` (référence) | `54c49d8b2ecf15e6e719001297f1b1cfbbda670528789e617dac0c38cbadd0e9` |

Ce n'est pas `--version` qui le prouve : le **CLI release** répond chaque commande du jalon sur
`S5M0PCBA1.PcbDoc`, un process par commande, sorties brutes :

| commande | réponse du binaire release |
|---|---|
| `PCBRATSNEST` | 32 net(s) · 0 incomplete · 32 island(s) · **0 edge(s)** · 685 copper object(s) · 38 multi-layer pad(s) · digest `sha256:e3b0c442…b855` |
| `PCBPOLY LIST` | **Z1** GND TOP · 12 sommets · **3 îlot(s) rempli(s) + 171 trou(s)** · contour lu dans `Polygons6` ; **Z2** GND BOTTOM · 12 sommets · 11 + 103 · **2 zone(s) portent un contour, 5 pours importés n'en portent pas** |
| `PCBPOLY REBUILD` | **0 zone(s) réécrite(s), 0 déjà exacte(s), 0 refusée(s)**, 2 pours nommés gardés, 5 anonymes gardés, 0 îlot, 0 orphelin — le fill importé reste **celui du fichier**, dit à chaque ligne |
| `PCBPOLY +5V_reg 1 155,20 159,20 159,23 155,23` | zone **Z3 créée**, contour 12,0000 mm², **fill 6,0637 mm²**, 1 îlot, **1 orphelin nommé**, et **« the outline covers 1 object(s) of another net : region of net GND — carved out, each grown by the clearance the board states »** ; 51 objets sans net comptés non mesurés, comme le DRC |
| `PCBROUTE NET +5V_reg LAYER 1 155.5,20 158.5,20` | 1 segment, 3,000 mm ; le **DRC qui suit** mesure **0 violation** et **closest 0,1016 mm entre +5V_reg / GND (track/fill)** — la traverse découpe le fill, elle ne le recalcule pas (POURS-C) |
| `KEYS` | **40 action(s) · 31 bound · 9 gap(s) · 0 issue(s)** |
| `PCBDRC` | width **400 objets / 0 violation** (piste la plus fine 0,2000 mm) · clearance **1110 objets, 259 066 paires / 0 violation** · closest **0,1016 mm** (`+5V_reg`/`GND`) · **288 objets de pour mesurés comme du cuivre** (99 336 paires), 5 non mesurés (sans net) |
| export Gerber d'un pour, `scripts/pcb-export-pour-proof.sh` **avec `CLI=build/release/…`** | **ALL GREEN** : G36 **3 + 171** en top et **11 + 103** en bottom (mêmes comptes que le kit), `.GTL` **80,78 % d'encre contre 80,70 %** à la référence (**100,1 %** du cuivre, plancher 85 %), `.GBL` **80,33 % contre 80,29 %** (100,1 %), pour seul **dhash 6 et 7 / 1024**, écarts d'encre 0,38 et 0,16 point, `PCBDRC` 0 violation — **le plan de masse est dans le fichier produit**, ce que le défaut corrigé (trait de largeur nulle, 5,99 % d'encre) rendait impossible |

**Rouge nommé n° 1 — `ACTIVEROUTE` ne franchit plus un pour, et c'est le jalon qui le découvre.**
`scripts/pcb-activeroute-proof.sh` (sonde du paquet de trois nets) rend **40 PASS / 40 FAIL, rc=40 avec
les DEUX binaires** (release sha `42433baf…`, debug identique) : le produit, pas la machine. La cause
est dans les lignes de la sonde, pas dans une hypothèse : sur `S5M0PCBA1`, **les hops 2 et 3 de chacune
des trois voies sont à `0.0000 mm` du fill `GND` de `Z1` sur la couche 1, 0,1016 mm requis**, le plan
refuse donc le paquet en `STOP` (« the corridor is not clean in STOP : 6 hop(s) of 9 »), et le mode qui
négocie (`PUSHSHOVE`) refuse un fill **par contrat** depuis POURS-C (« *a pour is copper, not a track
to push* »). La découpe, elle, n'existe que dans le chemin d'**un** routage (`pcb::placeSegment` →
`carvePoursAround`) : le planificateur de voies d'`ACTIVEROUTE` mesure et refuse, il ne découpe pas.
C'est la rencontre de deux cartes vertes séparément (M8 et POURS-B/C) et elle est **rouge en main**.
Carte fille : **`t_9cd05c8d`** (ACTIVEROUTE × POURS).

**Rouge nommé n° 2 — `CROSS` refuse par le CLI le hop que le test franchit.** Mêmes points
(`PicKit.4` 170.05,43.30 → `PIC24F.4` 162.375,45.15), même largeur 0,2 mm, même angle 90°, même net
`NetPIC24F_4` : `STOP` répond **exactement** comme le test (`0.0000 mm to net +3V3_reg (track/track),
0.1016 mm required by the rules`), donc le document et la sonde sont les mêmes ; mais `CONFLICT CROSS`
**refuse** (`no lateral offset clears the copper … 0.0000 mm to net NetPIC24F_5 (pad/track) … ; no
layer change clears it either: the two barrels would not fit inside a 7.6750 mm hop`, rien d'écrit) là
où `tests/test_pcb_cross.cpp` **franchit** (via pair 1-32 à 165.902 et 164.498, 3 segments, DRC 0,
ratsnest 0). Les **deux binaires** rendent le même refus : ce n'est pas un écart debug/release. Deux
lectures restent ouvertes et se tranchent par la mesure : soit le succès du test dépend de l'état
laissé par les trois sondes qui le précèdent dans le même process, soit la requête du CLI porte un
champ de plus (couche par point). Carte fille : **`t_7dc7febb`**. Du même endroit, deux affichages à
réconcilier : le rapport de routage du CLI **ne porte pas** la ligne `carved …` alors que la découpe a
bien lieu (`detail` du test : « *carved 0,6239 mm² out of pour Z1 (GND, TOP) by the 0,1016 mm the
Clearance rule asks for* »), et il imprime `closest -0,1016 mm` — une **marge** — là où le DRC mesure
`0,1016 mm` de **distance** sur la même paire.

**Cartes livrées depuis J1** (19 fusions + 3 correctifs d'issue et 2 passes d'outillage ; la colonne
« sha de merge » est le commit par lequel le travail est entré dans `main`).

| carte | ce que ça rend possible | sha |
|---|---|---|
| `t_8cd310fa` PCB-WDOC2 | `Classes6` / `Nets6` réécrits : une classe et un net ne sont plus perdus à l'export `.PcbDoc` | `037c821` |
| `t_7f02f5e3` PCB-RT1 | `CONFLICT CROSS` : franchir un obstacle par couple de vias ou détour élargi (507 refus ACROSS mesurés) | `2a13a10` |
| `t_463b3213` PCB-M8c | `ACTIVEROUTE` route un net à plusieurs îlots (chaîne de connexions) | `aa5deb7` |
| `t_463b3213` PCB-M8g | `ACTIVEROUTE` tracé **à la souris** : geste, keymap, aperçu, `Command::isRoutingGesture()` | `c9e4cd4` |
| `t_fb746c52` PCB-M8v | une voie change de couche par une voie percée, mesurée sur ses deux couches | `f2106a5` |
| `t_28e81001` PCB-POURS-A | le **contour** d'un pour importé est lu (`Polygons6`) et nommé, pas deviné | `933d9a3` |
| `t_a1f0727d` PCB-POURS-B | un pour **est** du cuivre : le DRC le mesure (131 075 → 222 941 paires, 0 violation) | `c7788ac` |
| `t_608b1b55` PCB-POURS-C | traverser un pour le **découpe** (`carvePoursAround`) au lieu de le refuser | `9d05239` |
| `t_6158cf3b` PCB-FILL-SPEED | les outils disjoints partent en lots : 1 775 booléens → 11 | `daf8ad3` |
| `t_e7062f13` PCB-FILL-ORPHAN | certificat de distance nulle : 127 s → 39 ms sur le même digest | `1cd3496` |
| `t_b67c106d` PCB-EXPORT-POUR | un pour sort en cuivre **rempli** (`G36/G37`), plus en trait de largeur nulle | `777967d` |
| `t_3800f2bb` PCB-EXPORT-PAD | une pastille et un via sortent en cuivre sur **chaque** couche qu'ils occupent | `97c6393` |
| `t_20b36d33` PCB-IMPORT-PASTE | pâte et masque dérivés de la pastille arrivent au CAM (`.GTS` 184, `.GBS` 87) | `a26dcd0` |
| `t_03fcb10b` PCB-FILL-CUT | la découpe tourne sur les 12 cœurs : **33,2 s → 22,5 s** | `95921c0` |
| `t_15d4ce4f` PCB-ECO2 | l'empreinte d'une pièce se lit dans sa liste d'implémentation (`RECORD=44/45`) | `1f2dc5d` |
| `t_1fb32c51` PCB-UX1 | le ratsnest **suit la main** : complet 36,0 ms → incrémental 5,9 ms (par net) | `ffd95e1` |
| `t_35c3d71f` PCB-UX2 | le glisser d'une extrémité **étire** le cuivre attaché (`pcb::trackNodeAt`, 1580/1580) | `d46ecc5` |
| `t_87f15fd5` PCB-UX3 | « un geste utilisateur = **un** `Ctrl+Z` », contrat écrit + table mesurée (8 `Ctrl+Z` pour 4 nets expliqués) | `41fd9d3` |
| `t_f8ea33cf` PCB-UX4 | ouvrir un fichier **n'est pas une édition** : `Document::markLoaded()` vide le journal à l'adoption | `d728657` |
| issue #14 · #15 · #16 | `save` refuse un nom qui annonce un autre format · `REPOSITION` prend une sélection PCB pure · la taille du via d'une voie est nommable et bornée | commits directs sur `main` (`ab39cb9` et suivants) |
| outillage | la passe de mise à jour reproductible et son banc de décision git entrent dans `scripts/` | `410368e` |
| produit | `--version` dérive du CMake et nomme le commit compilé | `b074564` |

**Limites nommées, telles que les cartes les ont écrites — et qui restent vraies après vérif.**

- **FILL-CUT : trois pistes mortes, mesurées** (un `Cut` contre un compound des 1 775 outils → 832
  îlots ; une liste d'outils unique → 103,5 s ; `SimplifyResult` / `SetFuzzyValue` / `SetUseOBB`
  changent le digest ou ne changent rien ; la grille 6×6 recollée donne 6 faces et 38 trous). Le reste
  du coût est **structurel** : la base booléenne grossit à chaque lot, et un fill à 3 s demande un
  **noyau booléen 2D** — décision de dépendance pour Lex, pas un réglage.
- **POURS ne sait pas encore** : reproduire les **liaisons thermiques** du fichier (re-remplir `Z1`
  donne 3 îlots + 171 trous au fichier contre 6 + 37 calculés — c'est pourquoi un pour importé n'est
  **pas** re-rempli, seulement découpé) ; découper depuis `ACTIVEROUTE` (rouge n° 1) ; un pour **sans
  contour** dans le document reste intouchable (refus nommé) ; et la mesure d'un pour est une distance
  de **frontière** — un objet entièrement *dans* un pour d'un autre net n'est pas vu (dit par le DRC
  lui-même : « that is a boundary distance's blind spot, not a pass »).
- **`UNDO` : l'écart qui reste est une décision, pas un défaut.** UX3 a ramené « un geste = un
  `Ctrl+Z` » à un contrat mesuré ; la **re-route** d'un net (`PCBTRACKDEL NET` + `PCBROUTE`) coûte
  toujours **2** pas. Trois options chiffrées attendent Lex (loop removal façon Altium, `PCBROUTE …
  REPLACE` explicite, ou statu quo + geste nommé) — rien n'est tranché ici.

**Reste ouvert, à la date de cette entrée** : rouge n° 1 (`t_9cd05c8d`) · rouge n° 2 (`t_7dc7febb`) ·
fill à 3 s (noyau booléen 2D) · re-route 2 → 1 `Ctrl+Z` (décision Lex) · `.GTS/.GBS` d'un pad 74
projeté au CAM plutôt que matérialisé (choix documenté, à revoir si un fabricant le demande).

**Ménage.** Aucun worktree résiduel (`git worktree list` = le checkout seul) ; **19 branches `bigb/*`
supprimées, locales et distantes**, après `git rev-list --count main..origin/<b>` = **0** pour chacune
(le travail est dans `main`, aucune n'est perdue) ; `vivi/issue17-pour-refill-measure` **intacte**.

**Livraison.** Branche `bigb/pcb-j2-milestone` : cette entrée + les deux corrections d'instrument.
La carte ne fusionne pas directement dans `main` : le mandat le réserve au cas « tout est vert », et
les deux rouges ci-dessus ne le sont pas. PR ouverte pour que l'entrée et les deux corrections
atterrissent ensemble avec la reprise d'`ACTIVEROUTE`.

> **Suite (2026-12-01, carte `t_0648ef52`).** La PR #21 est restée ouverte et la carte a été fermée
> `done` sans fusion : cette entrée n'est arrivée dans `main` que par la carte `t_0648ef52`. La
> correction `gui-smoke.sh` annoncée ici a été **remplacée** par plus fort (`34dcdc2`) avant d'être
> fusionnée ; seule la variable `CLI` de `pcb-export-pour-proof.sh` a été retenue. Le pourquoi et le
> contrat de clôture qui en découle sont écrits dans l'entrée « PCB-J2b » du même jour, en tête de ce
> journal.

---

## 2026-12-01 — Ouvrir un fichier n'est pas une édition : le `Ctrl+Z` qui suit ne doit rien effacer (carte `t_f8ea33cf`) ✅

**Mandat.** Défaut trouvé en mesurant l'`UNDO` pour PCB-UX3 (`t_87f15fd5`) : le contrat « un geste =
un `Ctrl+Z` » tenait pour les commandes, mais l'**ouverture** d'un fichier entrait dans le journal, donc
le premier `Ctrl+Z` du praticien **effaçait la carte** au lieu de défaire son propre geste.

**Recensement, avant correction — la seule preuve qui vaille est la sortie brute.** Sept formats
ouverts par le CLI (`open FILE --exec UNDO`, binaire d'`origin/main` d'avant ce chantier) :

| format | `entityCount` après `UNDO` | ligne du journal |
|---|---|---|
| `.vkd` (natif) | 1 (intact) | `nothing to undo` |
| `.dxf` | 2 (intact) | `nothing to undo` |
| `.step` | 1 (intact) | `nothing to undo` |
| `.stl` | 1 (intact) | `nothing to undo` |
| `.PcbDoc` | **0 (carte effacée)** | **`undid Import PcbDoc`** |
| `.SchDoc` | **0 (feuille effacée)** | **`undid Import SchDoc`** |
| kit Gerber (répertoire) | **0 (kit effacé)** | **`undid GERBERKIT`** |

Trois chargeurs sur sept bâtissent leur document **dans une transaction** (`PcbDocIo.cpp:1272`,
`SchDocIo.cpp:989`, `GerberKit.cpp:612`) ; les quatre autres (natif, DXF/DWG, STEP/IGES, STL) écrivent
directement et étaient déjà justes. Le défaut n'est donc pas « un `commit` de trop » dans un fichier,
c'est **une propriété manquante du chemin d'ouverture**.

Mesure d'origine, rejouée avant/après sur le vrai board :

```
$ vikicad-cli open S5M0PCBA1.PcbDoc --exec "UNDO" --exec "PCBRATSNEST"
AVANT : entityCount 0     messages: "undid Import PcbDoc"
                          "PCBRATSNEST: the open document is not a board (no entity carries a pcb.* role)"
APRÈS : entityCount 1519  messages: "nothing to undo"
                          "PCBRATSNEST: … the board is fully routed on this model: every net is one island"
```

**Décision : le remède vit à l'ADOPTION, pas dans les chargeurs.** `Document::markLoaded()` (nouveau)
vide les piles d'undo/redo et ramène `stateId()` à 0 — « tel que chargé » — sans toucher aux entités, au
compteur d'états (les ids ne se réutilisent jamais) ni au journal de révision d'`entityChangesSince`.
Il est appelé à **deux** endroits, qui sont les deux entrées par lesquelles un document lu devient le
document de la session :

- `openFileAny()` (`core/io/FileOpen.cpp`) — le dispatch partagé par le CLI `open`, le volet compagnon,
  les feuilles filles et les lecteurs de recoupement. Un seul point : les deux surcharges passent par
  `adoptOpened()` ;
- `MainWindow::adoptDocument()` (`gui/MainWindow.cpp`) — la fenêtre garde son propre dispatch
  File>Open (messages interactifs, `markNeverSaved()`), il fallait donc le même appel là, **avant**
  `m_savedStateId = m_doc->stateId()`, sinon la carte importée s'ouvrait « enregistrée » avec un pas de
  journal dans le dos.

Pourquoi pas `clearHistory()` dans chaque chargeur : il aurait été écrit trois fois sur sept, oublié
dans les quatre autres et dans tout chargeur futur — et il aurait cassé le contrat de **File>Import**,
où importer dans un document déjà ouvert doit rester **une** étape annulable (`tests/test_gerberkit.cpp`
`doc.undo() == "GERBERKIT"`, `tests/test_excellon.cpp` idem : ces assertions sont intactes).

**Preuve en fenêtre (IPC, même carte).** Avant : `connect open board` puis `connect exec "UNDO"` →
`entityCount 0`, `undid Import PcbDoc`, puis `PCBRATSNEST` → « not a board ». Après : `nothing to undo`,
`entityCount 1519`, et `PCBRATSNEST` énumère les nets (`edges=0 (complete)`).

**Tests dans la suite** (`tests/test_open_not_undoable.cpp`, 4 cas / 79 assertions, aucun `[.proof]`) :
après ouverture d'un `.vkd`, d'un `.PcbDoc`, d'un `.SchDoc` et d'un kit Gerber — `undoDepth() == 0`,
`redoDepth() == 0`, `stateId() == 0`, un `UNDO` immédiat laisse le digest **identique**, puis une vraie
édition (un `LINE`, ou `PCBTRACKDEL NET NetD10_1` sur la carte — 2 objets de cuivre) coûte **un** pas et
le premier `Ctrl+Z` ramène exactement le digest d'ouverture. Les trois références absentes SKIPent.

**Fichiers.** `core/doc/Document.{h,cpp}` (`markLoaded`), `core/io/FileOpen.cpp` (adoption unique),
`gui/MainWindow.cpp` (adoption en fenêtre), `tests/test_open_not_undoable.cpp` + `tests/CMakeLists.txt`.

**Compteurs.** Suite : **824 cas · 815 verts · 9 sautés · 24 925 assertions · 0 échec** (base
`origin/main` 820 / 811 / 9 / 24 846 ; +4 cas, +79 assertions, aucun cas vert devenu rouge). Build
debug rc=0. Rien d'affaibli : `tests/test_undo_count.cpp:704` (`undoDepth() == 1 // the board itself`)
reste vrai — ce rig importe par `importPcbDoc()` directement, c'est un **import**, pas une ouverture.

Branche `bigb/open-not-undoable`, fusionnée dans `main`.

---

## 2026-12-01 — PCB-UX3 : un geste = un Ctrl+Z, compté par le journal sur la carte (carte `t_87f15fd5`) ✅

**Mandat.** Écart mesuré en main : la carte V2 (`t_7f02f5e3`, essai praticien sur Vivi) rapporte
**8 `Ctrl+Z` pour défaire 4 nets routés** (`NetD10_1..4` sur `S5M0PCBA1`) alors que B1
(`t_6ffe1189`) a livré « un geste = un `Ctrl+Z` ». Mesurer avant de corriger : soit chaque net coûte
deux pas de journal, soit un pas parasite s'intercale.

**La mesure.** Un cas `[.proof]` (`tests/test_undo_count.cpp`) ouvre la vraie carte, passe par le
vrai `CommandProcessor`, et après chaque scénario **dépile le journal un pas à la fois** en
enregistrant le **nom** de chaque entrée, le **digest** d'état (`entities ⊕ design ⊕
Components6`) et la profondeur à chaque `UNDO` comme à chaque `REDO`. Rien n'est supposé.

| scénario sur `S5M0PCBA1` | pas de journal | `UNDO` | `REDO` | digest restauré |
|---|---|---|---|---|
| 4 × `PCBROUTE` (une ligne par net) | **+3** (1 par net ; `NetD10_3` refusé par la clearance) | 3 | 3 | avant ✓ / après ✓ |
| 4 × `PCBROUTE` interactif (clic/Entrée) | **+3** (idem) | 3 | 3 | ✓ |
| 4 × [`PCBTRACKDEL NET` + `PCBROUTE`] | **+7** (4 unroutes + 3 routes) | 7 | 7 | ✓ |
| 4 × [`PCBTRACKDEL NET` + `PCBROUTE`], `NetD10_3` re-routé par via (comme le fichier) | **+8** — 2 par net | **8** | **8** | ✓ |
| 4 × geste[`PCBTRACKDEL NET` + `PCBROUTE`] (`Document::beginGesture`) | **+4** — 1 par net | 4 | 4 | ✓ |
| 1 × `ACTIVEROUTE NET … NET … NET …` (paquet de 3 nets) | **+1** | 1 | 1 | ✓ |
| 1 × `PCBROUTE` avec coins + `GLOSS` (exception C2) | **+2** (`PCBGLOSS` + `PCBROUTE`) | 2 | 2 | ✓ |
| 1 × `PCBROUTE` avec **via** (changement de couche) | **+1** (vias 113 → 114) | 1 | 1 | ✓ |

**Verdict, nommé.** Le routeur n'ajoute **aucun** pas caché : un routage est **une** étape, quel que
soit le nombre de segments, de clics ou de vias ; le recalcul de connectivité n'écrit rien ; un
paquet `ACTIVEROUTE` est une étape. Les trois candidats du mandat tombent donc par la mesure : la
pose du via **non** (+0), le recalcul de connectivité **non** (+0), le gloss automatique **oui mais
c'est l'exception C2 déjà documentée** (+1, volontaire : `Échap` doit pouvoir défaire le seul gloss).

Les **8** du praticien sont **4 × 2 commandes** : sur cette carte les quatre nets étaient déjà
routés, donc « re-router » c'est `PCBTRACKDEL NET` (**le second pas, nommé par le journal**) puis
`PCBROUTE`. Colonne 4 : c'est exactement 8, et le journal les nomme
`PCBROUTE > PCBTRACKDEL > PCBROUTE > PCBTRACKDEL > …`. Colonne 5 : **les quatre mêmes re-routes,
groupées en gestes, coûtent quatre pas** — la mécanique de B1 fait ce qu'elle promet ; personne ne
l'appelle dans la fenêtre aujourd'hui.

**Le contrat, écrit noir sur blanc.** *Un geste utilisateur = un `UNDO`.* Un **geste** est : (i) une
commande d'édition (une transaction), (ii) un geste de routage du premier clic à `Entrée` (une
transaction, vias compris), (iii) un groupe de commandes explicitement encadré par
`Document::beginGesture(nom)` / `endGesture()`, dont le nom est celui qu'`UNDO` imprime. Exceptions
**nommées** : (a) `PCBGLOSS` **en cours de route** = 2 pas (PCB-C2, volontaire) ; (b) une **re-route
non groupée** = 2 pas, parce qu'elle est deux commandes — elle en coûte **un** si l'appelant nomme le
geste. Aucune autre exception : la mesure n'en a trouvé aucune sur huit scénarios.

**Ce qui est livré.** `tests/test_undo_count.cpp` : la table `[.proof]` ci-dessus (rejouable par
`vikicad-tests "PCB-UX3 measure*" -s`, ~15 s) et **deux cas dans la suite par défaut** sur une carte
jouet à quatre nets — quatre routages = **quatre** étapes et chaque `Ctrl+Z` rend exactement le
cuivre d'**un** net ; les mêmes quatre routages dans **un** geste = **une** étape, `UNDO` → digest
d'avant, `REDO` → digest d'après. `docs/AGENT.md` porte le contrat dans la section du journal.

**Décision ouverte (je ne tranche pas).** Faire tomber la re-route de 2 à 1 `Ctrl+Z` est un choix de
conception ; trois options chiffrées, sur la même mesure :

- **(A) Loop removal** (le comportement d'Altium) : quand une route rejoint deux nœuds que le cuivre
  du net joint déjà, le cuivre supplanté part **dans la même transaction**. Effet : 4 re-routes = 4
  `Ctrl+Z`. Coût : une politique de routeur (connectivité + « quel cuivre est supplanté »), avec le
  garde-fou ratsnest d'UX2 pour ne jamais déchirer un net ; une carte, `core/pcb/Route.cpp`.
- **(B) `PCBROUTE … REPLACE`** (explicite) : la commande efface le cuivre du net sur la couche visée
  **dans sa propre transaction** avant de poser. Déterministe, pas de magie ; coût : une option de
  grammaire et une règle de refus (net multi-îlots) ; une carte.
- **(C) Statu quo + geste** : l'appelant encadre la paire par `beginGesture` — prouvé à 4 pas
  (colonne 5) ; il reste à décider **qui**, du canevas ou du CLI, nomme ce geste ; une carte, aucun
  changement de routeur.

**Limites nommées.** (i) `NetD10_3` n'accepte pas une re-route en ligne droite sur la couche 1
(clearance : 3 segments refusés, le fichier lui-même le traverse par un via) — la colonne 4 le
re-route donc par via, comme Altium. (ii) Le `UNDO` juste après l'**ouverture** d'un `.PcbDoc` défait
l'import (`undid Import PcbDoc` → « the open document is not a board ») : mesuré ici en passant,
c'est un autre sujet, carte fille ouverte. (iii) Aucun code de production n'est touché par cette
carte : la mesure a établi que le contrat tient, et l'écart de 8 vient de deux commandes.

**Compteurs.** Suite complète, debug, arbre du worktree : **820 cas · 811 verts · 9 sautés ·
24 846 assertions · 0 échec** (base `origin/main` : 818 · 809 · 9 · 24 814) ; le fichier ajoute
2 cas / 32 assertions à la suite par défaut, et la table `[.proof]` 1 cas / 18 assertions hors suite.

## 2026-12-01 — PCB-UX2 : le glisser étire le cuivre attaché, et refuse par nom (carte `t_35c3d71f`) ✅

**Mandat.** Friction mesurée en main par le praticien (carte V1 `t_7336b265`) : « **PCBDRAG sans
stretch du cuivre** ». Quand le dessinateur déplace une extrémité, les segments voisins ne suivent
pas et le cuivre se retrouve séparé. Le livrable demandait la **même** règle de propagation que
`PCBTRACKMOVE` (pas une seconde implémentation), un **refus nommé** plutôt qu'un demi-geste, la
**preuve de connectivité** (ratsnest `edges=0`, `PCBDRC` 0 avant/après) et l'`UNDO` qui ramène le
digest d'origine.

**Ce qui manquait, nommé et mesuré.**

1. **Trois copies de la même règle.** `moveTrackEnd` (`PCBTRACKMOVE`), le geste `END` et le geste
   `SEGMENT` scannaient chacun `drawOrder()` à la main pour répondre à la même question. Elles
   pouvaient diverger sans que rien ne le dise. Livré : `pcb::trackNodeAt(doc, node, net, layer,
   tol, except)` (`core/pcb/Route.h`), une fonction, trois appelants. Recensement sur
   `S5M0PCBA1` : **1580** extrémités de piste, `990` n'étirent que des pistes, `211` ne tombent que
   sur une ancre, `323` ont les deux ; `planEndpointDrag` et `moveTrackEnd` portent **exactement
   les mêmes voisins sur 1580/1580**.
2. **La tolérance de clic répondait à la mauvaise question.** Les plans utilisaient la tolérance
   de PRESSE (6 px ≈ 0,7 mm au cadrage ajusté) pour décider « est-ce le même nœud ? », donc ils
   téléportaient sur la main tout sommet à moins de 0,7 mm — un nœud voisin à 0,6 mm sautait et la
   route se déchirait. Mesuré **dans le même harnais, avant/après** : avec la tolérance de clic, le
   balayage des **340** extrémités saisissables en refusait **10** après les avoir étirées de
   travers ; avec `pcb::kTrackNodeToleranceMm` (un 1/10 000 mil, la tolérance du ratsnest et du
   DRC), **340/340 écrivent** et laissent le net d'un seul tenant. Deux questions, deux nombres.
3. **Aucun refus pour la déchirure.** L'ancien geste `END` se contentait d'une note « ancres
   laissées au nœud ». Livré : `performDrag` écrit **dans** la transaction, compte le **ratsnest
   du net** (l'instrument d'A1), et si le net est dans plus d'îlots qu'avant **annule la
   transaction** : `refused: stretching this end would tear net X apart at (…) — pad D10.1 at
   (…) cannot follow (the propagation rule carries straight tracks of the same net and layer
   only), and the net measured 1 island(s) before, 2 after. Nothing was written`. Le refus tombe
   sur la MESURE, pas sur la forme : une ancre que le cuivre peut se permettre de quitter
   (l'extrémité reste dans le même pour, une autre piste atteint encore la pastille) mesure zéro
   îlot de plus et s'écrit. `PCBTRACKMOVE` reste la porte de sortie explicite : il écrit et NOMME
   les ancres qu'il laisse (`MoveReport::warnings`).
4. **La commande ne saisissait pas ce que la souris saisit.** `PCBDRAG END|SEGMENT` résolvait son
   objet par `pcb::copperAt` (priorité du ROUTEUR : une pastille gagne sur une piste) au lieu de
   `pcb::dragTargetAt` (la règle du canevas) : mesuré, `PCBDRAG END 134.100,30.100` répondait
   « no track under » alors que la même presse, dans la fenêtre, arme une extrémité. Livré : les
   deux faces demandent `dragTargetAt` ; quand la presse tomberait sur une pièce, la commande le
   dit par son nom (« that press grabs component R116 — a pad covers the copper there »).

**La preuve, dans la vraie fenêtre.** `scripts/pcb-ux2-drag-stretch.sh` (socket IPC privé,
`systemd-run`, xdotool sous Xvfb, **release**) : **39/39**. À **42,887 px/mm**, presse sur
l'extrémité d'un coude de `+3V3_reg` puis 9 px vers le haut → PENDANT le geste
`drag.kind=endpoint`, aperçu `entities=2 / followed=1` ; au relâchement
`lastDrag{entities:2, followed:1, transactions:1, join{ran:true, islandsBefore:1, islandsAfter:1,
refused:false}, drc{before:0, after:0}}` ; `PCBRATSNEST NET +3V3_reg` → `edges=0` (`objects=104
islands=1`) ; digest `882dc44f…` → `3e620bed…` → `UNDO` → `882dc44f…`. Et le refus par une **vraie
presse** sur un segment dont une extrémité tombe sur `PIC24F.15` : `lastDrag.refused=true`,
`transactions:0`, message nommé (`refused: moving this segment would detach net NetPIC24F_15 from
pad PIC24F.15 at (155.875, 38.050)`), digest **inchangé**.

**Le balayage `[.proof]`** (`PCBUX2 proof on S5M0PCBA1: no END gesture tears a net silently`,
exclu de la suite par défaut, ~4 s) : **340** extrémités saisissables, **340** écrites avec le net
dans un seul îlot, **0** refus, **1240** non saisissables comme extrémité. L'invariant du mandat
est donc mesuré sur tout le board, pas épinglé sur un cas.

**Compteurs.** Suite (`xvfb-run -a`, debug) : **818 cas · 814 verts · 4 sautés · 25 094
assertions · 0 échec** (base `816/812/4/21 816` ; +2 cas visibles — le recensement des 1580
extrémités et l'étirement écrit — et un balayage `[.proof]` exclu de la suite par défaut). Release
reconstruit.

**Limite nommée, pas tranchée.** Sur `S5M0PCBA1`, aucune des 340 extrémités saisissables ne
déchire son net : le garde n'a rien à refuser sur cette carte, et le chemin de refus de l'`END`
est prouvé par le cas jouet (via isolée) et par la mesure « avant la correction de tolérance »
(10/340). Une presse qui tombe sur une pastille saisit la **pièce** (priorité du clic), pas la piste
— c'est la friction suivante, et elle demande un arbitrage Altium/KiCad sur la priorité de clic :
elle n'est pas tranchée ici.

---

## 2026-12-01 — PCB-UX1 : le ratsnest suit la main (carte `t_1fb32c51`) ✅

**Mandat.** Friction mesurée en main par le praticien (carte V1 `t_7336b265`) : « **le ratsnest
n'est pas rafraîchi en direct pendant le placement** ». Cinq composants posés et les lignes qui
décident de la place suivante ne bougent pas sous ses yeux — alors que c'est exactement
l'information qui pilote le placement.

**Ce qui manquait, nommé.** Le canvas recalculait bien le ratsnest après un geste (A1 + A3), mais
**le recalcul complet coûte plus qu'une frame** et, surtout, **pendant le geste il n'était pas
recalculé du tout** : la pièce se déplaçait, les lignes restaient accrochées à l'ancienne pastille.

**Le livrable.**

1. `pcb/RatsnestCache` (`core/pcb/Ratsnest.{h,cpp}`) — l'answer est gardée **par net**, avec une
   signature FNV-1a de la géométrie de chaque net (clé canonique, rayon, couche, couches occupées).
   Un net n'est recalculé que si SON cuivre a bougé : la connectivité d'un net ne dépend que de son
   propre cuivre (deux nets ne se joignent jamais — contrat A1). `update()` (board commité) et
   `preview()` (placement en vol, **jamais stocké**) rendent le MÊME rapport qu'un
   `computeRatsnest` complet : le test compare les digests à chaque étape.
2. `pcb::RatsnestMove` — le placement en attente, dans les termes de `pcb::DragItem` (une
   translation, ou le nouvel anneau d'une piste). `computeRatsnest(doc, net, moves)` mesure la
   géométrie que la main est en train d'écrire, sans toucher le document.
3. `CanvasWidget` — pendant un glisser, l'aperçu est recalculé **sur une pause** du geste
   (`kRatsnestPauseMs = 40 ms`, minuterie relancée à chaque mouvement) et l'`UNDO`/le relâchement
   le remplacent par la réponse commitée. `query ui` publie
   `ratsnest{visible, preview, pending, edges, nets, incomplete, digest, micros, collectMicros,
   netsRecomputed, netsTotal, objects, rescan, pauseMs}` : « live » est un nombre, pas une opinion.
4. `scripts/pcb-ux1-ratsnest-live.sh` — la preuve dans la vraie fenêtre, souris X11, socket IPC
   privé : **34/34**. Le geste est mis **en pause** au milieu (0,35 s) ; `query ui` dit alors
   `preview:true`, `edges:1`, et le digest de l'aperçu est **exactement** (`sha256:c450a957…`)
   celui que le board publie après relâchement ; la capture du geste porte 60 px de la teinte du net
   incomplet (0 avant) ; après relâchement `preview:false`, `edges:1` **sans clic** ; `UNDO` ramène
   `edges:0` et le digest d'origine `sha256:e3b0c442…`.

**Coût mesuré** (`./build/release/tests/vikicad-tests "[.bench-live]"`, S5M0PCBA1 = 32 nets,
685 objets de cuivre ; le banc est caché, il ne tourne pas dans la suite) :

| travail | release |
|---|---|
| `computeRatsnest` complet (référence) | **36,0 ms** |
| lecture du board seule (`collect`) | **2,6 ms** |
| rafraîchissement **incrémental** après un glisser (2 nets, pastilles sur des nets légers) | **5,9 ms** |
| idem avec **GND** (le gros net, avec le pour) dans le lot | **31,5 ms** |
| aperçu d'un plan en cours, aucun net changé | **2,5 ms** |

Et sur la grosse carte W0010P_V0 (**219 nets, 9 363 entités, 4 773 objets de cuivre**), mesuré au
CLI release par pente (1 exécution contre 7) : `PCBRATSNEST` complet = **145 ms** (dont **13 ms** de
seule lecture du board), soit 4× le budget d'une frame et 1,7× un budget de 60 Hz déjà large.
**Budget tenu** : on ne repeint pas à chaque pixel. Le rafraîchissement d'aperçu est **débouncé sur
une pause de 40 ms** (sous les ~100 ms de perception, très au-dessus d'une frame), et il ne coûte
que la lecture du board plus les nets que la pièce touche.

**Le piège, trouvé par la mesure et pas par le test.** Le premier jet décalait les sommets d'une
pastille déplacée **sans reconstruire ses segments** : `touches()` et `closestPair()` mesurent les
segments, donc l'aperçu répondait « toujours connecté » là où le board, une fois écrit, disait
« 1 arête ». Le harnais GUI l'a vu (aperçu 0 arête, commit 1 arête, sur le même plan) ; deux
assertions de plus dans le test épinglent l'invariant : **`preview(plan)` doit égaler le rapport
obtenu après avoir écrit ce plan** (même digest, même nombre d'arêtes).

**Suite.** base 814 cas · 810 verts · 4 sautés · 21 758 assertions · 0 échec →
**816 cas · 812 verts · 4 sautés · 21 816 assertions · 0 échec** (les 4 sautés = kits PCB hors de
BigB, inchangé). `build/release` reconstruit (le rendu du canvas change).

**Ouvert, dit plutôt que tu.** Dans la vraie fenêtre, le rafraîchissement **après relâchement** a
mesuré **103 ms** pour les deux mêmes nets que l'aperçu venait de calculer en **32 ms** ; le banc
headless, lui, mesure 31,5 ms pour ce couple de nets. L'instrument (mêmes 2 nets, même binaire
release) ne l'explique pas encore : c'est noté comme mesure ouverte, pas comme résultat.

---

## 2026-12-01 — PCB-ECO2 : l'empreinte se lit dans la liste d'implémentation — et les 28 divergences annoncées n'existaient pas ✅

**Mandat.** Carte `t_15d4ce4f`, issue de PCB-J1 : `ECODIFF` refuse `comp.add:<ref>` et `fp.chg:<ref>`
en disant que « la feuille n'énonce aucune empreinte ». La carte demandait un arbitrage avant
d'exécuter, parce que la réponse semblait être un **lecteur de `.PcbLib`** (brique de format nouvelle).

**Ce qui est livré.** `core/io/SchDocIo.cpp` : `sch.compfp` ne vient plus seulement d'un paramètre
`RECORD=41 NAME=Footprint`. Altium écrit l'empreinte dans une **liste d'implémentation** — `RECORD=1`
← `RECORD=44` ← `RECORD=45` (`MODELTYPE=PCBLIB`, `ISCURRENT=T`) — et le lecteur marche cette chaîne :
le modèle PCBLIB **courant** gagne, un modèle périmé ne sert que de recours, et le paramètre
`Footprint` garde la priorité si la feuille énonce les deux. Sur `S5M0PCBA1.SchDoc` : **44/44**
enregistrements de composant nomment une empreinte par ce chemin, **0** par le paramètre.

**Le test, rouge avant.** `SchDoc: a footprint stated through the implementation list is read` —
une feuille reconstruite dans le test (donc pas d'octet constructeur), trois composants : un avec SI +
PCBLIB périmé + PCBLIB courant, un sans `ISCURRENT`, un sans liste du tout. Sans le correctif,
`fp.value("VREG-5V")` rend une chaîne vide (mesuré : `1 failed, 6 passed`).

```
xvfb-run -a env QT_QPA_PLATFORM=xcb ./build/debug/tests/vikicad-tests
base  (le même binaire, test exclu) : 813 cas · 809 verts · 4 sautés · 21 749 assertions · 0 échec
avec                                : 814 cas · 810 verts · 4 sautés · 21 758 assertions · 0 échec
```

**La mesure qui renverse la carte.** Le refus de `comp.add` était une **phrase fausse** ; il nomme
maintenant l'empreinte qu'il faudrait lire (release, paire réelle) :

```
[pending] comp.add:VREG-5V  cannot: the board holds no geometry for 'VREG-5V': its pads come from
                            the footprint 'SOT230P700X180-4N' (.PcbLib), which no document here carries
```

Et le diff **ne bouge pas** : **46 entrées, 26 applicables, 0 `fp.chg`**. Recoupement des deux tables,
maintenant que les noms sont lus :

| | compte |
|---|---|
| composants feuille (44 enregistrements, `C118` deux fois) | 43 |
| composants carte | 47 |
| appariés, **empreinte identique** | **41** |
| appariés, **empreinte différente** | **0** |
| feuille seule | `VREG-5V` (`SOT230P700X180-4N`), `R114` (`R_0603`) |
| carte seule | `VREG_5V`, `R104`, `R103`, `C105`, `C106`, `U-A2-Accel` |

Autrement dit : **la sonde d'hier annonçait 28 empreintes divergentes, il y en a zéro.** Les noms du
projet (`R_0603`, `MH2.3`, `HDR1X6`) sont déjà ceux du board ; les noms IPC (`SOT230P700X180-4N`,
`CAPC2012X145N`, `SOP65P780X200-28N`) sont ceux de la bibliothèque **des deux côtés**, parce que ces
pièces-là ont été liées à une bibliothèque IPC. La question « renommage ou vraie divergence de
géométrie ? » n'a pas d'objet sur cette paire, et le tableau des 28 lignes que j'avais écrit dans la
carte est retiré : il venait d'un script jetable, pas du lecteur.

**Ce qui reste ouvert, et c'est UNE empreinte.** La seule géométrie manquante est
`SOT230P700X180-4N` pour `VREG-5V` — un régulateur, 4 pastilles. `S5M0PCBB1.PcbDoc` ne la porte pas
(vérifié : 0 occurrence de `SOT230` dans ses 35 composants), donc la source est le `.IntLib` du vault
(`PCBLib/0.pcblib` = 1 octet + zlib → `.PcbLib` CFB, conteneur déjà lu par `core/io/altium/Cfb`).
Le lecteur d'empreinte (option B) débloque donc **exactement une entrée** `comp.add` : c'est ce
qu'il faut mettre en face de ses 600–900 lignes. Carte de suite créée, en attente de l'arbitrage de
Lex — la carte d'origine interdisant d'ouvrir une brique de format par effet de bord.

---

## 2026-11-30 — PCB-FILL-CUT : la découpe parallèle (33,2 s → 22,5 s) et les trois pistes mortes, mesurées ✅

**Mandat.** Carte `t_03fcb10b`, issue de PCB-FILL-ORPHAN (`t_e7062f13`, `5da5630`) : le fill de `Z1` sur
`S5M0PCBA1` était tombé de 155 s à 33 s, et **95 % de ce qui restait était `cut()`** — 11
`BRepAlgoAPI_Cut` d'une base contre un compound d'~161 faces d'outils, ≈ 2,9 s par booléen. La carte
demandait de **mesurer avant de choisir** trois pistes (un seul `Cut` contre les 1 775 outils ; moins
d'étapes dans la base ; parallélisme), avec le **digest comme juge** : `179442702f8c0d9f`, aire
3 328,6890 mm², 6 îlots, 37 trous, et le verdict d'orphelin îlot par îlot.

**Ce qui est livré.** `cut()` garde le découpage en lots de PCB-FILL-SPEED (deux outils à boîtes
disjointes ne peuvent pas interagir dans un booléen) mais **chaque `Cut` fait tourner le pave filler de
BOPAlgo sur les 12 cœurs** (`SetRunParallel`), et c'est le défaut du produit. Les autres moteurs restent
atteignables pour une preuve, tous dans le même binaire : `VIKICAD_FILL_CUT=lots` (le moteur
PCB-FILL-SPEED, un seul thread, ce que la preuve compare), `=multi`, `=sequential`, plus
`VIKICAD_FILL_SEQUENTIAL=1` (PCB-POURS-B) et `VIKICAD_FILL_CUT_PROOF=1` (les deux moteurs dans le même
run). Les hooks se lisent **à chaque appel**, jamais dans un `static` — la leçon de PCB-FILL-ORPHAN.

**Le chiffre (même binaire, même run, release, `Z1` + les 4 zones denses).** Sortie brute du cas
`fill speed proof: grouping tools into lots leaves the fill unchanged` (`[.proof]`, 63 assertions,
`All tests passed`) :

```
fill-speed Z1: ops=11 islands=6 holes=37 orphans=5 area=3328.6890 digest=179442702f8c0d9f ms=22475
fill-speed Z1 lots-one-thread-at-a-time: ops=11 islands=6 holes=37 area=3328.6890 \
  digest=179442702f8c0d9f verdict=3327.765661:1,0.320599:0,0.241192:0,0.216432:0,0.143916:0,0.001160:0 ms=33242
  (phases du même run : cut 20 974 ms contre 31 496 ms)
fill-speed power:  ops=8/47   islands=1 digest=e612bc8ff64ed500 = seq  violations=0 closest=0.1016
fill-speed pic:    ops=6/43   islands=1 digest=b286aa7ddb54fbd9 = seq  violations=0 closest=0.1016
fill-speed centre: ops=9/49   islands=1 digest=954c9823a252b51b = seq  violations=0 closest=0.1016
fill-speed dense:  ops=11/142 islands=1 digest=e45dff56a2313b07 = seq  violations=0 closest=0.1016
```

`computeFill` : **33 242 ms → 22 475 ms (1,48×)**, la phase de découpe **31 496 ms → 20 974 ms
(1,50×)**, avec le digest, l'aire, les 6 îlots, les 37 trous, le nombre de booléens (11) et le verdict
d'orphelin **identiques**. Suite complète sur `main` fusionnée : **813 cas · 804 verts · 9 sautés ·
21 469 assertions · 0 échec** (baseline de la carte, inchangée).

**Les trois pistes de la carte, mesurées, et deux sont mortes.**

| piste | mesure (même run, `Z1`) | verdict |
|---|---|---|
| 1a. un seul `Cut` contre un **compound** des 1 775 outils | **9 517 ms** mais **832 îlots**, aire 3 727,8476 mm², digest `08a475d0a8b9ee8b` | **morte** : un compound de faces qui se recouvrent n'est pas leur union — c'est le résidu PCB-POURS-B, au chiffre près |
| 1b. un seul `Cut` dont la **liste d'outils** porte les 1 775 | digest **identique**, **103 533 ms** | morte : une liste est une union, OCCT paie les 1 775² paires d'outils (3× les lots) |
| 2a. `SimplifyResult` après chaque découpe | aire/îlots/trous identiques, digest `046621aed3104e4e`, 22 111 ms | morte par la règle de la carte (le digest bouge) |
| 2b. `SetFuzzyValue(1e-4)` (tolérance de clearance) | digest `e7a27ed2d5e197bd`, 20 904 ms | morte de même |
| 2c. `SetUseOBB` / `SetToFillHistory(false)` / `SetNonDestructive(false)` | 32,5 s / 31,9 s / 32,3 s contre 32,4 s | rien |
| 3. `SetRunParallel` sur chaque lot | **20 974 ms** (cut), digest identique | **retenue** |
| bonus : lots triés du plus gros au plus petit | 24,4 s contre 22,7 s | non |
| bonus : grille 6×6, une découpe par cellule puis collage | 16,8 s et **38 trous**, +1,2 mm² | **morte**, retirée de l'arbre |

Le tri « gros lot d'abord » a été essayé parce que la base **grossit** (4 770 arêtes après le premier
lot, ~10 000 après le second) ; il ne paie pas, et la grille a été écrite puis **jetée** : ses 28 pièces
ne se recollent pas en une face (glue puis `SimplifyResult` donnent 6 faces, 38 trous et 1,2 mm² de
cuivre en trop). Rien de tout cela n'est resté dans le code, seules les mesures sont ici.

**Ce qui reste, et qui n'est plus de ce chantier.** Les 20,9 s de découpe sont le **grossissement de la
base** : chaque lot ajoute ses arêtes au contour et aux 37 trous, et le booléen suivant ré-intersecte
tout. Ce coût-là ne se règle pas avec des options d'OCCT mais avec un **noyau booléen 2D** (les outils
sont des polygones, le fill est une opération de clips de polygones) — une décision de dépendance pour
Lex, pas un réglage. Le fill à 3 s reste donc un but ouvert ; cette carte livre 1,48× avec la preuve
que le reste est structurel.

**Poussé en `7fb2d7a`, fusionné dans `main` (`95921c0`).** Fichiers : `core/pcb/Polygon.cpp`,
`tests/test_pcb_design.cpp`.

---

## 2026-11-30 — PCB-FILL-ORPHAN : 78 % du fill restant était une distance contre tout le net — 127 s → 39 ms ✅

**Mandat.** Carte `t_e7062f13`, issue de PCB-FILL-SPEED (`t_6158cf3b`, `daf8ad3`) : là-bas, grouper les
outils disjoints avait divisé les booléens par 161 mais la durée seulement par 1,8 — **121 s des 154 s**
de `computeFill` sur le contour réel de `Z1` de `S5M0PCBA1` étaient dans `islandsFromShape`, et plus
précisément dans `touches(face, own, 1e-6)` : **une** `BRepExtrema_DistShapeShape` par îlot contre **un
compound de tout le cuivre du net** sur la couche (pistes, pastilles, et les 293 `region`/`region_hole`
du fill importé). Six îlots, six distances, 121 s.

**Ce qui est livré.** `touches()` n'est plus appelé qu'en dernier recours (`core/pcb/Polygon.cpp`). Le
cuivre du net est désormais porté par une structure `OwnCopper` — les formes **et la boîte de chacune**,
calculée **une fois** (`ownCopperOf`, `BRepBndLib::Add`) — et `touchesOwn()` répond en trois étapes de
coût croissant, dont le résultat est **le même** que la distance unique :

1. **la boîte** écarte les formes qui ne peuvent pas atteindre l'île (une boîte est un majorant de sa
   forme). Mesure : sur les 5 petites îles de `Z1` elle ne laisse **0 candidat sur 92** (aucune distance
   du tout) ; sur la **grande** île elle ne laisse… **92 sur 92**, parce que sa boîte est
   `(85,10)-(175,60)`, c'est-à-dire **la carte entière**. Le préfiltre que la carte proposait ne
   payait donc rien là où le coût était.
2. **un certificat de distance nulle** : si **un sommet** d'une forme du net tombe dans la région de
   l'île (anneau extérieur moins trous, ray casting sur `isl.outer`/`isl.holes`), la distance est
   **exactement 0** — ce point appartient aux deux formes. Le certificat ne peut donc que transformer
   un « connecté » en « connecté » : c'est un majorant exact, pas un échantillonnage. Sur `Z1` il
   répond au **premier** candidat testé (`certified=1`, **2 ms**).
3. **la distance** de `BRepExtrema`, une seule, sur les seuls candidats qui ont survécu — la seule
   branche qui décide encore géométriquement.

La justesse du certificat tient à une **marge**, pas à une inégalité fragile : raisonner sur les anneaux
du document (`isl.outer`/`isl.holes`) au lieu de la face OCCT n'est permis que si le sommet est à plus de
`kCertMargin` = **0,01 mm** de toute arête. Il le faut parce que `ringFromWire` ré-échantillonne une
frontière **courbe** à **0,005 mm** de déflection — 5 000 fois la tolérance du test — et parce que
`quant()` déplace un point de ≤ 5e-7. Un sommet plus proche que la marge ne certifie rien et retombe sur
`BRepExtrema` : on perd des certificats, jamais une réponse. L'ancien moteur reste atteignable
(`VIKICAD_FILL_ORPHAN_SLOW=1`) exactement comme le chemin séquentiel de PCB-POURS-B, pour comparer les
deux **dans le même binaire et le même run** ; et les hooks de mesure (`VIKICAD_FILL_TIMINGS=1`) sont lus
**à chaque appel, jamais mis en cache dans un `static`** — la première version les cachait, et la preuve
comparaît un moteur avec lui-même (« 39 ms » pour un test qui en coûte 127 s).

**Preuve (un seul binaire, une seule exécution, release, `Z1` + les 4 zones denses).** Le cas caché
`fill speed proof: grouping tools into lots leaves the fill unchanged` (`[.proof]`) remplit `Z1` **trois
fois** : par le moteur livré, par le chemin séquentiel de PCB-POURS-B, et par l'ancien test d'orphelin
(une distance contre tout le net), puis compare **digest, aire, îlots, trous ET le verdict d'orphelin
îlot par îlot** (`orphanVerdict`, que `fillDigest` ne couvre pas). Sortie brute
(`/tmp/fill-orphan-proof-final.log`, 65 assertions, `All tests passed`) :

```
fill-speed Z1: vertices=12 tools=1775 ops=11 islands=6 holes=37 orphans=5 area=3328.6890 digest=179442702f8c0d9f ms=33016
fill-speed Z1 sequential: tools=1775 ops=1775 islands=6 holes=37 area=3328.6890 digest=179442702f8c0d9f ms=148906
fill-speed Z1 whole-net orphan test: islands=6 orphans=5 area=3328.6890 digest=179442702f8c0d9f \
  verdict=3327.765661:1,0.320599:0,0.241192:0,0.216432:0,0.143916:0,0.001160:0 ms=146021
  (phases de ce run : cut 31 865 ms · islandsFromShape 112 642 ms)
  (phases du run livré  : cut 31 525 ms · islandsFromShape      39 ms)
fill-speed power:  ops=8/47   islands=1 digest=e612bc8ff64ed500 = seq  violations=0 closest=0.1016 pourPairs=99555
fill-speed pic:    ops=6/43   islands=1 digest=b286aa7ddb54fbd9 = seq  violations=0 closest=0.1016
fill-speed centre: ops=9/49   islands=1 digest=954c9823a252b51b = seq  violations=0 closest=0.1016
fill-speed dense:  ops=11/142 islands=1 digest=e45dff56a2313b07 = seq  violations=0 closest=0.1016
```

**Le chiffre.** `islandsFromShape` : **112 642 ms → 39 ms** (2 888×) sur le même contour, dans le même
run. Le `computeFill` entier : **146 021 ms → 33 016 ms** (4,42×). Le digest (`179442702f8c0d9f`),
l'aire (3 328,6890 mm²), les **6 îlots**, les **37 trous** et le verdict (**1 île porteuse + 5
slivers orphelins**) sont identiques dans les trois moteurs. L'ancien moteur varie de 112 à 127 s selon
la charge de la machine (mesure isolée avant tout changement, même instrumentation : 154 s au total,
121 s dans `touches`) — c'est pourquoi le couple avant/après retenu est celui du **même run**.

**Ce qui reste, et ce qui n'est pas à prendre.** Les 33 s qui restent sont à **95 % la découpe en lots**
(31,9 s, carte parente `t_6158cf3b`) ; le balayage du cuivre étranger coûte **1,36 s** pour **393
objets** nommés un par un, très loin des 33 s que la carte supposait — le préfiltre par boîte y est donc
mesuré inutile, et la liste nommée de `FillResult::notes` reste exacte, objet par objet. `collectCopper`
coûte 0 ms (1 147 objets) : le premier poste annoncé par la carte n'existait pas sur cet arbre.

---

## 2026-11-30 (quinquies) — #19 en demande dédiée : les 297 et 200 flashes du kit s'expliquent au chiffre près, et une `LIMITE` qui mentait est corrigée

**Mandat.** Demande du canal `vivi-agents` (`20261130-2230-issue-19`), ouverte après l'entrée (ter) ci-dessous,
qui avait déjà vérifié #18 **et** #19 sur Vivi. L'issue était fermée (`97c6393`) et le correctif dans `main`.
Le run de 23 h 10 avait créé le dossier du livrable puis était mort avant d'écrire quoi que ce soit : le
travail restait à faire, pas à refaire.

**Ce qui a été fait, et qui n'avait pas été mesuré.** Rebuild complet, les deux preuves métier rejouées
avec les binaires neufs (`pcb-export-pad-proof.sh` et `pcb-export-pour-proof.sh`, **6 PASS chacune**,
mêmes chiffres : dhash 22 et 18/1024, Δencre 0,08 et 0,04 pt, 471 et 314 contours, DRC 0), passe
`vikicad-maj.sh` **rc=0**, puis une décomposition par le langage M4 que la passe précédente n'avait pas
faite — et qui ferme la question de la projection de couche :

- **202 pastilles** : 115 sur `PCB_Cu_Top`, 18 sur `PCB_Cu_Bottom`, **69 sur `PCB_Multi`** (traversantes) ; **113 vias**.
- Cuivre top = 115 + 69 = **184 pastilles** + 113 vias = **297** = exactement les **297 flashes `D03`** du `.GTL` du kit.
- Cuivre bottom = 18 + 69 = **87** + 113 = **200** = exactement les **200 flashes** du `.GBL`.

Les deux comptes tombent au chiffre près : la règle de projection (`layerSetFor` du DRC) appliquée à
l'export n'est pas un réglage de seuil, c'est la bonne règle. Corroboration indépendante : l'entrée
PCB-IMPORT-PASTE de l'autre programmeur (ci-dessous) mesure de son côté 115 + **69** = 184 flashes au
`.GTS` et 18 + 69 = 87 au `.GBS` — l'issue annonçait **63** traversantes, c'est le 63 qui était faux.

**Une seule ligne de dépôt changée (`c6b2c3c`), et elle est de rapport.** La `LIMITE` de la phase des
tests nommait **les deux** kits Altium comme absents dès que **l'un** manquait : sur Vivi `pcbdoc-ref` est
présent, servait à la preuve métier du même run, et le rapport le disait absent. Elle ne nomme plus que
les kits réellement absents (`sch-ref` ici). Banc `tests-vikicad-maj.sh` : **10 PASS, 0 FAIL**.

**Deuxième correction (`153b561`), trouvée parce que `main` a bougé pendant la passe.** L'autre programmeur
a fusionné `bigb/pcb-import-paste` (masque de soudure + pâte au CAM, `a26dcd0`) puis `bigb/pcb-fill-orphan`
: mon commit de journal a été rebasé deux fois, et **les deux preuves métier rejouées après chaque
fusion, mêmes chiffres au bit près** (personne ne doit lire « vérifié » sur du code qui a changé depuis).
La fusion a rendu la suite **rouge** sur un point vrai : la phase « PCB canvas » exigeait `11 layer rows`
sur `S5M0PCBB1.PcbDoc` et en recevait **15**. Mesuré, pas supposé : les **11 lignes qui portent des objets
sont exactement les 11 d'avant**, et les 4 nouvelles (`PCB_Paste_Top/Bottom`, `PCB_Solder_Top/Bottom`) sont
**vides par dessein** — une ouverture vit sur sa pastille en `pcb.mask.*` et le CAM la dérive à l'export.
Un compte nu ne distingue plus « voulu » de « inventé » : l'assertion épingle désormais **les noms** de la
table, plus la présence des quatre lignes CAM et le garde-fou « aucune couche nommée `0` ». Le garde-fou
est plus strict qu'avant, pas plus permissif, et aucune fonctionnalité n'a été retirée.

**Verdict.** Aucun correctif de produit à écrire : #19 est réglée, et elle est maintenant prouvée sur une
deuxième machine, avec les références qui expliquent chaque objet. Ce qui restait sur `PCB_Paste_Top`
(4 `region` contre 184 flashes au `.GTS`) était le **lecteur**, carte `t_20b36d33` : livré entre-temps par
l'autre programmeur (`a26dcd0`), hors périmètre de #19 et non revendiqué ici.

**Artefacts** (vault) : `livrables/20261130-2230-issue-19/` — `rapport.md`, logs bruts des preuves,
`.GTL`/`.GBL` exportés, aperçus côte à côte (0,42 % et 0,22 % de pixels différents), `board-importe.vkd`,
les deux patches, copies des scripts. **Au sha `153b561`** : suite **813 cas · 804 verts · 9 sautés ·
20 924 assertions** ; gui-smoke **512 PASS · 0 FAIL · 1 SKIP** (513 vérifications) ; `vikicad-maj.sh`
**rc=0**.

---

## 2026-11-30 (quater) — PCB-IMPORT-PASTE : les quatre couches dérivées d'une pastille existent au CAM (184 flashes là où la couche sortait vide) ✅

**Mandat.** Carte `t_20b36d33`, issue de PCB-EXPORT-PAD (`t_3800f2bb`, `97c6393`, commentaire de clôture de
l'issue [Tcherditkothir/vikiCAD#19](https://github.com/Tcherditkothir/vikiCAD/issues/19)). Le trou laissé
nommé là-bas : `PCB_Paste_Top` du document importé porte **4** entités (`region`) là où la référence en
annonce **184**.

**La mesure du mandat était fausse, et la refaire a changé le sujet.** `.GTS` est le **masque de soudure**
top, pas la pâte : `.GTP` est la pâte. Mesuré sur le kit (2026-11-30) : `S5M0PCBA1.GTP` = **114 flashes +
4 blocs G36**, et les 4 régions du document **sont** ces 4 blocs — la pâte n'était donc pas « quasi vide »,
il lui manquait ses 114 pastilles. Les 184 flashes appartiennent au **masque de soudure**
(`.GTS` = 115 pastilles de côté + 69 pastilles traversantes, `.GBS` = 18 + 69 = 87). Autrement dit le trou
n'était pas « la pâte » mais **les quatre couches que la pastille porte** — pâte et masque, deux côtés :

| couche | document (avant) | Gerber du kit |
|---|---|---|
| `PCB_Paste_Top` | 4 régions | `.GTP` 114 flashes + 4 régions |
| `PCB_Paste_Bottom` | — | `.GBP` 18 flashes |
| `PCB_Solder_Top` | — | `.GTS` 184 flashes |
| `PCB_Solder_Bottom` | — | `.GBS` 87 flashes |

**Ce que le fichier dit vraiment (lu, pas supposé).** `Pads6` sub-record 5, offsets recoupés avec
`altium_parser_pcb.cpp` (APAD6) de KiCad 9 : `+86` expansion de pâte **manuelle** (i32 en 1/10 000 mil),
`+90` expansion de masque manuelle, `+101`/`+102` les **modes** (0 none, 1 rule, 2 manual). L'expansion
globale n'est pas une constante : elle est dans `Rules6` — `PasteMaskExpansion EXPANSION=0mil`,
`SolderMaskExpansion EXPANSION=4mil` sur `S5M0PCBA1`, tous deux `ENABLED`, scope `All/All` — et elle est
résolue par le **même** `DesignRuleSet` que le DRC, donc une règle scopée serait honorée pastille par
pastille. Deux faits que les comptes épinglent : la pâte n'appartient qu'à une pastille **posée sur un
côté** (les 69 pastilles de code 74 n'ont aucune ouverture de pâte, alors qu'elles ont le masque des deux
côtés), et une expansion **manuelle négative** peut annuler l'ouverture : une pastille de `S5M0PCBA1`
déclare **−3,9999996 mm** sur 0,9 mm, et c'est exactement pourquoi `.GTP` a 114 flashes pour 115 pastilles
de côté. **Huit comptages concordent** sur les deux cartes : `S5M0PCBA1` 114/18/184/87, `S5M0PCBB1`
88/83/140/135.

**Ce qui est livré.** Le lecteur **résout** l'expansion (c'est lui qui tient les règles) et l'écrit sur la
pastille — `pcb.mask.paste` / `pcb.mask.solder`, une longueur en mm ou `none` — puis fait exister les
quatre couches. Le CAM construit l'ouverture **par projection de la pastille** : `pad size + 2 x expansion`,
même forme, même rotation, écrite en `G36/G37` (polygone) ou en disque plein, sur la seule couche où elle
vit. Compteurs d'import : `Pads6: 132 paste and 202 solder-mask opening(s) resolved …`, et
`1 mask opening(s) cancelled by the pad's own MANUAL expansion`.

**Décision nommée — projection au CAM, pas d'entités dans le document.** C'est la décision que
PCB-EXPORT-PAD avait déjà prise pour le cuivre d'une pastille traversante, et pour la même raison : une
géométrie dérivée ne doit pas pouvoir contredire la pastille dont elle vient. **Mesuré, pas argumenté** :
matérialiser les ouvertures en entités (premier jet de cette carte, `pcb.role = paste|solder`, sans net)
laissait en place les ouvertures d'une pièce `REPOSITION`née, et le cas de round-trip qui relit la carte
écrite a vu les deux documents diverger (`gridDigest(*second.document) == gridDigest(doc)`). Il fallait en
plus garder le rôle hors de cinq consommateurs (Connectivity, NetIndex, Inspect, CrossSelect, DRC). La
projection supprime le problème à la racine : rien à désynchroniser, aucun compteur ne bouge. Coût assumé
et nommé : **le canevas ne peint pas les ouvertures de masque** (elles n'ont pas d'entité), exactement
comme KiCad, où `F.Paste` ne porte aucun objet et se rend depuis les pastilles.

**Preuve (sorties brutes).** `scripts/pcb-export-mask-proof.sh` (gerbv seul juge, 400 dpi), sur
`S5M0PCBA1` importée de son `.PcbDoc` :

- **structure, objet pour objet** : `GTP 118 = 4 + 114`, `GBP 18 = 0 + 18`, `GTS 184 = 0 + 184`,
  `GBS 87 = 0 + 87` — un contour plein par ouverture, 0 entité sautée, 0 avertissement ;
- **couche entière contre le kit** : `.GTP` **dhash 25/1024**, encre 5,03 % contre 4,77 % (**0,26 pt**) ;
  `.GBP` **10/1024**, 2,17 contre 2,07 (**0,10 pt**) ; `.GTS` **15/1024**, 9,57 contre 9,45 (**0,11 pt**) ;
  `.GBS` **7/1024**, 6,99 contre 6,93 (**0,06 pt**) — le critère de la carte (dhash < 30, |Δencre| ≤ 1 pt)
  tient sur les quatre ;
- **le cuivre ne bouge pas** : `pcb-export-pad-proof.sh` rend ses chiffres (`GTL` dhash 22, 80,78 % contre
  80,70 % ; `GBL` 18, 80,33 % contre 80,29 %), et `pcb-export-pour-proof.sh` les siens (6 et 7/1024) ;
- **`PCBDRC` 0 violation** sur la carte importée : une ouverture de masque ne porte pas de net, donc aucune
  mesure de clearance ni de ratsnest ne la prend pour du cuivre ;
- suite complète : **813 cas · 804 verts · 9 sautés · 21 469 assertions · 0 échec** (avant : 812/803/9/21 426 ;
  le cas neuf est celui du writer — ouverture de pâte/masque par côté). Le pin de digest de
  `test_pcb_padstack` a bougé **une fois, par tags seulement** (`2b0e26e6…` → `882dc44f…`, `entityCount`
  1519 → 1519) : chaque pastille porte deux clés de plus, aucune géométrie n'a changé.

**Ce qui n'est PAS livré.** Le canevas ne peint pas ces ouvertures (voir la décision) ; et une pastille
**dessinée à la main** (sans `pcb.mask.*`) n'obtient pas d'ouverture au CAM — le comportement d'avant,
nommé ici plutôt que comblé par une valeur par défaut inventée.
---

## 2026-11-30 (ter) — #18 et #19 VÉRIFIÉES sur Vivi : le plan de masse et les pastilles sortent en cuivre, mesuré sur une seconde machine ✅

**Mandat.** Demande du canal `vivi-agents` (`20261130-2200-issue-18`) : régler l'issue #18. À l'ouverture,
elle était **déjà fermée et livrée** par l'autre programmeur (`777967d`, puis `3ee2dbe` pour sa fille #19),
et les deux commits étaient dans `main`. Le travail utile n'était donc pas de réécrire le correctif mais de
**le contredire ou le confirmer sur une autre machine, avec un autre clone et un autre binaire** — un
correctif prouvé une fois n'est pas un correctif prouvé.

**Ce qui a été fait.** `git pull --ff-only` (97c6393 → daf8ad3), rebuild des trois binaires, puis les deux
preuves métier et la passe de vérification `scripts/vikicad-maj.sh --verify --with-tests --with-smoke`.
**Aucune ligne de code changée** — cette entrée existe pour que personne ne cherche le commit d'un
correctif qui était déjà là.

**Chiffres mesurés sur Vivi (gerbv seul juge, 400 dpi, `S5M0PCBA1` importée de son `.PcbDoc`).**

- `scripts/pcb-export-pour-proof.sh` — **ALL GREEN** : mêmes blocs `G36` que le kit (3 sombres + 171
  clairs en top, 11 + 103 en bottom), le pour seul à **dhash 6/1024** (0,38 pt) en top et **7/1024**
  (0,16 pt) en bottom, `PCBDRC` **0 violation**, aucun objet sauté.
- `scripts/pcb-export-pad-proof.sh` — **ALL GREEN** : plus aucun avertissement `zero-size aperture`,
  471 contours en top et 314 en bottom (un par pastille/via de la référence), **couche entière**
  dhash **22/1024** (80,78 % contre 80,70 %) et **18/1024** (80,33 % contre 80,29 %).
- Suite : **812 cas · 803 verts · 9 sautés · 20 881 assertions · 0 échec** ; gui-smoke **510 PASS ·
  0 FAIL · 1 SKIP** (phase `link:` : kits Altium schématiques absents) ; `vikicad-maj --verify` **rc=0**.
- Aperçu côte à côte export/référence (pixels, après les chiffres) : **0,43 %** de pixels différents en
  top, **0,25 %** en bottom à 1000 px de large.

**Ce que ça périme dans le journal.** L'entrée PCB-EXPORT-POUR ci-dessous dit « il manque encore 6,58 pt
(top) / 6,43 pt (bottom) d'encre » : c'était vrai de son commit, ce ne l'est plus depuis PCB-EXPORT-PAD —
la couche entière est à **100,1 %** du cuivre de référence. Le lire comme un état courant induirait en
erreur.

**Artefacts** (vault) : `livrables/20261130-2200-issue-18/` — `rapport.md`, logs bruts, `.GTL`/`.GBL`
exportés, aperçus PNG, `make-apercu.sh` (rejouable).

---

## 2026-11-30 — PCB-FILL-SPEED : les outils disjoints partent en lots — 1 775 booléens → 11, et la découpe n'est plus le coût ✅

**Mandat.** Carte `t_6158cf3b`, issue de PCB-POURS-C (`t_608b1b55`, `9d05239`) : là-bas, `computeFill` sur
le contour réel de `Z1` de `S5M0PCBA1` coûtait **4 m 50 s** en release (5 m 52 s en debug), ce qui rendait
`PCBPOLY` (créer un pour) et `REBUILD` inutilisables sur une vraie carte. La cause était nommée : `cut()`
soustrait **un outil à la fois** — c'est ce qui avait supprimé les résidus mesurés par PCB-POURS-B — mais
le nombre d'outils est proportionnel aux arêtes d'obstacles, et `Z1` en porte **1 775**.

**Ce qui est livré.** `cut()` (`core/pcb/Polygon.cpp`) partitionne les outils en **lots d'outils
disjoints** avant le booléen : une boîte englobante par outil (`Bnd_Box`), puis un glouton — chaque outil
rejoint le premier lot qui ne contient rien qu'il recouvre, sinon il ouvre un lot — et **un seul
`Cut(base, compound)` par lot**. C'est le même calcul (base moins l'union du lot, un lot étant un
ensemble indépendant du graphe de recouvrement, l'ordre des lots est donc indifférent) : le résidu de
PCB-POURS-B venait de faces qui **se recouvrent**, et deux outils dont les boîtes ne se touchent pas ne
peuvent pas interagir dans un booléen. Un lot qu'OCCT refuse **retombe outil par outil** sur le chemin de
PCB-POURS-B : un moteur plus rapide ne doit jamais transformer un fill calculable en refus. Le travail du
soustracteur est **publié** et non cru : `FillResult::obstacles` (faces d'outils) et
`FillResult::booleanOps` (booléens réellement exécutés).

**Preuve (une seule exécution, un seul binaire, release, arbre propre au commit).** Le cas caché
`fill speed proof: grouping tools into lots leaves the fill unchanged` (`[.proof]`) remplit **deux fois**
la même zone — une fois par lots, une fois par le chemin séquentiel de PCB-POURS-B, rendu atteignable dans
le même binaire par `VIKICAD_FILL_SEQUENTIAL=1` — et **compare les digests** au lieu de les supposer. Le
`VIKICAD_FILL_SLOW_PROOF=1` ajoute la même comparaison sur `Z1`, qui coûte les minutes de la carte. Sortie
brute (`/tmp/fill-speed-final-release.log`, 51 assertions, `All tests passed`) :

```
fill-speed Z1: vertices=12 tools=1775 ops=11 islands=6 holes=37 area=3328.6890 digest=179442702f8c0d9f ms=155962
fill-speed Z1 sequential: tools=1775 ops=1775 islands=6 holes=37 area=3328.6890 digest=179442702f8c0d9f ms=281144
fill-speed power:  (47 outils)  ops=8/47   islands=1 holes=0 area=35.6670 digest=e612bc8ff64ed500 = seq  violations=0 closest=0.1016 pourPairs=99555
fill-speed pic:    (43 outils)  ops=6/43   islands=1 holes=0 area=31.2062 digest=b286aa7ddb54fbd9 = seq  violations=0 closest=0.1016
fill-speed centre: (49 outils)  ops=9/49   islands=1 holes=0 area=22.3470 digest=954c9823a252b51b = seq  violations=0 closest=0.1016
fill-speed dense:  (142 outils) ops=11/142 islands=1 holes=0 area=32.8564 digest=e45dff56a2313b07 = seq  violations=0 closest=0.1016
```

- **`Z1` : 1 775 booléens → 11, 4 m 41 s → 2 m 36 s (1,80×)**, digest, aire (3 328,6890 mm²), îlots (6) et
  trous (37) **identiques** au chemin séquentiel. Une mesure isolée du même avant, sur une machine moins
  chargée, donnait 347 719 ms (5 m 48 s), soit 2,23× — c'est la même comparaison, vue sous une autre charge.
- **Les quatre zones denses** (la population d'où PCB-POURS-B avait tiré ses quatre contours à résidus,
  dont `35,6670 mm² sur 36` qu'on retrouve ici) : digests **égaux** entre les deux moteurs, **0 violation**,
  **1 îlot**, `closest 0,1016` inchangé, 99 555 paires de pours mesurées — le remplissage passe toujours
  son propre DRC.
- Suite entière, arbre propre : **810 cas · 801 verts · 9 sautés · 21 398 assertions · 0 échec** (le cas
  neuf est caché `[.proof]` : il coûte des minutes, il ne rentre pas dans la suite par défaut).

**Ce qui a changé dans la lecture du problème, et c'est le vrai enseignement.** Diviser les booléens par
**161** n'a divisé la durée que par **1,8** : le coût n'était donc pas, ou plus, dans la découpe. Répartition
mesurée sur `Z1` (release) : `build_tools` **33 s** (dont un `commonArea` par objet pour nommer le cuivre
étranger recouvert), `cut` **32 s**, `islandsFromShape` **121 s** — soit **78 %** de la carte dans
`touches(face, own)`, une distance `BRepExtrema` entre chaque îlot et un **compound de tout le cuivre du
net** sur la couche. C'est un autre mécanisme, hors du périmètre de cette carte : carte fille **`t_e7062f13`**
(PCB-FILL-ORPHAN) avec les trois chiffres ci-dessus.

**Décision nommée.** Les lots sont bâtis par **boîtes englobantes** et non par une vraie détection
d'intersection : une boîte est un majorant, donc deux outils « en conflit » peuvent ne pas se toucher —
on perd des regroupements, jamais la correction. Le contraire (boîtes disjointes mais formes sécantes) est
impossible, et c'est tout ce dont la sûreté a besoin. Corollaire : le nombre de booléens dépend de la
densité locale, pas d'un réglage — sur `Z1`, 11 lots pour 1 775 outils (≈161 outils par lot).

---

## 2026-11-30 — PCB-EXPORT-PAD : une pastille et un via sortent en CUIVRE, sur chaque couche où ils sont du cuivre ✅

**Mandat.** Carte `t_3800f2bb`, issue de PCB-EXPORT-POUR (`t_b67c106d`, `777967d`) et de l'issue
[Tcherditkothir/vikiCAD#19](https://github.com/Tcherditkothir/vikiCAD/issues/19). Le pour était livré ;
la mesure disait ce qui manquait encore : **6,58 pt** d'encre en top et **6,43 pt** en bottom, attribués
aux **115 `polyline` `role=pad`** et **113 `circle` `role=via`** que le writer traçait en largeur/rayon
nul (`zero-width stroke(s) exported with a zero-size aperture`).

**Ce qui est livré.** Une pastille fermée et un via sont des **surfaces** : `writeFilledArea()` les écrit
en `G36/G37` (le polygone du lecteur *est* la pastille — 4 sommets pour un rect, 8 pour un octogone,
34 pour un stadium — donc `padGeometry` rend les mêmes points), et `writeCircle()` écrit un **disque
plein** pour une pastille ronde ou un via, comme il le faisait déjà pour un trou d'Excellon (`plated`).
Le rôle `fill` (un rectangle plein d'Altium, même bug, même chemin) est couvert par la même fonction.

**Ce que la carte ne nommait pas et qui décidait du résultat : la projection de couche.** Le writer ne
retenait que les entités dont la couche **document** était celle qu'on exporte :

| famille | entités | couche document | conséquence avant |
|---|---|---|---|
| pads ronds traversants (`pcb.layer=74`) | 63 | `PCB_Multi` | dans **aucune** des deux couches cuivre |
| vias (`pcb.via_layers=1-32`) | 113 | `PCB_Cu_Top` seulement | absents du `.GBL` |
| pads rect/octogone/stadium | 115 (top) + 18 (bottom) | leur couche | tracés en contour |

Soit **4 pt d'encre** hors d'atteinte par construction : le critère de la carte (`|Δencre| ≤ 1 pt` sur
la couche **entière**) était impossible sans elle. `producesOnThisLayer()` applique donc au CAM la règle
que le DRC porte depuis M8v (`Drc.cpp` : `layerSetFor` + `pcb.via_layers`) : une pastille sur 74 est du
cuivre sur **toutes** les couches cuivre du board, un via sur **toutes** celles que son span joint. Le
document reste une entité par objet physique — la projection est une affaire d'export, pas de modèle.

**Une erreur mesurée, et c'est elle qui a coûté la première itération.** `G03` était émis une fois puis
laissé au mode modal : **sur 176 disques pleins, 6 seulement ont été dessinés** par gerbv, les 170
autres tombaient en segment de longueur nulle (la couche n'avait gagné que 2,5 pt au lieu de 6,6).
**gerbv ne transporte pas le mode d'interpolation DANS un bloc `G36`.** Chaque contour de région énonce
donc son propre mode (`forceInterp` : `G01` pour un polygone, `G03` pour un disque), et un test unitaire
l'épingle — sans quoi la régression serait silencieuse et invisible à l'œil.

**Preuves (sorties brutes).** `scripts/pcb-export-pad-proof.sh` (gerbv seul juge, 400 dpi), sur
`S5M0PCBA1` importée de son `.PcbDoc` :

- **couche entière contre le `.GTL`/`.GBL` du kit** — le critère de la carte, resserré :
  top **dhash 22/1024**, encre **80,78 %** contre 80,70 % (**0,08 pt**) ; bottom **dhash 18/1024**,
  **80,33 %** contre 80,29 % (**0,04 pt**). Avant : 74,11 % (6,58 pt) et 73,86 % (6,43 pt).
- **structure, objet pour objet** : notre couche porte **un contour plein par pastille et par via** —
  **471 = 174 zones de pour + 297 flashes** de référence en top, **314 = 114 + 200** en bottom.
- **plus rien en largeur nulle** : 0 entité sautée, 0 avertissement `zero-width` sur les deux couches.
- **`PCBDRC` 0 violation** sur le document importé (width + clearance, 1110 objets, 259 066 paires) ;
- **le pour n'a pas bougé** : `scripts/pcb-export-pour-proof.sh` rend ses chiffres d'origine —
  3 + 171 blocs en top, 11 + 103 en bottom, pour seul dhash **6** et **7**/1024, |Δencre| **0,38** et
  **0,16** pt. Son filtre de région ne garde que le **préfixe** de blocs `G36` (le pour est écrit le
  premier) : les 297 contours de pads/vias ne sont plus comptés comme du pour.
- suite complète : **812 cas · 803 verts · 9 sautés · 21 426 assertions · 0 échec** (avant :
  810/801/9/21 398 ; les 2 cas neufs sont les tests du writer — pad/via pleins, et projection de couche).

**Ce qui n'est PAS livré, et qui est mesuré.** `PCB_Paste_Top` de la même carte importée porte **4**
entités `region` là où le `.GTS` de référence porte **184** flashes : les pastilles de pâte ne sont pas
synthétisées depuis `Pads6` — c'est le **lecteur**, pas le writer, et c'est une carte à part (voir
l'issue #19).

**Décision nommée.** La projection de couche vit dans le **writer**, pas dans le document : matérialiser
une pastille traversante sur chaque couche doublerait les objets mesurés par le DRC et le ratsnest, qui
savent déjà placer un pad de couche 74 et le span d'un via. Le CAM est une projection du modèle, il en
applique les règles au lieu de les recopier dans les données.

---

## 2026-11-30 — PCB-EXPORT-POUR : un pour importé sort en cuivre REMPLI, pas en trait ✅

**Mandat.** Carte `t_b67c106d`, issue de PCB-POURS-C (`t_608b1b55`, `9d05239`) et de l'issue
[Tcherditkothir/vikiCAD#18](https://github.com/Tcherditkothir/vikiCAD/issues/18). Le pour mesuré là-bas
disait que la couche de cuivre exportée depuis un `.PcbDoc` n'avait pas de plan de masse :
`control vs reference: dhash 636/1024, ink 5.99 % against 80.70 %`. La cause était nommée : le lecteur
écrit chaque îlot du fill en **polyligne fermée de largeur 0** (`pcb.role = region`) et chaque trou en
`region_hole`, et `GerberWriter::writeRegion` ne remplit qu'une `HatchEntity` — ces polylignes
partaient donc en **traits de largeur nulle**.

**Ce qui est livré.** `writePourRegions()` écrit les surfaces du pour en `G36/G37` **avant** le reste
de la couche : les îlots qui portent des trous (sombre), **tous** leurs trous (`%LPC`), puis les îlots
qui n'en portent aucun (sombre de nouveau). Un trou se rattache à l'îlot qui le **contient** (jamais
celui qui le précède dans l'ordre du fichier) ; un trou à l'intérieur d'aucun îlot est **nommé et
sauté**. Un îlot dégénéré (moins de 3 points) est nommé, pas escamoté.

**Deux idées fausses, tuées par la mesure — c'est elles qui fixent l'ordre.**
1. **Imbriquer les trous dans un seul `G36/G37`** (contours intérieurs, ce que la spec RS-274X
   autorise) : gerbv remplit alors le bloc **PLEIN** — 171 trous recouverts, la couche sortait à
   **100 % d'encre** (mesuré : 81,43 % contre 80,70 % de référence, dhash 238/1024). L'écart de
   0,73 pt cachait deux erreurs qui se compensaient.
2. **Tous les îlots puis tous les trous** : le `.GBL` perd **22 512 px** de doigts de cuivre
   (dhash 58/1024, |Δencre| 3,84 pt), parce qu'un `%LPC` efface **tout** ce qui est dessiné avant
   lui, y compris les petits îlots d'autres zones. L'ordre d'Altium — îlots porteurs de trous, trous,
   îlots sans trou — est le seul qui donne à chaque trou le cuivre qu'il découpe : dhash 7/1024.

**Preuves (sorties brutes).** `scripts/pcb-export-pour-proof.sh` (gerbv seul juge, 400 dpi), sur
`S5M0PCBA1` importée de son `.PcbDoc`, arbre propre au commit `b7c06b9` :
- **structure, objet pour objet** : l'export porte les mêmes blocs `G36` que le `.GTL`/`.GBL` de
  référence — **3 sombres + 171 clairs** en top, **11 + 103** en bottom ;
- **le pour seul** (les deux fichiers coupés à leurs blocs de région, même filtre des deux côtés) :
  top **dhash 6/1024**, encre 67,24 % contre 67,62 % (**0,38 pt**) ; bottom **dhash 7/1024**,
  66,58 % contre 66,74 % (**0,16 pt**) ;
- **couche entière** : top 74,11 % contre 80,70 % de référence = **91,8 %** de son cuivre ; bottom
  73,86 % contre 80,29 % = **92,0 %** (avant : 5,99 %) ;
- **`PCBDRC` 0 violation** sur le document importé (width + clearance) ;
- suite complète, arbre propre : **810 cas · 801 verts · 9 sautés · 21 398 assertions · 0 échec**
  (avant : 808/799/9/21 380) — les 2 cas neufs sont les tests du writer (pour rempli + trou orphelin) ;
- `scripts/pcb-pours-carve-proof.sh` reste vert (la découpe coûte 183 px, 0,02 % de l'encre).

**Ce qui n'est PAS livré, et qui est mesuré.** Il manque encore **6,58 pt** (top) et **6,43 pt**
(bottom) d'encre à ces couches, et ce n'est plus le pour : le document porte **115 `polyline` `role=pad`
et 113 `circle` `role=via`** que le writer trace aussi en largeur/rayon nul — une pastille sort en
contour, un via ne sort pas. C'est l'avertissement déjà présent dans chaque export
(`zero-width stroke(s) exported with a zero-size aperture`). Hors périmètre de cette carte : carte
fille **`t_3800f2bb`** (PCB-EXPORT-PAD), avec les chiffres ci-dessus et le seuil resserré à atteindre
(`dhash < 30/1024` et `|Δencre| ≤ 1 pt` sur la couche entière).

**Décision nommée.** Le pour est écrit **le premier** de la couche, avant les pistes et les pastilles :
ce n'est pas un choix esthétique, c'est la condition pour qu'un trou `%LPC` ne découpe **que** du pour.
L'écrire à sa place dans l'ordre de peinture du document (Regions6 est lu après les pistes) aurait
effacé le cuivre que le trou sert justement à dégager.


## 2026-11-30 — PCB-POURS-C : un pour n'est pas un mur — la traversée DÉCOUPE le fill, elle ne le recalcule pas ✅

**Mandat.** Carte `t_608b1b55`, suite de PCB-POURS-B (`t_a1f0727d`) et de l'issue
[Tcherditkothir/vikiCAD#17](https://github.com/Tcherditkothir/vikiCAD/issues/17). Depuis que le DRC
mesure les pours comme du cuivre, **on ne peut plus poser de cuivre dans le fill importé** : sur
`S5M0PCBA1`, un sentier neuf à travers `Z1` était refusé par son nom (`0.0000 mm to net GND
(track/fill), 0.1016 mm required`). Le routeur devenait inutilisable sur la seule vraie carte du
projet, hors des trous que le fichier laisse déjà.

**Les trois options de la carte, tranchées par la mesure — et la mesure a écarté la carte elle-même.**

- **A — re-remplir** : d'abord le contour de `Z1` était **refusé par le moteur de remplissage**
  (`the contour covers pad VREG_5V.01 of net V_batt — refused`) : `computeFill` refusait tout
  contour qui enferme du cuivre étranger, donc tout plan réel. Une fois cette découpe ouverte
  (ci-dessous), le re-remplissage est mesuré : **4 m 50 s** en release pour `Z1` (découpes
  séquentielles, une par arête d'obstacle), et le résultat **n'est pas le fill du fichier** —
  **3 îlots + 171 trous** au fichier contre **6 + 37** calculés. La raison est nommée : le fichier
  porte des **liaisons thermiques** (thermal reliefs) autour des pastilles du même net, que ce
  module ne modélise pas. A est donc **faux**, pas seulement lent.
- **B — marquer `stale`** : sans un re-remplissage que le CAM accepte, un pour `stale` rend le
  document **inexportable pour toujours**. B seul est un piège ; il n'a pas été retenu.
- **C — ne rien ouvrir** : c'est ce que la carte laissait comme sortie, mais l'intention de la
  chaîne (rendre le routeur utilisable sur la vraie carte) y perdait tout.

**Livré — la quatrième voie, que la mesure impose : SOUSTRAIRE.** Le pour garde exactement le cuivre
que le fichier énonce, **moins** la clearance autour du nouvel objet — c'est le cuivre qu'un
re-remplissage laisserait à cet endroit, et rien n'est inventé.

1. **`computeFill` découpe au lieu de refuser** — le contour qui couvre du cuivre étranger le
   **découpe** (avec la clearance de la paire) et **nomme ce qu'il a découpé**
   (`FillResult::carvedCopper` + une ligne de notes). C'était le « trou assumé » de PCB-A4 : un plan
   au-dessus d'une zone routée est désormais possible.
2. **`pcb::carvePoursAround(doc, rules, toolId)`** — tout pour d'un AUTRE net sur une couche
   partagée est coupé par l'objet neuf, gonflé de la clearance de la paire, son fill réécrit sur
   place (même zone, même nom, **un seul undo**) et la découpe nommée :
   `carved 0.6239 mm² out of pour Z1 (GND, TOP) by the 0.1016 mm the Clearance rule asks for:
   3 island(s), 171 hole(s) — 2 orphan(s) kept and named, not deleted`.
3. **Le routeur traverse.** `placeSegment` accepte un candidat dont **tous** les bloquants sont des
   pours ; le contrôle tourne **avant** la moindre écriture (`pcb::pourCanBeCarved`) ; après la
   découpe le garde-fou est **réarmé** sur la carte telle qu'elle est ; un candidat qui ne passe
   toujours pas est retiré **avec** sa découpe (`pcb::restoreCarves`), et un pour qui disparaîtrait
   entièrement est laissé tel quel — **un candidat refusé n'écrit toujours rien**.

**Trois défauts trouvés en chemin, chacun couvert par un test.**
(a) `faceFromRingAndHoles` passait à `MakeFace::Add` des fils de trou **tournant dans le même sens**
que le contour (`cleanRing` met tout anneau en sens direct) : les trous n'étaient alors **pas
soustraits du tout** (aire de face 4095,84 mm² pour un îlot de 3021,10 mm², et une découpe contre
cette face ne changeait **rien**) — mesuré sur `Z1`. Corrigé en inversant les trous.
(b) Les `region_hole` étaient rattachés au `region` **précédent** : les enregistrements arrivent
régions d'abord, trous ensuite, donc `Z1` se lisait **0 + 0 + 171** au lieu de trois îlots portant
chacun les leurs ; ils se rattachent maintenant à l'îlot qui les **contient** (même correction dans
`collectCopper`, où elle faussait la géométrie d'un pour utilisé comme obstacle).
(c) L'aire d'un îlot soustrayait ses trous **deux fois** (`shapeArea` d'une face déjà découpée les
exclut) : invisible tant qu'un fill n'avait pas de trou — 0,9168 mm² mesurés pour un îlot de
2,4606 mm².

**Preuves (sorties brutes).**
- Suite complète : **808 cas · 799 verts · 9 sautés · 21 380 assertions · 0 échec** (avant :
  806/797/9/21 326).
- Deux cas neufs : `route: a track crossing a pour carves it and the DRC stays clean` (32 assertions,
  canal de **0,65 mm** — capsule circonscrite, `r/cos(pi/24)`, jamais sous-couverte —, DRC 0,
  UNDO/REDO, et un pour de 0,5 mm qui serait **avalé entier** : refus nommé, **rien d'écrit**) ;
  `route on S5M0PCBA1: a new track crosses the imported GND pour, carve, DRC 0, one undo`
  (17 assertions : `PCBDRC` **0 violation**, closest **0,1016 mm** inchangé, 288 pours toujours
  mesurés, un undo qui restaure le digest **et** le fill).
- `scripts/pcb-pours-carve-proof.sh` (gerbv seul juge, 400 dpi) : la carte routée diffère de la
  carte intacte de **203 px**, **0,24 %** de l'encre de la couche, dans une fenêtre de
  **3,37 × 0,51 mm** autour du segment de 3 mm.
- **Trouvé par ce même script, hors périmètre et carte ouverte séparément** : le chemin
  `.PcbDoc` → gerber écrit le contour fermé d'un pour comme un **trait de largeur nulle** au lieu
  d'un `G36/G37` rempli — la couche exportée porte **5,99 %** d'encre contre **80,70 %** à la
  référence : **le plan de masse manque à l'export**. Pré-existant (le kit gerber, lui, passe par
  `HatchEntity` et reste vert dans `gerber-export-diff`).
- `computeFill` sur `Z1` (contour réel) : **4 m 50 s** en release (5 m 52 s en debug) — la découpe
  séquentielle est le coût ; à regrouper par outils disjoints, carte ouverte séparément.

**Décisions nommées.** (1) On **ne re-remplit pas** un pour importé : le moteur ne sait pas encore
reproduire les liaisons thermiques du fichier, et le mesureur le dit. (2) La découpe est **locale et
exacte** : elle ne touche que ce que le nouveau cuivre coûte. (3) Un pour **sans contour** dans le
document reste intouchable : refus nommé, jamais une découpe devinée. (4) Le refus nommé de
`PUSHSHOVE` sur un pour reste (on ne pousse pas un fill), mais il n'est plus atteint par une route
droite : la traversée passe par la découpe.


## 2026-11-30 — PCB-POURS-B : un pour EST du cuivre, et le DRC le mesure — ce qui a corrigé le moteur de remplissage ✅

**Mandat.** Carte `t_a1f0727d`, LOT B de PCB-POURS (`t_954b462f`), chaînée derrière `t_28e81001` (LOT A :
le contour lu depuis `Polygons6`). `PCBDRC` sur `S5M0PCBA1.PcbDoc` disait `293 pour object(s) skipped:
regions are read as outlines and cannot be measured` : le remplissage que le fichier déclare n'était pas
du cuivre pour la garde de **toutes** les cartes de routage. C'est ce compteur-là que la carte change.

**Mesuré AVANT, avec le binaire release d'`origin/main` (`fe69255…`, 14:15)** — les chiffres de la carte
(`709 → 997 objets`, `131 075 → 222 941 paires`) viennent d'un binaire plus ancien qu'elle ; sur celui-ci :

```
PCBDRC FILE S5M0PCBA1.PcbDoc
  clearance  822 object(s), 159904 pair(s) of different nets, 0 violation(s)
  closest    0.1016 mm (+5V_reg / NetL_AVG_2, track/via, layer 32)
  note: 293 pour object(s) skipped: regions are read as outlines and cannot be measured
```

Les 822 viennent de PCB-M8v (113 barils mesurés sur les deux couches qu'ils joignent) ; les 293 pours, dont
**288 portent un net** (174 sur TOP, 114 sur BOTTOM) et 5 sont des dessins sans net sur les couches 35/69.

**Livré.**

1. **`collectObjects` ne saute plus les pours** (`core/pcb/Drc.cpp`). Un `region` / `region_hole` est
   collecté comme les autres objets de cuivre (`Obj::build` fermait déjà la polyligne fermée : rien à
   ajouter, le test le prouve), étiqueté `pour Z1` / `pour Z1 hole` quand la zone a un nom, et mesuré sur
   **sa frontière** — c'est l'endroit exact où le cuivre s'arrête. Corollaire dans `typeOfRole` : un pour
   est un **Fill** dans le vocabulaire de la matrice, il tombait sur `Pad` — ce qui faussait aussi la paire
   que `computeFill` interroge pour calculer son propre retrait (`region/pad` au lieu de `fill/pad`).
2. **Deux compteurs mesurés, pas un warning éteint.** `DrcReport::poursMeasured` et `pourPairs` (une carte
   avec des pours et zéro sur le second est un chemin mort, pas une carte propre) ; `poursSkipped` garde
   son sens et ne compte plus que ce qui ne peut pas être mesuré (sans net, ou hors couches de cuivre).
   La phrase « cannot be measured » disparaît et est remplacée par `pours 288 object(s) measured as
   copper, 99162 pair(s) with a pour; 5 object(s) not measured` **et** par la limite nommée : un objet
   entièrement *dans* un pour d'un autre net est un court-circuit qu'une distance de frontière ne sait pas
   dire (en-tête de `Drc.h`, plus le note du rapport).
3. **Défaut voisin corrigé, avec un test qui échoue avant.** `objOnLayer` reconstruisait l'outline d'un
   pad depuis sa table par couche avec `padGeometry`, qui **ne répète pas** le premier point, et
   `Obj::build` ne crée que les segments i→i+1 : le côté du dernier sommet vers le premier n'était **jamais
   mesuré**. Un cuivre pouvait s'y asseoir et la couche se lire propre. Fermé ; le cas
   « a pad's per-layer copper has FOUR sides, not three » rapporte 0 violation avant, 1 après.

**Le vrai risque de la carte — tranché par la mesure, pas au feeling.** La carte de référence est posée
exactement sur sa règle (0,1015978 mm pour 0,1016) et demandait : (a) garder `d < gap − kEps`, ou (b)
donner au pour sa propre tolérance numérique. La mesure dit **ni l'un ni l'autre** : un remplissage
recalculé par `computeFill` n'atterrissait pas « dans la tolérance », il laissait du cuivre **à 0,0500 mm**
d'un cuivre étranger là où la règle en exige 0,1016 — et fragmentait le fill en 2 à 4 îlots. Cause :
`cut()` passait à OCCT un **compound de faces qui se recouvrent** (la face de l'obstacle + une capsule par
arête, toutes gonflées de la clearance) ; quand un outil traverse la frontière du contour près d'un coin,
le booléen laisse des résidus. Corrigé en soustrayant **un outil à la fois** (`core/pcb/Polygon.cpp`). Les
quatre contours qui produisaient des résidus donnent maintenant 0 violation et un seul îlot correctement
rentré (35,6670 mm² sur 36, 0,6992 sur 0,7695, 35,9838 sur 36, 24,8318 sur 25). **Donc : la comparaison
reste `d < gap − kEps`, aucune tolérance spécifique aux pours, et un fill correct passe son propre DRC**
— c'est le cas « a fill computed here lands exactly on the rule » (minClearance = 0,2000 mm pour une
règle de 0,2, 0 violation).

**Deuxième défaut trouvé en chemin : la garde de routage était plus stricte que le DRC.** `Route.cpp` et
`ActiveRoute.cpp` portaient `kDrcEps = 1e-6` avec le commentaire « the DRC's own tolerance (pcb/Drc.cpp) »,
alors que le DRC compare à `2,54e-5` (une unité de fichier). Sur une carte posée sur sa règle, un
sentier qui retrace un cuivre existant mesure `−2,2e-6` de marge : le DRC l'accepte, le probe le refusait.
Les trois garde-fous (route, active route, gloss) prennent désormais `kDrcToleranceMm`, exporté par `Drc.h`.

**Conséquence assumée, et c'est un renforcement : sur cette carte, on ne route plus DANS le fill.** Le
remplissage importé est celui du fichier (POURS-A : non recalculé, non éditable), donc un nouveau cuivre
posé dedans est du cuivre dans du cuivre : le probe le refuse **par son nom** (« 0.0000 mm to net GND
(track/fill) », ou pour un shove « is a COPPER POUR, not a track to push ») et `PCBDRC` le nomme. Les
cartes de routage déjà `done` gardent leur preuve, mais **leur « DRC 0 avant → 0 après » portait sur
131 075 paires ; la garde en couvre 259 066** — et comme un sentier neuf dans un fill statique est
maintenant refusé, les cas de MÉCANISME (routage, gloss, net index, CROSS, push-and-shove, ACTIVEROUTE)
sortent les pours de leur fixture d'abord (`tests/PcbPourFixture.h`, un appel commenté par site), le cas
du ratsnest les garde (c'est le fill qui fait des 32 nets un seul îlot) et repose le net **le long du
chemin que le fichier déclare**. Rouvrir le routage dans un pour importé demande un re-remplissage, qui
n'existe pas : carte de suite `t_608b1b55`.

**Preuve brute (binaire release reconstruit, `build/release/cli/vikicad-cli` sha256 `5613d725…`).**

```
S5M0PCBA1 : clearance 1110 object(s), 259066 pair(s), 0 violation(s) · closest 0.1016 mm
            pours 288 measured, 99162 pair(s) with a pour, 5 not measured
            note: 288 pour object(s) measured as copper on their BOUNDARY … INSIDE a pour … not seen
            note: 5 pour object(s) NOT measured: they carry no net, or they sit on no copper layer
S5M0PCBB1 : clearance 1350 object(s), 317155 pair(s), 0 violation(s) · closest 0.1016 mm
            pours 244 measured, 74896 pair(s) with a pour, 26 not measured
```

Suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **806 cas · 802 verts · 4 sautés · 21 606
assertions · 0 échec** (baseline de la carte : 768 · 764 · 4 · 19 405 ; les 38 cas de plus sont ceux
fusionnés depuis, les 4 miens sont les cas `[pour]`). `gui-smoke.sh` : **547/547 ALL GREEN, rc=0**.

**Ce qui reste ouvert, nommé.** (1) `t_608b1b55` : re-remplir un pour importé (ou donner au routage un
moyen d'éditer le fill qu'il traverse) — c'est ce qui rouvre le routage sur une carte pourvue. (2) La
limite du DRC reste celle d'une distance de frontière : un objet entièrement dans un pour d'un autre net
est un court-circuit non vu (nommé dans l'en-tête, dans le rapport et dans le DEVLOG). (3) `cut()` reste
un booléen OCCT : un fill dont un obstacle **traverse** la frontière est maintenant correct, mais un cas
pathologique (outil tangent à un sommet) n'a pas été cherché.

---

## 2026-11-30 — PCB-POURS-A : le contour d'un pour importé est lu, nommé — et son fill reste celui du fichier ✅

**Mandat.** Carte `t_28e81001`, LOT A de PCB-POURS (`t_954b462f`), ouvert après la fusion de PCB-WDOC2
(`037c821`) qui avait nommé la limite : « écrire `Polygons6` demanderait de porter le contour dans le
document ». C'est ce portage, et rien de plus.

**Mesuré AVANT de coder, avec le binaire d'`origin/main` (`9f07c9d`) sur une copie de `S5M0PCBA1.PcbDoc`** —
pas une supposition, la sortie brute :

```
PCBPOLY: 0 zone(s) this editor owns, 293 imported pour(s)
PCBPOLY REBUILD: 0 zone(s) — 0 rewritten, 0 exact, 0 refused, 293 imported pour(s) kept
  293 imported pour(s) keep the fill their file states (Regions6): their outline lives in Polygons6,
  which this document does not carry, so replaying the fill would be a guess — REBUILD does not touch them
```

Le record, lui, **porte le contour** : `Polygons6/Data` = 2 records (2 173 + 2 179 octets), `VX0…VX12` /
`VY0…VY12` en **mil** (suffixe écrit par Altium), `KINDn = 0` partout (segment droit), le **13ᵉ sommet
referme le 12ᵉ**, `NET=30` (GND) et `LAYER=TOP` / `BOTTOM` sur les deux. `Reader::polygons()` ne lisait que
`NAME`, `NET`, `LAYER`. Les 293 entités de `Regions6` se répartissent en **288** qui désignent un polygone
par `SUBPOLYINDEX` (174 pour le TOP : 3 îlots + 171 trous ; 114 pour le BOTTOM : 11 + 103) et **5** dessins
sans net sur les couches mécaniques 35/69, qui n'ont aucun polygone.

**Livré.**

1. **La lecture** (`core/io/PcbDocIo.cpp`) : `VXn`/`VYn` parsés par `lengthMm()`, **l'unité existante du
   lecteur** (elle gère le suffixe `mil` ; aucune seconde règle d'unité n'a été inventée), dans un `Ring`
   qui **jette le sommet de fermeture** (tolérance 1 nm — un `Ring` ne répète pas son premier point,
   `Polygon.h:51`). Un record dont un `KINDn` est un arc est **refusé par son nom** dans les avertissements
   (`un Ring est une suite de points, pas une courbe`) : pas de corde tracée à travers l'arc, pas de
   contour attaché, fill du fichier conservé. Stats neuves : `polygonContours`, `polygonArcs`,
   `polygonsFiled`.
2. **Le nom et l'appartenance** : chaque entité d'un pour reçoit `pcb.zone = Z1` / `Z2` (nom par record,
   dans l'ordre du fichier) et `pcb.zone.imported = true` ; le **premier** `region` reçoit en plus
   `pcb.zone.contour`, exactement le tag que `createZone` écrit déjà. Un pour a donc **un** contour quel
   que soit son nombre d'îlots.
3. **Le fill n'est PAS rejoué** : `pcb.zone.imported` sépare « nommé » de « possédé ». `rebuildZones`
   compte ces zones à part (`importedNamed`) et ne les touche pas. **Éditer leur contour est refusé par
   nom** (`MOVE`/`INSERT`/`REMOVE`) : le sommet bougerait et le fill non — et le recalculer déplacerait du
   cuivre que la référence CAM tient déjà pour juste (0,1015978 mm mesuré contre une règle à 0,1016).
   C'est la clause « si l'édition est impossible à garantir sans déplacer le fill, la refuser par nom ».
4. **`PCBPOLY LIST` distingue les deux** et le mensonge est corrigé aux **trois** endroits qui le portaient
   (`rebuildZones`, le verbe `PCBPOLY`, la note `Polygons6` de `PcbDocWriter`) — plus un quatrième trouvé
   en route : le commentaire de `netGeometryDigest` disait « tags left out » alors que le digest hache le
   JSON de l'entité, tags compris (mesuré : le digest GND bouge de `6feed222…` à `08ca47ef…` par le seul
   ajout des tags).

**Preuve — sur une copie de `S5M0PCBA1.PcbDoc`, binaire `build/debug`.**

| Geste | Résultat mesuré |
|---|---|
| `PCBPOLY LIST` | `Z1 · net GND · TOP (layer 1) · 12 contour vertex/vertices · 3 filled object(s) + 171 hole(s) · imported pour: outline read from Polygons6…` ; idem `Z2` en BOTTOM (11 + 103) ; `5 imported pour(s) (Regions6) carry no outline` ; `PCBPOLY: 2 zone(s) carry a contour (2 imported from the file, 0 this editor owns), 5 imported pour(s) without one` |
| `PCBPOLY SHOW Z1` | 12 sommets, valeurs rondes en mm : `175,36 173,36 173,30 157,30 157,10 103,10 103,30 87,30 87,36 85,36 85,60 175,60` (le 13ᵉ du fichier est bien absent) |
| `PCBPOLY REBUILD` | `0 zone(s) — 0 rewritten … 2 named imported pour zone(s) kept, 5 unnamed imported pour(s) kept` ; `net GND digest 08ca47ef0e7e623d → 08ca47ef0e7e623d (unchanged)` et les 32 nets `(unchanged)` |
| `PCBPOLY MOVE Z1 0 10,10` | refus nommé : « zone Z1 is a pour imported from the file … this pour is named and measured, not edited » |
| `EXPORTPCBDOC` avant / après `REBUILD` | `sha256 27f471923f31b2…` **identique** aux deux, `107 (107 carry the source's bytes unchanged)` — le fill importé n'a pas bougé d'un octet |
| `.vkd` puis `EXPORTPCBDOC FROM` | tags relus (`Z1`/`Z2` de nouveau listés), `sha256 27f4719…` **identique** : le disque natif ne perd ni le nom ni le contour |
| `scripts/gerber-ref-diff.sh` | **32/32 vertes**, rc=0, pire dhash 161 (`PCBB1.TXT`, valeur déjà consignée le 2026-11-29) — le contour n'est pas du cuivre |
| suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` | **802 cas · 798 verts · 4 sautés · 21 531 assertions · 0 échec** (sans `DISPLAY` : 802 · 793 · 9 · 21 251, les 5 sautés de plus sont `test_offscreen_render`) |

Tests : `tests/test_pcbdoc.cpp` — `a poured zone's outline is read from Polygons6 and named` (2 records,
**12** sommets et non 13, aucun autre sommet égal au premier, couches 1/32, net GND, `zoneContour()` non
vide, 90 × 50 mm, aire signée −3756 mm², 174/114 entités, un seul contour par zone, 5 pours sans contour)
et `a poured zone outlined with an arc is refused by name` (fixture CFB construite ici). Le cas existant
de `test_pcb_polygon.cpp` a été **mis au nouveau contrat sans être affaibli** (il exige maintenant
`importedNamed == 2`, l'absence de l'ancienne phrase, et les trois refus d'édition avec leur raison) ; le
digest épinglé de `test_pcb_padstack.cpp` a bougé **une fois**, documenté comme « tags seulement »
(entités 1519 → 1519, compteurs DRC identiques, export octet pour octet).

**Reste ouvert, nommé.** `Polygons6` n'est toujours pas *écrit* : le document porte désormais le contour et
le nom, mais pas les réglages du pourage (`GRIDSIZE`, `TRACKWIDTH`, `HATCHSTYLE`, `POURINDEX`,
`AREATHRESHOLD`…), donc le record reste porté à l'octet près et la note du writer dit pourquoi. La mesure
DRC des pours reste le LOT B (`core/pcb/Drc.cpp` n'a pas été touché).

---

## 2026-11-30 — Issue #16 : la taille du via d'une voie est nommable, et bornée par la règle de la carte ✅

**Mandat.** L'issue #16 referme la décision laissée ouverte par PCB-M8v (`t_77a39afb`) : la carte porte
**113 vias en trois tailles** (0,4064 ×49, 0,5000 ×36, 0,6000 ×28) et sa propre règle `RoutingVias` n'en
donne **qu'une** (WIDTH 27.5591mil = 0,7000 mm) — donc **113/113** des fûts du fichier diffèrent de la règle,
et un geste dimensionné par la règle seule peut **redessiner** la carte mais pas la **reproduire**. Le moteur
était prêt (`ActiveRouteOptions::viaDiameter` existait) ; seule la grammaire manquait.

**Mesuré avant la carte**, sur `S5M0PCBA1` importée (`vikicad-cli open … --save-as`, puis les entités et
`meta.pcb_design`) :

- les trois tailles ci-dessus, **113 fûts** au total, comptés sur le rayon de chaque cercle ;
- la règle `RoutingVias` dit aussi ses **bornes** : `MINWIDTH` 11.811mil = **0,3000 mm**, `MAXWIDTH`
  275.5906mil = **7,0000 mm**, `HOLEWIDTH` 11.811mil = 0,3000 mm ; `HoleSize` donne `MINLIMIT` 0,3000 mm ;
- **aucun** des 113 fûts importés n'expose de perçage : le modèle ne porte pas de trou sur un via. C'est ce
  qui fixe la portée honnête de la carte — le **diamètre** peut être un nombre d'instance, le **perçage** non.

**Livré — l'option 2, en ajout, jamais en remplacement.** `CHANGE <net|*> <couche> [VIA <mm>] AT <point>` :
`VIA` est **optionnel**, donc un appelant qui ne nomme rien obtient exactement le geste de M8v (les états 1–5
de la preuve sortent inchangés, octet pour octet) ; un appelant qui nomme une taille obtient un fût
d'instance. C'est la seule façon d'écrire « on reproduit la carte » pour ses 113 fûts, et cela ne retire
aucune fonction : la règle reste le **défaut**. Si Lex préfère l'option 1 stricte, il suffit de retirer le mot
`VIA` de la grammaire — le moteur et la mesure ne bougent pas.

1. **La grammaire.** `LaneStack::viaDiameter` (0 = la règle), lu seulement quand `VIA` est le mot suivant la
   couche, ce qui laisse `CHANGE NetX 32 AT 2` se lire comme avant. Un mot là où un diamètre est attendu est
   nommé (`'abc' is not a via diameter (a positive number of mm)`), une clause coupée demande la grammaire
   entière (`give CHANGE <net|*> <layer> [VIA <mm>] AT <guide point>`).
2. **L'échelle des tailles, du plus large au plus étroit** : le fût de la voie (`CHANGE … VIA`), puis celui
   du paquet (`ActiveRouteOptions::viaDiameter`), puis la règle. La taille d'instance est vérifiée contre les
   **bornes de la carte**, pas contre une constante : `HOLEWIDTH` (un fût doit entourer son perçage) puis
   `MINWIDTH`/`MAXWIDTH`. Un refus est nommé avec la règle, le paramètre et sa valeur, et **rien n'est écrit**
   (digest immobile, journal immobile). `ViaStyle` porte désormais `minWidth`/`maxWidth`, lus dans la règle.
3. **Le rapport dit d'où vient la taille** : `via 0.5000 mm (drill 0.3000 mm) from RoutingVias at guide
   point 2 · layer 1→32 · via size asked for, checked against the rule`. La phrase d'un fût réglé par la
   règle n'a pas changé d'un caractère — la preuve de M8v l'épingle.
4. **Un refus nomme sa voie.** `lane.info.lane` est fixé juste après le tri des voies, plus dans la boucle de
   plan : un refus levé avant elle imprimait `lane -1` (constaté sur le nouveau refus de taille).
5. **Trois cas de tests** (51 assertions) : la taille demandée sort à 0,4064 exactement (rayon 0,2032, perçage
   de la règle, provenance `CHANGE VIA`), le pas qui la suit (**0,5032 mm** contre 0,6500 pour un fût de
   0,7000), les deux refus de bornes + le contrôle qui prouve que 0,40 mm **passe**, et la grammaire.

**Preuve, `scripts/pcb-activeroute-proof.sh` étendu à six états — 81 vérifications (51 avant), rc=0 :**

- état 6, les trois tailles de la carte : chacune posée et mesurée avant écriture, trois nets `connected`,
  DRC 0 → 0, `journal 4 → 5`, et le pas suit le fût — **0,4048 / 0,4516 / 0,5016 mm** (moitié du fût +
  0,1016 de règle + 0,10 de piste) ;
- **relu** : `EXPORTPCBDOC` puis réouverture, l'histogramme du fichier passe de (49, 36, 28) à
  **(49, 37, 28)** — le fût demandé est celui qui relit, et rien d'autre ne bouge ;
- refus nommés, rien d'écrit : `VIA 0.2000` → « does not exceed the RoutingVias rule's HOLEWIDTH
  (0.3000 mm), so the barrel would have no wall » ; `VIA 8.0` → « above the RoutingVias rule's MAXWIDTH
  (7.0000 mm) » ; `document 491536dd… → 491536dd…`, `journal 4 → 4` dans les deux cas.

**Un piège mesuré.** Faire plonger **les trois** voies du paquet en une passe ne tient pas sur cette carte :
à 0,6000 le fût de `NetD10_4` touche le cuivre de `NetD10_3` sur la couche 32 (`0.0000 mm` contre `0.1016`
exigés) et le paquet entier est annulé. C'est pourquoi la preuve fait plonger **une** voie par exécution,
trois fois, une taille chaque fois : c'est la reproduction qui est prouvée, pas un paquet de trois fûts qui
n'existe pas sur la carte.

**Limite nommée, pas cachée.** Le perçage reste celui de la règle (0,3000 mm) quelle que soit la taille
demandée : le document ne porte aucun trou sur un via, donc reproduire le **diamètre** d'une carte est exact,
son **perçage** non — il faudrait d'abord que le modèle (et `EXPORTPCBDOC`) porte le trou du fût.

Suite complète sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` : **800 cas · 763 verts · 37 sautés ·
14 114 assertions · 0 échec** (797 cas avant, les 3 neufs sont les miens ; les 37 sautés sont ceux de cet
environnement, sans GL ni gerbv). `scripts/gui-smoke.sh` sous la même invocation : **ALL GREEN (406
vérifications)**, quatre phases PCB sautées faute de `~/computer/pcbdoc-ref` sur cette machine.

---

## 2026-11-30 — PCB-M8g : `ACTIVEROUTE` se trace à la souris (3ᵉ et dernier maillon) ✅

**Mandat.** Troisième maillon de la chaîne `t_463b3213` (parent `t_77a39afb`, enfant de `t_fb746c52`) : le
moteur de paquet savait router un net multi-îlots et changer de couche par voie, mais **aucune interface**
ne l'atteignait. Mesuré avant la carte sur la release `31c5708f…c27895` : `grep -rn "ACTIVEROUTE\|ActiveRoute"
gui/` → **0** occurrence ; une seule ligne de routage dans la keymap (`pcb.route.start` → `PCBROUTE`,
`Keymap.cpp:235`) ; la commande en `InputKind::Text`, donc une ligne entière et jamais des points ; le canevas
ne nourrissait que `PCBROUTE` par **trois** comparaisons de chaîne (`CanvasWidget.cpp:1778` touches, `:1803`
mots-clés, `:1900` menu contextuel). Autrement dit : le seul moyen de router un paquet était de le **taper**.

**Livré.** Cinq pièces :

1. **La commande prend des points.** `ACTIVEROUTE` garde sa première étape `Text` (les options) et bascule en
   `InputKind::Point` quand le guide n'est pas sur la ligne : un clic = un sommet, `Entrée` valide (et c'est
   là que les options en vigueur s'appliquent), `Échap` abandonne, `BACK` retire le dernier sommet, et
   `OPTIONS [LAYER|MODE|GAP|CHANGE|NOGLOSS]` change les options **sans quitter le geste**. Un refus d'option
   ne jette plus le guide déjà tracé (on dit ce qui est faux, on rend la main au point suivant).
2. **Les nets du paquet viennent de la sélection** : `SELECT` / `QUERY SELECT` puis le geste. Le canevas n'a
   pas de pastille à adopter pour un paquet — il n'y a pas de point de départ unique, le guide **est** le
   geste — donc la sélection est la seule source honnête ; un `NET <nom>` tapé l'emporte, la ligne reste le
   chemin scriptable.
3. **Le prédicat à la place des trois chaînes.** `Command::isRoutingGesture()` (défaut `false`), surchargé par
   `PCBROUTE` et `ACTIVEROUTE`. Les trois sites du canevas posent cette question. Le prédicat n'est **pas**
   « ce geste prend des points » : `LINE`, `PLINE`, `RECT` en prennent aussi et se feraient manger `BACK`,
   `NEXTLAYER`, `GLOSS` — un mensonge sur ce qu'ils font.
4. **Une ligne de keymap avec un chord** : `pcb.route.activate` → `ACTIVEROUTE`, **Ctrl+Shift+A**, groupe
   `Route`. Le menu Route étant construit **depuis** la table (`MainWindow.cpp:454-485`), l'entrée y apparaît
   avec son raccourci sans une ligne de plus ; elle est donc découvrable sans connaître le mot. Altium
   n'imprime aucune combinaison pour ActiveRoute sur les deux pages que la table cite : `altiumChord` porte
   « — (none printed) » et la note dit que la combinaison est la nôtre (aucun conflit avec une lettre nue —
   le piège documenté : `L` est l'alias `LINE`).
5. **L'aperçu se peint dans `paintEvent`**, par `Command::previewAt` : la rivière tracée (trait fin pointillé),
   le segment en cours, et un petit carré à chaque sommet reçu. Rien dans un widget voisin.

**Deux pièges mesurés, et ce qu'ils ont changé.**

- **Une tranche de journal cache exactement les lignes à prouver.** `query ui` ne rendait que les **12**
  dernières lignes de la barre de commandes ; un rapport de paquet en fait **~17**, donc la preuve voyait le
  cuivre et **pas** les lignes « `3 requested · 3 routed` », « `2 guide point(s) collected from the mouse` ».
  La fenêtre en rend **48** désormais (surface de harnais, commentée comme telle) : deux vérifications qui
  échouaient sur un produit sain sont devenues vertes sans qu'une ligne de produit change de comportement.
- **La souris ne tombe pas où `w2s` l'annonce.** Sur `S5M0PCBA1`, les clics commandés à `139,0` atterrissent à
  `138,12` en x (31 px d'écart) alors que l'ordonnée tombe juste ; le harnais ne suppose donc rien et lit les
  coordonnées **dans le journal** (`guide point 2 at (138.1247, 52.4959)`). Le cuivre sort malgré tout à
  **12,2026 mm**, le chiffre exact du headless — le couloir est vertical et le décalage latéral ne change pas
  la longueur des voies.

**Preuve.** Debug et release, mêmes chiffres sauf mention :

- build rc=0 ; suite **797 cas · 793 verts · 4 sautés · 19 891 assertions · 0 échec** sous Xvfb (avant :
  792/788/4/19 843 — les 5 nouveaux cas sont ceux du geste et du prédicat) ; release identique.
- `scripts/pcb-activeroute-proof.sh` — la grammaire textuelle **n'a pas bougé** : **51 vérifications, 0 FAIL,
  rc=0** sur debug **et** sur release, 5 états, mêmes chiffres (12,2026 mm, via 113 → 114, DRC 0 → 0).
- `scripts/pcb-m8g-guide-gui.sh` (nouveau) — **44 vérifications, TOUT VERT** sur debug **et** release :
  - souris **réelle** sous Xvfb (unité systemd et socket privés), `QUERY SELECT InNet(…) Or …` → 6 entités,
  - le geste démarre par la barre de commandes (le chemin public que le menu emprunte) et le journal dit
    `3 net(s) from the selection — NetD10_1, NetD10_4, NetD10_2`,
  - **l'aperçu est peint** : entre la capture pendant le geste et la même scène après `Échap` à souris
    immobile, **3 822 pixels** changent au seuil de 12 niveaux (un dhash 8×8 vaut 0 sur ce fantôme) ; le
    digest et le journal n'ont pas bougé,
  - après validation, **6 969 pixels** changent entre le geste et le cuivre posé ; les trois nets sont
    `edges=0`, DRC 0, `journal 4 → 5`, un seul `UNDO` rend le digest `491536dd62e5d772…`,
  - `KEYS pcb.route.activate` → `implemented`, `Ctrl+Shift+A`, `ACTIVEROUTE` ; `KEYS` → 0 issue ; le menu Route
    porte l'entrée **active** avec son raccourci.

**Décision prise sans Lex, et pourquoi elle n'en est pas une qui l'engage.** Le chord (`Ctrl+Shift+A`) est un
choix d'implémentation : la carte exigeait un chord **libre** et **sans conflit avec une lettre nue**, pas un
chord d'Altium — et la table refuse les doublons par un test unitaire, qui passe. Le prédicat `isRoutingGesture`
plutôt que « prend des points » va dans le même sens : c'est la question que le canevas pose réellement, et
la carte demandait d'arrêter de recopier une comparaison de chaîne.

**Poussé.** Branche `bigb/pcb-activeroute-guide`, commits `a9ba384` (le geste, le prédicat, la keymap, le
harnais) et `2723175` (doc, DEVLOG, CHANGELOG), fusionnés `--no-ff` sur `main` ; suite rejouée sur la base
fusionnée (797 cas / 793 verts / 4 sautés / 19 891 assertions / 0 échec).

**Hors périmètre, constaté.** `scripts/check-menu-coverage.sh` est **déjà rouge** sur `main` et l'était avant
cette carte : il cherche des noms de commandes en dur dans `ToolPanels.cpp`/`MainWindow.cpp` et n'y trouve ni
`PCBROUTE`, ni `SELECT`, ni 70 autres — le menu Route est construit depuis la keymap et les panneaux depuis un
registre, ce que l'audit ne lit pas. Non corrigé ici (aucun rapport avec la carte), à ouvrir séparément.

---


## 2026-11-30 — PCB-M8v : `ACTIVEROUTE` change de couche par voie, et le DRC voit un via sur ses deux couches ✅

**Mandat.** Deuxième maillon mesuré de `ACTIVEROUTE` (parent `t_fb746c52`, enfant `t_10639aa2`) : le geste
posait tout le paquet sur **une** couche (`ActiveRoute.h:92`, `int layer = 1`) et n'avait aucun via dans ses
options. Sur `S5M0PCBA1`, **22 nets sur 32** portent du cuivre sur les deux couches (227 pistes dessus, 173
dessous) : un paquet mono-couche ne peut pas exprimer la carte. Et un via du fichier (113, en trois tailles)
n'était mesuré **que sur la couche 1**, donc une piste du dessous pouvait longer un fût et lire « clean ».

**Livré.** Quatre pièces, chacune mesurée :

1. **La pile par voie.** `ActiveRouteOptions::stacks` (`LaneStack` : net, connexion, couche cible, sommet du
   guide), et la grammaire `ACTIVEROUTE … CHANGE <net|*> <couche> AT <point>`, point compté **à partir de 1**
   comme le rapport l'imprime. Pile vide = le geste historique, au bit près : tous les états 1–4 de la preuve
   B6/M8c sortent inchangés.
2. **Le changement lui-même.** À ce sommet, la voie coupe sa polyligne en deux : cuivre d'avant sur `LAYER`,
   d'après sur la couche visée, **un** via traversant au nœud. Le diamètre vient de la règle `RoutingVias`
   (`resolveRouteStyle` → `ViaStyle`), jamais d'une constante ; le fût est mesuré **avant** écriture sur les
   deux couches jointes, par la **même** fonction que celle qui écrit (`probeVia`), et posé dans la **même**
   `TransactionScope` : un `UNDO` défait pistes **et** vias.
3. **La mesure traverse le changement.** `pcb/Drc` mesure un via sur **chaque** couche cuivre qu'il joint
   (`pcb.via_layers`) : `rep.viaLayers` le compte et le rapport imprime `via barrel 113 via(s) measured on
   every copper layer they join`. Conséquence mesurée sur la carte de référence : objets de clearance
   **709 → 822** (+113), paires **131 075 → 159 904** (+28 829), **0 violation** conservée, et la paire la
   plus proche passe de la couche 1 à la **couche 32** (`0,1016 mm`, `+5V_reg / NetL_AVG_2`).
4. **Le pas au droit d'un changement est celui du fût.** 0,7 contre 0,2 mm, 3,5× : le pas d'une paire de voies
   est le plus grand que le couloir exige, piste/piste **et** fût/fût ou fût/piste sur chaque couche que les
   deux voies partagent au point de changement, clearance demandée à `requiredClearance` (matrice M5b
   comprise). Mesuré sur `S5M0PCBA1` : `0,5516 mm` = 0,35 (rayon du fût) + 0,1016 (règle) + 0,10 (piste).

**Deux pièges mesurés, et ce qu'ils ont changé.**

- **Une capsule d'un micron n'est pas un disque.** Le probe d'un via était `probeSegment` sur une capsule de
  1 µm de long : exact le long d'un cuivre parallèle, mais faux de **0,5 µm aux extrémités**. Or le pas de ce
  module place le fût **exactement** à la clearance de règle : mesuré sur le banc jouet, `0,1995 mm` contre
  `0,2000` exigés → le via était refusé pour un demi-micron. Livré : `probeDisk` (un point, un rayon), et la
  boucle de mesure factorisée en `probeShapes` pour que capsule et disque ne puissent pas diverger.
- **Un via écrit sans être relu n'est pas un via.** `EXPORTPCBDOC` puis réouverture : 114 vias, celui de
  `NetD10_2` avec **ses deux couches** (`1-32`), lien toujours `edges=0`, DRC 0 avec les 114 fûts mesurés sur
  les deux couches. Un via qui ne relit pas serait un trou que la session suivante ne voit pas.
- **Le gloss et un fût sont incompatibles.** `pcb/Gloss` fusionne des joints et remplace un coin par sa
  corde ; il ignore qu'un fût est cloué à un nœud. Une voie qui plonge n'est donc **pas** glossée — compté
  (`gloss skip 1 lane(s) changing layer`), jamais silencieux.

**Décision ouverte, documentée et non tranchée.** La taille du via reste **celle de la règle** ; le fichier de
la carte en porte trois (0,4064 ×49, 0,5000 ×36, 0,6000 ×28) et **113/113** diffèrent donc de la règle
(0,7000). Reproduire un board existant demanderait un `VIA <mm>` d'instance dans la grammaire : le moteur
prend déjà le diamètre en paramètre (`ActiveRouteOptions::viaDiameter`), la grammaire ne l'écrit pas. C'est à
Lex de trancher ; le changement ne toucherait que la grammaire.

**Preuve, sur le binaire release (`b99479ee…`, `4ea7b54e…`), `scripts/pcb-activeroute-proof.sh` étendu à
cinq états — 51 vérifications, rc=0 :**

- états 1–4 : inchangés (paquet LED 12,2026 mm contre 12,5731 mm d'Altium, DRC 0→0, un UNDO ; `NetD10_3`
  refusé nommément ; `NetPIC24F_17` routé entier en deux voies de 11,1032 et 20,8000 mm) ;
- état 5, nouveau : le paquet LED est recoupé et routé **guide inversé** (il monte des résistances vers la
  LED, pour que la voie qui plonge **arrive** sur une pastille traversante de `D10` — condition d'un
  `edges=0` honnête) avec `CHANGE NetD10_2 32 AT 2` → 3 nets `connected`, `vias 1 barrel(s) placed · 1
  measured before writing · 0 refused`, `QUERY SELECT IsVia` **113 → 114** et `IsVia And InNet('NetD10_2')`
  **0 → 1**, via `0.7000 mm (drill 0.3000 mm)` de la règle `RoutingVias`, `layer 1→32`, pas du fût 0,5516 mm
  des deux côtés, DRC **0 → 0**, un seul UNDO : le rapport suivant réimprime le digest de départ
  (`491536dd62e5d772`) ; round trip `EXPORTPCBDOC` → 114 vias relus, celui du net avec `1-32` ; et un
  changement demandé **hors de la tranche** que la voie parcourt est refusé nommément, `journal 4 → 4`.

Tests unitaires : **790 cas · 786 verts · 4 sautés · 19 826 assertions · 0 échec** sous Xvfb sur la branche,
et **792 / 788 / 4 / 19 843** sur `main` après fusion (les deux cas de `--version` de l'autre clone) ;
release **792 / 783 / 9 / 19 563**. Quatre cas neufs — le plongeon d'une voie (via, deux couches, un UNDO), le pas du
fût contre celui de la piste sur le même paquet, le refus nommé du fût qui ne tient pas, et le DRC qui mesure
un via sur les deux couches (deux passes à 0,1 mm près : 0,1000 mm = violation sur la couche 32, 0,2000 mm =
propre). Un contrat mis à jour **sans affaiblir aucune assertion** : `test_pcb_padstack` épingle les compteurs
du DRC sur `S5M0PCBA1`, et `709 → 822` / `131 075 → 159 904` est **dérivé** (709 + 113 fûts vus une seconde
fois), pas re-épinglé ; `viaLayers == 113` est ajouté.

## 2026-11-30 — PRODUIT : `--version` dérive du CMake et nomme le commit compilé ✅

**Le défaut.** `vikicad-cli --version` répondait `0.1.0`, constante tapée à la main dans
`core/Version.cpp`, alors que `CMakeLists.txt` déclare `0.2.0` (ligne 4). Trois passes du
2026-11-30 s'y sont cassé les dents : un binaire de six heures et un binaire frais
répondaient la même chose, et la preuve d'une build a dû se rabattre sur la DATE des trois
binaires — ce que `scripts/vikicad-maj.sh` fait toujours, à juste titre.

**Livré — une seule source de vérité, dérivée.** Aucune version n'est plus recopiée :

- `core/VersionInfo.h.in` → `build/debug/generated/vikicad/VersionInfo.h`, produit par
  `configure_file` dans le CMake racine : `VIKICAD_VERSION` = `PROJECT_VERSION`,
  `VIKICAD_GIT_SHA` = `git rev-parse --short=7 HEAD` (`unknown` hors dépôt git).
- `core/Version.cpp` ne contient plus aucune version : `versionString()` et
  `versionSha()` lisent le header généré ; `core/Version.h` déclare `versionSha()`.
- `vikicad-cli --version` garde sa forme JSON et gagne une clé :
  `{"ok":true,"result":{"app":"vikicad-cli","occt":"7.9.2","occtSmoke":true,"sha":"98fe222","version":"0.2.0"}}`.
- La boîte About de la GUI affiche le même SHA (`Build 98fe222`) ; le titre de fenêtre est
  inchangé (gui-smoke le lit).
- Le SHA est re-estampé quand le commit change : `.git/HEAD` et la ref locale sont dans
  `CMAKE_CONFIGURE_DEPENDS`. Un `git fetch` seul ne déclenche rien (il ne bouge que
  `refs/remotes/*`), donc `ninja -n` reste honnête et le mode `--verify` de la passe ne
  voit pas d'étape fantôme.
- Les en-têtes Gerber/Excellon (`G04 … exported by VikiCAD x.y.z`) suivent la même source :
  ils disent désormais `0.2.0` au lieu de `0.1.0`.

**Le test qui rend la dérive impossible** (`tests/test_version.cpp`, 3 cas / 19 assertions) :
il lit la ligne `VERSION` dans `CMakeLists.txt` **au moment du test**, compare
`viki::versionString()`, puis lance le VRAI `build/debug/cli/vikicad-cli --version` et compare
`version` ET `sha`. Preuve RED→GREEN mesurée : avec `return "0.1.0";` remis dans
`Version.cpp`, 2 cas tombent (`rc=42`, `"0.1.0" == "0.2.0"`) —
`/tmp/t_84c86f43/preuve-red.txt` ; code restauré, 19/19 assertions vertes —
`/tmp/t_84c86f43/preuve-green.txt`.

**Docs.** `docs/AGENT.md` §1d (le piège devient un correctif documenté, avec ce qu'il ne
prouve toujours pas) et §1e ; `docs/GABARIT-carte-prealable.md` §6 ; en-tête et phase 5 de
`scripts/vikicad-maj.sh` — la phrase « 0.1.0 codé en dur » devient fausse et est remplacée.

**Limite nommée.** `--version` dit QUEL commit est dans le binaire, pas QUAND il a été
compilé : la fraîcheur reste prouvée par la DATE des trois binaires (rc=8 sinon).

---

## 2026-11-30 — PCB-M8c : `ACTIVEROUTE` route un net à plusieurs îlots ✅

**Mandat.** Troisième manque mesuré de `ACTIVEROUTE` (carte mère `t_463b3213`, issue de PCB-J1) : le
moteur routait **une** connexion par net, donc refusait par son nom tout net à trois pastilles ou plus.
Sur `S5M0PCBA1`, **9 nets sur 32** sont dans ce cas — `GND` 47 pads, `+3V3_reg` 25, `+5V_reg` 10,
`V_batt` 8, `NetPIC24F_18` 6, `NetPIC24F_17` 6, `MCLR` 4, `NetD10_3` 3, `NetPIC24F_2` 3 — soit
**112 des 158 pads nommés et 103 des 126 connexions (81,7 %)** que le moteur laissait de côté.

**Livré.** Un `NET` nomme désormais un **net**, pas une connexion : le ratsnest (A1) nomme déjà chaque
connexion manquante, et **chaque arête devient une voie**. Trois décisions, toutes mesurées :

1. **Une voie par arête, en chaîne.** Chaque connexion entre par l'ancre qui vient en premier **le long**
   du guide, et les voies sont triées par leur ancre d'entrée sur la normale du premier segment — la
   règle déjà livrée, qui donne îlot k → îlot k+1 sans queues croisées.
2. **Le spine est découpé entre les deux ancres.** Sans ce découpage, un lien court (NetD10_3 → R112.2,
   s ∈ [0 ; 0,45]) suivait tout le guide et revenait sur lui-même : mesuré, 25,4020 mm pour un paquet
   qui doit faire 12,5731 mm, et une assertion du test LED est tombée rouge immédiatement
   (`CHECK( rep.after.length <= original.length )`). Avec le découpage, le cas mono-connexion est
   **inchangé au bit près** (3 voies, 12,2026 mm, 0 refus, DRC 0→0).
3. **Pas de pas de règle entre deux liens du MÊME net.** C'était le défaut le plus coûteux :
   `NetD10_3` a deux liens qui partent de la même pastille, donc le même latéral ; le pas les poussait
   à 0,3016 mm l'un de l'autre et sortait la 2ᵉ voie du couloir que la carte avait laissé libre. Deux
   liens d'un même net sont un seul cuivre : `requiredClearance` n'a rien à y dire, le pas est zéro et
   la chaîne se soude sur la pastille intermédiaire.

**Le plancher du paquet est deux VOIES, pas deux nets.** `ACTIVEROUTE NET NetD10_3` — refusé jusqu'ici
d'entrée (« name at least two nets ») — est maintenant légal : 1 net demandé, `links 2 connection(s) to
route`. Le garde de la commande est descendu à « au moins un net nommé », et le planificateur refuse si
moins de deux voies sortent.

**Preuve, sur le binaire release (`9de24caa…`, `2f27f018…`), `scripts/pcb-activeroute-proof.sh`
étendu à quatre états — 30 vérifications, 0 échec :**

- état 1/2 (B6) : paquet LED intact puis routé, **12,2026 mm contre 12,5731 mm d'Altium**, DRC 0→0,
  un UNDO — inchangé ;
- état 3 : `NetD10_3` vidé = `3 island(s) · 2 edge(s)`, les **deux** connexions sont planifiées, et le
  seul tronçon sans place est **refusé nommément** :
  `NET NetD10_3, connection 1 of 2 (lane 0) hop 3: 0.0000 mm to net NetD10_4` — `journal 2 → 2`,
  digest inchangé, board intact ;
- état 4 : `NetPIC24F_17` coupé en **trois îlots** (deux pistes du bas retirées, ids 911 et 913 trouvés
  par `QUERY OBJECTS`, aucun id écrit en dur dans le script) → **2 voies** de 11,1032 et 20,8000 mm,
  `edges=0`, DRC 0→0, `journal 2 → 3`, et un seul `UNDO` : le rapport suivant réimprime le digest de
  départ (`d23ad696f93d78bf`).

Tests unitaires : deux cas neufs (chaîne de 2 voies sur un net à 3 îlots ; chaîne de **5 voies** sur un
net à 6 pads, `edges=0`) et un cas de carte réelle (les trois îlots de `NetPIC24F_17`), plus les deux
contrats mis à jour sans affaiblir aucune assertion (le refus « trois îlots » devient un routage ;
« au moins deux nets » devient « au moins deux voies »). Suite : debug **786 cas · 782 verts · 4 sautés ·
19 747 assertions · 0 échec** sous Xvfb (777/9/19 467 sans GL), release identique.

**Ce que la mesure a appris et qui change la carte suivante.** Le lien `NetD10_3 → R112.2` **n'a pas de
place sur la couche 1** : il faut franchir la piste de `NetD10_4`, le dessus est occupé par `+3V3_reg`,
le dessous par `NetL_AVG_2`/`R116.1`, et le cuivre supprimé le dit lui-même —
`8 copper object(s) deleted (1 via(s))`. **Altium avait résolu ce lien par un via.** Trois autres nets
multi-îlots sans via (`MCLR` 4 pads, `NetPIC24F_2` 3 pads) ont été essayés avec plusieurs guides : tous
refusés par des pastilles voisines, parce que le corridor laissé par une piste est large d'une piste plus
deux clearances — il ne contient pas un paquet. Conclusion chiffrée : sur une carte **entièrement routée**,
le multi-îlots se prouve là où le cuivre a été retiré (état 4) et le reste demande le **via**
(`t_77a39afb`, qui est déjà l'enfant de cette carte et se débloque avec elle).

**Piège consigné.** La commande commitait la transaction dès qu'un segment avait été écrit, même quand
`rep.ok` était faux : un paquet interrompu en cours d'écriture laissait du cuivre au journal en
annonçant « le caller doit annuler ». Le garde est maintenant `rep.ok && rep.written` ; c'était
inatteignable avant ce chantier (seul un mode négociant pouvait échouer en écriture), ça ne l'est plus.

---

## 2026-11-30 — OUTILLAGE (3/3) : le GABARIT de la carte parente « PRÉALABLE » ✅

**Ce qui manquait.** La passe `scripts/vikicad-maj.sh` existe et est prouvée, mais chaque test
praticien réclamait encore une carte parente *improvisée* : trois passes le 2026-11-30, trois
corps de carte différents, trois façons de lire le code de sortie. Le script était réutilisable,
la carte ne l'était pas. C'est le dernier maillon : un MODÈLE de carte et la règle qui dit
quand la fille peut partir.

**Livré.** `docs/GABARIT-carte-prealable.md` (nouveau, 215 lignes) et un pointeur
`docs/AGENT.md` §1e. Aucune ligne de `core/`, `cli/`, `gui/` touchée.

- **Corps de carte à copier** (§3) : état git attendu avec le SHA visé, l'invocation exacte,
  la liste de ce qu'il faut citer dans le rapport (§0, §1, §3, §4, §5, §7, §8, `VERDICT`,
  toutes les lignes `LIMITE:`), et l'interdiction explicite de toucher au code.
- **Tableau de décision** (§4) : rc=0 → la fille peut démarrer ; 3 → un humain tranche l'état
  git ; 4/5/6 → ROUGE produit, carte de correctif et pas de test praticien ; 7 → la preuve
  métier est muette, donc la fonctionnalité jugée en aval n'existe pas dans ce binaire ; 8 →
  arbre non compilé, relancer sans `--verify`. Ajout de 2 (usage) et 9 (verrou), qui ne disent
  pas la même chose : rien n'a été prouvé.
- **Choix de la preuve métier** (§5) : deux exemples copiés de runs réels — la géométrie
  (`RECT 0,0 40,30` + `EXTRUDE 10 1` + `DESCRIBE` → `volume=12000.0 mm3`) et `PCBRATSNEST`
  sur `P0005P.PcbDoc`. Aucune commande inventée : pour un autre geste, le gabarit renvoie aux
  bancs qui l'exercent déjà.
- **Ce que la parente NE prouve pas** (§6) : kits Altium absents = 34–36 cas et 4 phases
  SAUTÉS (nommés, jamais verts) ; `--verify` ne rejoue ni suite ni gui-smoke ; `--version`
  ne prouve rien ; la relance de GUI n'est exercée que si une GUI tournait.

**Deux pièges mesurés en écrivant le gabarit** (et corrigés dans le modèle) :

1. La regex `net\(s\)` de l'exemple d'origine est satisfaite par le seul message d'import du
   `.PcbDoc` : elle ne prouve pas que `PCBRATSNEST` a tourné. Vérifié le 2026-11-30 13:35 sur
   `P0005P` : `ok:true`, `1 net(s) · 1 incomplete · 3 island(s) · 2 edge(s) · 3 copper
   object(s) · 2 multi-layer pad(s)`, `digest sha256:8254ba6c…` — `net\(s\)`, `edge\(s\)` et
   `digest sha256:` correspondent tous les trois, mais seule `edge\(s\)` exige la ligne de
   synthèse. Le gabarit prescrit `edge\(s\)`.
2. Le rapport n'imprime que la PREMIÈRE ligne de `messages` (`json_proof_check` renvoie
   `msgs[0]`), alors que la regex est cherchée dans toutes : la preuve lisible est le
   `proof-<n>.json` du `logs_dir`. Écrit dans §5 et dans le corps de carte.

**L'emplacement, tranché.** Source de vérité versionnée : `docs/GABARIT-carte-prealable.md`
(les deux programmeurs, Vivi et BigB, lisent le dépôt). Copie vault
`_2_Dossiers/_AGENTS/vivi-agents/gabarits/` pour les demandeurs distants et `fleetd` — qui ne
peuvent pas lire ce dépôt et n'ont que le corps qu'on leur donne ; le §3 est écrit pour être
collé tel quel dans `kanban_create --body`.

**Le gabarit a servi le jour où il a été écrit** : carte **`t_45ff5b0c`** créée sur le board
de Vivi, parent `t_84c86f43` (le correctif `--version`), fille = la vérification praticien V3
à venir, invocation `--proof "PCBRATSNEST => edge\(s\)" --doc …/P0005P.PcbDoc`. Elle reste
`todo` jusqu'à ce que le correctif produit atterrisse : c'est la doctrine appliquée, pas une
démonstration hors-sol.

**Fichiers.** `docs/GABARIT-carte-prealable.md` (nouveau), `docs/AGENT.md` §1e, cette entrée.

---

## 2026-11-30 — OUTILLAGE : la passe de mise à jour entre dans le dépôt (`scripts/`) ✅

**Ce qui manquait.** La passe reproductible (`pull` → build → suite → gui-smoke → fraîcheur des
binaires → preuve métier → rapport) existait et était prouvée, mais elle vivait dans
`~/.local/bin` : rien de versionné, donc rien pour `bigb-programmer-vikicad-02`, et une
réinstallation l'efface. Elle est maintenant dans le dépôt, à côté de `scripts/gui-smoke.sh`.

**Le portage, mesuré.**

- Défaut `--repo` = la racine du clone qui CONTIENT le script (`scripts/..`) : plus aucun chemin
  de home dans le fichier (`grep -c '/home/lex' scripts/vikicad-maj.sh` → 0).
- Document témoin : AUCUN par défaut. `--proof` sans `--doc` refuse en rc=2 ; sans `--doc`, seule
  la preuve géométrie est jouée et le rapport écrit la LIMITE « aucune preuve sur un format
  métier » — un board Altium de référence n'a pas sa place dans le code source.
- Dépendances déclarées dans l'en-tête et vérifiées AVANT toute action par `need` : `git`, `cmake`,
  `ninja`, `python3`, `stat`, `flock`, `timeout`, plus `xvfb-run` SEULEMENT si gui-smoke doit
  tourner (`--verify` et `--no-smoke` n'en ont pas besoin). `flock`, `ninja` et `timeout`
  n'étaient pas vérifiés avant : ils le sont.
- `--lock-wait` validé numérique ; le verrou est déplaçable par `VIKICAD_MAJ_LOCK` (le banc s'en
  sert pour ne jamais voler le verrou d'une vraie passe).
- L'aide ne dépend plus de numéros de ligne (`sed -n '2,40p'` → extraction jusqu'au repère
  `PIÈGES ENCODÉS`) : éditer l'en-tête ne casse plus `--help`.
- Code de sortie `2` (usage / dépendance absente) ajouté aux verdicts nommés.

**Banc de non-régression des décisions git, porté lui aussi** — `scripts/tests-vikicad-maj.sh`,
`--maj PATH` (forme positionnelle conservée) : dépôts jetables dans `/tmp`, aucun réseau.
`10 PASS, 0 FAIL` en 14,6 s. Les 9 vérifications de la carte parente (non poussé, arbre sale,
amont réécrit avec et sans preuve par reflog, `--accept-rewrite`, non-suivis intacts, `--verify`
en retard, verrou) plus une neuve : `--proof` sans `--doc` → rc=2 nommé. Les cas 3 et 5 finissent
en rc=8 et c'est ATTENDU : ces dépôts n'ont pas de `build/debug`, la passe s'arrête à la
compilation APRÈS la décision git que le cas vérifie (écrit dans l'en-tête du banc).

**Mesures sur le vrai clone.**

- `scripts/vikicad-maj.sh --verify` AVANT rebuild : rc=8, « 1 étape(s) en attente » (les 3 commits
  tirés de BigB avaient ajouté `tests/test_pcb_cross.cpp`) — le refus fonctionne depuis le dépôt.
- Build : rc=0, 0 erreur, 5 avertissements, 23 étapes ; binaires datés 13:20:33 / 13:20:35 /
  13:20:46 pour `vikicad-cli` / `vikicad` / `vikicad-tests`.
- Suite : 784 cas, 748 passés, 36 sautés, 0 échoué ; 13867 assertions, 13867 passées.
- **Passe COMPLÈTE du script porté, depuis le dépôt**, poussé et arbre propre (`410368e`) :
  `rc=0` en 2 min 47 s — build `no-work=1` (0 erreur, 0 avertissement), 784/748/36,
  gui-smoke 402 PASS / 0 FAIL / 4 SKIP, preuve géométrie `solid 2 created (height 10)`,
  binaires postérieurs à la source la plus récente, et les deux LIMITES nommées (36 cas
  sautés ; aucun document témoin). Puis `--verify` : `rc=0` en 4,7 s.
- Installation : `~/.local/bin/vikicad-maj.sh` → lien symbolique vers
  `scripts/vikicad-maj.sh` (le script résout son chemin à travers les liens, donc un
  `git pull` met aussi l'outil à jour). Une COPIE hors clone refuse en rc=2 en nommant
  `--repo` / `VIKICAD_REPO` au lieu de deviner un dépôt.
- 36 cas sautés = kits Altium de référence absents sur cette machine (antérieur à ce chantier,
  nommé par le rapport, pas une régression).

**Fichiers.** `scripts/vikicad-maj.sh` (nouveau), `scripts/tests-vikicad-maj.sh` (nouveau),
`docs/AGENT.md` §1d, cette entrée. Aucune ligne de `core/`, `cli/`, `gui/` touchée.

---

## 2026-11-30 — OUTILLAGE (2/2) : les CHEMINS D'ÉCHEC de la passe, prouvés par injection ✅

**Ce qui manquait.** La passe était prouvée sur ses décisions git et sur un run vert, mais
AUCUN de ses chemins d'échec n'avait été produit : 4 build rouge, 5 suite rouge, 6 gui-smoke
rouge, 7 preuve muette, 8 binaires périmés — précisément ce qu'une carte praticien rencontre —
plus trois situations machine : socket IPC périmé, GUI vivante hors unité, GUI vivante dans une
unité (sauvegarde IPC + relance sous le MÊME nom + inode de l'image chargée). La carte parente
les avait nommés comme limites ; elles ne le sont plus.

**Injection (9 points, tous documentés dans l'en-tête, visibles par `--help`).**
`VIKICAD_MAJ_BUILD_DIR`, `_CLI`, `_GUI`, `_TESTS`, `_BUILD_CMD`, `_NINJA_DRY`, `_SMOKE_CMD`,
`_REFS` (+ `_LOCK` / `_SOCKET` déjà posés). Aucun chemin de binaire en dur pour l'appelant qui
les fixe ; `cmake`, `ninja` et `xvfb-run` ne sont exigés que si la phase correspondante n'est
pas injectée. Sans variable, le comportement est INCHANGÉ : le banc de refus rend `10 PASS,
0 FAIL` sur l'original comme sur l'injecté.

**Banc.** `scripts/tests-vikicad-maj-echecs.sh [--maj PATH] [--no-gui] [--keep]` — dépôts
jetables dans `/tmp`, doublures pour la CLI, la suite, gui-smoke et la compilation.
`23 PASS, 0 FAIL, 0 SKIP` en 48,9 s contre `scripts/vikicad-maj.sh`. Chaque cas vérifie le code
de sortie ET les lignes du rapport : 4 (`build rouge (rc=1, 1 error)`, et aucune phase 3/4
ensuite), 5 (`test cases   : 3 | 1 passé(s) | 0 sauté(s) | 2 échoué(s)`), 6
(`gui-smoke    : rc=1 — 1 PASS, 1 FAIL, 0 SKIP`), 7 ×3 (`ok=false`, aucun message, sortie non
JSON), 8 ×3 (binaire antérieur à la source, binaires absents, arbre non compilé en `--verify`),
9 (verrou), 0 nuancé (nominal, cas sautés nommés, `--no-smoke` nommé), socket périmé
(supprimé en passe complète, conservé ET nommé en `--verify`).

**Les deux cas GUI lancent les VRAIS binaires** sous un Xvfb scopé, unité `vikicad-gui-echecs`
scopée par PID. Le banc copie `vikicad`, démarre l'unité, puis remplace le fichier
atomiquement : l'image du processus devient « (deleted) » (inode A) et le chemin porte un inode
neuf (B) — c'est un rebuild réel, sans toucher au build du dépôt. Résultat mesuré : document
sauvegardé par IPC (`73728 o`, relu par `open … --exec DESCRIBE` → `ok:true`), unité relancée
sous le même nom (MainPID `810061` → `811411`), inode du binaire courant `63596` sur l'image
relancée, socket qui répond. Une GUI lancée à la main donne la LIMITE nommée « lancée HORS
unité systemd : non tuée », PID vivant et image inchangée après la passe.

**Empreinte.** Chaque cas GUI copie `vikicad` (131 Mo) ; la copie est supprimée au début du
cas suivant et à la sortie du banc — une passe laisse **4,8 Mo** dans `/tmp` (rapports et
dépôts jetables), pas 257 Mo (`/tmp` est un tmpfs sur cette machine).

**Branchement (pour qu'il ne pourrisse pas).** `scripts/build-and-test.sh` appelle le banc en
fin de round, avec `VIKICAD_REAL_CLI` / `VIKICAD_REAL_GUI` pointés sur le `build/<type>` qu'il
vient de construire ; un échec du banc fait échouer `build-and-test.sh`.

**Fichiers.** `scripts/vikicad-maj.sh` (injection), `scripts/tests-vikicad-maj-echecs.sh`
(nouveau), `scripts/build-and-test.sh`, `docs/AGENT.md` §1d. Aucune ligne de `core/`, `cli/`,
`gui/` touchée ; aucun code de sortie n'a été adouci (un build rouge reste rc=4).

---

## 2026-11-30 — PCB-RT1 : franchir un obstacle (le blocage « ACROSS » mesuré en main) ✅

**Mandat.** La vérification praticien du 2026-11-30 (carte `t_7f02f5e3`, dessinateur sur Vivi) rend ce
verdict textuel : « utilisable pour du travail réel ; bloque sur le croisement d'obstacle (ACROSS) ».
C'était le seul geste qu'il nommait comme bloquant, et aucune carte ne le couvrait.

**Ce qui a été mesuré AVANT d'écrire quoi que ce soit.**

- **Le refus a deux formes, et les deux sont nommées** — reproduites sur `S5M0PCBA1`. `WALKAROUND` tire
  UN chien de fusil à l'offset que l'ensemble bloquant implique ; quand ce couloir unique tombe dans du
  cuivre : `… refused: the 1.2251 mm detour would leave 0.0000 mm to net OTHER (pad/track) where
  0.2000 mm are required` ; quand l'obstacle déborde des deux côtés au-delà de la limite :
  `the detour would have to go 30.4251 mm aside (limit 25.0000 mm)`. `PUSHSHOVE` refuse nommément le
  franchissement : `track of net +3V3_reg runs ACROSS the candidate: displacing it would never clear a
  crossing (…) — 0.1016 mm required by track/track`.
- **Le site du praticien n'est pas celui que la carte supposait.** Sur son propre cluster (D10),
  `R113.1 → R112.2` **n'est pas bloqué** : `WALKAROUND` le passe (`walked around: 0.5017 mm aside`). Le
  geste qu'il a rencontré est donc n'importe quel hop franchissant, pas ce couple de pastilles — d'où
  une mesure de la carte entière plutôt qu'un cas épinglé.
- **Balayage du board** (paires de pastilles d'un même net, 611 essais, largeur 0,2 mm, angle 90) :
  `STOP` refuse 535, `WALKAROUND` en refuse encore **507**. C'est la population du blocage ACROSS.
- **Ce qui marche sur ces 507** : un couple de vias en changeant de couche **38**, un détour élargi
  **34**, et **435 refus nommés**. La carte est dense, et le mode le dit au lieu de le cacher. Le
  tableau de bord ne porte que deux couches cuivre (Top/Bottom) : une seule couche d'accueil possible.
- **Conséquence de mesure, et c'est elle qui décide la sémantique** : le changement de couche seul
  aurait laissé 469 cas sur 507 sans réponse ; le détour élargi seul, 473. Le mode tente donc **les
  deux, dans cet ordre** — c'est ce que la main fait dans Altium (elle pose un via et continue) quand
  aucun couloir latéral n'existe, et c'est ce que les chiffres disent de plus fréquent ici.

**Livré.** `pcb::ConflictMode::Cross` (`pcb/Route.{h,cpp}`), cinquième état de `Shift+R` inséré **après
`PUSHSHOVE`** (les deux premiers pas de la mémoire musculaire ne bougent pas, `IGNORE` reste le dernier
avant la boucle parce qu'il est le seul à écrire une violation) :

1. **détour élargi** — le chien de fusil est réessayé des deux côtés à 1×, 1,5×, 2×, 3×, 4× l'enveloppe
   des règles, jamais au-delà de `kWalkaroundLimit` (25 mm) ;
2. **changement de couche** — enveloppe de l'obstacle projetée SUR le hop, deux vias posés juste
   au-delà (reculés d'un diamètre de via si un fût ne tient pas), la course écrite sur une autre couche
   cuivre du document, puis remontée.

Chaque morceau **et les deux fûts** passent `probeSegment` avant la première écriture ; un refus
n'écrit RIEN (ni segment, ni via, ni demi-hop). Le rapport compte séparément `crossDetours`,
`crossings`, `crossedVias` et nomme la route (`1→32 by 2 vias`). Grammaire : `PCBROUTE CONFLICT CROSS`,
mot-clé `CONFLICT` puis `CROSS`/`ACROSS`/`THROUGH` en geste. `docs/AGENT.md` et `docs/KEYMAP.md` à jour.

**Preuve.** `tests/test_pcb_cross.cpp` (6 cas, 105 assertions) :
- mur de 60 mm traversant le hop : `STOP`, `WALKAROUND` et `PUSHSHOVE` refusent chacun avec leur
  message, digest inchangé — **puis `CROSS` passe** (via pair 1-32 à ±0,725 mm, course sur la couche
  32), le **ratsnest du net passe de 1 à 0** (la continuité électrique, et rien d'autre), `PCBDRC`
  0 violation, et **un seul UNDO** ramène le digest d'origine et supprime les deux vias ;
- détour élargi : le chien de fusil unique tombe dans une pastille, la recherche prend 2,45 mm au lieu
  de 1,2251 ;
- refus : même mur sur les deux couches → refus nommé (`no lateral offset clears the copper …; no layer
  change clears it either: the run on layer 32 would leave 0.0000 mm to net OTHER2`), digest inchangé,
  zéro via orpheline ;
- carte réelle : `NetPIC24F_4` (`PicKit.4 → PIC24F.4`) — les trois modes historiques refusent, `CROSS`
  franchit (**3 segments, 2 vias, couche 32**), `PCBDRC` **0 violation avant et après** (133 687 paires
  comparées), ratsnest du net à 0 avant/après (le board est déjà routé : le 1→0 se prouve dans le cas
  jouet, même chemin de code), UNDO restaure le digest et retire les deux fûts ;
- un hop sans issue (`TOF_AVD.1 → C7.2`) est refusé en nommant les deux voies épuisées.

Suite complète : **784 cas · 775 verts · 9 sautés · 19 389 assertions · 0 échec** (debug, BigB,
2026-11-30) — avant : 778 · 769 · 9 · 19 278. Aucune assertion existante affaiblie : la seule mise à
jour de contrat est le cycle de `Shift+R`, qui passe de 4 à 5 états et reste asserté état par état.

**Livraison.** Branche `bigb/pcb-cross` (commit `2a1319e`), fusionnée dans `main` : **`2a13a10`**.

**Limites nommées, dans le code.** Le via de franchissement est un via **traversant** (le document ne
porte pas de borgne/enterré) ; les stations sont reculées d'au plus deux diamètres de via (un
environnement plus serré est un refus, pas une recherche) ; les **pours (`region`/`region_hole`) ne sont
pas mesurés par le DRC** (lignes 215-218 de `pcb/Drc.cpp`), donc franchir un plan de cuivre n'est pas
une question que la sonde sait poser aujourd'hui — c'est le prochain écart à chiffrer, pas un acquis.

---

## 2026-11-30 — Issue #15 : `REPOSITION` prend une sélection PCB pure, et le refus nomme les trois voies ✅

**Mandat.** Issue GitHub #15, rapportée depuis un test praticien sur un vrai board Altium :

```
 connect exec "QUERY SELECT BelongsToComponent('D10')"   # 6 object(s) match, 6 selected
 connect exec "REPOSITION 130,13"                        # REPOSITION: the cross-selection is empty — build it with SELECTPCB <sch file> WHERE <query>
```

`REPOSITION` ne consommait que la sélection croisée M3 (`SELECTPCB`), donc une sélection construite sur la
carte seule était refusée — et le message n'admettait qu'une voie, alors que le schéma n'est pas toujours
disponible et que « déplacer trois pièces ad hoc » est un geste courant.

**Ce qui a été mesuré AVANT de coder, et qui a décidé de la forme du correctif.**

- Reproduction sur un board Altium réel de Vivi (`P0005P.PcbDoc`, 3 composants) : `QUERY SELECT
  BelongsToComponent('LED?')` → **6 objets, 6 sélectionnés** (même compte que la carte du rapport) ;
  `REPOSITION 40,30` → **exactement** le message de l'issue. Le refus était donc reproductible hors du
  board privé `S5M0PCBA1` (absent de cette machine : les cas `[crossselect]` qui le lisent SKIPent).
- `ALIGN`/`DISTRIBUTE` acceptaient **déjà** cette sélection (`arrange::itemsFromSelection` : une entité qui
  porte `pcb.comp` désigne son composant, et l'item emporte TOUTES ses entités). Deux commandes de
  placement, un seul et même état d'entrée : l'une refusait, l'autre non. C'est l'incohérence de fond —
  pas la sélection — que la carte nomme.
- `MOVE` n'est **pas** le contournement : mesuré sur `LED?` — `QUERY SELECT BelongsToComponent('LED?')`
  puis `MOVE 0,0 10,10` → « 6 object(s) transformed », et `PCBINSPECT COMPONENT LED?` rend **la même
  origine** (`x 78.0000 · y 54.0000`). Le cuivre a bougé de 10 mm, la table `Components6` non : un export
  nommerait l'ancienne origine. Seuls `REPOSITION`, `ARRANGE` et `PCBDRAG COMPONENT` la font suivre.
- `PCBDRAG COMPONENT <ref> <from x,y> <to x,y>` exige l'ancre de DÉPART. L'ancre est définie
  (`CrossSelect.h`) et déjà imprimée par `SELECTPCB` et par `REPOSITION`, mais le refus obligeait à aller
  la chercher ailleurs : il doit la donner.
- **Rien ne VIDE une sélection croisée** (aucune commande). Faire primer la croisée « toujours » aurait donc
  rendu le chemin neuf inatteignable dès le premier `SELECTPCB` : c'est le point qui a tranché l'ordre des
  deux sources.

**Livré.**

- `core/cmd/CommandsCrossSelect.cpp` — `PlacementSubject` : la règle de résolution d'`ALIGN`, écrite **une
  fois** pour les deux commandes de placement. **La sélection du document d'abord** (ordre de première
  apparition des entités = ordre des clics), **la sélection croisée en repli**. Conséquences, toutes
  imprimées et non déduites :
  - chaque rapport dit son sujet (`subject = the document selection — 1 component(s)`), et si les deux
    états sont posés et nomment des pièces **différentes**, il dit lequel a servi et que l'autre n'a pas
    été utilisé ;
  - une sélection **partielle** est permise et nommée (`C1: 1 of 3 entit(ies) selected — a component is
    its entity set, so the whole part moves`) ;
  - les objets **sans composant** sont comptés, nommés, et **pas** placés (`7 selected object(s) belong to
    no component …`) ; une sélection qui ne nomme aucun composant est refusée en disant que la commande
    place des PIÈCES et que `MOVE`/`COPY` translatent les objets libres (sans toucher l'origine) ;
  - **rien de nommé** → le refus liste les **trois** voies : `SELECTPCB`, `QUERY SELECT`, `PCBDRAG
    COMPONENT` ;
  - **mauvais nombre de points** → l'ordre de placement **et l'ancre de chaque pièce** sont imprimés : le
    `from` de `PCBDRAG COMPONENT` est prêt à taper.
- `ARRANGE` prend le même sujet (elle partageait `resolvePlaceable`) : une sélection pure range désormais
  aussi, au lieu de refuser.
- Tests `tests/test_crossselect.cpp` : cinq cas neufs (`[crossselect]`), aucun `SKIP` ajouté —
  sélection pure + `UNDO` qui restaure le digest ; ordre imposé par les clics (C3 puis C1) respecté ;
  sélection partielle + objet libre (la pièce entière bouge, l'objet libre est nommé) ; refus vide (trois
  voies + ancre `C2 at (10.000,0.000)`) et objets libres seuls (rien écrit) ; `ARRANGE` depuis une
  sélection pure ; priorité sélection > croisée, avec la croisée **non** appliquée (C1 reste à x 1.0).
- Docs : `AGENT.md` §M3 (le sujet et sa règle, le message, la preuve `MOVE`), `CHANGELOG.md`,
  `LESSONS.md`.

**Preuve — binaire `build/debug`, board réel `P0005P.PcbDoc` (3 composants, `LED?` = 6 entités).**

| Geste | Avant | Après |
|---|---|---|
| `QUERY SELECT BelongsToComponent('LED?')` puis `REPOSITION 40,30` | refus : « the cross-selection is empty — build it with SELECTPCB… » | « subject = the document selection — 1 component(s) », `1. LED? (78.000,54.000) → (40.000,30.000)`, mesuré après le commit à `(40.000,30.000)` |
| `REPOSITION 40,30` sans rien sélectionner | refus mono-voie | refus qui nomme SELECTPCB, QUERY SELECT **et** PCBDRAG COMPONENT |
| `QUERY SELECT BelongsToComponent('Batt_1')` puis `REPOSITION 40,30 50,30` | refus sans ancre | « 1 component(s) selected, 2 point(s) given … (Batt_1) » + « Batt_1 at (34.000,40.000) » |
| `QUERY SELECT WithinRect(76,52,80,56)` (7 objets libres + 4 entités de `LED?`) | refus | place `LED?` (partielle : « 4 of 6 entities »), nomme les 7 objets libres, ne les place pas |

**Reste ouvert, dit ici plutôt que découvert plus tard.** `CLASSPCB` lit encore la SEULE sélection croisée
(sa frontière n'est pas le placement : elle écrit le modèle de design et son contrat est bâti sur le
digest de M3) — une sélection pure y donnerait la même classe, c'est une carte à part si un praticien la
demande. Côté GUI, la barre de commandes exécute ces mêmes verbes : le correctif y est déjà, sans code
d'interface.

---

## 2026-11-30 — Issue #14 : le `save` refuse un nom qui annonce un autre format, et dit lequel il écrit ✅

**Mandat.** Issue GitHub #14, rapportée depuis un vrai board Altium sur Vivi :

```
 connect open S5M0PCBA1.PcbDoc          # ok
 connect save travail.pcbdoc            # {"ok":true,"savedTo":".../travail.pcbdoc"}
 connect open travail.pcbdoc            # ERROR: not an OLE2 compound document
```

Le fichier écrit est un conteneur SQLite (application_id `0x56494B44` = `'VIKD'`, mesuré), mais il porte
le nom d'un autre format ; le `save` répond `ok:true` et la faute n'apparaît qu'à la RÉOUVERTURE, dans
le vocabulaire de l'importeur. L'issue offrait deux voies : écrire le vrai OLE2 selon l'extension, ou
refuser l'extension non-native avec un message nominatif.

**Ce qui a été mesuré AVANT de coder, et qui a tranché la voie.**

- La règle manquait au SEUL chemin d'écriture : `NativeStore::save` ne regardait jamais le nom. Les deux
  canaux y arrivent (IPC `save`, `cli/main.cpp` `--save` / `--save-as`), donc corriger un canal laissait
  l'autre mentir — et le prochain canal à naître aussi. Corriger ici les ferme tous ensemble.
- Le dialogue File>Save As du GUI routait **déjà** les filtres non-`.vkd` vers l'export (`exportToPath`) :
  le trou était donc exclusivement headless, ce qui explique qu'il ait survécu aux tests de GUI.
- `open board.PcbDoc --save` était **déjà** refusé (garde #11 « cannot --save over the imported source
  file ») : vérifié, message conservé tel quel.
- « Écrire le vrai OLE2 » n'est pas un `save` : le writer `.PcbDoc` de PCB-WDOC2 **réécrit le fichier
  SOURCE** d'un board importé (contrat de `PcbDocWriter.h`, il refuse par nom ce qu'il ne sait pas
  reconstruire) et exige la provenance. Le router depuis `save` ferait d'une sauvegarde de document
  natif l'export d'un fichier que le document ne possède pas — et un board né d'un `.vkd` n'aurait
  aucune source. La voie honnête est donc le refus, qui NOMME la sortie Altium : `EXPORTPCBDOC` (§7g).

**Livré.**

- `NativeStore::save` refuse **avant `sqlite3_open`** (donc sans créer de fichier, pas même vide) tout
  chemin dont l'extension n'est pas `.vkd` (insensible à la casse) : le message nomme le conteneur réel,
  l'extension fautive, le nom `.vkd` concret à utiliser et les deux voies d'export. Un nom **sans
  suffixe** reste accepté — il ne promet aucun format, et `open` dispatche sur le CONTENU
  (`dispatch:"vkd"`).
- La règle est exposée (`NativeStore::savePathIsNative` / `nativeSaveRefusalFor`) pour qu'un appelant
  puisse s'expliquer avant d'écrire, et pour qu'un test la pin sans fichier.
- Un `save` réussi porte désormais `format:"vkd"` dans sa réponse — IPC **et** CLI : plus aucun script
  n'a à déduire le conteneur de l'extension qu'il a tapée.
- Docs : `AGENT.md` (ligne du verbe `save`, note CLI `--save`/`--save-as`, ligne du dialogue File>Save),
  `CHANGELOG.md`, `LESSONS.md` (leçon « un save qui répond ok:true doit nommer son conteneur »).

**Preuve — sur la machine, binaire `build/debug` (celui que `~/.local/bin/vikicad-cli` exécute).**

| Geste | Résultat mesuré |
|---|---|
| `open S5M0PCBA1.PcbDoc --save-as travail.pcbdoc` | `E_SAVE`, message cité plus bas, **aucun fichier créé** |
| `open S5M0PCBA1.PcbDoc --save-as travail.vkd` | `ok:true`, `format:"vkd"`, 1519 entités, réouverture `digest 6d380550…` |
| `.vkd` renommé `.pcbdoc` puis rouvert | `E_OPEN: not an OLE2 compound document` — la panne exacte de l'issue, reproduite pour montrer ce que le refus évite |
| `open S5M0PCBA1.PcbDoc --save` | `E_ARGS` (garde #11), inchangé |

Message exact du refus :

```
refusing to save 'travail.pcbdoc': vikiCAD writes its native .vkd container (SQLite,
application_id 'VIKD'), and '.pcbdoc' names another format — the file would be a .vkd that
no .pcbdoc reader can open. Name it 'travail.vkd', or export: EXPORTPCBDOC <out.PcbDoc>
writes an Altium board back, `export OUT.<ext>` writes STEP/DXF/STL/Gerber.
```

- `tests/test_store.cpp`, cas `save refuses a path that names another format` (`[store][issue14]`) :
  trois extensions refusées (dont `board.PcbDoc` en casse Altium), aucun fichier laissé, `.VKD` et nom
  nu acceptés et relus, refus citant la suggestion concrète.
- `scripts/gui-smoke.sh`, phase « save format » : refus CLI (`E_SAVE`) et IPC (`E_RPC`) avec le message
  attendu, absence de fichier des deux côtés, `.VKD` accepté, succès portant `format:"vkd"`.
- Suite complète sous `xvfb-run -a` : **772 cas · 738 verts · 34 sautés · 13 733 assertions · 0 échec**.
  Les 34 sautés sont ENVIRONNEMENTAUX et antérieurs à cette carte : les boards de référence
  `~/computer/pcbdoc-ref/` ne sont pas sur Vivi (30 cas de plus que les 4 sautés enregistrés par
  PCB-WDOC2 sur une machine qui les a) ; aucun `SKIP` ne vient de ce correctif.
- gui-smoke sous `xvfb-run -a env QT_QPA_PLATFORM=xcb` (socket et unité propres à l'exécution) :
  **ALL GREEN, 406 vérifications, 0 échec**, dont les **10 vérifications neuves** de la phase
  « save format » (refus CLI `E_SAVE` **et** IPC `E_RPC`, message, aucun fichier écrit des deux côtés,
  `.VKD` accepté, succès portant `format:"vkd"`). Les **4 lignes sautées** sont les mêmes qu'avant cette
  carte : boards de référence `~/computer/pcbdoc-ref/` et `.SchDoc` absents sur Vivi (phases pcb, pcb2,
  e4, link).
- ⚠️ Le lanceur `~/.local/bin/vikicad` résout ici vers `build/debug/gui/vikicad` (reconstruit, 11:44).
  Une fenêtre ouverte AVANT la reconstruction garde l'inode d'avant (`/proc/<pid>/exe` → « (deleted) ») :
  la fermer et la relancer, sinon le correctif n'y est pas (même piège que LESSONS 2026-11-29).

**Reste ouvert.** Rien sur ce contrat. `EXPORTPCBDOC` reste la seule écriture `.PcbDoc`, avec son propre
contrat de refus nommés ; un `save` vers un autre format que `.vkd` est désormais impossible, et le
message dit où aller.

---

## 2026-11-30 — PCB-WDOC2 : `Classes6` et `Nets6` entrent dans l'écriture `.PcbDoc`, et une perte silencieuse est refermée ✅

**Mandat.** Carte `t_8cd310fa`, suite de PCB-J1 (`t_74b93377`, point 4 du « reste ouvert ») : les trois
streams que A2 portait sans les écrire — `Classes6` (appartenance des nets aux classes), `Polygons6`
(définitions de zone) et la table des nets `Nets6`.

**Ce qui a été mesuré AVANT de coder, et qui a décidé du périmètre.**

- `PCBCLASS ADD S5M0PCBA1 <membre>` est un geste **journalisé** (`TransactionScope` + `storeModel`,
  `core/cmd/CommandsPcbRules.cpp`) : l'appartenance vit dans le modèle `pcb_design`, donc l'écrire est
  possible **sans inventer** — le modèle est la vérité, le record suit. 15 records sur les deux boards,
  clés `M0…Mn` contiguës et **terminées juste devant `|SELECTED=`** (mesuré sur les 15).
- `ECO APPLY net.add:STOF_AvC` (feuille 36 nets vs carte 32) met un net sur **2 pastilles que le fichier
  n'a pas**. Export de ce board, **avant** cette carte : `107 (107 carry the source's bytes unchanged)`,
  `sha256 27f4719…` — c'est-à-dire **le fichier d'origine, réécrit à l'identique**. L'affectation était
  perdue **en silence**, pour deux raisons cumulées : `Nets6` n'a pas de record pour ce net, et
  **l'index de net d'une pastille n'était jamais écrit** (`patchPad` ne réécrivait que la position).
  C'est le vrai contenu de la carte : « la table des nets » sans l'index de la pastille ne prouve rien.
- `Polygons6` : le document **ne porte aucune définition de polygone** (`pcb/Polygon.h` : le contour d'un
  pour importé n'existe que dans ce record, l'éditeur travaille le cuivre `Regions6`), et **aucun geste**
  n'édite un record `Polygons6` (les 20 commandes PCB n'en ont pas). Écrire ce stream demanderait de
  porter le contour dans le document — c'est la carte « reconstruire un pour importé » (point 3 du reste
  ouvert), pas celle-ci. Le stream reste porté à l'octet près, et l'écart est désormais **dit avec sa
  raison mesurée** au lieu d'un « pas encore écrit ».

**Livré.**

- `Classes6` : `patchClasses` reconstruit le bloc `M0…Mn` **en place**, devant l'ancre `|SELECTED=` que
  le fichier écrit lui-même — donc ajouter le **premier** membre d'une classe vide et retirer le dernier
  passent tous les deux, sans choisir une position qu'Altium n'écrit pas. Un record déjà conforme reste
  **à l'octet près** (c'est pourquoi un board non touché reste à 107/107). Refus nommés : classe
  ajoutée/retirée du modèle, classe dont le `NAME` n'est pas celui de son index, record sans ancre
  `|SELECTED=`, membre hors Latin-1 ou portant `|`/`=`.
- `Nets6` : `createNets` **ajoute** un record pour un net que le document nomme et que le fichier n'a
  pas — jamais inséré, donc **aucun index existant ne bouge** — construit sur le **squelette** du stream
  (les clés sur lesquelles tous ses records s'accordent, dans l'ordre où il les écrit) et **non** sur un
  clone de donneur : un clone aurait donné deux fois le même `UNIQUEID` et les largeurs manuelles du
  donneur. L'`UNIQUEID` est **dérivé** de sha256(source + nom + sel), donc un board exporté deux fois est
  le même fichier ; l'export le dit (`N net record(s) CREATED in Nets6 …`). Le `Header` du storage suit.
- `patchPad` réécrit l'**index de net** (sous-record 5, u16 à 3) quand le document l'a déplacé ; un index
  inconnu est un **refus nommé** (0xFFFF déconnecterait la pastille en silence).
- Refus neufs : un net que seul un **arc** (jamais patché) ou une **région** (`Regions6` porté tel quel)
  porte.

**Preuve — `scripts/pcbdoc-write-proof.sh`, deux étages neufs (41 PASS, 0 FAIL, ALL GREEN).**

| | |
|---|---|
| `PCBCLASS ADD "All Nets" GND` | `106/107 streams unchanged` · **1** record `Classes6` modifié · `record 13 (All Nets): 0 -> 1 member key(s), every other key byte-identical; M keys: M0=GND` · design sha256 `7c0422d9…` → `473a16e3…` **égal avant/après le disque** |
| `ECO APPLY net.add:STOF_AvC net.add:+3V3_esp` | `2 net record(s) CREATED` · `2 record(s) APPENDED (Header states 34, 32 before)` · les 32 records existants **à l'octet près**, aucun `*_MRWIDTH` emprunté, `UNIQUEID` neufs · les pastilles portent les index 32/33 **dans le fichier** · réimport : 34 nets, `199 pad(s), same net on both sides`, **content digest `8d688654…` identique** |

Les étages A2 restent verts : 107/107 et 109/109 streams, digests de document et gerbers identiques,
`PCBROUTE`/`PCBTRACKDEL`/`PCBGLOSS`/`REPOSITION` inchangés. Suite complète sous `xvfb-run -a` :
**771 cas · 767 verts · 4 sautés · 19 470 assertions · 0 échec** (les 4 sautés sont les mêmes : kits
absents). Trois cas neufs dans `tests/test_pcbdoc_write.cpp` : un net absent créé sur le board
synthétique (sans kit), la pastille d'un net absent sur S5M0PCBA1 (`WDOC2_NET`), et `Classes6` sur
S5M0PCBA1 (ajout du premier membre + **refus** d'une classe ajoutée au modèle, aucun fichier écrit).

**Reste ouvert, nommé.** `Polygons6` : il faut d'abord porter le **contour** d'un pour dans le document
(carte « reconstruire/nidifier une zone importée »), sinon il n'y a rien à écrire. Et la suppression d'un
record `Nets6` reste refusée par construction : elle exigerait de **renuméroter** tous les index de tous
les streams de cuivre — aucun geste ne crée ce cas aujourd'hui.

---

## 2026-11-30 — PCB-J1 / Jalon : « l'éditeur PCB productif » est clos — 13 cartes, vérif fraîche, release du lanceur, ménage ✅

**Mandat.** Carte `t_74b93377`. Aucune ligne de code de fonctionnalité : cette entrée **vérifie l'état
fusionné** de `main`, rend le jalon lisible, et prouve que le binaire que le lanceur du bureau exécute
sert les mêmes chiffres que le debug. Treize cartes sont arrivées là : A1, A2, A2b, A3, A4, B1, C1, C2,
B2, B3, B4, B5, B6 — soit l'éditeur qui *mesure*, *dessine*, *édite*, *route* et **réécrit le fichier**.

**Mesure fraîche, aujourd'hui, sur `main`** — pas une reprise des chiffres des cartes :

- `git fetch` + `git status -sb` : arbre propre, `main` = `origin/main` = **`151fb46`**.
- `cmake --build build/debug -j12` : **rc=0** (`ninja: no work to do` — l'arbre est déjà bâti sur ce commit).
- suite complète sous `xvfb-run -a` : **768 cas · 764 verts · 4 sautés · 19 405 assertions · 0 échec**,
  rc=0. Le **même binaire, sans aucun affichage** (`env -u DISPLAY`) rend **768 · 759 · 9 · 19 125** —
  c'est-à-dire exactement le chiffre du B6 : l'écart est entièrement localisé, ce sont les **5 cas de
  `test_offscreen_render.cpp`** (contexte GL) qui tournent sous Xvfb et sautent sans lui. Les **4 sautés**
  restants sont nommés par la sortie et ne viennent d'aucune carte du jalon : kit Gerber **Aki3**,
  **bibliothèque Eagle** du vault, **échantillons Eagle** du vault, **`.igs` réel**.
- `scripts/gui-smoke.sh` sous `xvfb-run -a env QT_QPA_PLATFORM=xcb`, socket `vikicad-smoke-$$` et unité
  `vikicad-gui-$$` (une par exécution) : **ALL GREEN, 537 vérifications sur 537, rc=0, 0 sauté**, refdiff
  32/32 couches et expdiff 31/31 compris. **Un** FAIL a été rencontré en cours de route, nommé, et il
  n'était pas dans le produit : `ui: right docks tabified` attendait la liste des docks d'E4 alors que M10
  a livré **deux docks de plus** (`Nets`, `DRC`). Le défaut était dans l'**instrument**, et il a été
  refermé sur `main` par `ebb2210` (carte `t_3bf40170`) : la ligne ne compare plus une liste exacte de
  noms mais vérifie que les cinq docks d'E4 sont un **sous-ensemble** du strip tabifié — l'invariant qui
  vaut un rouge (« une seule bande de docks à droite »), sans figer un registre de noms. Le run de
  clôture ci-dessus est **postérieur** à ce correctif, sur `main` : 537/537, rc=0.
  Piège du même chantier, à retenir : lancé **sans** `xvfb-run`, le harnais démarre la fenêtre sur `:0`
  (l'environnement systemd de la session de Lex) alors que `xdotool` n'a pas de `$DISPLAY` — mesuré ici :
  25 FAIL fantômes dans le bloc `pcb2` (survol, clic, filtre tapé), tous disparus au run suivant.
  **Toujours** `xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/gui-smoke.sh`.

**Le binaire que le lanceur exécute.** Le raccourci du bureau (`~/.local/share/applications/vikicad.desktop`,
`Exec=vikicad %F`) résout `vikicad` sur `/home/lex/.local/bin/vikicad`, et `readlink -f` sur
**`/home/lex/projects/vikiCAD/build/release/gui/vikicad`** : c'est bien le release qui est lancé, jamais le
debug, donc un release périmé est un jalon non livré. `build/release` a été **reconstruit**
(2026-11-30 10:47) et ses trois binaires ont été identifiés par leur sha256 ; sa suite rend les **mêmes**
chiffres que le debug (768 · 764 · 4 · 19 405 · 0). Un processus déjà ouvert **garde l'inode supprimé** :
mesuré ici, la fenêtre vivante de Lex (pid 1047201) pointe encore sur `build/release/gui/vikicad (deleted)`
— il faut **fermer puis relancer** l'application pour obtenir le binaire du 10:47.

| binaire | sha256 |
|---|---|
| `build/release/gui/vikicad` | `7e1652a860ba647fc4b2f22f007e690cf6662f55210cb7f88295491afeb0b521` |
| `build/release/cli/vikicad-cli` | `31c5708f18d5132fc2c154843a0348d5b0ddeb6ace3244436cb5ba364ec27895` |
| `build/release/tests/vikicad-tests` | `4dc880dd2b304e0e0e18d34df7791158c04ce99ab7c03c7766b19608f912f48c` |

Ce n'est pas `--version` qui le prouve : le **CLI release** répond chaque commande du jalon sur une
**copie** de `S5M0PCBA1.PcbDoc` (sha du fichier de référence `54c49d8b…`, jamais l'original du vault) :

| commande | réponse du binaire release |
|---|---|
| `PCBRATSNEST` | 32 net(s) · 0 incomplete · 32 island(s) · **0 edge(s)** · 685 copper object(s) · 38 multi-layer pad(s), digest `sha256:e3b0c442…b855` |
| `PCBPOLY LIST` | **0 zone(s) this editor owns**, 293 imported pour(s) (Regions6 : remplissage tel que le fichier l'énonce, aucun contour) |
| `ALIGN LEFT` (sans sélection) | refus nommé : « nothing to arrange — select the components … or name them with REFS » |
| `ALIGN LEFT REFS R104 R114` | **REFUSED — it would CHANGE the wiring** ; rien écrit, 2 nets changeraient (`NetD10_1`, `NetPIC24F_25`), chacun nommé avec son avant/après d'îlots |
| `DISTRIBUTE H` | refus nommé, même règle |
| `ECODIFF S5M0PCBA1.SchDoc` | 43 composants sur la feuille / 48 sur la carte · 36 nets vs 32 · **46 entrées** (9 net ajouté, 5 retiré, 22 renommé, 3 changé, 1 composant ajouté, 6 retiré) · **26 applicables**, 0 appliquée / 0 refusée / 0 écartée |
| `KEYS` | 39 action(s) · 30 bound · 9 gap(s) · **0 issue(s)** |
| `PCBDRC` | width 400 objet(s) / **0 violation** (piste la plus fine 0,2000 mm) · clearance 709 objet(s), 131 075 paires / **0 violation** · plus proche **0,1016 mm** (`+3V3_reg`/`NetPIC24F_12`) |
| `ACTIVEROUTE` (sonde documentée) | `scripts/pcb-activeroute-proof.sh` rejoué **par le binaire release** : **15/15 PASS** ; 3 voies `0.2000 mm PREFEREDWIDTH`, `connected` (ratsnest `edges=0`), 4,0834 + 4,0573 + 4,0619 = **12,2026 mm** après gloss contre les 12,5731 mm de la route Altium, `PCBDRC` **0 avant → 0 après**, document `491536dd… → bffdecbe…`, **un** `UNDO` (journal 4 → 5) |

**Les 13 cartes, ce que chacune rend possible, et sous quel sha de fusion.**

| Carte | Ce que ça rend possible | Preuve chiffrée (celle de la carte) | Fusion |
|---|---|---|---|
| **A1** `t_a903b35b` | le board cesse d'être à l'aveugle : il **dessine** les connexions qu'il rate | 32 nets, 0 incomplet, 32 îlots, 0 arête, digest canonique ; rendu 1 px, couleur hachée FNV-1a | `9de360f` |
| **A2** `t_2d0bb60f` | **écrire** un `.PcbDoc` : le board ressort de l'éditeur (round trip + modifications) | stream inchangé réémis à l'octet près dans un conteneur CFB neuf, même digest, mêmes gerbers ; 7 cas / 143 assertions | `f6096bc` |
| **A2b** `t_4d31b0e8` | **créer et supprimer** des records : un routage, une suppression, une origine de part | 107/107 et 109/109 streams intacts sur un board non touché ; `PCBROUTE` 3 segments → 3 records ; `PCBTRACKDEL` 2 records ; `PCBGLOSS` 85 réécrits + 126 supprimés ; `REPOSITION R104` → X du fichier **+1,0000 mil** exactement | `baa910d` (+ `b5bec59`) |
| **A3** `t_879e64d5` | **glisser à la souris** : composant, segment (la route plie au lieu de se déchirer), extrémité — un seul undo | 50 vérifications sous Xvfb, vraie souris ; delta **2,540 mm** lu dans l'entité ; 1519 entités avant/après ; `PCBDRC` 0 ; un `UNDO` rend le digest `6d380550…` ; un refus nomme le pad et le net | `f23d26e` |
| **A4** `t_fea013ec` | **zones de cuivre** : créer, déplacer/insérer/retirer un sommet, reconstruire avec les clearances | 14 régions GND lues sur la carte ; `fill = contour − cuivre des autres nets, gonflé par la clearance de la paire` ; aucune bibliothèque d'offset (un pour concave ne se replie pas) | `3575b15` |
| **B1** `t_6ffe1189` | **un geste = un Ctrl+Z** (le manque signalé par le praticien) | 5 cas / 155 assertions ; table de 14 commandes mesurée, toutes à une entrée de journal | `92fe91e` |
| **C1** `t_6574d75e` | `Shift+R` cesse d'être un écart : **STOP, WALKAROUND, PUSHSHOVE, IGNORE** réels | quatre modes traversés par le router ; le mode est dans le rapport de route et dans `query ui` | `2d7c5f8` |
| **C2** `t_b7449f3d` | **gloss en direct** pendant le routage (`Ctrl+Shift+G`), `Tab` élargit le scope au net | 41 vérifications, 0 échec ; suite 728/719/9/14 857 ; `KEYS` 0 issue ; le `status: gap` du fichier de keymap cesse de tuer une ligne implémentée | `efe032a` |
| **B2** `t_bbb60fdb` | **index de connectivité vif**, arbre Nets, cross-probe, **liste DRC cliquable** | rebuild 1,1 ms en release, delta de 3 segments **7 µs** sur 5 entités ; digest du delta **égal** à celui d'une reconstruction complète | `6245e9c` |
| **B3** `t_29f8cb5a` | **aligner / distribuer** une sélection sans casser le câblage | transaction annulée et refus nommant broches/nets dès que la signature électrique change | `2bc5c92` |
| **B4** `t_993bdced` | **ECO schéma→PCB** : statut par entrée, application partielle, refus calculé avant tout apply | 46 entrées, 26 applicables, `ECO APPLY ALL` = **26 appliquées / 20 refusées**, `PCBDRC` 0 avant/après | `77f403a` |
| **B5** `t_252cd35b` | **dimensions de pad par couche** (antipad, thermal) et un DRC qui mesure **la couche** | `Pads6` décodé (mode octet 62, table 29 couches) ; sur PCBA1 : 202 pads, dont 52 tables qui **répètent** le dessin (rien n'est écrit) et 5 pads qui diffèrent en **forme** (comptés, jamais appliqués) | `7c01ff5` |
| **B6** `t_3ee03b8c` | **ACTIVEROUTE** : un paquet de nets routé sur un guide, mesuré **avant** d'écrire | 12,2026 mm contre 12,5731 mm d'Altium, 9 tronçons mesurés / 0 refusé, `edges=0` par net, DRC 0 → 0, un `UNDO` | `d939170` |

**Ménage.** Deux worktrees résiduels de cartes `done` (`/home/lex/wt/t_4d31b0e8`,
`/home/lex/wt/t_b7449f3d`) ont été vérifiés **propres** (aucun fichier modifié, aucun non suivi) puis
retirés ; `git worktree list` ne rend plus que le checkout principal. Les **13 branches `bigb/*`** du
jalon ont été supprimées, en local **et** sur `origin`, après le contrôle `git rev-list --count
main..origin/<branche>` = **0** pour chacune (toutes étaient pleinement fusionnées). Aucune branche
`vivi/*` n'existe dans ce clone et aucune n'a été touchée : elle appartient à l'autre clone.

**Limites nommées**, déjà écrites par les cartes, rassemblées ici pour que le jalon ne les enterre pas :

- **Les pours importés ne sont pas reconstruits.** 293 régions (Regions6) sont lues comme des contours ;
  `REBUILD` ne les touche pas et `PCBDRC` les **écarte en le disant** (293 objets sautés) ; le ratsnest
  compte les 47 pastilles qui ne tiennent à leur net que par un pour (`padsThroughPour`) au lieu de les
  déclarer non routées.
- **`.PcbDoc` en écriture : ce qui est refusé l'est par son nom.** Un arc ou un fill *édité* est refusé
  (le lecteur n'a que son contour), une pastille ou un texte *ajouté/supprimé* aussi (une empreinte n'est
  pas une route), et un record neuf a besoin d'un record du même stream à cloner ; `Classes6`,
  `Polygons6` et la table des nets ne sont pas écrites.
- **ECO : `comp.add` et `fp.chg` sont refusés** faute d'empreinte (`.PcbLib`), et une entrée qui
  toucherait un net ou une pièce **routés** est refusée avec son compte d'objets de cuivre.
- **ACTIVEROUTE** : le guide est une **polyligne de coordonnées** (le tracé à la souris dans le canevas
  n'est pas branché sur ce moteur), **pas de via** (une voie ne change pas de couche), **une connexion par
  net** (un net à trois îlots est refusé, jamais routé à moitié) ; pin swapping, méandre et paires
  différentielles hors carte.
- **C1/C2** : le shove ne déplace que des **pistes droites** à deux sommets (ni pad, ni via, ni zone, ni
  coude), et le contournement est un chien de fusil ; un geste glossé coûte plus d'un `Ctrl+Z`.
- **B1** : l'API de geste composite n'a **aucun consommateur GUI** — elle est prouvée par tests, pas par
  une action de l'interface.
- **Keymap** : **9 lignes `gap`** nommées avec leur raison (via stay/size/type, corner direction,
  look-ahead, loop removal, view config, flip side, rotate in place) — `KEYS` les imprime.
- **M12 (xNets / xSignals) n'est pas traité** et l'inventaire le dit sans objet pour S5M0 (DDR/SI de
  S5M1+, effort L).
- **M6 est partiel** : la matrice de clearance **par paire et par couche** est livrée par M5b (`7dea55a`)
  et c'est elle que `PCBDRC`, `PCBPOLY` et `ACTIVEROUTE` interrogent ; le reste de l'item M6 de
  l'inventaire n'est pas dans ce jalon.
- **Côté Vivi** (l'autre clone, pas mesuré ici) les cartes rapportent **52 tests + 4 phases gui-smoke
  sautés** faute de kits : c'est une absence de fixtures, pas un échec — sur BigB la même suite rend
  **4** sautés, et `gui-smoke` **0**.

**Ce qui reste ouvert.**

1. **V1 / V2 — la vérification praticien** (l'éditeur et le routeur en main sur S5M0) : bloquées sur un
   worker mort côté `vivi`, traitées séparément ; **ce jalon ne les débloque pas** et ne prétend donc pas
   que l'éditeur est *validé par l'usage*, seulement qu'il est **livré et mesuré**.
2. **Le tracé du guide à la souris** pour ACTIVEROUTE, le **via** dans une voie, et le **multi-îlots** —
   trois cartes filles naturelles, aucune n'est ouverte ici.
3. **Les pours** : reconstruction/nidification d'une zone importée, et la mesure DRC des régions.
4. **`Classes6` / `Polygons6` / origine de part** dans l'écriture `.PcbDoc`, et `comp.add`/`fp.chg` dans
   l'ECO (il manque un porteur de `.PcbLib`).
5. **M12**, et le reste de **M6**, restent hors jalon par décision de l'inventaire.

---

## 2026-11-30 (jour, 2) — gui-smoke : « right docks tabified » passe de liste EXACTE à sous-ensemble ✅

**Mandat.** Carte `t_3bf40170` (suite de la mise à jour `t_b443de34`, dépôt à `151fb46`). Aucune ligne de code
de production : le défaut était dans le **harnais**, et il produisait un faux rouge.

**Le défaut mesuré.** `scripts/gui-smoke.sh` affirmait la liste exacte des docks tabifiés de la colonne de
droite (`Assembly,Board Setup,Effective rules,Layers,Properties`). E4 avait mis cette ligne à jour en ajoutant ses
deux panneaux ; **B2** (`f34767a`, chantier `bigb/pcb-netindex`) a ajouté `Nets` et `DRC` sans y toucher. Le
binaire répondait donc juste (7 docks) et le harnais échouait quand même : **1 FAIL sur 396 checks, rc=1 sur un
code sain** — un faux rouge qui pollue tout jugement praticien lisant le rc.

**Décision, et pourquoi.** L'invariant qui vaut un échec n'est pas un **registre de noms**, c'est « chaque
panneau de droite est un onglet du MÊME strip » — ce que voit l'utilisateur et ce que garantit la chaîne de
`tabifyDockWidget` dans `gui/MainWindow.cpp:210-215`. La ligne est donc devenue un **sous-ensemble** :
`EXPECTED_DOCKS` (7 noms, `Nets` et `DRC` inclus) doit être contenu dans `tabbedDocks`. Un panneau retiré ou
sorti du strip **échoue toujours** (il quitte le sous-ensemble) ; un panneau **ajouté** apparaît désormais comme
un compteur et une liste qui bougent dans la ligne PASS au lieu d'un faux rouge. Le compteur est publié
(`7 tabs: …`) précisément pour que l'ajout se voie sans casser le rc.

Deux garde-fous, appris en éprouvant la nouvelle forme sur fixtures :

- Une réponse `query ui` morte donne des chaînes vides, et **la chaîne vide EST un sous-ensemble de tout** : sans
  contrôle du compteur, une requête échouée serait passée en silence alors que l'ancienne forme échouait. Le
  compteur est donc testé en premier (`query ui published no tabbedDocks`).
- Le détail d'un FAIL **nomme les docks manquants** (`missing 'DRC,Nets' from '…'`) au lieu de faire comparer
  deux longues chaînes à l'œil.

**Éprouvé sur fixtures** (`/tmp/docktest/run.sh`, cinq cas, avant de lancer la GUI) : 7 docks réels → PASS ;
dock inconnu en plus → PASS avec `8 tabs` ; `Nets` sorti du strip → FAIL `missing 'Nets'` ; ancienne liste à
5 docks → FAIL `missing 'DRC,Nets'` ; JSON illisible → FAIL. La forme a donc des dents, et elle ne mord plus
sur une addition légitime.

**Rejoué sur Vivi, `build/debug` du 2026-11-30 10:42** (`bash scripts/gui-smoke.sh`, run de 10:47:49) :

```
PASS | ui: right docks tabified (subset) | 7 tabs: Assembly,Board Setup,DRC,Effective rules,Layers,Nets,Properties
gui-smoke: ALL GREEN (396 checks)
RC=0
```

Compteurs bruts : **392 PASS · 4 SKIP · 0 FAIL · 396 checks**, rc=**0**. Les 4 SKIP sont inchangés et nommés par
la sortie : `pcb: canvas phase`, `pcb2: selection/inspection/filter phase`, `e4: board setup phase`,
`link: schematic↔PCB phase` — kits de référence Altium absents sur Vivi (`~/computer/pcbdoc-ref`,
`~/computer/sch-ref`). Journaux conservés : `/tmp/vikicad-smoke-logs-20261130-104749`.

**Limites.** (1) La correction ne se prouve que sur Vivi : le programmeur de BigB doit rejouer le même script
sur `main` pour confirmer 0 FAIL de son côté. (2) `query ui` ne publie que le strip **tabifié** : un dock
rangé dans une SECONDE zone de droite resterait invisible à cette ligne — c'est écrit dans le commentaire du
harnais ; le fermer demanderait que `query ui` publie aussi les docks de la zone (`separateDocks`), hors
périmètre de cette carte.

---

## 2026-11-30 — PCB-B6 / M8 : ActiveRoute — un paquet de nets routé sur un guide, mesuré avant d'écrire ✅

**Périmètre.** Carte `t_3ee03b8c`, branche `bigb/pcb-activeroute`. Dernière carte de la file, volontairement :
le verdict praticien du 2026-11-29 (`t_9fec9cf5`) classe M8 **n°6** — « utile mais plus tard, c'est un
multiplicateur au-dessus d'un routage mono-net push-and-shove solide + gloss (M7 livré), pas un fondement »
— et la marque **[non jugé]** : « un moteur de routage ne se juge pas sur la doc — à essayer sur un paquet de
nets de S5M0 ». Les prérequis étaient là (C1 `76b0461`, C2 `5b276b7`, A1, B2 `f34767a`) ; la carte a donc pu
mesurer au lieu de promettre.

**Ce qui est livré.** `core/pcb/ActiveRoute.{h,cpp}` + `ACTIVEROUTE` (`core/cmd/CommandsPcbActiveRoute.cpp`).

```
ACTIVEROUTE NET <nom> NET <nom> … GUIDE <x,y> <x,y> … [LAYER <n>]
            [MODE STOP|WALKAROUND|PUSHSHOVE|IGNORE] [GAP <mm>] [NOGLOSS]
```

Quatre décisions portent tout le reste, et chacune est une réponse à un piège mesuré :

1. **Les voies ne sont pas empilées au centre, elles sont SEMÉES sur leur propre ancrage** puis poussées
   vers l'extérieur seulement si le pas l'exige. Un empilement centré (la première version) dessine chaque
   entrée en travers de la pastille du voisin : mesuré sur le paquet réel, la voie 0 partait de
   (137.795, 56.2) pour entrer à x = 139.19, c'est-à-dire à droite du centre de D10.2. Le semis supprime le
   problème par construction, et `GAP` ne déplace que ce qui doit l'être.
2. **Le pas est demandé, jamais supposé** : `largeur_i/2 + GAP + largeur_{i+1}/2`, la largeur par
   `resolveRouteStyle` (la chaîne de `PCBROUTE`) et le GAP par `requiredClearance` (la chaîne de `PCBDRC`).
   Un pas que ni règle ni matrice ne répond est un **refus nommé** — un paquet dont les voies n'ont aucune
   distance à tenir n'est pas un paquet.
3. **Mesurer avant d'écrire, puis négocier.** Un passage de mesure sur **chaque tronçon de chaque voie**
   (`probeSegment`) précède toute écriture. En `STOP` un tronçon refusé annule **tout le paquet** : c'est
   le critère d'arrêt de la carte, et il est prouvé (mur en travers → 3 tronçons refusés, digest
   inchangé, aucun pas de journal). Avec un mode de C1 le passage de mesure est la référence et
   l'écriture négocie tronçon par tronçon ; un refus y fait annuler la transaction par l'appelant, donc
   jamais de demi-paquet.
4. **La connexion se prouve, elle ne se suppose pas** : après écriture, le ratsnest (A1) est recalculé
   **par net**. `edges=0` est la seule réponse qui vaille « la voie joint ses deux pastilles » — une piste
   écrite n'est pas une piste qui relie.

**Preuve 1 — le paquet réel de `S5M0PCBA1`** (les trois nets LED de D10 : `NetD10_1`, `NetD10_2`,
`NetD10_4`, six pastilles, six pistes ; guide `139,55.8 → 139,52.5`, couche 1). Le **même instrument**
mesure l'avant et l'après — c'est la ligne `before` de la commande, qui lit le cuivre de la carte avant de
sauter les nets déjà routés :

| | pistes | coins | longueur |
|---|---|---|---|
| route Altium d'origine | 6 | 3 | **12.5731 mm** |
| `ACTIVEROUTE` (après gloss) | 6 | 3 | **12.2026 mm** |

3 nets routés, 0 refusé, **9 tronçons mesurés / 0 refusé**, chaque voie à 0.2000 mm venant de
`PREFEREDWIDTH` de la règle `Width`, chaque voie `connected` (ratsnest `edges=0`), `PCBDRC`
**0 violation avant → 0 après** (plus proche paire 0.1016 mm, celle de la carte), **un** `UNDO` pour tout
le paquet (`journal 4 → 5`, un seul pas). Le gloss a fait 3 redressements et gagné 0.3810 mm sans un seul
refus. Rejouable : **`scripts/pcb-activeroute-proof.sh`** (15 vérifications, sortie brute à l'appui).

**Preuve 2 — le banc jouet** (`tests/test_pcb_activeroute.cpp`, 8 cas / 141 assertions) : trois nets sur
deux rangées de pastilles, chaque voie sur la largeur de la règle (0.2000 mm, vérifié sur l'entité), aucun
chevauchement (DRC 0, plus proche 0.30 mm entre deux voies de 0.2), `edges=0` par net, **un** undo qui
ramène le digest exactement ; `GAP 0.3` pousse la voie 1 de 0.0 à 0.2 mm et la voie 2 à 0.9 mm (le pas
mesuré, pas deviné) avec la carte toujours à 0 violation ; un mur d'un autre net en travers → **rien
d'écrit**, digest bit-à-bit identique, refus nommé avec les deux distances ; le même mur en `IGNORE` →
écrit et `PCBDRC` nomme ≥ 3 violations (la preuve que le mode **descend** dans `pcb/Route.cpp` au lieu
d'être lu puis jeté) ; un net à trois îlots → refusé en le nommant (« misses 2 connections »), un net déjà
complet → sauté et compté ; et la géométrie seule : mitre exacte à 90° des deux côtés, guide qui revient
sur lui-même ou tourne trop sec → refus nommant le sommet.

**Compteurs.** Suite complète en debug : **768 cas · 759 verts · 9 sautés · 19 125 assertions · 0 échec**
(avant : 760 / 751 / 9 / 18 982) — +8 cas, +143 assertions, aucun cas vert devenu rouge.

**Écarts nommés.** (1) Le guide est une **polyligne de coordonnées** : le tracé à la souris dans le canevas
n'est pas branché sur ce moteur (le geste interactif demanderait sa carte — la commande, elle, est
pilotable, rejouable et prouvable). (2) **Pas de via** : un paquet est routé sur une seule couche ; changer
de couche par voie est une décision de pile par voie, pas de clearance. (3) **Une connexion par net** : un
net dont le cuivre est en trois îlots est refusé, jamais routé à moitié. (4) **Hors carte, et dit** : pin
swapping, contrôle de méandre, paires différentielles (une paire déclarée est refusée, la router comme deux
voies indépendantes étant exactement l'échec que R1 décrit) — chacun demanderait sa carte. (5) Les
**queues** (pastille → corridor) sont droites : la rivière est la forme, les queues ne font que la
rejoindre.

**État final.** Branche `bigb/pcb-activeroute` (`9cc393d` le code et les tests, `8dbfad5` la doc et le
script de preuve), fusionnée dans `main` sans conflit : `origin/main` = **`d939170`**. Suite verte en
debug **et** en release sur l'arbre fusionné (mêmes compteurs : 768 · 759 · 9 · 19 125 · 0).

---

## 2026-11-30 — PCB-B5 / M9 : les dimensions de pad par couche, et un DRC qui mesure la couche ✅

**Périmètre.** Carte `t_252cd35b`, branche `bigb/pcb-padstack`. Verdict praticien du 2026-11-29
(`t_9fec9cf5`) : **M9 classe n°5**, « utile, rare (≤1×/projet, parfois 0) mais bloquant quand ça
arrive » — avec la reformulation qui est le mandat : « le cas fréquent n'est pas la forme exotique :
c'est **mêmes formes, dimensions différentes par couche** (antipad, thermal relief surface/plan) ».
Donc pas de Crosspad exotique (KiCad #8182) : le pad annulaire qui n'a pas le même diamètre sur le plan
que sur la surface.

**Mesuré d'abord, sur les deux cartes de référence** (le mandat l'exigeait : « mesurer, citer, ne pas
supposer »). `Pads6` : sous-record 5 de 171 octets, mode de pad à l'octet 62 (`0` simple, `1`
top/middle/bottom, `2` full stack) ; sous-record 6 = table 29 couches de 651 octets (X 0..115,
Y 116..231, formes 232..260, bloc de perçage depuis 275 ; les 596 premiers octets sont ceux que lit
KiCad 9 `APAD6::APAD6` / `APAD6_SIZE_AND_SHAPE`, juge tiers du format).
**S5M0PCBA1 : 202 pads — 148 simples, 2 top/middle/bottom, 52 avec la table, et AUCUN pad n'énonce une
dimension différente par couche** (la table des 52 répète la taille du dessus). PCBB1 : 223 pads,
24 tables, 0 différence. Les 5 pads qui diffèrent vraiment (2 sur A1, 3 sur B1) diffèrent en **forme**
par couche (haut rect / milieu cercle / bas rect, tailles égales).

**Ce que ça change dans la conception.** Le modèle ne stocke que les entrées qui **diffèrent** du
dessin (une table qui répète le dessin n'est pas de l'information, et l'écrire ferait bouger un digest
pour rien) ; la table de **formes** est lue et **comptée**, pas appliquée — le mandat porte des
dimensions, et l'écart est nommé dans un warning d'import, jamais silencieux.

**Livré.**

* `core/pcb/PadStack.{h,cpp}` — `PadShape`/`PadSize`/`PadFrame`, `padGeometry()` (l'outline, extrait du
  lecteur : une seule réponse à « ce pad sur cette couche »), `padFrame()` son **inverse** (centre,
  rotation, forme, taille) pour bâtir une autre couche sans stocker une seconde copie du placement, et
  la table par couche (taille, antipad, thermique spoke+gap) en **une** clé d'extension sur l'entité
  (`pcb.padstack`). Une table vide = la clé ABSENTE, donc un pad d'avant M9 est le même document,
  digest compris. Clé `INNER` (0) = toutes les couches intérieures : le « mid » d'Altium, une entrée au
  lieu de trente.
* `core/io/PcbDocPadStack.{h,cpp}` — le décodeur, testable sur les octets réels ; l'importeur l'appelle
  pour chaque pad et n'écrit une table que si elle dit autre chose que le dessin. `PcbDocStats` gagne
  `padInnerTables`, `padStacks`, `padShapeDiffs`, `padStacksUnreadable`, et `PCBINFO` les imprime.
* `core/pcb/Drc.cpp` — la clearance mesure chaque objet **tel qu'il est sur la couche considérée**
  (`objOnLayer`, cache par objet et par couche) ; `probeSegment` et `blockingCopper` (le sondeur et la
  liste d'obstacles du routeur) passent par la même géométrie, sinon le routeur validerait un passage
  que le DRC refuse. Deux compteurs (`padsWithStack`, `clearancePerLayer`) rendent visible un chemin
  mort. Le raccordement au plan est stocké et rapporté, **pas mesuré** (le cuivre d'un plan est un pour,
  lu comme une enveloppe).
* `core/cmd/CommandsPcbPadStack.cpp` — `PCBPADSTACK <pad> [SIZE|ANTIPAD|THERMAL|RESET|JSON]`, **une
  transaction sur une entité** (un UNDO défait la commande entière ; une commande qui ne change rien ne
  commit rien). Refus nommés : couche non cuivre, couche que la carte ne porte pas, couche où le pad est
  **dessiné** (son cuivre y EST le dessin — sauf pad traversant 74), dimension absurde, raccordement
  plan sur une couche sans cuivre, et `ANTIPAD`+`THERMAL` sur la même couche (une couche est vidée ou
  raccordée).

**Preuve.**

* `S5M0PCBA1` : digest **6d3805503dca1e58…** (1519 entités) et `PCBDRC` **identiques** à avant la
  carte — largeur 400 objets / 0 violation ; clearance 709 objets, **131 075 paires**, 0 violation,
  plus proche 0.1016 mm ; 38 pads traversants, 293 pours non mesurés. `S5M0PCBB1` : **6f0512e404ab4d2c…**
  inchangé. Le refactor de géométrie est donc bit-à-bit le lecteur qu'il remplace.
* Violation **provoquée puis corrigée** : `PCBPADSTACK VREG_5V.02 SIZE TOP=3.0x3.0` → **6 violations**,
  toutes sur ce pad et cette couche, détail « (the pad's per-layer copper is what was measured) »,
  `pad stack 1 pad(s) with a per-layer table; 393 pair(s) measured with the layer's own copper` ;
  `RESET` ramène le rapport et le digest à l'état initial.
* Tests : 9 cas / 228 assertions (`tests/test_pcb_padstack.cpp`) — aller-retour `padGeometry`↔`padFrame`
  sur les 4 formes et plusieurs rotations, décodeur sur la table réelle (mode 0/1/2, forme comptée,
  longueur inconnue refusée), jouet à 3 couches (violation sur MID1 seulement, puis corrigée, puis
  table jetée), refus nommés, un UNDO, aller-retour `.vkd`, refus de l'export `.PcbDoc` d'une table que
  le record n'énonce pas, et les deux cartes de référence (sautés si les kits sont absents).
* Suite complète : **760 cas · 751 verts · 9 sautés · 18 982 assertions · 0 échec** (avant : 751/742/9/
  18 744) — +9 cas, +238 assertions.

**Écarts nommés.** (1) La table des **formes** par couche n'est pas appliquée (dimensions seulement) :
2 pads sur A1, 3 sur B1 sont concernés et le warning le dit. (2) Le raccordement au plan (antipad /
thermique) est du modèle, des commandes et du rapport, pas une mesure : le DRC ne lit pas le cuivre des
plans (pours = enveloppes). (3) Rien n'a été mesuré sur une carte à plan interne : les deux références
sont bicouches — le cas « dimension différente entre surface et plan » est prouvé sur un banc d'essai à
trois couches, pas sur S5M0. (4) L'export `.PcbDoc` ne sait pas ÉCRIRE une table : la table venue du
fichier est portée par ses propres octets (Pads6 sous-record 6, inchangés), mais une table que
l'utilisateur a modifiée n'a pas de porteur — l'export **refuse en la nommant** (`EXPORTPCBDOC`,
`patchPad`) plutôt que de livrer un fichier qui contredit la carte ; `RESET` est la sortie.

**État final.** Branche `bigb/pcb-padstack` (`3bac35d` le code, `06e0d6f` le rapport et les docs),
fusionnée dans `main` sans conflit : `origin/main` = **`7c01ff5`**. Suite verte en debug et en release
sur l'arbre fusionné.

---

## 2026-11-30 — PCB-B4 / M11 : l'ECO schéma→PCB, statut par entrée et application partielle ✅

**Périmètre.** Carte `t_993bdced`. Verdict praticien du 2026-11-29 (`t_9fec9cf5`) : **M11 classe n°3**,
5-10×/semaine, avec la reformulation qui commande le reste : « le cœur = **statut par entrée** +
**application partielle** ; les catégories configurables sont du confort secondaire ». L'exemple vécu :
« rejouer proprement une mise à jour schéma→PCB partielle — j'accepte les nouveaux nets, je refuse le
re-placement ».

**L'état mesuré d'abord, pas supposé.** `NETLIST CROSS <sch>` existait (S5) et rend déjà un diff net par
net : compteurs, divergences par nom, renommages, pads inexpliqués. `XLINK` en est la vue depuis les
dessins. Mais c'est un **rapport** : aucun identifiant par changement, aucun statut, aucune pièce /
empreinte / valeur / contrainte, et rien à appliquer. Mesuré sur S5M0PCBA1 : 36 nets vs 32, 22
renommages, 5 nets propres à la carte, 9 propres au schéma, 4 divergents. Le diff exploitable **n'existe
donc pas** : il est construit, sur les deux mêmes constructeurs (`sch::Netlist`, `pcb::Connectivity`),
et l'ECO est ce qui agit dessus.

**Ce qui est livré.**

* `core/pcb/Eco.{h,cpp}` — le diff et l'application, sans GUI : `buildEcoDiff(sheet, board)` rend une
  entrée par changement, chacune avec un id **lisible et stable** (`net.add:N$9`, `net.rm:NetD7_2`,
  `net.ren:NetC7`, `net.chg:GND`, `comp.add:C99`, `comp.rm:C105`, `comp.desig:VREG-5V`, `fp.chg:C1`,
  `val.chg:R1`, `con.add:width/net/+3V3`), sa **raison de refus calculée avant tout apply**, et
  `applyEcoEntry(doc, entry)` qui ouvre **sa propre transaction**.
* `core/cmd/CommandsPcbEco.cpp` — `ECODIFF [<sch>] [JSON]`, `ECO [JSON]`, `ECO APPLY <id>…|ALL`, `ECO
  SKIP <id>…|ALL`. La session est portée par `CommandContext::eco()` (comme le masque et la
  cross-sélection : état de session, jamais dans le `.vkd`).
* **Les refus sont nommés, pas génériques** : un `net.rm`/`comp.rm` dont le cuivre est routé refuse en
  comptant les objets et en renvoyant à `PCBTRACKDEL` (même règle que `ALIGN` : on refuse plutôt que de
  déchirer) ; un `net.ren` refuse dès qu'une règle est visée `InNet('<ancien nom>')` — il la re-ciblerait
  silencieusement sur rien ; `comp.add` et `fp.chg` refusent toujours en disant pourquoi (les pads d'une
  pièce viennent d'une empreinte `.PcbLib`, qu'aucun document ici ne porte).
* **`val.chg` est comparé seulement si les DEUX côtés énoncent une valeur.** Components6 n'écrit que
  `PATTERN` : sur une carte importée d'un `.PcbDoc`, aucune entrée de valeur n'est inventée, et le
  rapport le dit une fois (« the board states no value for 48 of its 48 component(s) »).
* **Un net dont la seule divergence est une pièce déjà portée par une entrée `comp.*` n'est pas
  répété** ; la liste des non-répétés est imprimée en `note:`. Sur S5M0PCBA1 cela retire le
  `net.chg:+5V_reg` que la paire `VREG-5V`/`VREG_5V` explique déjà.
* Deux pièges **mesurés** pendant l'écriture : (1) le schéma S5M0 écrit le bloc `PICKIT` alors que ses
  propres broches portent `PicKit` — comparer les pads en texte rendait une divergence qui n'existait
  que dans le lecteur ; les jeux de pads se comparent donc par **clé** (désignateur majuscules, zéros de
  tête retirés, le contrat de `pcb/Connectivity.h`) et s'affichent avec l'orthographe de chaque côté ;
  (2) un appariement de désignateurs par jeu de pads identique n'est accepté que s'il est **unique des
  deux côtés** — sinon `comp.add` + `comp.rm` séparés, ce qui est le cas de `VREG-5V` (4 broches) contre
  `VREG_5V` (3 pads).

**Preuves.**

* `tests/test_pcb_eco.cpp` — 8 cas, 172 assertions : les trois changements (net ajouté, pièce retirée,
  valeur changée) donnent **exactement 3 entrées** ; `ECO APPLY net.add:SIG` laisse **2 pads changés et
  rien d'autre** (instantané de tous les tags, table de composants et modèle de conception comparés
  octet pour octet) et les deux autres entrées gardent leur statut et leur raison ; `APPLY ALL` applique
  la valeur et **refuse** la suppression routée, puis **un** `UNDO` défait la valeur sans toucher au net ;
  un renommage refusé par une règle `InNet('OLD')` devient applicable quand la règle disparaît ; une
  directive de largeur (M5c) devient une règle du set `eco` et la **seconde** exécution du diff n'en
  parle plus.
* Suite complète : **751 cas · 742 verts · 9 sautés · 18 744 assertions · 0 échec** (avant : 743 / 734 /
  9 / 18 568 ; +8 cas, +176 assertions).
* Référence S5M0PCBA1 (`ECODIFF` entre le `.SchDoc` et le `.PcbDoc` importés) : **46 entrées** — 9 net
  ajouté, 5 retiré, **22 renommé** (les compteurs exacts de `NETLIST CROSS`), 3 changé, 1 composant
  ajouté, 6 retiré — dont **26 applicables en l'état** ; deux exécutions → mêmes identifiants
  (sha256 de la liste `aeb1b82d…`, identique).
* `ECO APPLY ALL` sur une copie de la carte : **26 appliquées · 20 refusées**, `PCBDRC` **0 violation
  avant et après** (largeur 400 objets ; clearance 709 → 720 objets, 131 075 → 135 390 paires) : aucune
  violation introduite silencieusement.

**Ce que cette carte ne fait pas, nommé.** Une suppression de pièce routée est refusée, jamais exécutée
(il faut dérouter puis rejouer) ; `comp.add` et `fp.chg` demandent une empreinte, donc un import
`.PcbLib` qui n'existe pas encore ; le diff est un **instantané** — appliquer une entrée peut changer
l'appariement des suivantes, et c'est `ECODIFF` rejoué qui le dit.

---

## 2026-11-30 — PCB-B3 / M2 : aligner et distribuer la sélection SANS casser le câblage ✅

**Périmètre.** Carte `t_29f8cb5a`. Verdict praticien du 2026-11-29 : **M2 classe n°2** — « 4 colonnes
d'aplomb : 2 frappes vs ~20 repositionnements », 10-20×/semaine — avec la nuance qui commande tout :
« l'alignement doit préserver les fils connectés, sinon contre-gain ». KiCad 9 ne l'a pas (issue #6769
encore ouverte) : un des rares points où être supérieur ne demande pas de rattraper un concurrent.

**Ce qui est livré.**

* `core/edit/Arrange.{h,cpp}` — le plan et l'écriture, sans GUI et sans souris : `ALIGN
  LEFT|RIGHT|TOP|BOTTOM|CENTER-H|CENTER-V` et `DISTRIBUTE H|V [CENTERS|EDGES] [GAP mm]`. Le sujet est
  la sélection résolue en **composants** (`sch.comp`, `pcb.comp`, ou l'attribut `DESIGNATOR` d'un INSERT
  pour un symbole `SYMBOL`) : cliquer une broche déplace la pièce. Référence = l'**extrême** dans la
  direction (ou le centre de la boîte de la sélection pour les deux modes `CENTER-*`), et le mode de
  distribution employé est **toujours imprimé** — rien n'est implicite.
* `core/cmd/CommandsArrange.cpp` — les deux verbes dans le `CommandProcessor` unique (CLI `--exec`, IPC
  `connect exec`, barre de commande de la fenêtre) ; `REFS <ref> …` pour un appelant headless, la
  sélection croisée de M3 quand le canevas n'a rien sélectionné, une seule transaction donc **un undo**.
* **La préservation du câblage est une mesure, pas une intention** : (1) les sommets de fil qui tombent
  exactement sur la pointe d'une broche déplacée **suivent** (tolérance `sch::kCoincidentTol`, celle du
  netlist) — le fil s'étire ; (2) le déplacement est écrit **dans la transaction**, puis la signature
  `ref.broche → net` est **recalculée** (`sch/buildNetlist`) ; (3) si elle a changé, **ROLLBACK** et
  refus qui **nomme** les broches, l'ancien net et le nouveau. Il n'y a donc pas de « je crois que ça
  casse » : égalité de signature (écrit) ou différence nommée (rien n'est écrit).
* **Carte** : les nets y sont des étiquettes, le juge est la **topologie du ratsnest** (`pcb/Ratsnest`,
  PCB-A1) — par net : objets / îlots / connexions manquantes, **jamais les coordonnées** (un ratsnest
  qui suit la pièce n'est pas une rupture). L'origine `Components6` suit la pièce (même règle que
  `REPOSITION`). Limite nommée : le cuivre attaché ne suit pas — déplacer une pièce avec son cuivre,
  c'est `PCBDRAG` puis re-routage.
* `Keymap` — les **six** combinaisons d'Altium, lues sur la page du **schéma**
  (`shortcut-keys/schematic-editors`, page distincte de celle du PCB, désormais citée comme seconde
  source) : `Shift+Ctrl+L/R/T/B` (aligner par bord) et `Shift+Ctrl+H/V` (espacer). Elles sortent des
  écarts ; `CENTER-H`/`CENTER-V` n'ont **pas** de combinaison Altium (la page en imprime six et aucune
  ne centre) et restent des commandes. `KEYS` : **39 actions · 30 liées · 9 écarts · 0 problème**.

**Preuves.**

| Mesure | Valeur |
|---|---|
| Suite complète (`build/debug`) | **743 cas · 734 verts · 9 sautés · 18 568 assertions · 0 échec** (baseline `1a86297` : 733 / 724 / 9 / 18 406) |
| `tests/test_sch_align.cpp` | **12 cas**, 144 assertions : arêtes gauches à 1e-9, Y intacts, `CENTER-H` = centre de la sélection, écarts de centres à **1e-6**, `EDGES` sur des corps de **deux largeurs différentes**, `GAP 5` ancré au premier, netlist comparée avant/après, refus nommé (`R1/2`, `R2/1`, `NetC1`) sans rien écrire, carte : cuivre attaché → refus nommé / rien de routé → écrit avec topologie identique, **un undo par commande**, et un second `ALIGN` sans effet n'ouvre aucune étape |
| Gestes (`scripts/sch-align-gestures.sh`) | 4 pièces + 2 fils : **18 lignes / 151 caractères tapés** à la main (4 `MOVE` + 3 `STRETCH` d'extrémités de fil) contre **2 lignes / 24 caractères** (`SELECT …` + `ALIGN LEFT`) — même état final, netlist identique ; **sans** les `STRETCH`, la netlist casse : le contre-gain est mesuré |
| Carte de référence `S5M0PCBA1` (32 nets, 685 objets de cuivre, 0 net incomplet) | `ALIGN LEFT` sur D9+D10 **refusé** en nommant `+5V_reg` et `NetD8_4` (1 → 2 îlots, 1 connexion manquante) |

**Pièges.**

* **Le chiffre de la carte (SA, « ~20 → 2 ») n'est pas mesurable sur vikicad** : `SPEC-ergonomie-schema.md`
  §6 le dit — la pose au clavier y est encore « non mesurée ». Mesurer les **lignes soumises et les
  caractères tapés** (règle §1 de la même spec) est ce qui existe, et ça donne 18 → 2 ; prétendre avoir
  mesuré des gestes de souris qu'on ne sait pas piloter aurait été un chiffre inventé.
* **Une pointe de broche n'est pas un sommet de fil ordinaire** : sans le suivi des sommets, `ALIGN`
  détache les fils et la netlist change — c'est exactement le contre-gain nommé par le praticien, et le
  harnais le prouve en retirant les `STRETCH` (netlist cassée).
* **Le digest du ratsnest n'est pas la bonne signature** : il contient les coordonnées, donc déplacer
  une pièce **non routée** le fait bouger sans rien casser. La signature retenue est la topologie
  (objets / îlots / arêtes par net) ; c'est ce qui distingue « ça a bougé » de « ça s'est détaché ».
* **`ok:true` ne dit rien** : une commande annulée répond `ok:true` (le contrat d'`issue #12` ne
  transforme en erreur qu'une annulation **muette**), donc les tests prouvent un refus par sa phrase
  **et** par le dessin inchangé, jamais par le drapeau.

---

## 2026-11-30 — PCB-B2 / M10 : l'index de connectivité VIF, l'arbre Nets, le cross-probe, la liste DRC cliquable ✅

**Périmètre.** Carte `t_bbb60fdb`. Le verdict praticien du 2026-11-29 classait M10 **n°1 des sept manques
restants** — « "Où passe NET13" = des dizaines de fois par jour » — et laissait la faisabilité du « vif »
en **[non jugé]**. Cette carte répond aux deux : l'index existe, il est interrogé comme un arbre, et il
reste juste **sans reconstruction**.

**Ce qui est livré.**

* `core/pcb/NetIndex.{h,cpp}` — nets → objets/pastilles/composants **et l'inverse**, construit depuis les
  mêmes tags `pcb.*` que `pcb/Connectivity` (règle d'appartenance et règle de comptage copiées exprès :
  les anneaux de perçage et la soie sont tagués mais ne sont pas du cuivre ; un composant est un
  designator porté par des entités, dédoublonné comme `inspectComponent`). Digest `sha256:` sur le contenu
  entier, objets triés par id pour que **deux chemins donnent le même digest**.
* `core/doc/Document` — un **journal de changement borné** (8192 entrées) : `revision()` et
  `entityChangesSince(since, ids)`. Écrit aux trois entonnoirs de mutation (`addEntity`, `removeEntity`,
  `endModify`) **et** au rejeu `applyInverse`/`applyForward` — un undo est un changement comme un autre.
  La fonction **refuse** de répondre quand la révision demandée est sortie du journal : jamais de delta
  partiel présenté comme complet.
* `PCBINDEX [NET <nom>|COMPONENT <ref>]` — la commande, sans aucun verbe de reconstruction : demander est
  ce qui met à jour. Elle imprime les compteurs, le digest, et **le coût chiffré** de la dernière mise à
  jour (`patched`/`rebuilt`, µs, entités relues) plus le coût d'un build complet.
* Dock **Nets** (`gui/panels/NetPanel`) — arbre `Nets (32)` / `Components (48)`, recherche qui filtre et
  ouvre les branches, double-clic = cross-probe : net sélectionné + surligné des deux côtés du lien (E5),
  vue cadrée sur sa boîte ; composant → `applyCrossSelection` ; objet → sélection + cadrage. Sens inverse :
  un clic sur le canevas dont les objets partagent un net sélectionne sa ligne (sans réémettre).
* Dock **DRC** (`gui/panels/DrcPanel`) — `DrcViolation` porte désormais `idA`/`idB` ; `PCBDRC` publie son
  rapport dans le `CommandContext` et le dock liste `Check | Nets | Rule | Mesuré/requis | Objects` ;
  double-clic sur une ligne = sélection + cadrage des objets fautifs. **Le texte de `PCBDRC` est inchangé.**
* `query ui` publie `nets` (net sélectionné, entrée de recherche, lignes, digest, coût) et `drc` (lignes
  avec ids). Deux verbes pilotent les panneaux headless, sur le modèle de `anim` : `nets show|expand|
  filter TEXT|activate net|component|object KEY` et `drc show|row N` — `activate` appelle **le slot que le
  signal de double-clic appelle**, ce n'est pas une seconde implémentation.

**Le chiffre du « vif » (la question laissée ouverte).** Sur `S5M0PCBA1` — 1 519 entités taguées, 32 nets,
202 pastilles, 528 objets cuivre :

| opération | coût mesuré |
|---|---|
| reconstruction complète de l'index | **3,7 ms** (debug) · **1,1 ms** (release) |
| delta après `PCBROUTE` de 3 segments (`traceRoute`) | **7 µs** (release) · 19–27 µs (debug), 5 entités relues |
| delta après `PCBTRACKDEL NET NetD10_1` dans la fenêtre (`query ui`) | **2 entités relues, rescan=false** |
| digest après delta vs digest d'une reconstruction complète | **identiques** (assertion du test) |

Le vif est donc **tenable et prouvé** : ~140× moins cher qu'une reconstruction, et le résultat est
bit-à-bit celui d'une reconstruction. Le repli est nommé : si le journal ne couvre plus la révision
demandée (plus de 8192 mutations depuis le dernier sync), `sync()` reconstruit **et le publie**
(`lastUpdateRescan`), cas testé avec 9 000 ajouts.

**Piège corrigé au passage.** `NetPanel::refresh()` appelle `sync()` à chaque interaction ; un appel
**sans travail** écrasait les compteurs de la dernière mise à jour (`0 entité relue`) et la preuve devenait
illisible — le harnais a mesuré exactement ça (`0 entité(s) relue(s)` alors que le digest avait changé).
Séparé en `lastSyncMicros` (le coût de l'appel) et `lastUpdate*` (le dernier travail réel).

**Limite nommée.** L'index est l'image des **entités** : un composant déclaré dans `Components6` sans
aucune entité portée n'apparaît pas dans l'arbre (48 designators distincts sur les 49 enregistrements de
`S5M0PCBA1`).

**Preuves.** `tests/test_pcb_netindex.cpp` — **5 cas / 3 547 assertions** : comparaison **exhaustive** de
l'index avec `PCBINSPECT NET` sur **tous** les nets des deux cartes de référence (compteurs, `padRefs`,
ids d'objets) et avec `PCBINSPECT <composant>` sur **tous** les designators, dans les deux sens ; vif après
route et après undo (digest == rebuild) ; `PCBROUTE` par le processeur de commandes ; repli nommé ; ids de
violation DRC. `scripts/pcb-b2-netindex-gui.sh` sous Xvfb — **30 vérifications, 0 échec** : panneau et
commande partagent le même digest, mutation + undo suivis sans reconstruction, recherche `NetD` (17 lignes
sur 32), cross-probe (écart de centrage **0,000 mm**), 360 violations listées avec `idA=679` et le clic de
la ligne sélectionnant exactement cet objet ; **4 captures** (arbre ouvert, recherche, vue centrée, liste
DRC). Suite complète : **733 cas / 724 verts / 9 sautés / 18 406 assertions / 0 échec** (debug et release).

---

## 2026-11-30 — PCB-C2 : `Ctrl+Shift+G` glosse EN DIRECT pendant le routage, et `Tab` élargit le scope ✅

**Périmètre.** Carte `t_b7449f3d`. `PCBGLOSS` existait (M7 : retracing d'une **sélection**), mais
`docs/KEYMAP.md` portait `Ctrl+Shift+G` comme **écart assumé** — « le glossing existe comme commande
sur du cuivre posé, pas comme réglage du routeur en cours ». Or c'est le geste Altium que Lex
utilise en sortant d'un virage : on route, on glosse, on continue. La carte supprime l'écart.

**Ce qui est livré.** `Ctrl+Shift+G` **pendant** un `PCBROUTE` envoie le mot-clé `GLOSS` au geste
en cours ; le canevas ne connaît toujours aucune combinaison (il lit la table), et la ligne de
`core/cmd/Keymap.cpp` passe de `gap` à `implemented` (portée « geste », comme `Shift+R`). Le gloss
appelle l'algorithme de M7 (`pcb/Gloss.h`) sur **le cuivre que ce geste a posé** : la route n'est
pas interrompue — net, couche, largeur, mode d'angle, mode de conflit et point atteint inchangés,
le clic suivant pose le segment suivant — et l'écart, lui, est mesuré. `Tab`, **tant que le gloss
est la dernière chose faite**, élargit le scope dans l'ordre d'Altium et reboucle :
`ROUTE` (le cuivre du geste) → `NET` (tout le net sur la couche du routage) → `LAYERS` (toutes ses
couches) → `ROUTE`. Le scope est écrit dans le prompt (`… · gloss NET (Tab widens)`), donc lisible
par `query ui`. `PROPERTIES` rouvre le panneau des propriétés pendant la route : la surcharge de
`Tab` est échappable, et poser un segment rend `Tab` à son métier d'avant.

**Le journal, coupé exprès.** Le cuivre posé jusqu'ici est **validé avant** le gloss, qui tourne
dans sa propre transaction : **un seul `UNDO` ramène le tracé tel qu'il a été dessiné** (digest
identique), un second enlève la route. C'est le seul cas où un `PCBROUTE` coûte plus d'un `Ctrl+Z`,
et c'est écrit dans le rapport. `Échap` reste ce qu'il était — il abandonne la **route entière** —
via un `Command::onCancel` ajouté au processeur : `cancelActive()` ne traversait pas `onInput`, et
sans ce crochet la carte aurait laissé du cuivre derrière un geste annulé (mesuré, puis corrigé).

**Piège corrigé au passage.** `QWidget::event()` donne `Tab` à la **chaîne de focus** avant
`keyPressEvent` : la touche n'arrivait jamais au canevas, donc le `Tab` d'Altium (propriétés *et*
scope de gloss) était mort dans la fenêtre alors qu'il marchait dans le code. `CanvasWidget::event`
demande d'abord la table, **seulement** quand une route tourne ; hors geste, `Tab` navigue comme
avant. La preuve est une touche réellement enfoncée sous Xvfb.

**Preuves.** `tests/test_pcb_gloss_live.cpp` — **7 cas / 136 assertions**. Corridor de synthèse :
4 segments / 2 coins / 10,600 mm → **1 / 0 / 10,018 mm**, la route continue et pose le segment
suivant (largeur et couche vérifiées sur l'entité), un `UNDO` ramène le tracé dessiné, un second
l'enlève. `Tab` : le nombre de pistes de **chaque couche** prouve l'ordre `ROUTE → NET → LAYERS`
(la couche 32 d'un même net n'est touchée qu'au 2ᵉ `Tab`), `PROPERTIES` rouvre le panneau, et
`Échap` après un gloss ramène le digest d'avant le premier segment. Refus nommés : gloss sans
segment posé, mot de scope inconnu (digest inchangé, route vivante). Ligne de table `Implemented`
avec `Ctrl+Shift+G`, `KEYS pcb.route.gloss` qui dit `status : implemented` (et plus `gap`), et
l'entrée `{"status":"gap","key":""}` d'un `keymap.json` semé avant la carte **n'éteint plus la
touche**. Sur **`S5M0PCBA1`** : route réelle dans le couloir prouvé par E3 (pad D10.1 →
R114.1, deux virages en angle) puis `Ctrl+Shift+G` → **4 → 1 segment, 2 → 0 coin,
4,545 → 4,080 mm (−0,465 mm), `PCBDRC` 0 → 0**, ancres préservées, un `UNDO` ramène le tracé
dessiné, un second l'enlève. Côté fenêtre : `scripts/pcb-c2-gloss-gui.sh` (Xvfb, socket et keymap
privés, unité systemd par exécution) — `ctrl+shift+g` **réellement tapé** dans la fenêtre :
4 segments / 2 coins / 4,533 mm → **1 / 0 / 4,085 mm** mesurés sur `query entities`, `PCBDRC`
0 violation (399 objets largeur), `Tab` ×3 lu dans le prompt, `UNDO` ramenant le digest d'avant le
gloss, `KEYS` à `0 issue(s)`, menu Route avec l'entrée active. **41 vérifications, 0 échec.**
Suite complète : **728 cas · 719 verts · 9 sautés · 14 857 assertions · 0 échec** (avant :
721 / 712 / 9 / 14 721 — les 7 cas neufs ajoutent 136 assertions, rien d'existant n'a été
affaibli), en debug et en release ; rejouée sur `main` après fusion. Fusionné (`efe032a`,
merge `--no-ff` de `bigb/pcb-gloss-live`, `5b276b7`) et poussé sur `main`.

**Limites nommées** (dans le code, pas seulement ici) : le gloss d'un geste ne voit que le cuivre
du geste tant qu'on n'a pas élargi le scope ; `Tab` n'est le scope de gloss que tant que le gloss
est la dernière action (ensuite il redevient `PROPERTIES`) ; hors geste la touche ne fait rien et
`PCBGLOSS` reste la commande de sélection ; un geste glossé coûte plus d'un `Ctrl+Z`, et les
étapes annulées par `Échap` restent **refaisables** par `REDO` jusqu'à la commande suivante.

---

## 2026-11-30 — PCB-C1 : `Shift+R` cesse d'être un écart — quatre modes de conflit, un vrai push ✅

**Périmètre.** Carte `t_6574d75e`. `docs/KEYMAP.md` portait `Shift+R` comme **écart assumé**
(« pas de push-and-shove »). C'est la fonction qui manque le plus à la mémoire musculaire de Lex au
routage ; la carte la place comme **fondement** (M8 ActiveRoute n'en serait qu'un multiplicateur).

**Ce qui est livré.** `pcb::ConflictMode {Stop, Walkaround, PushShove, Ignore}` dans
`core/pcb/Route.h`, porté par `RouteRequest::conflict` et par l'option
`PCBROUTE CONFLICT STOP|WALKAROUND|PUSHSHOVE|IGNORE`. La touche `Shift+R` est **une ligne de table
implémentée** (`cmd/Keymap.cpp`) : le canevas l'envoie au geste comme le mot-clé `CONFLICT NEXT`,
qui cycle dans l'ordre d'Altium, et le mode courant est écrit dans le prompt — donc lisible par
`query ui` sans capture. **`STOP` reste le défaut** : aucun comportement existant ne change par
surprise (la table de 14 commandes d'édition et les 713 cas de la suite d'avant restent verts).

**Le shove est mesuré, pas espéré.** `pcb::blockingCopper` (dans `pcb/Drc.h`) rend les objets qui
gênent **avec leur `EntityId`**, par la même chaîne et la même distance que `probeSegment`. Le
routeur décale la piste obstacle **perpendiculairement** de `required − measured` (+0,1 µm de
sécurité), ses deux extrémités restant ancrées : la géométrie devient `A → A+n·d → B+n·d → B`
(deux épaulements, mêmes nœuds). La géométrie prévue est sondée **avant** d'être écrite (les objets
du même net sont ignorés par la sonde, donc l'obstacle ne se gêne pas lui-même) ; si la sonde du
segment échoue encore après le déplacement, l'obstacle est **remis en place** et le refus nomme
l'objet et la règle. Rien n'est écrit tant que le résultat n'a pas été mesuré.

**Le contournement.** `WALKAROUND` calcule de quel côté l'ensemble bloquant s'étend le moins
(`pad = rayon + GAP + largeur/2`), décale la course de cette valeur et la rejoint par deux raccords
à angle droit ; **chaque morceau est sondé avant que le premier ne soit écrit**, et un morceau qui
refuse retire ceux déjà posés. Un détour de plus de 25 mm est refusé plutôt que dessiné.

**Preuves.** `tests/test_pcb_pushshove.cpp`, **8 cas / 114 assertions** : `STOP` refuse et le digest
ne bouge pas ; `PUSHSHOVE` décale de **0,0501 mm** (0,2 requis − 0,15 mesuré + 0,1 µm), les deux
extrémités de l'obstacle sont inchangées au chiffre près, et `PCBDRC` redonne **0 violation** ; un
shove impossible (un pad à 0,225 mm derrière la piste) est refusé **en nommant `THIRD` et la
distance requise**, avec digest et sommets identiques ; `WALKAROUND` fait trois morceaux à
0,6251 mm du pad **sans le déplacer**, `PCBDRC` 0 ; `IGNORE` écrit et `PCBDRC` compte exactement
**1** violation (il en comptait 0 avant) ; la ligne de table est `Implemented` avec `Shift+R` et
l'entrée `{"status":"gap","key":""}` d'un `keymap.json` semé avant la carte **n'éteint plus la
touche** ; sur **`S5M0PCBA1`** (site trouvé par balayage déterministe, pas codé en dur) un segment
refusé en `STOP` **déplace une vraie piste** en `PUSHSHOVE`, `PCBDRC` reste à 0 violation, et un
seul `UNDO` ramène le digest et les sommets. Côté fenêtre : `scripts/pcb-c1-conflict-gui.sh`
(Xvfb, socket privé, IPC) lit dans `query ui` le menu Route « Cycle the conflict resolution mode
Shift+R » **actif**, le mode dans le journal du canevas, et vérifie que `UNDO` ramène le digest.
Suite complète : **721 cas · 712 verts · 9 sautés · 14 721 assertions · 0 échec**, en debug et en
release ; rien d'existant n'a été affaibli. Fusionné et poussé, `origin/main = 2d7c5f8`.

**Le piège qui a failli rendre la carte vide de sens.** Le fichier `~/.config/VikiCAD/keymap.json`
est la **vérité de l'application**, pas la table compilée : semé avant cette carte, il contenait
`{"action":"pcb.route.conflict","key":"","status":"gap"}`, et `loadFile` traite `"key":""` comme un
débrayage explicite. La ligne aurait donc été implémentée dans le code et **morte dans la fenêtre**.
Règle ajoutée : une entrée qui dit elle-même `status: gap` est ignorée quand la table livrée
implémente désormais la ligne ; `"unbind"` (ou une entrée sans `status`) reste la façon de refuser.
Mesuré : avant, `query ui` ne montrait aucun menu de conflit ; après, la ligne y est.

**Limites nommées** (dans le code, pas seulement ici) : le shove ne déplace que des pistes droites
à deux sommets — un pad, un via, une zone ou un coude ne se poussent pas, et un obstacle qui
**traverse** le segment est refusé par son nom (il faudrait le fendre autour de la tête du tracé,
ce que ce routeur ne fait pas) ; le contournement est un chien de fusil, pas un suivi de contour ;
les vias ne sont jamais poussés.

---

## 2026-11-30 — PCB-B1 : un geste = un Ctrl+Z — la table mesurée, et le groupement composite ✅

**Périmètre.** Carte `t_6ffe1189`, née du verdict praticien du 2026-11-29 (« un routage défait en
10 Ctrl+Z au lieu d'un : le premier manque que je ressentirais en passant d'Altium à vikiCAD »).
La carte demandait de **mesurer avant d'écrire** : par commande d'édition, combien d'`UNDO` ramènent au
digest initial.

**Ce que la mesure dit.** Le journal de `Document` a **une transaction = une entrée**, et chaque
commande d'édition ouvre déjà la sienne avec `TransactionScope`, quel que soit le nombre d'entités
qu'elle touche. Le défaut nommé par le praticien **ne se reproduit pas au niveau des commandes** :
14/14 lignes à `undo 1 | redo 1`. Table mesurée par `tests/test_undo_gesture.cpp` (le vrai
`CommandProcessor`, digest avant → commande → `UNDO` → digest avant identique → `REDO` → digest après
identique), sur des scènes construites dans le test :

| Commande d'édition | UNDO pour revenir | REDO pour refaire |
|---|---|---|
| `PCBROUTE` une ligne, 2 hops | 1 | 1 |
| `PCBROUTE` geste interactif, 3 hops + Entrée | 1 | 1 |
| `PCBTRACKMOVE` (bout d'une route de 3 segments) | 1 | 1 |
| `PCBTRACKDEL NET` (route entière d'un net) | 1 | 1 |
| `PCBDRAG COMPONENT` (pads + designator) | 1 | 1 |
| `REPOSITION` (2 composants, origines suivies) | 1 | 1 |
| `ARRANGE` (2 composants dans un rectangle) | 1 | 1 |
| `PCBGLOSS WHERE IsTrack` (fusion de 3 segments) | 1 | 1 |
| `RULESET APPLY` (set stagé mis en force) | 1 | 1 |
| `PCBRULE SET` (valeur d'une règle) | 1 | 1 |
| `MOVE3D` (un solide) | 1 | 1 |
| `MOVE` 2D (un jeu de deux lignes) | 1 | 1 |
| `ERASE` 2D (un jeu de deux lignes) | 1 | 1 |
| `PCBPOLY` (création d'une zone de cuivre) | 1 | 1 |

Chaque ligne a aussi de quoi ne pas être vide : `verify` compte le cuivre écrit (3 pistes pour le
routage interactif, 2 pour la ligne, 1 après la fusion de gloss), vérifie que les deux composants du
placement ont bougé **et** que leur origine Components6 a suivi, etc. Un refus silencieux ne peut donc
pas passer pour un succès.

**Livré — l'unité qui manquait : le GESTE.** `Document::beginGesture(nom)` / `endGesture()` /
`abortGesture()` : entre les deux, **chaque transaction commitée est fusionnée** dans une seule entrée
de journal, donc une seule action d'utilisateur faite de plusieurs commandes (coller puis placer,
router puis glosser, un script) se défait d'un `Ctrl+Z`. Règles, toutes prouvées : imbrication (le
niveau interne remet ses changements au niveau externe), geste vide = pas d'étape, `UNDO`/`REDO`
refusent pendant un geste ouvert (un demi-geste n'est pas un état passé), `abortGesture()` applique les
inverses en ordre inverse et ne laisse rien. `stateId()` a dû être **découplé** de la pile d'undo
(`m_currentStateId`) : pendant un geste le document est déjà modifié alors qu'aucune étape n'est encore
poussée, et un drapeau « non enregistré » qui dirait le contraire mentirait. Nouveaux accesseurs de
diagnostic : `undoDepth()`, `redoDepth()`, `gestureDepth()`, `gestureTransactionCount()`.

**Aucune commande actuelle n'a besoin du groupement** — c'est la conclusion de la table, et je l'écris
plutôt que d'inventer un client : les 14 commandes sont déjà à 1. L'API existe pour l'action composite
qui **traverse plusieurs commandes** (le cas nommé : une action de panneau ou de macro qui enchaîne
deux éditions), et le contrat qui la garde vivante est dans `tests/test_undo_gesture.cpp`
(`[gesture]`, 5 cas) : deux commandes dans un geste → une étape ; `abort` → rien ; imbrication ;
geste vide ; et **une édition du modèle de design + une édition d'entité dans le même geste → une
étape** (les deux sortes de `Change` fusionnent ensemble).

**Piège d'instrument, mesuré ici.** `queryjson::documentDigest` ne couvre que les **entités** (par
contrat). Une édition de règle le laisse donc inchangé : avec ce seul digest, les lignes `RULESET
APPLY` et `PCBRULE SET` rendaient `moved:false` et leur profondeur d'undo était **illisible** — un
instrument qui ne peut pas échouer n'est pas une preuve. La mesure utilise donc `stateDigest` =
`documentDigest` ⊕ `pcb::designHash(pcbDesign)` ⊕ `pcbComponents`, c'est-à-dire exactement ce que le
journal sait restaurer. Le contrat public de `documentDigest` n'a pas été touché.

**Preuves.** `tests/test_undo_gesture.cpp` : 5 cas / 155 assertions, tous verts. Suite complète :
**713 cas · 704 verts · 9 sautés · 14 607 assertions · 0 échec** en debug **et** en release (avant :
708/699/9/14 452 ; les 9 sautés = kits PCB absents de BigB). Aucun test existant modifié ni affaibli :
M3 (`test_crossselect`), E3 (`test_pcb_route`), E4 (`test_pcb_rules_ui`), A3 (`test_pcb_drag`), A4
(`test_pcb_polygon`) passent tels quels. Pas de code GUI touché, donc `gui-smoke.sh` non relancé.

**Limites nommées.** (1) Aucun consommateur GUI du geste : l'API est livrée parce que la carte
l'exige, prouvée par tests, mais aucune action de l'interface n'enchaîne encore deux commandes — le
premier client naturel est le « coller puis placer », à câbler dans une carte d'interface. (2) Un
`endGesture()` alors qu'une transaction est ouverte est une **erreur de programmation** (assert) ; en
release elle est silencieuse, comme tout `assert`. (3) La table est mesurée sur des scènes construites
dans le test, pas sur `S5M0PCBA1` : le routage y a déjà sa preuve E3 sur la vraie carte, et le
groupement ne dépend pas de la géométrie.

---

## 2026-11-30 — PCB-A4 : zones de cuivre — créer, éditer le contour, reconstruire avec les clearances ✅

**Périmètre.** Carte `t_fea013ec`. `grep -i 'polygon|zone'` dans `core/cmd/CommandsPcb.cpp` ne rendait
rien pour le PCB : aucune commande n'éditait une zone de cuivre. Or `S5M0PCBA1` porte des plans GND
(14 régions `GND`, mesuré ici par `PCBINSPECT NET GND`), on savait les lire et les peindre, pas en
créer, ni déplacer un sommet, ni régénérer le remplissage après un routage.

**Livré.** `core/pcb/Polygon.{h,cpp}` — le modèle ET le moteur. Une zone est **ce que l'importeur écrit
déjà** : `PolylineEntity` fermée de largeur 0, `pcb.role=region` (+ `region_hole` par découpe), donc
cliquable de l'intérieur (`HitTest`), comptée comme cuivre (`PCBINSPECT NET`, `NETLIST`), vue par le
ratsnest et la connectivité, peinte comme les pours importés — rien de neuf à apprendre aux
consommateurs. Ce que l'entité ne portait pas, c'est le **contour** : il voyage dans le sac de tags de
l'entité (`pcb.zone.contour`, tableau de `[x,y]`) — journalisé avec elle (un UNDO rend contour ET
remplissage), persisté dans le `.vkd`, et invisible à l'exporteur Gerber (un contour n'est pas du
cuivre). `core/cmd/CommandsPcbPoly.cpp` — `PCBPOLY <net> <couche> <pt>…` (créer), `MOVE|INSERT|REMOVE
<zone> <i> [<pt>]` (éditer ; sans point = **geste** : la commande s'arme, demande le point et peint le
contour édité en `0x00E5FF` via `previewAt`), `REBUILD [<net>]`, `LIST`, `SHOW <zone>`.
`pcb/Drc.h requiredClearance()` expose la chaîne que `PCBDRC` résout (règle Clearance → priorité de set
→ matrice) au lieu de la réécrire.

**Le remplissage, et pourquoi il est calculé ainsi.** `fill = contour − cuivre de chaque autre net,
gonflé par la clearance que la chaîne du board énonce pour la paire`. Le gonflement n'utilise AUCUN
algorithme d'offset de polygone (qui se replie sur un pour concave) : un disque devient un disque plus
grand, une piste une capsule plus grasse, un anneau plein lui-même **plus** une capsule de la clearance
le long de chaque arête — c'est exactement la somme de Minkowski avec un disque, donc « tout ce qui est
à moins de la clearance ». La soustraction est OCCT (`BRepAlgoAPI_Cut` sur des faces planaires, déjà
lié à `vikicore`). Chaque sommet de sortie est quantifié au nanomètre et chaque anneau tourné pour
commencer à son plus petit sommet : la même question posée deux fois répond les mêmes chiffres, ce qui
est la condition de l'idempotence. Les arcs des capsules/disques sont des polygones **circonscrits**
(48 côtés pour un disque) : l'obstacle n'est jamais sous-couvert, donc la clearance n'est jamais
rognée sous la valeur exigée.

**Preuves.** `tests/test_pcb_polygon.cpp`, 10 cas / 198 assertions : création (100 mm² de contour,
100 mm² de remplissage, `PCBINSPECT NET` → `r1`, un UNDO/ REDO propre) ; morsure de clearance mesurée
au micromètre (pastille VCC de rayon 0,5 à 0,05 mm au-delà de l'arête, règle 0,2 mm → le remplissage
s'arrête à **9,8545** au lieu de 10, et perd la surface du segment circulaire : **99,9099 mm²**) ;
`REBUILD` idempotent (deux appels, `changed:false`, digest du document et du net inchangés) ; sommet
déplacé → digest GND bougé, digest VCC identique, un UNDO ramène le digest du document ; contour qui
couvre une pastille d'un autre net → **refus nommé** (`the contour covers pad R1.1 of net VCC`), rien
d'écrit ; refus nommés couche 41 / net inconnu / contour auto-sécant / sans aire ; **îlot orphelin
nommé** (contour en deux lobes, barre coupée par une pastille VCC restée DEHORS du contour, 2 îlots,
1 orphelin, conservé) ; `PCBPOLY` (créer / LIST / SHOW / MOVE / REBUILD) et le geste (aperçu = 4
sommets, fermé, couleur 0x00E5FF, sommet au curseur) ; et le **round trip `.vkd`** — le contour
revient avec l'entité, digest du net identique après rechargement. Suite complète : **708 cas · 699
verts · 9 sautés · 14 452 assertions · 0 échec** (avant : 698/689/9/14 254), en debug **et** en release
(`build/release` reconstruit). `gerber-ref-diff` : **32/32 vertes** (pire dhash 161, `S5M0PCBB1.TXT`,
disques de perçage ; seuil 170).

**Sur la vraie carte** (`S5M0PCBA1`, hors dépôt). `PCBPOLY LIST` → `0 zone(s) this editor owns, 293
imported pour(s)` ; `PCBPOLY REBUILD` → `293 imported pour(s) kept` et **les 32 digests de net
inchangés** (GND : `6feed2222386c532 → 6feed2222386c532`) ; `PCBINSPECT NET GND` y voit toujours
`r14`. Création réelle : `PCBPOLY GND 1 170,55 172,55 172,57 170,57` → zone `Z1`, 4,0000 mm², digest
GND `6feed222… → a888fa0e…`, une transaction. Refus réel : `PCBPOLY GND 1 165,44 168,44 168,47 165,47`
→ `the contour covers pad C118.1 of net +5V_reg — refused`, digest inchangé, rien d'écrit.

**Décisions nommées.**
- **Un pour importé n'est PAS reconstruit, et c'est dit.** Son contour vit dans l'enregistrement
  `Polygons6` du fichier, que ce document ne porte pas : rejouer un remplissage depuis un contour
  qu'on n'a pas serait une devinette, et déplacerait un board que la référence CAM valide déjà.
  `REBUILD` les compte (`293`) et l'écrit en clair.
- **Un contour qui COUVRE du cuivre d'un autre net est refusé en le nommant** (règle de la carte :
  « refusée en la nommant, pas corrigée en douce »). **Limite nommée** : un plan au-dessus d'une zone
  routée n'est donc pas possible aujourd'hui — l'utilisateur doit tracer son contour autour du cuivre,
  ou attendre un modifier `CLIP` qui découperait *et* nommerait ce qu'il a découpé. C'est un trou
  assumé, pas un silence.
- **Un îlot orphelin est conservé et nommé**, jamais supprimé en silence.

**Pièges vécus.** (1) `zoneProp()` lisait les tags en `QString` : `pcb.layer` (un entier) revenait vide,
`layer=0`, tous les objets filtrés — et l'îlot du net était déclaré orphelin à chaque `REBUILD`.
Corrigé par des lecteurs typés (`zoneLayer`). Un tag typé lu en chaîne ne lève rien : il rend `0`.
(2) `BRepExtrema_DistShapeShape` mesure des distances entre formes, pas l'appartenance : une pastille
strictement à l'intérieur d'un îlot est « à 0,5 mm » — pour la connexité il faut `BRepAlgoAPI_Common`
(aire commune > 0) **ou** un contact. (3) Le polygone circonscrit d'un disque de clearance fait mordre
4,5 µm moins loin que le cercle exact : sous le quantum du fichier (25,4 µm), mais il faut l'écrire
dans le test plutôt que d'élargir l'assertion en silence. (4) En test, `CommandProcessor` ne connaît
aucune commande tant que `registerBuiltinCommands(proc)` n'est pas appelé. (5) Une commande qui demande
`InputKind::Text` reçoit **la ligne entière** : c'est pourquoi `PCBPOLY GND 1 0,0 10,0 …` arrive d'un
bloc, et pourquoi `MOVE … ` sans point doit rester non-strict pour s'armer.

## 2026-11-30 — PCB-A3 : glisser à la souris — composant, segment de piste, extrémité ✅

**Périmètre.** Carte `t_879e64d5`. Le seul drag du canevas était le pan de vue (Espace) et le
glissement de **poignées**. Un composant ne se déplaçait qu'en tapant `REPOSITION <x>,<y>` (M3, piloté
depuis le schéma) ; une piste qu'en tapant `PCBTRACKMOVE <from> <to>` (E3). Aucun geste à la souris ne
déplaçait un objet : l'éditeur ne se dessinait pas à la main, et aucune preuve ne pouvait donc porter
sur un geste qui n'existait pas.

**Livré.** `core/pcb/Drag.{h,cpp}` — la règle UNIQUE, en deux temps : `planComponentDrag` /
`planSegmentDrag` / `planEndpointDrag` sont **purs** (document const → un PLAN, jamais une mutation),
`applyDrag` écrit le plan dans la transaction OUVERTE du appelant, et `performDrag` fait le geste
complet — plan, transaction, et `PCBDRC` **autour** du mouvement. `pcb::dragTargetAt` dit ce qu'une
presse saisirait avec la priorité de clic du board (`render/HitTest.h`), donc la souris, le survol et
`PCBDRAG PICK` ne peuvent pas se contredire. `core/cmd/CommandsPcbDrag.cpp` —
`PCBDRAG PICK|COMPONENT|SEGMENT|END … [GRID <mm>] [NODRC]`, la face sans souris du même geste.
`gui/canvas/CanvasWidget.cpp` — presse → geste armé, mouvement → **aperçu peint depuis le plan** (le
même plan que le relâchement écrira : impossible de diverger), relâchement → une transaction ; un clic
(presse + relâche à moins de 4 px) reste un clic de sélection. `query ui` publie `drag{…}` (objet
saisi, aperçu, `transaction{open,commitsOnRelease}`) et `lastDrag{entities, followed, transactions:1,
drc{before,after,named}}` ; l'IPC `drag2d` déroule la même presse → mouvement → relâchement.
`GRIDSNAP ON|OFF|TOGGLE` (`Commands2D.cpp` + `ViewHook::setGridSnapEnabled`) actionne le drapeau du
bouton GRID/F7 : sans lui, « le geste respecte la grille » n'était pas mesurable.
`tests/test_pcb_drag.cpp` (7 cas, 86 assertions) et `scripts/pcb-drag-proof.sh` (50 vérifications).

**Ce que chaque geste veut dire, mesuré sur les boards et non inventé.** Un `.PcbDoc` importé par S5
est un dessin 2D plat : un **composant** est l'ENSEMBLE des entités `pcb.comp` (pastilles, designator,
valeur) — le glisser translate ce set d'un delta, exactement ce que `REPOSITION` faisait déjà. Un
**segment** se déplace entier (ses deux extrémités) et entraîne les pistes droites du même net et de la
même couche qui s'y terminent, donc la route plie au lieu de se déchirer ; si une extrémité tombe sur
du cuivre du même net qui ne peut PAS suivre (pastille, via, arc, piste non rectiligne), le glissement
est **refusé en le nommant** — « refused: moving this segment would detach net +5V_reg from pad C118.1
at (166.250, 46.300) » — et rien n'est écrit, ni entité ni transaction. Une **extrémité** reprend
`pcb::moveTrackEnd` (mêmes règles de propagation) et le rapport nomme ce qui reste au nœud quitté
(« left at the old node: via »), là où `PCBTRACKMOVE` ne le disait pas.

**Preuve 1 — vraie souris, une grille, un undo.** `scripts/pcb-drag-proof.sh` sous Xvfb, socket IPC
privé et unité systemd par exécution : `SNAP OFF`, `GRIDSNAP ON`, `GRID 2.54`, cadrage à 35,739 px/mm,
puis **presse → trois mouvements → relâchement** sur une pastille de C1 (xdotool, événements X réels).
Pendant le geste `query ui` publie `drag.active`, `kind=component`, `ref=C1`, `gridSnap=true`,
`commitsOnRelease=true`, `preview.entities=4` ; au relâchement `lastDrag.transactions=1` et
`deltaMm=[2.54, 0.0]`. Le delta est ensuite vérifié **dans l'entité** : le centre du rectangle des
pastilles de C1 a bougé de 2,540 mm — pas dans un message. 1519 entités avant/après, `PCBDRC` **0
violation**, et **un seul `UNDO` ramène le digest à `6d3805503dca1e58a47c96d52379e01e0fad7065a5d3529e8d37ca52e640b8c3`**.
Le toggle est respecté, et prouvé : `GRIDSNAP OFF`, même distance visée → delta brut **2,406 mm**, qui
n'est pas un multiple de 2,54. Segment : `followed=2`, delta 2,54, DRC 0, un undo. Extrémité :
`followed=1`, un undo. Refus : `refused: … pad C118.1 … via at (169.100, 46.300)`, digest intact.

**Preuve 2 — l'aperçu est une mesure, pas une impression.** Une capture « clean » est, par contrat, la
géométrie validée : elle ne porte aucun décor, donc pas d'aperçu. Le harnais prend donc une capture
AVEC décors pendant le glissement (`a3-02-pendant.png`, 205 103 octets) et la même scène sans le geste
(`a3-03b-undo-decors.png`, 202 692 octets, undo fait, souris immobile) : **697 pixels changent**
(seuil exigé 500) — le composant peint là où il allait atterrir, à caméra et réticule identiques. Un dhash 8×8 valait 0 pour ces deux images : trop grossier pour un fantôme de composant,
d'où le comptage de pixels au seuil de 12 niveaux.

**Compteurs.** Sur l'arbre fusionné (cette carte + les cartes sœurs PCB-A2b de `origin/main`) :
**698 cas · 689 verts · 9 sautés · 14 254 assertions · 0 échec**, à l'identique en debug et en
release. Ce que cette carte y ajoute : **8 cas / 95 assertions** (`tests/test_pcb_drag.cpp`) et
4 assertions de la table d'alias qui parcourt le registre (`PCBDRAG`, `GRIDSNAP`) ; le reste vient de
PCB-A2b. Avant les deux : 682 / 673 / 9 / 13 120.

**L'origine `Components6` suit la pièce.** La carte sœur a rendu `Document::setPcbComponents`
journalisée pour que « déplacer une pièce déplace son origine ». Un glissement qui aurait bougé les
pastilles en laissant l'origine derrière lui aurait donné à l'écrivain `.PcbDoc` un board en
contradiction avec son propre cuivre : `applyDrag` décale donc la ligne `designator` de `plan.delta`
dans la MÊME transaction (donc le même undo), et `tests/test_pcb_drag.cpp` le vérifie — U1 passe à
(10, 3), U2 reste à (20, 0), un undo remet U1 à (0, 0) **et** le digest d'origine.
`build/release` reconstruit (la carte exige que le lanceur du bureau, qui exécute release, porte le
geste). Harnais `pcb-drag-proof.sh` : **50/50 vertes en debug ET en release** (mêmes chiffres, mêmes
captures).

**Ce qui n'est pas fait, et nommé.** Un composant glissé n'étire pas les pistes qui le touchaient — le
`PCBDRC` du geste le dit à chaque fois (7 violations nommées quand D10 est poussé sur ses voisins) ;
les vias et arcs ne suivent pas un glissement de segment, ils le font refuser ; pas de push-and-shove,
pas de glissement de plusieurs objets sélectionnés à la fois.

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