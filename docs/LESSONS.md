# VikiCAD — Erreurs et leçons apprises

Log continu des erreurs commises, impasses, et leçons techniques. Ajouter au fil de l'eau, ne jamais réécrire l'historique.

---

## 2026-12-01 — deux tolérances qui ne mesurent pas la même chose, et un aimant qui avale le geste (PCB-20 / issue #20)

Deux pièges payés en mesurant l'arbitrage pastille/extrémité sur `S5M0PCBA1`, tous deux visibles
seulement parce que la mesure a été refaite en fenêtre après avoir été faite en CLI.

1. **La tolérance de clic du CLI n'est pas celle du canevas.** Headless, `ctx.pickTolerance()`
   retombe sur `1e-3 × la diagonale du document` (≈ **0,1 mm** ici) ; dans la fenêtre, c'est
   `pixelsToWorld(6)` — **0,69 mm** au cadrage ajusté, et **0,17 mm** au cadrage serré. Les trois
   lignes de l'issue (« component R116 », « component R101 », « component C118 ») se reproduisent
   à 0,1 mm et **pas** à 0,69 mm, où la presse tombe sur un texte de sérigraphie d'une AUTRE pièce
   (rang 40, peint au-dessus du cuivre) ou sur un segment qui traverse le point. Corollaire : `query
   pick <x,y>` publie la pile avec `tolerance_mm`, et c'est ce champ qu'il faut lire avant de croire
   un chiffre de priorité. Le même chiffre mesuré aux deux tolérances est épinglé dans
   `tests/test_pcb_drag.cpp` (cas PCB20) pour que la prochaine lecture ne puisse pas se tromper.

2. **L'accrochage d'objet avale un geste plus court que son rayon, et écrit une transaction vide.**
   `snapQuery` colle le pointeur sur une pastille/un via à **10 px** : au cadrage serré (35,5 px/mm)
   un glissement de 0,2 mm (7 px) est ramené SUR le nœud de départ, `delta` vaut **(-0,004, +0,011)**,
   le plan s'écrit, `transactions:1`, et le **digest ne bouge pas** — un geste qui a l'air d'avoir eu
   lieu. Le harnais coupe donc `SNAP OFF` (commande faite pour ça) avant de mesurer un déplacement, et
   un test qui compare des digests doit toujours vérifier AVANT que `delta ≠ 0`, sinon il compare deux
   fois le même document. À l'inverse, c'est ce même aimant qui rend la presse précise : ne pas le
   désactiver « pour aller plus vite », le désactiver quand on MESURE un delta.

3. **Un garde de connectivité peut refuser l'étirement qu'on vient d'armer — et c'est correct.**
   Étirer une extrémité qui se termine dans une pastille ne s'écrit que si le cuivre reste joint :
   pousser l'extrémité HORS de la pastille est refusé par son nom (`refused: … would tear net …`),
   transactions 0, digest intact. Un test doit donc prévoir les deux issues et ne pas conclure
   « ça ne marche pas » du refus — c'est la mesure qui décide, pas l'intention.

---

## 2026-11-30 — un compound de faces qui se recouvrent n'est pas leur union, et la liste d'outils qui l'est coûte 3× (PCB-FILL-CUT)

Trois mesures de la même carte (`t_03fcb10b`), sur `Z1` de `S5M0PCBA1`, dans **un seul binaire et un
seul run** (le hook `VIKICAD_FILL_CUT` se lit à chaque appel).

1. **`BRepAlgoAPI_Cut(base, compound_de_tous_les_outils)` ne fait pas ce qu'on croit.** La carte le
   proposait comme « le régime où OCCT est bon » : 9 517 ms, c'est-à-dire **3,3× plus rapide que les
   lots** — et **faux** : 832 îlots au lieu de 6, 3 727,8476 mm² au lieu de 3 328,6890, digest
   `08a475d0a8b9ee8b` au lieu de `179442702f8c0d9f`. Un compound de faces **qui se recouvrent** n'est pas
   leur union : les morceaux que deux outils partagent ne sont pas soustraits. C'est exactement le
   résidu de PCB-POURS-B, et il revient par la porte du compound au lieu de la porte du séquentiel. Une
   découpe rapide et fausse coûte plus qu'une découpe lente : c'est le digest qui tranche, jamais la
   durée seule.
2. **La même chose en LISTE d'outils est juste, et coûte 3× les lots** (103 533 ms contre 31 496 ms).
   Une liste d'arguments est bien une union pour BOPAlgo, donc le résultat est exact, mais OCCT paie
   les 1 775² paires d'outils que la partition en lots disjoints évite par construction. Deux packings
   qui « font la même chose » à l'écriture n'ont ni le même coût ni la même réponse.
3. **Ce qui reste ne se règle pas par des options.** `SetUseOBB`, `SetToFillHistory(false)`,
   `SetNonDestructive(false)` ne bougent rien (32,5 / 31,9 / 32,3 s contre 32,4 s), `SimplifyResult` et
   `SetFuzzyValue(1e-4)` gagnent 0 à 7 % **en déplaçant le digest**. Le seul levier réel est
   `SetRunParallel` sur chaque `Cut` : **1,48×** (33 242 → 22 475 ms), digest, aire, îlots, trous et
   verdict d'orphelin identiques. Corollaire de méthode : le coût restant est le **grossissement de la
   base** (4 770 arêtes après le premier lot, ~10 000 après le second), et une découpe par cellule de
   grille + collage a été essayée puis **jetée** — 16,8 s mais 38 trous et +1,2 mm², parce que 28 pièces
   découpées séparément ne se recollent pas en une face, ni par `BOPAlgo_GlueFull` ni par
   `SimplifyResult`. Avant d'écrire une décomposition spatiale, mesurer le **recollage**, pas seulement
   la découpe.
4. **`BRepAlgoAPI_Fuse` veut des arguments ET des outils** : tout donner à `SetArguments` répond
   `BOPAlgo_AlertTooFewArguments`, et un seul argument échoue aussi (même en glue). Piège de diagnostic
   vécu : un helper à plusieurs `return` silencieux fait croire qu'il n'a jamais tourné — les 28 cellules
   semblaient « pas exécutées » alors qu'elles l'étaient, et la seule façon de le savoir a été de poser
   un `fprintf` **à l'entrée** et sur **chaque** sortie, sur `stderr`. Un compteur d'opérations
   (`ops=39` pour 11 lots) était le seul indice que du travail avait eu lieu.

## 2026-11-30 — un préfiltre par boîte ne filtre rien quand la boîte EST la carte (PCB-FILL-ORPHAN)

Trois leçons, trouvées en mesurant `touches()` sur `Z1` de `S5M0PCBA1` (`t_e7062f13`). La carte
proposait un préfiltre par boîte englobante ; la mesure a dit non, et c'est la troisième piste qui a
payé.

- **Un majorant ne vaut que si l'objet est petit.** La grande île de `Z1` a pour boîte
  `(85,10)-(175,60)` : **toute la carte**. Le préfiltre a donc gardé **92 candidats sur 92** et les
  122 s sont restées intactes — un préfiltre mesuré sur une population de slivers (les 5 petites
  îles, elles, tombaient à 0 candidat) ne dit rien de l'île qui coûte. Instrumenter par île, avec
  `own`, `candidates`, `certified` et `touch_ms`, a coûté une exécution et évité d'écrire un
  « optimisé » qui n'optimisait que les cas déjà gratuits.

- **Un certificat exact bat un préfiltre approché quand la réponse est « oui ».** `touches()` demande
  « distance ≤ 1e-6 ? » ; pour une île qui **contient** des pastilles de son propre net, la réponse est
  oui avec une distance **exactement nulle**, et il suffit qu'**un sommet** d'une forme du net tombe
  dans la région (anneau extérieur moins trous) pour le prouver sans géométrie 3D. Le certificat ne
  peut que transformer un « connecté » en « connecté » — il est exact dans le même sens que la
  distance, contrairement à un échantillonnage. Mesuré : **122 651 ms → 2 ms**, `certified=1` au
  premier candidat testé.

- **Un certificat « le point est dedans » a besoin d'une marge, parce que les anneaux ne sont pas la
  face.** Raisonner sur `isl.outer`/`isl.holes` (les anneaux du document) est légitime **à condition
  d'exiger que le sommet soit à plus de `kCertMargin` = 0,01 mm de toute arête** : `quant()` déplace
  un point de ≤ `kQuantum/2` = 5e-7 et `ringFromWire` ré-échantillonne une frontière **courbe** à
  **0,005 mm** de déflection — 5 000 fois la tolérance du test. Sans marge, un sommet à 2 µm « dedans »
  pouvait certifier une distance nulle alors que la vraie face ne le contient pas. Avec marge, la
  branche qui certifie est inattaquable et tout ce qui est plus près retombe sur `BRepExtrema`, le juge
  exact : on perd des certificats, jamais une réponse.

---

## 2026-11-30 — diviser les booléens par 161 n'a divisé la durée que par 1,8 (PCB-FILL-SPEED)

Deux leçons, trouvées en instrumentant `computeFill` sur `Z1` de `S5M0PCBA1` (`t_6158cf3b`).

- **Un compteur d'opérations n'est pas un coût.** Grouper les outils disjoints a fait passer les
  booléens de **1 775 à 11** (161×) et la durée de **281 s à 156 s** (1,80×) seulement : le coût
  unitaire d'un `Cut` contre un compound de ~161 faces absorbe presque tout le gain. Le corollaire de
  méthode : avant de promettre un facteur d'accélération, **mesurer la répartition par phase** (ici un
  `fprintf` gardé par une variable d'environnement, trois phases, une exécution) — la troisième phase
  (`islandsFromShape`, 121 s sur 154) était invisible dans le compteur qu'on optimisait. Sans cette
  mesure, la carte se serait fermée sur « 161× moins d'opérations » et la vraie moitié du problème
  serait restée non nommée.

- **Deux outils dont les boîtes englobantes sont disjointes ne peuvent pas interagir dans un booléen —
  c'est ce qui rend un lot licite.** Le résidu mesuré par PCB-POURS-B venait de faces qui se
  **recouvrent** (la face de l'obstacle + une capsule par arête, toutes gonflées) ; la partition doit
  donc porter sur le recouvrement, pas sur « des outils différents ». Une boîte est un **majorant** :
  deux outils jugés « en conflit » peuvent ne pas se toucher — on perd des regroupements, jamais la
  correction. Mesuré : `Z1` se partage en 11 lots de ~161 outils, et les lots rendent **le même
  digest** que le chemin séquentiel (6 îlots, 37 trous, 3 328,6890 mm²), sur `Z1` comme sur quatre
  zones denses où la bordure du DRC est en jeu (0 violation, `closest 0,1016` inchangé).

- **Une preuve « avant/après » sur deux binaires n'est pas une preuve, si l'ancien moteur peut rester
  atteignable.** Un hook d'environnement (`VIKICAD_FILL_SEQUENTIAL=1`) a permis de faire tourner les
  **deux** moteurs dans **le même binaire, le même run**, et de comparer les digests au lieu de
  comparer deux journaux distants de deux heures et de deux charges machine (4 m 50 s / 5 m 48 s pour
  le même « avant »). Le hook est documenté comme surface de harnais, pas comme mode de
  fonctionnement.

---

## 2026-11-30 — un booléen qui « ne change rien » cache trois défauts en chaîne (PCB-POURS-C)

Trois leçons, toutes trouvées en essayant de **découper** un pour importé (`t_608b1b55`), pas en
relisant le code. La première s'est présentée comme « la découpe retourne exactement la même face ».

- **`MakeFace::Add` ne soustrait pas un trou qui tourne dans le même sens que son contour, et rien
  ne le dit.** `cleanRing` ramène **tout** anneau en sens direct, donc un trou relu du document a la
  même orientation que son îlot ; `BRepBuilderAPI_MakeFace(outer).Add(hole)` produit alors une face
  dont les trous ne sont **pas** exclus, `IsDone()` reste vrai, et `BRepAlgoAPI_Cut(face, outil)`
  rend la face **inchangée**. Mesuré sur `Z1` de `S5M0PCBA1` : aire de face **4095,84 mm²** pour un
  îlot de **3021,10 mm²**, et zéro changement après une découpe qui touchait pourtant le cuivre.
  Le diagnostic qui a tranché : imprimer `commonArea(face, outil)` **et** `shapeArea(face)` côte à
  côte — 0 de recouvrement sur une face dont la boîte contient l'outil ne peut vouloir dire qu'une
  chose. Corrigé : inverser les fils de trou quand ils tournent comme le contour.

- **Un ordre de fichier n'est pas une structure.** Les `region_hole` d'un pour étaient rattachés au
  `region` **précédent** ; le fichier liste les régions d'abord et les trous ensuite, donc `Z1` se
  lisait « 0 trou, 0 trou, 171 trous » au lieu de trois îlots portant chacun les leurs. Le
  rattachement se fait maintenant par **contenance** (`ringContains`). Le piège est silencieux : les
  nombres restent plausibles (`3 îlots + 171 trous`, exactement ce que dit le fichier) et seule la
  géométrie d'une découpe révèle que les trous sont sur le mauvais îlot.

- **Une aire calculée sur une face OCCT déjà découpée n'a pas besoin qu'on lui resoustraie ses
  trous.** `shapeArea(face)` intègre la surface **découpée** (trous exclus) ; le code faisait
  `outerArea - holesArea` et comptait donc les trous deux fois. Invisible tant qu'aucun fill ne
  pouvait avoir de trou : mesuré 0,9168 mm² pour un îlot de 2,4606 mm². Corollaire : une branche
  qu'aucune donnée n'emprunte n'est pas « couverte » — elle est inconnue.

- **Un moteur qui ne peut pas reproduire le fichier ne doit pas le réécrire.** `computeFill` sur le
  contour réel de `Z1` prend **4 m 50 s** et rend **6 îlots + 37 trous** là où le fichier en porte
  **3 + 171** (liaisons thermiques non modélisées). La bonne réponse n'était pas d'accélérer le
  recalcul mais de **soustraire** : le fill du fichier moins la clearance du cuivre neuf. Mesurer
  l'option « re-remplir » avant de l'implémenter a évité une carte entière de travail faux.


## 2026-11-30 — une garde plus stricte que la règle refuse tout, et un booléen qui reçoit des faces qui se recouvrent laisse des résidus

Cinq leçons de PCB-POURS-B (`t_a1f0727d`), toutes trouvées **en mesurant**, pas en relisant le diff.

- **Une garde-fou doit prendre la tolérance du contrôle qu'elle prédit, pas la sienne.**
  `Route.cpp` et `ActiveRoute.cpp` portaient `kDrcEps = 1e-6` avec le commentaire « the DRC's own
  tolerance (pcb/Drc.cpp) » — alors que `Drc.cpp` compare à **2,54e-5** (une unité de fichier).
  Sur une carte posée exactement sur sa règle (0,1015978 mm pour 0,1016), un sentier qui retrace un
  cuivre existant mesure −2,2e-6 de marge : le DRC l'accepte, le probe le refusait, et **tout le
  routage de la carte de référence est devenu impossible** dès que les pours ont été mesurées. La
  valeur est maintenant exportée (`kDrcToleranceMm`, `Drc.h`) et les trois garde-fous la partagent.
  Corollaire : un commentaire qui cite une constante d'un autre fichier est une affirmation à
  vérifier, pas une décoration — c'est exactement le genre de phrase qui survit des mois.

- **`BRepAlgoAPI_Cut(base, compound_de_faces_qui_se_recouvrent)` n'est pas la même question que
  N fois `Cut(base, face)`.** `computeFill` gonfle chaque obstacle en une face + une capsule par
  arête (toutes chevauchantes) et les passait d'un coup : là où un outil **traverse la frontière du
  contour** près d'un coin, le résultat garde du cuivre **dans** l'outil (mesuré 0,0500 mm d'un
  cuivre étranger là où la règle exige 0,1016) et fragmente le fill en 2 à 4 îlots. Soustraction
  **un outil à la fois** : même intention, résultat correct (un îlot, 0 violation). Le piège du
  diagnostic : le fill avait l'air plausible (`fill 35.9890 mm²` au lieu de 36 — « ça a bien
  mordu quelque part »), et c'est le **DRC** qui a dit où.

- **Un « skip » dans un contrôle est une dette qui se paie ailleurs.** Les pours étaient sautés par
  le DRC depuis des mois ; le jour où on les mesure, le moteur de remplissage du projet apparaît
  faux (deux défauts : le booléen ci-dessus et un côté de pad jamais mesuré). Le corollaire utile :
  quand on branche un contrôle sur un objet qu'il ignorait, **lancer la suite entière avant de
  conclure quoi que ce soit sur le code touché** — ici 9 cas de routage sont tombés, et leur
  échec (0.0000 mm to net GND) était l'information la plus utile de la carte.

- **Un cas de « mécanisme » ne doit pas dépendre d'une donnée que le produit refuse désormais.**
  Les cas de routage/gloss/CROSS reposaient sur un sentier NEUF tracé à travers un fill statique.
  Plutôt que d'affaiblir leurs assertions, ils sortent les pours de leur fixture d'abord
  (`tests/PcbPourFixture.h`, un appel commenté par site) ; le cas du ratsnest, lui, les GARDE (c'est
  le fill qui fait des 32 nets un seul îlot) et repose le net le long du chemin que le fichier
  déclare. La règle : ce qui prouve un mécanisme ne doit pas dépendre du contenu d'une donnée dont
  une autre carte est propriétaire.

- **Un test « qui échoue avant » doit être vérifié en l'exécutant sans le correctif.** Le cas du
  quatrième côté d'un pad passait même sans le correctif, parce que le cuivre était posé près d'un
  COIN : les deux points du côté manquant suffisaient à donner la bonne distance. Il a fallu
  raccourcir le cuivre pour qu'il n'approche que le **milieu** du côté. Deuxième exécution sans le
  correctif = 0 violation, avec = 1 : c'est cette paire de sorties qui fait la preuve, pas la
  lecture du code.

---

## 2026-11-30 — un message qui dit « ce document ne porte pas X » est une affirmation datée

- **Leçon (le mensonge qui survit à son motif)** : trois messages justifiaient
  une limite par « their outline lives in Polygons6, which this document does
  not carry » — un fait vrai *avant* A4, faux dès que le lecteur l'a lu. Un
  message de refus est un **contrat daté** : quand la capacité arrive, il faut
  le chercher partout (`rebuildZones`, le verbe `PCBPOLY`, la note `Polygons6`
  du writer). Le troisième n'a été trouvé qu'en **lisant la sortie réelle** de
  l'export après le correctif — pas en relisant le diff. Corollaire : une carte
  qui dit « corrige le message de X et Y » a presque toujours un Z ; le chercher
  par la **phrase**, pas par le fichier.
- **Leçon (le sommet qui ferme un ring de fichier n'est pas un sommet)** : un
  record Altium écrit le dernier point égal au premier (13 valeurs → 12
  sommets). Un `Ring` de vikiCAD ne répète pas son premier point, donc le
  lecteur doit **jeter** ce doublon (tolérance 1 nm) : le garder donne une arête
  dégénérée et un test qui compte 13 là où la géométrie en a 12. La preuve est
  une assertion sur la TAILLE plus « aucun autre sommet n'égale le premier ».
- **Leçon (`netGeometryDigest` hache l'entité entière, tags compris)** : son
  commentaire disait « ids, draw order and tags left out » — faux, le code hache
  `e->toJson()`, et les extras y sont (`Entity::toJson` les copie d'abord). Un
  digest épinglé dans un test (`test_pcb_padstack.cpp`) a donc bougé pour trois
  tags ajoutés (`6d380550…` → `2b0e26e6…`) sans qu'une seule coordonnée change.
  Quand une épingle bouge sans géométrie, mesurer **ce qui a bougé** (nombre
  d'entités, compteurs DRC, export octet pour octet) et l'écrire dans le test,
  plutôt que de re-épingler en silence.
- **Leçon (le « avant » se mesure, il ne se cite pas)** : pour prouver un
  changement de comportement, un `git worktree add /tmp/base origin/main` +
  `cmake --build … --target vikicad-cli` donne en ~2 min la **sortie brute
  d'avant** sur le même fichier. Citer la carte ne vaut pas la sortie du
  binaire.

---

## 2026-11-30 — un refus qui n'admet qu'une voie décrit l'ÉTAT, pas le besoin (issue #15)

- **Leçon (le refus qui ne nomme qu'un chemin)** : `REPOSITION` refusait une
  sélection PCB valide avec « build it with SELECTPCB <sch file> WHERE … ».
  Le message était VRAI sur la lettre et faux sur le besoin : le schéma n'est
  pas toujours là, et déplacer trois pièces ad hoc est un geste courant. Une
  commande qui refuse doit nommer **toutes** les voies qui marchent — y compris
  celle qui n'a pas besoin de l'état qu'elle réclame (`QUERY SELECT` sur la
  carte) et celle qui n'en a besoin d'aucun (`PCBDRAG COMPONENT <ref> <from>
  <to>`) — et donner les VALEURS à taper (ici l'ancre de départ), pas le nom de
  la commande à consulter ailleurs.
- **Leçon (même état, même sens)** : `ALIGN` acceptait déjà
  `QUERY SELECT BelongsToComponent('D10')` (elle résout une entité `pcb.comp`
  vers son composant entier) alors que `REPOSITION` la refusait. Deux commandes
  qui prennent « la sélection » doivent la résoudre par la MÊME fonction, sinon
  la différence est un bug qui se répartit sur des cartes. La règle d'un ordre
  de sources doit aussi laisser les DEUX sources atteignables : rien ne vide une
  sélection croisée, donc la faire primer toujours aurait enterré le chemin neuf
  dès le premier `SELECTPCB`.
- **Leçon (`MOVE` n'est pas un déplacement de pièce)** : `MOVE` translate les
  entités d'un composant et **ne touche pas** la table `Components6` ; mesuré,
  `PCBINSPECT COMPONENT` rend la même origine après un `MOVE` de 10 mm. Un geste
  qui déplace du cuivre étiqueté `pcb.comp` doit faire suivre l'origine, sinon
  l'export écrit un fichier qui se contredit. C'est ce qui rend le correctif
  nécessaire plutôt que cosmétique.

## 2026-11-30 — un save qui répond `ok:true` doit nommer le conteneur qu'il écrit (issue #14)

- **Leçon (mensonge de format)** : `connect save travail.pcbdoc` a répondu
  `ok:true` en écrivant une base SQLite `VIKD` sous un nom `.pcbdoc` ; l'erreur
  n'est apparue qu'à la RÉOUVERTURE, dans le vocabulaire de l'importeur
  (« not an OLE2 compound document ») — trois gestes après la cause. La règle
  générale : un `save` doit soit écrire le format que le nom annonce, soit
  refuser en nommant le conteneur réel. Ici la voie honnête est le refus, parce
  que le writer `.PcbDoc` (PCB-WDOC2) **réécrit le fichier source** d'un board
  importé — ce n'est pas un save de document natif, c'est `EXPORTPCBDOC`.
- **Leçon (où mettre la garde)** : dans le SEUL chemin d'écriture
  (`NativeStore::save`), pas dans chaque canal. Corriger `connect` seul laissait
  `--save-as` mentir ; corriger les deux laissait le prochain canal à naître
  mentir. Et la garde passe **avant `sqlite3_open`** : un refus ne doit pas
  laisser un fichier vide derrière lui, sinon la prochaine ouverture échoue
  encore, sur un fichier de 0 octet.
- **Leçon (l'extension vide n'est pas un mensonge)** : `.vkd` insensible à la
  casse, et un nom SANS suffixe reste accepté — `open` dispatche sur le CONTENU
  et répond `dispatch:"vkd"`, donc rien n'est promis que le fichier ne tient
  pas. C'est l'extension d'un AUTRE format qui est un mensonge.

## 2026-11-29 — « ça ne marche toujours pas » : le binaire lancé n'était pas celui testé

- **Leçon (canal de lancement)** : `~/.local/bin/vikicad` — et donc l'entrée de
  menu du bureau — est un LIEN vers `build/release/gui/vikicad`, pas vers
  `build/debug/...`. Une fonctionnalité vérifiée uniquement en debug ne change
  RIEN pour Lex : il relance la release, datée ici du 2026-11-06, et retrouve le
  comportement d'avant. Pire : un processus déjà lancé garde en mémoire l'image
  supprimée par la reconstruction (`/proc/PID/exe` → « … (deleted) ») — il faut
  FERMER puis RELANCER l'application, pas seulement recompiler. Règle : toute
  livraison qui touche le GUI se termine par `cmake --build build/release -j12`
  et la preuve cite l'heure de `build/release/gui/vikicad` ; pour une session
  déjà ouverte, `readlink /proc/$(pgrep -x vikicad)/exe` doit répondre sans
  « (deleted) ».
- **Leçon (fixtures)** : les kits Altium de référence ne sont pas à
  `/home/lex/computer/pcb-ref` sur BigB mais dans
  `/mnt/ssd120/LSB/_1_Projets/S5M0/S5M0/Hardware/ALTIUM/Project Outputs for
  S5M0PBCA` et `…PBCB`. Deux liens symboliques sous `~/computer/pcb-ref` font
  passer la suite de 456 à 471 cas verts (9 662 assertions) : les tests de kit
  réels tournent alors au lieu de se sauter.
- **Leçon (seuil de pixels ≠ mesure)** : trois métriques de similarité d'image
  (dhash, IoU, couverture à 1 px de tolérance) ont été essayées le même jour
  pour comparer nos rendus à ceux de gerbv ; toutes dépendent du CADRE — chaque
  côté est recadré et remis à l'échelle sur sa PROPRE bbox d'encre. Chiffres
  mesurés sur les 32 couches des kits : deux couches dont l'encre s'accorde à
  2-3 % donnent IoU 0,47 et couverture 0,04 (traits fins comparés dans deux
  repères). Règle : avant de régler un seuil, vérifier que la grandeur comparée
  vit dans le même repère ; sinon on calibre du bruit de recadrage. Un contrôle
  de pixels sans repère commun se remplace par une assertion structurelle
  (l'entité existe, son type, sa valeur) — fait pour la cote DIMALIGNED.
- **Leçon (IPC non instance-scopé)** : le socket s'appelait « vikicad » pour
  TOUT LE MONDE, et `RpcServer::start()` supprimait le fichier avant d'écouter.
  Conséquence vécue le même jour : un harnais lancé alors qu'une fenêtre
  utilisateur était ouverte a piloté CETTE fenêtre — ses imports ont remplacé
  le document de Lex sous ses yeux (2390 entités lues au premier `query`,
  fenêtre « untitled * » à la fin). Corrigé sur trois plans : (1)
  `VIKICAD_SOCKET` nomme le socket, GUI et CLI le respectent, et gui-smoke s'en
  donne un par exécution ; (2) `RpcServer::start()` ne déplace plus un socket
  VIVANT — il sonde, refuse, et nomme l'instance qui détient le nom ; seul un
  fichier orphelin est nettoyé ; (3) un bind raté n'est plus silencieux (ligne
  « ! IPC: … » dans la barre) et le harnais exige que le socket appartienne au
  MainPID de SON unité avant de dérouler le scénario. Règle : un canal de
  pilotage partagé doit être instance-scopé, sinon « tester » devient
  « modifier le travail de quelqu'un d'autre ».

## 2026-07-07

- **Leçon (recherche préalable) :** OCCT n'a AUCUNE voie supportée pour exporter des notes texte AP242 (`XCAFDoc_NotesTool` ne traduit pas vers STEP). Décidé d'avance : sidecar JSON d'abord, injection d'UDA AP242 time-boxée plus tard. Ne pas redécouvrir ça en M7.
- **Leçon (environnement) :** toujours vérifier réseau + sudo AVANT de planifier une session d'installation ; la machine peut être hors-ligne. Le squelette a pu être écrit intégralement hors-ligne grâce au guard `if(EXISTS)` sur libdxfrw — pattern à retenir pour tout vendoring.
- **À vérifier à la première compilation :** noms des toolkits OCCT 7.9 sur Ubuntu (TKSTEP → TKDESTEP depuis 7.8 pour l'échange de données — le lien actuel de vikicore n'utilise que les toolkits de modélisation, à étendre en M7). → Vérifié : les toolkits de modélisation portent les noms attendus.
- **Piège Qt :** ne jamais nommer une fonction `emit` — c'est une macro Qt (keywords). Renommée `emitJson` dans le CLI.
- **Leçon (conception script)** : la première version du ScriptRunner soumettait chaque ligne en mode strict, ce qui cassait les commandes multi-lignes façon .scr d'AutoCAD (`LINE` sur une ligne, points sur les suivantes). Corrigé avant même la compilation en relisant le comportement attendu. Les sémantiques d'AutoCAD sont la référence de moindre surprise pour ce projet.
- **Leçon (undo)** : le choix « journal enregistré par le Document » a tenu ses promesses dès M1 — ERASE/UNDO/REDO ont fonctionné sans écrire une ligne d'undo dans les commandes, et le filet « rollback si transaction ouverte à l'annulation » a un test dédié.
- **Leçon (grammaire de commandes)** : le glouton EntitySet (qui avale tous les tokens numériques) a mordu TROIS fois (ARRAYRECT, test store, FILLET3D). Règle désormais gravée : **dans toute commande headless, les paramètres numériques viennent AVANT la sélection d'entités.**
- **Leçon (sanitizers)** : ASan a attrapé un use-after-free réel (TRIM/BREAK) qui passait tous les tests fonctionnels. La passe sanitizers avant chaque tag n'est pas du luxe.
- **Leçon (bulge DXF)** : bulge positif = arc CCW = à DROITE du sens de parcours pour une corde +x. Mon intuition disait l'inverse ; la dérivation (3 méthodes concordantes : spec, Lee Mac, QCAD) a tranché contre le test, pas contre le code.
- **Leçon (libdxfrw)** : trois lacunes réelles trouvées et traitées — fit points de spline jamais écrits (patch 0001), XDATA d'entité jamais écrits (patch 0002), boucles polyligne de hatch « writeme » (contourné par boucles d'arêtes). Le choix « vendored patchable » du plan était le bon.
- **Leçon (OCCT)** : STEPControl écrit ses statistiques sur stdout — mortel pour un CLI JSON ; museler `Message::DefaultMessenger` d'entrée. Et le Plan A AP242 (attributs utilisateur) est passé du premier coup une fois le contexte de représentation non-null — plus facile que craint, le sidecar reste quand même.
- **Leçon (méta)** : le plan initial complet (M0→M8) a tenu en une session parce que chaque jalon finissait testé-vert et taggé avant d'ouvrir le suivant, et parce que le CLI-harnais de test existait dès M1 — les deux meilleures décisions du plan.
- **Leçon (fausse piste)** : « le logiciel se ferme tout seul » n'était PAS un bug de VikiCAD — c'étaient les instances GUI lancées par l'agent depuis ses commandes sandboxées, fauchées à la fermeture du sandbox. Diagnostic par élimination : lancement via `systemd-run --user` → stable indéfiniment. Règle : l'agent lance la GUI en unité systemd (`vikicad-gui`) ; les lancements utilisateur (menu/icône) n'ont jamais été affectés.
- **Leçon (conventions d'angles DXF — le « massacre » du DWG)** : libdxfrw N'EST PAS cohérent entre entités : INSERT code 50 → converti en RADIANS au parse ; TEXT code 50 → laissé en DEGRÉS ; MTEXT code 50 → brut (la spec DXF dit radians). Mon importeur traitait tout en degrés → toutes les rotations de blocs divisées par ~57 → dessin « croche ». S'ajoute : xscale≠yscale et échelles négatives (blocs miroirés) écrasées par mon échelle uniforme. Règle : à CHAQUE champ libdxfrw, vérifier le commentaire du header ET le parseCode. Round-trip testé rotation+miroir+échelle.

## 2026-07-08

- **Leçon (MTEXT code 71)** : dans libdxfrw, l'attachment point du MTEXT atterrit dans `textgen` (hérité de DRW_Text via parseCode 71), PAS dans `alignV` malgré le commentaire du constructeur. Les deux chemins (DXF parseCode et DWG parseDwg) sont cohérents là-dessus. Toujours vérifier le parseCode, pas les commentaires.
- **Leçon (cotes DXF)** : des « textes géants » sur un dessin importé ne sont pas forcément un bug de texte — c'étaient des DIMENSION régénérées avec notre DimStyle par défaut (3,5 mm) dans une zone dessinée à ~0,01 unité. Trois mécanismes distincts à couvrir : la table DIMSTYLE du fichier (tailles absolues ×DIMSCALE), l'override de texte code 1 (avec `<>` = valeur mesurée), et l'échelle d'insertion des blocs (styleScale suivi par transform). Les trois manquaient.
- **Leçon (snap et perfs)** : pour snapper dans les blocs, transformer les POINTS de snap des sous-entités (xf.apply) au lieu de cloner+transformer les entités — même exactitude pour tous les types de points, et aucun coût mémoire par requête souris.
- **Piège (heredoc bash)** : un fixture DXF contient une ligne littérale `EOF` — un heredoc `<< 'EOF'` se fait couper au milieu. Utiliser un délimiteur improbable (`ENDOFTEST`).

- **Leçon (dwg2dxf enveloppe à 254 octets)** : LibreDWG coupe les valeurs de chaîne longues à une largeur FIXE (254 o, parfois 255 quand un caractère UTF-8 de 2 octets chevauche) en insérant un CR/LF brut au milieu de la valeur. Signal robuste pour distinguer une continuation d'un vrai code de groupe : la largeur d'enveloppe. Ne PAS se fier seulement à « ligne non numérique » (une continuation pourrait être purement numérique) ni re-coller inconditionnellement (un DXF natif pourrait avoir une valeur de 254 o légitime). Combiner : segment ≥ 254 ET ligne suivante non numérique. Le DXF bien formé n'a jamais de ligne non numérique là où un code est attendu, donc zéro régression.

## 2026-07-09 — Nuit autonome (workflows)

- **Piège OCCT** : `BRepPrimAPI_Make*::IsDone()` (cylindre, boîte…) renvoie
  souvent `false` tant que la forme n'est pas construite. Ne PAS s'y fier :
  forcer `.Shape()` (ce qui déclenche `Build()`) puis `IsNull()`-checker le
  résultat. A fait échouer le trou paramétrique (« building the hole cylinder
  failed » alors que le cylindre était valide).
- **Leçon (orchestration autonome)** : un agent qui meurt (ex. API 529) en
  laissant l'arbre sale empoisonne TOUS les agents suivants si la règle est
  « abort si arbre sale ». Correctif gravé dans les scripts de nuit : chaque
  agent fait `git reset --hard HEAD` au DÉMARRAGE (le travail commité est sauf
  dans HEAD ; seul le non-commité d'un agent mort saute). + idempotence (grep du
  symbole avant d'implémenter) pour qu'une relance de lot ne duplique rien.
  Séquentiel + reset-au-démarrage + commit-si-vert = arbre jamais cassé.
- **Leçon (résilience 529)** : les surcharges serveur transitoires arrivent en
  fenêtres ; relancer le même lot plus tard passe (les agents retentent en
  interne, mais une fenêtre de surcharge soutenue les tue quand même). Rendre le
  workflow ré-exécutable (idempotent, arbre propre) vaut mieux que d'essayer
  d'éviter le 529.
- **Leçon (récupération)** : quand un agent laisse un travail partiel propre dans
  le stash (ici `makeHole` complet à ~90 %), le finir à la main (enregistrement
  de la commande + test + build) est plus rapide et fiable que de tout jeter et
  relancer — mes propres appels d'outils ne subissent pas la même fenêtre 529.

## 2026-07-10 — Leçons de la passe « professionnel »

- **Piège Qt (grave)** : deux QShortcut (ou QAction+QShortcut) sur la même
  touche → « ambiguous » → AUCUN ne se déclenche, sans erreur ni log. Ctrl+Z
  était mort depuis sa création. Règle : une touche = UN SEUL propriétaire ;
  les raccourcis standards vivent sur les QAction de menu ; tout chargeur de
  raccourcis utilisateur doit filtrer les touches déjà prises.
- **Piège OCCT** : un booléen peut « réussir » (IsDone) en produisant un
  compound SANS solide (ex. prisme d'une face courbe re-fusionné). Toujours
  vérifier TopExp SOLID avant de déclarer ok — sinon l'utilisateur voit sa
  pièce disparaître.
- **Transactions** : Document::undo refuse si une transaction est ouverte —
  correct, mais une fuite (early return/exception entre begin et commit) tue
  l'undo EN SILENCE. RAII (TransactionScope) partout dans la GUI + soupape
  dans UNDO qui rollback et prévient.
- **Process (le plus important)** : reproduire le bug AVANT de corriger
  (headless d'abord), et valider sur la VRAIE GUI via IPC + diff de captures
  (`scripts/gui-smoke.sh`, 40 checks) AVANT de livrer. Les allers-retours
  « corrigé → non ça marche pas » venaient de corrections plausibles jamais
  exécutées dans la GUI réelle.

## 2026-07-16 — Parseur Gerber (G1)

- **Dialecte Altium 18 vérifié sur kits réels** : les flashes du GTL sont des
  `D02` suivis d'un `D03*` NU (flash au point courant, zéro coordonnée) — un
  parseur qui exige des coordonnées sur D03 rate 100 % des flashes. Idem
  `D02*` nu pour fermer les contours de région.
- **Macros Altium** : dans `ROUNDEDRECT` la rotation n'est portée QUE par les
  primitives 21 (rect) ; les cercles de coin (prim 1, 4 paramètres, sans champ
  rotation) ont leurs centres DÉJÀ tournés par Altium. Comparer les macros D15
  (rot 270) et D16 (rot 0) du même fichier l'a prouvé. Appliquer la rotation
  autour de l'origine macro reste correct dans les deux cas.
- **Vérité indépendante** : le `.REP` d'Altium (« Used DCodes » par fichier)
  égale exactement l'ensemble des apertures sélectionnées ET utilisées par des
  opérations — vérifié sur les 30 couches des 2 kits. Excellente vérité de
  test qui ne dépend pas de notre propre parseur.
- **Suppression de zéros** : FSLA (leading omis) => valeur = entier/10^déc ;
  FST (trailing omis) => compléter à DROITE jusqu'à int+déc chiffres d'abord.
  Les deux se confondent sur la plupart des nombres (94488 -> 0.94488 vs
  94.488) — tester les bornes (`X1`, `X1000000`) qui, elles, divergent.
- **Piège Qt (récidive du `emit`)** : `slots` est aussi une macro Qt (keywords)
  — un champ `std::vector<...> slots;` casse la compilation avec un message
  cryptique (« declaration does not declare anything »). Renommé `drillSlots`
  dans ExcellonIo. Liste noire pour les noms : `emit`, `signals`, `slots`,
  `foreach`.
- **Excellon vs Gerber (nommage inversé des zéros)** : Excellon `TZ`/`LZ`
  nomme les zéros CONSERVÉS (TZ = trailing gardés = leading supprimés),
  alors que Gerber %FS L/T nomme les zéros OMIS. Même arithmétique, noms
  croisés — les deux parseurs le documentent côte à côte.

## 2026-07-16 — Ouverture de kit + rendu LPC (G1 suite)

- **LPC = pixmap ARGB par calque, pas un mode de composition global** : un
  CompositionMode_Clear sur le pixmap partagé du canvas efface TOUS les
  calques dessous ; peindre le LPC couleur-fond simule le même bug. Seule
  la composition par calque (LPD peint, LPC troue l'alpha, blit ensuite)
  donne la sémantique Gerber. Les calques sans LPC gardent le chemin rapide.
- **Fausse alerte à connaître (kits 2 couches)** : sur la vue kit complète,
  des « pistes bleues par-dessus le plan rouge » ne sont PAS un bug d'ordre
  de peinture — ce sont les canaux d'isolation LPC du plan top qui laissent
  voir le plan bottom (bleu) en dessous. Le GTL importé SEUL montre les
  mêmes canaux en noir (fond) : c'est le test discriminant.
- **Fixtures Gerber synthétiques** : notre parseur (fidèle au dialecte)
  exige un mode G01 avant le premier D01 — un fixture minimal sans `G01*`
  échoue avec « D01 before any G01/G02/G03 mode ». Toujours copier l'en-tête
  des goldens existants (`%FS` + `%MO` + `G01*`).

## 2026-07-16 — Élection de contour (durcissement G1)

- **Un GKO non vide n'est PAS forcément le contour** : sur S5M0PCBB c'est
  une vraie zone keepout (UN rectangle G36 plein sur l'antenne ESP32).
  L'élire « Outline » (magenta, peint en dernier) = pavé opaque qui masque
  le cuivre. Critère qui discrimine : un contour contient des TRAITS
  (Draw/Arc) ; un fichier fait uniquement de régions pleines est une zone.
  En plus : « Keepout » se peint désormais SOUS le cuivre (rang 5).
- **Le « contour » réel peut n'être qu'un fragment** : le GM1 de PCBB ne
  dessine QUE le bord haut façonné (encoches + languettes — 68 % de la
  largeur, 24 % de la hauteur de la carte). Exiger une couverture sur les
  DEUX axes rejette le vrai contour ; l'heuristique retenue = ≥ 60 % de
  l'étendue de la carte sur AU MOINS un axe.
- **Bbox « grep » trompeuse** : estimer l'étendue d'un Gerber en regexant
  tous les X/Y du fichier compte aussi les D02 (déplacements) — le GM1 de
  PCBB semblait couvrir 88×50 mm alors que ses objets DESSINÉS tiennent
  dans 67×13. Toujours mesurer sur les objets parsés (fileBbox), jamais
  sur le texte brut.
- **Excellon seul via IPC** : `connect open` d'un .TXT de perçage marche
  depuis le fix single-file (sniff M48) — 330 cercles pour PCBB1.TXT,
  utile pour inspecter les perçages sans le reste du kit.

## 2026-07-17 — Premier run réel de gerber-ref-diff (calibration)

- **Fausse alerte (récidive, variante capture)** : le premier run réel
  affichait ~27 % d'écart d'encre sur les 4 couches cuivre et un diagnostic
  « les pistes re-dessinées après LPC sont mangées ». FAUX : la composition
  par calque suit déjà strictement l'ordre du document (vérifié par golden
  synthétique lpc_redraw.gbr + sondes de pixels, ET en injectant exprès le
  bug « deux passes » — les sondes le détectent). Le vrai coupable : les
  DÉCORATIONS du canvas (glyphe UCS, réticule collé aux bords) gonflaient la
  bbox d'encre de la capture côté VikiCAD → crop faussé → dhash/encre
  divergents sur TOUTES les couches. Règle : toute comparaison d'images
  contre un renderer de référence passe par `screenshot PATH clean` (capture
  sans overlays), jamais par le grab décoré.
- **Un masque « plus clair que le fond » perd les calques noirs** : les
  perçages (calque Drill, noir 0x000000) se dessinent PLUS SOMBRES que le
  fond du canvas (24,26,28) — un seuil de luminance les efface du masque.
  Côté VikiCAD le masque d'encre est « différent de la couleur du fond »
  (échantillonnée au coin, zoom-extents garantit la marge), pas un seuil.
- **Divergence résiduelle connue** : perçages = ANNEAUX (CircleEntity
  cosmétique) chez nous vs DISQUES pleins chez gerbv → dhash .TXT plus haut
  (58/104 vs médiane ~25) mais sous seuil. Affichage rempli = candidat G2.
  → RÉGLÉ le jour même : `CircleEntity::buildPrimitives` remplit le disque
  quand l'entité porte le tag `plated` de l'importeur Excellon (dhash .TXT :
  11/40). Le renderer de référence sert aussi à ÇA : transformer une dette
  d'affichage floue en chiffre qui baisse.
- **Une composition en 2 passes ≠ ordre de peinture Gerber** : « tous les
  LPD puis tous les LPC » est SÉduisant (deux boucles simples) mais faux —
  un objet LPD re-dessiné APRÈS un clear doit rester visible dedans, et un
  clear suivant peut le re-manger. La seule sémantique correcte est
  l'alternance SourceOver/Clear objet par objet dans l'ordre du document ;
  verrouillée par le golden lpc_redraw.gbr + 5 sondes de pixels gui-smoke.
- **gerber-ref-diff est maintenant un stage de gui-smoke** (~12 s, SKIP
  silencieux sans gerbv/kits) : la parité visuelle avec gerbv ne peut plus
  régresser sans casser le harnais.

## 2026-07-17 — G2 pile de couches (alpha/rang/rôle, BOARDVIEW)

- **Le comparateur d'encre en niveaux de gris est aveugle au rouge↔bleu** :
  les cuivres top (0xE53935) et bottom (0x3D7EFF) ont des luminances quasi
  égales (108 vs 121, sous le seuil de 16 niveaux du bp gui-smoke) — un swap
  d'ordre de pile peut rendre « 0 pixel changé » en gris alors que le plan a
  visiblement changé de couleur. Valider les inversions de pile par sonde
  RGB (pixel du plan : (229,57,53) → (61,126,255)), pas par le diff gris.
- **Égalité de rang = ordre du document** : le tri stable par rang de calque
  ne change RIEN quand tous les rangs sont à 0 — c'est ce qui garantit que
  les documents pré-G2 (et les hashes gui-smoke/refdiff existants) rendent
  bit-identique. Toute future clé de tri au rendu doit garder cette
  propriété « défaut = comportement historique ».
- **Miroir X au niveau caméra = gratuit partout** : en le posant dans les
  DEUX fonctions de mapping de Camera2d (worldToScreen/screenToWorld) +
  panPixels, picking, snaps, zoomAt et rubber band marchent sans une ligne
  de plus — et la sérigraphie bottom (stockée en miroir dans le Gerber) se
  lit à l'endroit, comme dans un vrai viewer CAM. Seul drawGrid a demandé
  une normalisation min/max de la fenêtre monde.

## 2026-07-17 — G2 mesure (MINDIST, snaps pastilles)

- **La distance « matière » se calcule sur la soupe du renderer** : plutôt
  qu'un algorithme par paire de types (n² de cas spéciaux), chaque entité
  se réduit via son propre buildPrimitives en capsules (stroke width/2),
  disques et polygones remplis — segment-segment/point-segment font le
  reste. Les caps ronds Gerber rendent ça EXACT pour les traces : distance
  des axes moins les demi-largeurs. Seuls les cercles gardent un chemin
  analytique dédié (disque plein, pas d'aplatissement).
- **Un bord-à-bord positif peut mentir : tester le containment.** Un
  perçage entièrement DANS sa pastille a une distance de FRONTIÈRE
  positive alors que la matière se recouvre — après la passe par paires,
  tester un point représentatif de chaque forme contre les polygones de
  l'autre (even-odd), sinon la « clearance » d'un via annulaire sort
  fausse.
- **Les bp du diff d'images planchonnent sur les traits fins** : une cote
  sur une carte de 90 mm change ~150 pixels sur un canvas d'1 Mpx = 1 bp,
  et le dhash 32×32 n'en voit RIEN. Le canvas 2D étant déterministe
  (QPainter, même process), le compte BRUT de pixels changés
  (img_px_changed, 0 attendu pour « identique ») est le bon outil pour les
  petits deltas — les seuils bp/dhash restent pour les changements de
  masse.

## 2026-07-17 — G2 inspection (dcode/tool, APERTURES, DRILLREPORT)

- **Les métadonnées de fab vivent à DEUX niveaux, pas un.** Le fait
  par-objet (quelle aperture M'a peint → `dcode` dans l'extra JSON de
  l'entité) et le fait par-fichier (la table des apertures → `camMeta` du
  calque). Tout mettre sur les entités duplique la table des centaines de
  fois ; tout mettre au calque perd le lien objet→aperture qu'exigera
  l'export G3. La séparation rend aussi DRILLREPORT honnête : les comptes
  se font sur les entités VIVANTES, les diamètres déclarés restent au
  calque.
- **Le commentaire vaut parfois plus que la géométrie : AMPARAMS.** Les
  primitives %AM d'un RoundedRect Altium (2 rects + 4 cercles) sont la
  vérité de RENDU mais illisibles pour un humain. Altium émet à côté
  `G04:AMPARAMS|XSize=...|CornerRadius=...|Shape=RoundedRectangle|` — la
  vérité de CONCEPTION. Parser ce commentaire (sans jamais s'en servir
  pour le rendu) donne l'inspecteur rêvé pour zéro risque géométrique.
- **Une colonne SQLite de plus = un étage de repli de plus, pas un
  remplacement.** Le SELECT à repli unique (G2) aurait envoyé les fichiers
  « d'hier » (alpha/rank/role présents, cam_meta absent) dans la branche
  legacy — pile de couches perdue en silence. Chaque génération de schéma
  garde SON étage : essayer le plus récent, descendre d'un cran à la fois.
- **Supprimer un défaut du constructeur oblige à traiter le CHARGEMENT.**
  Document() crée la couche « 0 » ; la dropper à l'import kit ne suffit
  pas — au load d'un .vkd sans ligne id 0, le défaut du constructeur
  réapparaîtrait. Le loader doit constater « le fichier n'a pas de 0 » et
  re-dropper le résidu (avec les mêmes gardes : rien ne la référence).
- **Un SELECT headless rend le GUI testable gratuitement.** Le panneau
  Propriétés ne s'inspectait qu'à la souris ; une commande SELECT de 40
  lignes + `propRows` dans query ui, et gui-smoke lit le CONTENU RÉEL du
  QTableWidget après sélection d'une pastille — l'inspecteur est verrouillé
  par le harnais, pas par une capture d'écran illisible.

## 2026-07-17 — Clôture G2 (revue adversariale)

- **Even-odd n'est PAS la sémantique des anneaux Gerber : c'est l'UNION.**
  Une pastille macro Altium (RoundedRect) flashe des anneaux qui se
  RECOUVRENT (2 rects + 4 disques de coin) ; le renderer SOLID remplit
  chaque anneau individuellement (= union à l'écran), mais le containment
  de MINDIST appliquait la parité even-odd À TRAVERS les anneaux : un
  point couvert par 2 anneaux comptait « dehors » et un perçage enterré
  dans la pastille sortait avec une clearance positive étiquetée
  « exact ». Règle : even-odd DANS un anneau (polygone simple), union
  ENTRE anneaux — et tout test géométrique doit suivre la sémantique du
  RENDERER, pas celle qui arrange l'algorithme. Attrapé uniquement parce
  que la revue a recalculé à la main depuis les fichiers bruts ; les cas
  mono-anneau passaient tous.
- **Une revue adversariale qui recalcule TOUT à la main paie.** Les 3
  rapports G2 étaient « verts partout » ; le recoupement indépendant
  (DRR/REP/coordonnées brutes du Gerber) a quand même sorti un bug majeur
  + un biais de ~2 µm (polygones inscrits, dette PCB_CAM). Les valeurs
  vérifiées à 1e-9 par un chemin INDÉPENDANT valent plus que dix tests
  qui reproduisent le calcul du code.
- **Assumé : le snap Center au point d'insertion vaut pour TOUT insert**,
  pas seulement les pastilles GBR-* (InsertEntity::snapPoints est
  générique). Dans un dessin 2D legacy, Center près d'un bloc peut donc
  accrocher son point d'insertion en plus des vrais centres de
  cercles/arcs internes. Comportement voulu (symétrie Endpoint/Center,
  utile aussi pour les blocs mécaniques) — si un jour ça gêne, restreindre
  au préfixe de nom de bloc, pas au SnapEngine.

## 2026-07-17 — G3 écrivain RS-274X

- **Ré-émettre la définition D'ORIGINE bat toute reconstruction.** Le
  renderer VikiCAD approxime les tracés à aperture RECT en bouts ronds
  (dette G1), mais l'export n'a PAS à reproduire notre rendu : il ressort
  l'ADD..R d'origine (camMeta) et gerbv peint l'exporté exactement comme
  l'original — dhash 0/1024 sur 28 couches réelles. Corollaire : le juge
  du test de vérité doit être le renderer de référence des DEUX côtés
  (gerbv vs gerbv), jamais notre propre pipeline.
- **Un comparateur point-à-point casse sur les formes RE-TESSELLÉES.** Un
  insert de pastille ronde scalé ×2 ressort en `C,d×2` ; au ré-import la
  tessellation (tolérance de corde fixe 1e-3) met PLUS de points sur le
  cercle plus grand — anneaux 61 vs 87 points pour la MÊME forme. Le
  comparateur de round-trip doit dégrader en métriques de forme (bbox à
  2 tolérances de corde près + aire à 1 %) quand les comptes de points
  diffèrent, et rester point-à-point sinon.
- **Piège Catch2/QString** : `text.contains("D15*")` matche aussi
  `%ADD10ROUNDEDRECTD15*%` — sur du Gerber, toujours ancrer les checks de
  sous-chaînes sur le préfixe de statement complet (`%ADD10...`, `%AM...*`).

## 2026-07-17 — G3 écrivain Excellon

- **Trancher un dialecte par l'expérience, pas par la doctrine.** Les deux
  candidats (METRIC,TZ 3:3 entiers vs coordonnées décimales explicites) ont
  été générés depuis le kit A réel et rendus par gerbv AVANT d'écrire le
  writer : bit-identiques à l'original Altium (dhash 0/1024, encre 0.000 pt),
  y compris avec hits modaux (87 lignes à axe omis) et picture
  `METRIC,TZ,0000.000`. gerbv honore aussi le commentaire `;FILE_FORMAT=4:4`
  (prouvé par l'absence de facteur 10 sur le rendu). Choix : décimales
  explicites — auto-descriptives (immunes au piège 3:3 vs 4:4 et LZ/TZ qui
  a justifié tout le soin du parseur G1) et pleine précision 1e-6 mm là où
  3:3 tronque à 1e-3.
- **Jamais de coordonnée sans point décimal dans ce dialecte.** Le trim des
  zéros de traîne doit garder « .0 » (`X24.0`, pas `X24`) : un entier nu
  retomberait dans l'arithmétique de suppression de zéros du consommateur —
  exactement l'ambiguïté que les décimales éliminent. Le test du dialecte
  vérifie qu'AUCUNE ligne X/Y n'est sans point.
- **Diamètre d'outil = celui du PREMIER cercle du groupe, pas le seau
  1e-4.** Grouper à 1e-4 mm mais écrire le diamètre pleine précision du
  premier cercle rencontré : un import Altium non édité (0.299974 mm issu de
  0.01181 in) fait alors le round-trip exact à 1e-6, au lieu de ressortir
  « 0.3 » arrondi. Les conversions 2:5 inch → mm tombent d'ailleurs
  TOUJOURS sur 6 décimales exactes (entier × 254 / 1e6).

## 2026-07-17 — G3 boucle CAM (export kit, PANELIZE, pont DXF)

- **Un rapport et un writer qui regardent le même objet doivent partager la
  MÊME règle d'appartenance.** DRILLREPORT ne comptait que les cercles
  tagués `tool` (importés) alors que l'écrivain Excellon exporte AUSSI les
  cercles nus des calques à rôle Drill : un trou dessiné dans VikiCAD était
  exporté mais invisible au rapport — l'incohérence est sortie en exécutant
  l'exemple de doc, pas par un test. Règle : sélection ET platage par
  défaut copiés du writer (tag sinon rôle), l'outil affiché « new ».
- **Tester « la pastille a bougé » sur un kit réel = scoper par calque.**
  Au même (x,y) qu'une pastille cuivre vivent ses flashes mask/paste ;
  « plus rien à l'ancienne position » n'est vrai QUE sur le calque édité —
  le test global échouait avec 2 inserts « restants » parfaitement
  légitimes.
- **Jamais d'arrondi-à-la-grille pour comparer deux multisets de
  flottants.** `round(x*1e4)` fait basculer de seau une valeur posée SUR la
  frontière pour un chouia de 1e-12 (vu sur les positions de flash après le
  hop DXF) : trier puis comparer par paires avec tolérance.
- **L'encre brute de gerbv est un excellent invariant d'échelle.** À DPI
  fixe et sans crop, le COMPTE de pixels encrés d'un panel 2×2 vaut 4,007×
  celui de la carte — vérité de panélisation en 6 lignes de PIL, aucune
  géométrie à recalculer.

## 2026-07-17 — Clôture G3 (revue adversariale de l'export)

- **« Légal selon la spec » ne suffit pas pour un format d'échange : viser
  le silence chez le consommateur le plus vieux.** Le %TF nu est du X2
  parfaitement valide, mais gerbv (pré-X2) loguait CRITICAL sur CHAQUE
  fichier exporté — et un fab avec un viewer daté verrait pareil. Altium
  met ses attributs X2 en commentaires `G04 #@!` précisément pour ça ;
  faire pareil coûte une ligne. Même famille : un fichier 100 % régions
  sans %AD se fait sniffer « RS-274D » — UNE aperture placeholder inutile
  suffit. Vérité opérationnelle : `gerbv --export=png` DOIT être
  stderr-silencieux sur nos exports.
- **Un token atteignable seulement par heuristique de nommage = feature
  morte, et les tests peuvent codifier le bug.** Drill-NPTH : writer et
  rapport géraient le rôle, mais aucune commande ne pouvait le POSER
  (absent des specs) et le mapping nom→rôle matchait le préfixe DRILL
  d'abord. Deux tests existants VERROUILLAIENT le mauvais comportement
  (`role == "Drill"` sur le calque NPTH). Leçon double : pour chaque
  valeur d'un enum de comportement, un test doit passer par le CHEMIN
  UTILISATEUR (commande), pas par le setter interne ; et matcher les
  préfixes du plus long au plus court.
- **Un export multi-fichiers qui échoue au milieu doit nettoyer derrière
  lui.** 9 fichiers .G** plausibles + pas de .TXT = un kit sans perçages
  expédiable par un script qui ignore le JSON. Supprimer les fichiers
  déjà écrits ET les nommer dans l'erreur ; l'alternative temp+rename est
  plus lourde pour zéro gain ici.
- **Toute commande multiplicative (grille, réseau) mérite un plafond
  chiffré.** PANELIZE 100 100 (faute de frappe plausible) = 23 M
  d'entités clonées dans UNE transaction : minutes de gel + Go de RAM +
  undo qui double. Mesurer le coût unitaire (4.5 µs/entité), choisir un
  cap qui reste undoable (2 M ≈ 9 s), refuser AVANT la transaction avec
  le calcul affiché.
- **La parité CLI/GUI se teste sur les REFUS, pas seulement les succès.**
  `export FILE.vkd gerbers` (slash oublié) : la GUI répondait « unsupported
  format », le CLI écrivait un DXF nommé « gerbers » avec ok:true — le
  fallback « tout le reste est du DXF » datait d'avant les cibles
  répertoire. Chaque canal doit refuser les mêmes entrées.

## 2026-07-23 — Clôture « point de départ 3D » (revue adversariale)

- **Piège .scr/.vks des étapes optionnelles (corrigé)** : une commande en
  attente à une étape « mot-clé optionnel » (`WORKPLANE XZ` à son prompt
  `[OFFSET]`) consommait le premier token de la LIGNE SUIVANTE comme
  terminaison, puis `finishCommand` jetait le reste de la ligne —
  `WORKPLANE XZ` + `RECT ...` produisait un document VIDE avec ok:true.
  Correctif générique : `Step::doneRepush()` — la commande déclare le
  token non consommé et le CommandProcessor re-soumet ce token + la
  suite comme NOUVELLE ligne de commande (la vraie sémantique AutoCAD).
  Règle : toute étape optionnelle à mot-clé doit repousser les tokens
  étrangers, jamais les avaler. Reproduit par test AVANT le fix
  (test_workplane_planes.cpp, 4 sections : .vks, barre de commande,
  chaînage sur une ligne stricte).
- **« Vérifié par gui-smoke » doit se grep-er dans gui-smoke.** Le flux
  sketch-sur-face (beginSketchOnFace) était déclaré couvert par le
  harnais alors qu'aucune ligne ne l'exerçait (le harnais ne testait que
  SKETCH NEW/CLOSE). Avant d'écrire « le harnais couvre X » : `grep X
  scripts/gui-smoke.sh`. Couverture ajoutée : phase « face: » (pick3d
  centre → sketchface → CIRCLE → SKETCH CLOSE → EXTRUDE, volume/bbox
  du cylindre prédits à la main).

## 2026-07-23 — Clôture « ergonomie sketch » (revue adversariale)

- **PIÈGE IPC préexistant (documenté, non corrigé — hors périmètre) : une
  commande laissée EN ATTENTE d'un prompt avale les `exec` suivants.**
  En session `connect`, un `exec "SELECT 0,0 40,20"` qui échoue au parsing
  des ids (« expected entity ids ») laisse la commande ACTIVE ; les lignes
  exec suivantes (`RO 1 0,0 30`, `SELECT 1`…) sont consommées par le
  prompt EntitySet pendant, silencieusement. Déblocage : `connect exec ""`
  (Enter vide = Finish). Règle de pilotage IPC : après un exec qui peut
  laisser un prompt ouvert, vérifier le message retourné et envoyer un
  `exec ""` avant la ligne suivante. (Le chemin submit() strict/non-strict
  est antérieur au lot ergonomie ; à corriger un jour côté processeur —
  un exec strict ne devrait jamais laisser une commande suspendue.)
- **La liste d'un refus ambigu parle en noms CANONIQUES** : `D` liste
  ERASE (atteint via son alias DEL) et TEXTEDIT (via DDEDIT). C'est le
  design voulu (les préfixes matchent aussi les alias, dédupliqués par
  commande canonique) et rien n'est lancé, mais si un utilisateur s'en
  étonne, la réponse est là. Corollaire vérifié : `G` lance GEAR et `W`
  lance WORKPLANE — préfixes uniques légitimes.
- **Un commentaire de test avec des chiffres « à la main » se recalcule
  comme le test lui-même.** La revue a attrapé un `|v3|² = 724` qui vaut
  925 dans test_rect_profile.cpp — les assertions étaient justes, le
  commentaire non. Un chiffre faux en commentaire coûte une heure au
  prochain lecteur qui refait le calcul.

## 2026-07-25 — Maillages STL et couleurs STEP

- **Un STL binaire peut commencer par le mot `solid`.** L'en-tête binaire
  fait 80 octets libres et beaucoup d'exportateurs y écrivent
  `solid <nom>` : 12 des 13 STL du coffre de Lex sont dans ce cas. Toute
  détection ASCII/binaire par préfixe est donc FAUSSE. Le critère fiable
  est arithmétique : `taille == 84 + 50 × nb_triangles`. `RWStl::ReadFile`
  et le `STLLoader` de three.js font tous deux la bonne chose ; c'est le
  code de diagnostic écrit à la va-vite qui se trompe.
- **Une face porteuse d'une seule triangulation n'a AUCUNE `TopoDS_Edge`.**
  C'est ce qui rend l'import STL gratuit pour le canevas 2D : la garde
  `edges > 0 && edges <= 4000` de `SolidEntity::updateCache()` saute le
  HLR d'office. À retenir avant d'ajouter un traitement qui suppose des
  arêtes — sur un maillage il ne verra rien, ou pire, tournera à vide.
- **`STEPControl_Reader` ne lit QUE la géométrie.** Couleurs, noms de
  pièces et arbre d'assemblage sont silencieusement jetés. Le lecteur qui
  les voit est `STEPCAFControl_Reader` avec `SetColorMode(true)` /
  `SetNameMode(true)` — ces modes sont à FALSE par défaut, donc les
  oublier redonne exactement l'ancien comportement sans le moindre
  message. Symétrique côté écriture : `STEPControl_Writer` n'écrit aucune
  couleur, il faut `STEPCAFControl_Writer` alimenté par un doc XCAF.
- **Chercher la couleur au niveau de la PIÈCE ne trouve rien.** Les vrais
  exportateurs stylent chaque CORPS : SolidWorks écrit
  `STYLED_ITEM → MANIFOLD_SOLID_BREP`, un par solide. La recherche doit se
  faire par `TopAbs_SOLID`, sur la forme NON DÉPLACÉE (c'est celle
  qu'XCAF a indexée — déplacer avant de chercher casse la correspondance).
- **Un nom de matériau ne dit pas sa couleur.** Vu dans les fichiers de
  Lex : `COLOUR_RGB('Opaque(232,173,35)', 0., 0., 0.)`. SolidWorks garde
  les valeurs du sélecteur dans le NOM et exporte du noir pur. Rapporter
  le fichier, jamais le nom.
- **Un style STEP peut être orphelin** : chaîne complète
  `COLOUR_RGB → FILL_AREA_STYLE_COLOUR → … → PRESENTATION_STYLE_ASSIGNMENT`
  que plus aucun `STYLED_ITEM` ne référence. Avant de conclure « on perd
  une couleur », remonter la chaîne de références jusqu'au bout.
- **Distinguer « pas de couleur dans le fichier » de « couleur perdue ».**
  Les deux se ressemblent à l'écran (tout gris). D'où les compteurs
  `colored`/`named` de `StepResult`, remontés dans le JSON du CLI et dans
  la ligne d'historique : ils décrivent ce que le FICHIER portait. Un
  AP203 nu n'a légitimement aucune couleur.
- **Mesurer avant d'écrire le commentaire.** Le plafond de MESH2SOLID
  était documenté « 50k prend des minutes et des gigaoctets » — écrit
  avant la mesure. Réalité : 39 s et 817 Mo à 52 484 triangles, 48 s et
  1,64 Go à 107 628 (debug). Faux sur le temps, juste sur la mémoire.
- **Un test d'injection qui n'injecte rien est un test vert menteur.** Le
  premier essai (`sed` avec des tabulations sur un fichier indenté aux
  espaces) n'a modifié aucune ligne ; la suite est passée au vert sur du
  code intact. TOUJOURS vérifier que l'injection a bien été posée
  (`grep -c`) avant de lire le résultat.

## 2026-07-25 — Presse-papier (Ctrl+C/X/V)

- **Une commande qui SÉLECTIONNE son résultat arme le pickfirst pour la
  commande tapée suivante.** PASTECLIP laisse le collage sélectionné
  (voulu : MOVE immédiat en GUI) ; au smoke, le `CUTCLIP <ids>` suivant a
  pris la sélection et AVALÉ les ids tapés sans un mot (les tokens
  restants meurent avec la commande terminée). Remède de script : `SELECT`
  nu avant toute commande à ids explicites — la phase ergo le faisait
  déjà. À retenir pour toute future commande qui écrit dans la sélection.
- **Un aller-retour presse-papier DANS le même processus ne prouve pas le
  transport OS.** QClipboard ressert son propre QMimeData sans que les
  octets traversent le compositeur ; sous Wayland, le vrai passage
  n'existe qu'à la demande d'un AUTRE client. Preuve honnête : deux
  instances réelles (la 2e VOLE la socket IPC `vikicad` par
  `removeServer`+`listen` — utile ET destructeur : l'instance A devient
  impilotable, d'où la phase en FIN de smoke).
- **ShortcutOverride est l'arbitre texte/entités, pas nous.** Un QAction
  `ApplicationShortcut` sur Ctrl+C/V/X perd contre un QLineEdit focusé
  (qui accepte les touches standard via ShortcutOverride) — c'est
  précisément ce qu'on veut, et c'est déjà ce qui route Ctrl+Z vers
  l'undo de texte de la barre. Aucune garde de focus à coder ; ne PAS
  redéclarer ces touches dans shortcuts.json (doublon = ambigu = mort).

## Export DWG (chantier Enregistrer sous / DWG, 2026-07-26)

- **Un écrivain de fichier se juge à la RELECTURE INDÉPENDANTE, jamais au
  fichier produit.** Le premier DWG sorti de dxf2dwg contenait bel et bien
  LINE, CIRCLE et LWPOLYLINE dans sa carte d'objets (dwgread les listait)…
  mais ownerhandle absent = entités ORPHELINES, jamais rattachées à
  `*Model_Space` : tout lecteur voyait un dessin VIDE. Taille non nulle,
  exit 0, objets présents — et pourtant rien. Le verdict n'est venu que du
  cycle complet écrire → relire par une AUTRE implémentation → compter.
- **« AutoCAD le lit » ne veut pas dire canonique.** libdxfrw écrivait une
  section CLASSES vide, des entités sans owner 330 et la rotation MTEXT en
  groupe 50 : AutoCAD tolère les trois, LibreDWG refuse les trois (dont un
  FATAL). Écrire ce qu'AutoCAD ÉCRIT (owners, vecteur 11/21/31, pas de
  section creuse) sert tous les lecteurs stricts — patches 0005/0006,
  vendorisés et documentés.
- **Le message d'erreur d'un parseur peut nommer le mauvais coupable.**
  « Unknown DXF code 21 for HATCH » × 6 : reproduit à l'identique avec une
  section ENTITIES **VIDE** — les fautives étaient dans les BLOCS, et
  l'étiquette « HATCH » du message ne désignait même pas l'objet en cause
  au moment où j'ai bissecté. Bissecter le FICHIER (sections, puis entités
  une à une), pas la piste suggérée par le libellé.
- **Bissection par suppression : vérifier que chaque variante reste un
  fichier VALIDE.** Mes tranches h*/bh* cassaient parfois l'alternance
  code/valeur (« Unexpected DXF end-of-file ») : les résultats binaires
  oui/non restaient exploitables en DIFFÉRENTIEL (compte d'erreurs), mais
  « pas de DWG produit » ne voulait plus rien dire — j'ai failli conclure
  que des hachures innocentes étaient fatales.

## 2026-09-24 — Issue #8 : MESH2SOLID, orientation et coques multiples

- **Un volume signé négatif peut être parfaitement « valide ».** Le sew OCCT
  transmet la winding d'entrée sans la juger ; `BRepBuilderAPI_MakeSolid` en
  fait un `TopAbs_SOLID` que `BRepCheck_Analyzer` déclare VALIDE, et dont
  `BRepGProp::VolumeProperties` est négatif. Aucun garde-fou du projet ne
  l'attrapait : `requireSolid()` refuse les volumes nuls ou non positifs, mais
  il n'est appelé que par les producteurs de `SolidResult` (extrude, booléen,
  congé…) — **jamais par MESH2SOLID**, qui écrit sa forme directement via
  `beginModify`/`setShape`. Un chemin de production qui contourne le garde-fou
  central n'hérite pas de sa protection. Vérifier qui appelle quoi avant de
  supposer qu'une invariante tient.
- **L'orientation d'une coque fermée ne se déduit PAS de la géométrie.** Une
  surface fermée orientable a deux côtés ; la seule donnée géométrique ne dit
  pas lequel est « dehors ». Tout algorithme qui prétend le déduire devine. Le
  critère déterministe et bon marché est le **volume signé** : négatif = faces
  tournées vers l'intérieur. `BRepLib::OrientClosedSolid` l'applique ; c'est
  aussi ce que fait `trimesh.repair.fix_normals` côté Python.
- **Le sew peut rendre un `TopAbs_COMPOUND`, pas seulement un `TopAbs_SHELL`.**
  Un maillage d'union concaténée (deux corps qui se chevauchent sans partager
  un seul sommet — ce que produit une union `trimesh` naïve) se coud en
  plusieurs coques fermées disjointes, donc en compound. Le code ne testait que
  `sewn.ShapeType() == TopAbs_SHELL` : les deux moitiés, pourtant étanches,
  étaient rapportées « open shell » et AUCUNE n'était convertie. Parcourir
  TOUJOURS par `TopExp_Explorer(..., TopAbs_SHELL)`, jamais par le type du
  nœud racine.
- **Un libellé binaire masque un cas réel.** « closed solid / open shell » ne
  distinguait pas « une coque fermée » de « 24 coques fermées » ni de « 1
  coque ouverte ». Compter les corps et le dire (`24 closed solids`) coûte une
  ligne et rend le rapport diagnostique au lieu d'être rassurant.
- **Un chiffre plausible peut être faux.** Avant correctif, `tronc-cerebral.stl`
  mesurait 19 104 mm³ — parfaitement plausible. Après : 21 465 mm³. 14 de ses
  24 coques étaient **soustraites** : le volume d'avant était le résultat de
  soustractions parasites. Un volume signé négatif est spectaculaire et se
  repère ; un volume positif mais faux ne se repère pas — c'est ce dernier qui
  voyage loin.
- **Invalidité PRÉ-EXISTANTE ≠ régression introduite.** `BRepCheck_Analyzer`
  déclare invalides certains maillages sewés. Mesure faite : la même invalidité
  apparaît sur le chemin d'AVANT correctif, sur le sew brut. La sonde
  comparative (brut vs corrigé, sur le même fichier) est ce qui a permis de
  trancher — sans elle, j'aurais pu « corriger » un bug inexistant ou en
  introduire un en croyant réparer. Toujours établir la ligne de base AVANT de
  conclure qu'un changement dégrade.
- **Sonder hors du dépôt avant d'écrire dans le dépôt.** Les quatre sondes
  autonomes (`/tmp/vp8/probe*.cpp`, liées directement contre OCCT) ont permis
  d'essayer chaque remède candidat et d'éliminer les faux bons — dont
  `ShapeFix_Shell::FixFaceOrientation`, qui **ne redresse pas** une coque
  fermée globalement inversée (elle ne corrige que l'incohérence locale entre
  faces voisines : c'est ce que fait déjà le sew). Le compilateur et le linker
  OCCT sont disponibles sans passer par CMake : `g++ probe.cpp
  -I/usr/include/opencascade -lTKernel -lTKBRep -lTKShHealing …`. Zéro
  itération de build sur 27 cibles pour une question de 10 lignes.

## 2026-09-24 (bis) — Issue #13 : un solide VALIDE peut être faux, et le piège hors dépôt

- **Un résultat plausiblement faux est plus coûteux qu'un échec.** `MakePipe`
  sur une spine à coude franc rend une forme que `BRepCheck_Analyzer` déclare
  VALIDE et dont la coque est FERMÉE — avec la moitié du volume. Aucun garde
  ne l'attrape : `requireSolid` ne rejette que le volume NUL (`> 1e-12`), et un
  demi-tube vaut 153,9. Le diagnostic n'est pas la validité, c'est le CHIFFRE
  attendu (π·r²·L) : quand une primitive a une formule fermée, la comparer.
  Même famille que « un volume positif peut être faux » (LESSONS, maillages
  multi-coques) : la validité topologique ne dit rien de l'EXACTITUDE.
- **Sonder OCCT directement, côte à côte, avant de choisir un remède.** Une
  sonde de 10 lignes liée contre OCCT (zéro build du projet) a départagé quatre
  voies sur la MÊME géométrie en un seul run : `MakePipe` global 50,0 % ;
  par jambe + `Fuse` 99,7 % ; `MakePipeShell` dans ses trois modes de
  transition 71,9/71,2/33,3 % avec `TopAbs_SOLID` absent. Le remède « évident »
  (`MakePipeShell`, fait POUR les coins) était le pire — ne pas le présumer.
- **Un correctif de découpage doit se prouver non-dégradant sur ce qui
  marchait.** Le chemin DROIT et l'ARC doivent donner exactement pareil avant
  et après ; mesuré 307,9 et 242,0 dans les deux états. Un découpage
  « inoffensif » qui change le cas simple est une régression silencieuse.
  Corollaire : les tests de régression doivent ÉCHOUER sans le correctif —
  vérifié ici, et ils tombaient sur les volumes exacts du bug (153,938 ;
  147,781).
- **La bibliothèque tierce accusée peut l'être vraiment — vérifier, pas
  supposer.** L'issue #12 semblait viser à côté (l'ordre des arguments de
  `manifold3d`) ; l'issue #13 accuse la même famille et a RAISON :
  `Manifold.rotate(v)` est un EULER x-y-z en degrés (sa propre docstring le
  dit), pas un axe-angle, donc `rotate(axe × angle)` dérive de 0° à 6,7° selon
  la direction — 0° pour les directions « faciles » du plan YZ, ce qui masque
  le piège. Le réflexe utile reste le même : lire la docstring de la fonction
  réellement installée (`inspect.getdoc` sur l'objet), mesurer, et ne pas
  conclure « pas notre bug » avant d'avoir reproduit le BESOIN avec nos moyens.
- **Un sweep à coude est un assemblage de jambes, pas un seul balayage.**
  Découper en jambes tangent-continues maximales (tangente d'arête par arête,
  `gp_Dir::IsEqual` à 1e-6) et réorienter le profil sur la tangente ET le
  départ de SA jambe — réutiliser la tangente globale centre la première jambe
  seulement. Le manque de quelques pour cent sur un coude est normal (l'angle
  est taillé) ; 50 % ne l'est pas.

## 2026-09-24 — Issue #12 : l'annulation silencieuse, et la demande qui vise à côté

- **« ok:true » peut cacher une annulation.** Un stage de sélection affamé
  (le glouton `EntitySet` a tout donné au stage précédent) retourne
  `Step::cancelled()`, que `drive()` traduisait en `{true, {}, false, {}}` —
  un succès parfaitement indistinguable d'une réussite pour un appelant
  headless. `SWEEP 1 2` sur une ligne répondait donc `ok:true` avec un
  document intact et ZÉRO message. Le refus explicite existait déjà pour le
  cas VOISIN (un token non-numérique, issue #2) mais pas pour la famine d'un
  stage : quand on écrit un garde-fou pour une forme d'échec, chercher les
  AUTRES formes du même échec. C'est un état de la machine à états, pas un
  cas particulier de commande — le correctif appartient au processeur, pas à
  SWEEP. Mesuré après coup, trois commandes vivantes tombaient dans le
  silence (`SWEEP` profil→chemin, `EXTRUDE … CUT` cible→profils,
  `PATTERN3D`), tandis que `MATE`/`SPLITFACE`/`CHAMFEREDGES` consommaient
  leurs ids autrement et que `LOFT` refusait déjà en s'expliquant — la
  frontière ne se devine pas, elle se sonde.
- **Un garde-fou headless doit connaître son mode.** Transformer toute
  annulation en erreur aurait cassé la GUI, où un Échap EST la réponse de
  l'utilisateur. La condition utile n'est pas « annulé » mais « annulé SANS
  UN MOT » : une commande qui s'est expliquée (LOFT nomme sa cause) a rendu
  son verdict et ne doit pas être réécrite. Mesurer le nombre de messages
  AVANT et APRÈS l'appel est plus robuste que de tester le type d'erreur.
- **La demande peut viser à côté, et le vérifier fait partie du travail.**
  L'issue accusait `manifold3d` (`cylinder(height, radius)`) — un piège
  réel, mais dans le GÉNÉRATEUR PYTHON du demandeur : `grep -ri manifold`
  dans le dépôt ne rend AUCUNE dépendance. Répondre « pas notre bug » aurait
  laissé l'agent coincé ; reproduire son BESOIN (un tube r=1,4 sur 85 mm)
  avec les moyens natifs a révélé le vrai bug, à nous, et la réponse utile :
  SWEEP construit le tube directement, sans STL ni bibliothèque tierce. Le
  bug rapporté et le bug trouvé n'étaient pas le même — chercher le second.

