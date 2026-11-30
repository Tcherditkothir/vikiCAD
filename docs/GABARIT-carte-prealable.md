# Gabarit — carte parente « PRÉALABLE Vivi · pull + rebuild + preuve »

**Source de vérité : ce fichier.** Copie lisible par les demandeurs distants (Pi, BigB,
fleetd) : `_2_Dossiers/_AGENTS/vivi-agents/gabarits/` dans le vault. Aucun outil à installer :
la carte parente n'est qu'un corps de carte à copier et à remplir, et son invocation est
`scripts/vikicad-maj.sh`, versionné dans ce dépôt (`docs/AGENT.md` §1d).

Doctrine Lex du 2026-11-30 : **chaque carte de test du praticien a cette mise à jour en
parent**. Une carte = une unité : la parente ne teste RIEN, elle amène le clone à l'état
visé et prouve que le binaire sert bien le code que la fille va juger.

---

## 1. Quand cette carte existe

Trois cas, tous réels sur ce dépôt :

| Situation | Pourquoi la parente est obligatoire |
|---|---|
| La fille juge une fonctionnalité fraîchement fusionnée (B2, B6, ACROSS…) | un binaire antérieur au merge ne contient pas la fonctionnalité : la fille jugerait du code qui n'est pas là |
| La fille tombe sur un piège déjà corrigé | sans rebuild, elle re-signale un bug mort et brûle une séance de praticien |
| Mise à jour de routine | `origin/main` a avancé (BigB pousse depuis `bigb-linux`) ; personne ne sait ce qui tourne |

## 2. Titre

```
PRÉALABLE Vivi (<AAAAMMJJ-HHMM>, <n>e passe) — pull jusqu'à origin/main <SHA ou « post-<jalon> »> + rebuild + preuve <FONCTION>, avant <carte fille>
```

Exemples réels (les trois passes du 2026-11-30, sans horodatage dans le titre — c'est justement
ce que ce gabarit ajoute) : *« PRÉALABLE Vivi (2e passe) — pull jusqu'à origin/main post-B6 +
rebuild, avant la vérification praticien V2 »* ; *« PRÉALABLE Vivi (3e passe) — pull jusqu'à
origin/main d505e1c + rebuild, mise à jour de routine »*.

L'horodatage est celui du moment où la carte est écrite (pas celui du run) : le board stocke
`created_at`, mais un demandeur distant qui ne voit que le titre et le corps — c'est le cas de
`fleetd` et du canal inter-agents — doit pouvoir dater la carte sans interroger le board. Le
SHA d'arrivée attendu reste la seule chose qui rend la preuve vérifiable des jours plus tard ;
quand il n'est pas connu à la rédaction, écrire `post-<jalon>` et le lire dans la section 1 du
rapport.

## 3. Corps — à copier, puis remplacer chaque `<…>`

```
REQUIS DE LEX (doctrine 2026-11-30) : « chaque carte de test du praticien a cette mise à
jour en parent ». La vérification praticien juge <FONCTION> ; sans rebuild, elle jugerait
un binaire où <FONCTION> n'existe pas.

CARTE FILLE : <id kanban de la fille, ou « à créer : <titre> — condition d'entrée »>

ÉTAT GIT ATTENDU AVANT
  dépôt   /home/lex/LSB_LexSecondBrain/_1_Projets/vikicad
  branche main, HEAD = origin/main = <SHA 40 caractères ou « post-<jalon> », ou « inconnu au moment de la rédaction : lire la section 1 du rapport »>
  0 commit local non poussé · arbre suivi propre · N fichiers non suivis à préserver (jamais écrasés : nom+taille+mtime comparés)

CE QUE CETTE CARTE DOIT FAIRE — une seule invocation, dans le dépôt
  scripts/vikicad-maj.sh \
      --proof "<CMD> => <REGEX>" \
      --doc "<document témoin absolu>" \
      --report /tmp/maj-$(date +%Y%m%d-%H%M).txt

  La passe enchaîne : refus git → fetch/pull --ff-only → cmake --build → suite unitaire →
  gui-smoke → fraîcheur des trois binaires → preuves métier → rapport texte + JSON.
  Elle REFUSE plutôt que de réparer ; elle ne touche ni aux fichiers non suivis ni au code.

CE QU'IL FAUT LIRE DANS LE RAPPORT (et citer tel quel dans la clôture)
  §0 état de départ (HEAD, écart, arbre) · §1 sync git · §2 compilation · §3 compteurs de la
  suite (cas / passés / sautés / échoués + assertions) · §4 verdict gui-smoke (checks PASS /
  FAIL / SKIP) · §5 les TROIS dates de binaires · §7 les lignes de preuve · §8 état final ·
  puis `VERDICT: … (rc=N)` et TOUTES les lignes `LIMITE:`.

CODE DE SORTIE → décision : voir le tableau du §4 de docs/GABARIT-carte-prealable.md.
  rc=0 → la fille peut démarrer. Tout autre rc : NE PAS lancer la fille.

SORTIE ATTENDUE : SHA atteint, rc, compteurs bruts, dates des binaires, lignes de preuve,
limites nommées. Aucune modification de code, aucun commit, aucun push.
```

## 4. Tableau de décision — le code de sortie commande la suite

| rc | verdict | ce que ça veut dire | ce qu'on fait |
|---|---|---|---|
| **0** | OK | build, suite, gui-smoke et preuves verts ; les trois binaires postérieurs à la source la plus récente | **la fille peut démarrer** ; clore la parente en citant SHA + compteurs |
| 2 | USAGE | option fautive, dépendance absente (nommée par `need`), ou `--proof` sans `--doc` | corriger l'invocation de la carte, relancer ; la fille n'a pas démarré, rien n'est prouvé |
| **3** | REFUSÉ | état git : commits locaux non poussés, arbre suivi sale, `fetch` en échec, clone en retard en `--verify`, amont réécrit sans preuve par reflog | **un humain tranche** : pousser / ranger / accepter la réécriture (`--accept-rewrite`, branche de secours créée avant le `reset --keep`). Ne rien forcer, ne pas lancer la fille |
| **4** | BUILD ROUGE | `cmake --build` a échoué (les 25 dernières lignes sont dans le rapport) | **ne pas lancer la fille** ; ouvrir une carte de correctif (le produit ne compile pas sur `main`) |
| **5** | SUITE ROUGE | la suite unitaire échoue ou rapporte un cas en échec | idem : carte de correctif, pas de test praticien sur une suite rouge |
| **6** | GUI-SMOKE ROUGE | le harnais rend non-zéro ou imprime une ligne `FAIL` | idem ; joindre le log brut du répertoire `logs_dir` du JSON |
| **7** | PREUVE MUETTE | le binaire a tourné mais la mesure attendue manque ou `ok:false` | **la fonctionnalité testée en aval n'existe pas dans ce binaire** (ou la regex/doc est mauvaise) : vérifier le document et la commande, puis reconstruire la preuve ; ne pas lancer la fille sur cette fonction |
| **8** | BINAIRES PÉRIMÉS | un binaire est plus vieux que la source la plus récente, ou l'arbre n'est pas compilé (`--verify` sur un clone non compilé) | relancer **sans `--verify`** (passe complète) ; en `--verify`, c'est un refus attendu, pas une panne |
| 9 | VERROU | une autre passe tient `/tmp/vikicad-maj.lock` (`--lock-wait SEC`, défaut 1800) | attendre ou relancer ; jamais deux passes en parallèle |

`2` et `9` ne sont pas dans la liste d'origine de la doctrine : ils sortent du script et
doivent être traités comme « rien n'a été prouvé », pas comme un échec produit.

## 5. La preuve métier se choisit d'après la fonction jugée en aval

`--proof "CMD => REGEX"` s'exécute en `open <doc> --exec CMD` ; la première ligne de
`result.messages` est imprimée dans le rapport, la regex est cherchée dans **toutes** les
lignes. Deux conséquences mesurées :

- une regex trop large passe sur une ligne d'import — **choisir une regex que seule la
  fonctionnalité visée peut produire** ;
- pour lire la preuve complète, ouvrir le `proof-<n>.json` du répertoire `logs_dir` (le
  rapport n'imprime que la première ligne).

| Fonction jugée en aval | `--proof` | Ce que ça prouve | Document témoin |
|---|---|---|---|
| géométrie de base (toujours jouée, `--no-default-proof` pour la couper) | `RECT 0,0 40,30` + `EXTRUDE 10 1` + `DESCRIBE` → **`volume=12000\.0 mm3`** | le noyau géométrique répond : `solid 2 created (height 10)` puis `solid 2: volume=12000.0 mm3 area=3800.0 mm2` | aucun (document jetable) |
| ratsnest / index de connectivité (A1, B2) | `--proof "PCBRATSNEST => edge\(s\)"` | le board s'importe ET le calcul de ratsnest répond : `1 net(s) · 1 incomplete · 3 island(s) · 2 edge(s) · 3 copper object(s) · 2 multi-layer pad(s)` + `digest sha256:8254ba6c…` | `…/P0005_MTG_TOKEN_Elemental/P0005P.PcbDoc` |

Autre geste (routage, gloss, croisement, glisser) : la commande exacte se lit dans le banc
qui l'exerce déjà — `scripts/pcb-route-bench.sh`, `scripts/pcb-ratsnest-proof.sh`,
`scripts/pcb-drag-proof.sh`, `scripts/pcb-activeroute-proof.sh` — et le `--proof` se COPIE de
là. Ce gabarit n'invente aucune commande : si le banc n'existe pas, écrire le `--proof` après
l'avoir joué une fois à la main sur le document témoin et coller la sortie obtenue.

Deux exemples **copiés de runs réels** (aucune commande inventée) :

```sh
# 1) passe complète du 2026-11-30 13:12:57, rc=0 en 2 min 47 s
scripts/vikicad-maj.sh \
    --proof "PCBRATSNEST => net\(s\)" \
    --doc /home/lex/LSB_LexSecondBrain/_2_Dossiers/41-MTG/P0005_MTG_TOKEN_Elemental/P0005P.PcbDoc \
    --report /tmp/vikicad-maj-20261130-131257.txt
#   rapport §7 :
#   OK  [défaut] RECT 40x30 x EXTRUDE 10 -> solid 2 created (height 10)
#   document     : …/P0005P.PcbDoc
#   OK  [PCBRATSNEST] Imported Altium board …/P0005P.PcbDoc: 1 net(s), 3 component(s),
#                    10 pad(s), 7 pad(s) without net — 0 copper object(s), 33 net-less drawing(s)

# 2) re-vérification du 2026-11-30 13:15:39, rc=0 en ~3 s, aucune mutation
scripts/vikicad-maj.sh --verify --report /tmp/vikicad-maj-20261130-131539.txt
#   OK  [défaut] … volume=12000.0 mm3 (implicite : preuve géométrie)
```

**Correction mesurée le 2026-11-30 (13:35)** : la regex `net\(s\)` de l'exemple 1 est
satisfaite par la ligne d'import seule. Sur `P0005P`, `vikicad-cli open … --exec PCBRATSNEST`
rend `ok:true` avec `1 net(s)` dans le message d'import **et** la ligne de synthèse
`1 net(s) · 1 incomplete · 3 island(s) · 2 edge(s) …` ; `net\(s\)`, `edge\(s\)` et
`digest sha256:` correspondent tous les trois, mais seule `edge\(s\)` (ou `digest sha256:`)
exige la ligne produite par `PCBRATSNEST`. Pour un test de ratsnest, **prendre `edge\(s\)`** :
l'import seul ne prouve pas que le calcul tourne.

```sh
# 3) la ligne que ce gabarit prescrit, jouée pour de vrai (2026-11-30 13:30:27, rc=0 en 4 s)
scripts/vikicad-maj.sh --verify --proof "PCBRATSNEST => edge\(s\)" \
    --doc /home/lex/LSB_LexSecondBrain/_2_Dossiers/41-MTG/P0005_MTG_TOKEN_Elemental/P0005P.PcbDoc \
    --report /tmp/t_0237fc81/verify-gabarit.txt
#   §7 : OK  [défaut] RECT 40x30 x EXTRUDE 10 -> solid 2 created (height 10)
#        OK  [PCBRATSNEST] Imported Altium board …/P0005P.PcbDoc: 1 net(s), 3 component(s), …
#   et le proof-1.json du logs_dir porte, lui, la ligne qui a satisfait la regex :
#        1 net(s) · 1 incomplete · 3 island(s) · 2 edge(s) · 3 copper object(s) · 2 multi-layer pad(s)
#        digest sha256:8254ba6c08f2c91b3193037b670ada2ffbcdcbb2847531f8c6639f90baea114e
```

Ce troisième run prouve les deux pièges à la fois : la regex étroite passe, et le rapport
continue d'afficher la première ligne de `messages` — c'est le `proof-<n>.json` qui porte la
preuve, pas le texte du rapport.

## 6. Ce que la carte parente NE prouve PAS (à écrire dans le rapport, jamais en vert)

- **Kits Altium de référence absents** (`~/computer/pcbdoc-ref`, `~/computer/sch-ref`) :
  **N cas de test et M phases gui-smoke SAUTÉS**. Mesuré le 2026-11-30 : 34–36 cas sautés et
  4 phases sautées selon le run (`pcb: canvas`, `pcb2: selection/inspection/filter`,
  `e4: board setup`, `link: schematic↔PCB`). Un saut n'est pas un vert : donner le compte du
  run, jamais un adjectif.
- **La preuve métier ne couvre que ce que la regex exige.** Une passe sans `--doc` ne prouve
  rien sur un format métier (`.PcbDoc`, `.SchDoc`, Gerber) : le rapport l'écrit en `LIMITE:`.
- **`--verify` ne rejoue ni la suite ni gui-smoke** sauf `--with-tests` / `--with-smoke` :
  « aucune mutation » ne veut pas dire « tout revérifié ».
- **La relance d'une GUI vivante** n'est exercée que si une GUI tournait ; sinon le rapport
  dit « aucune GUI ne tournait : rien à relancer » (c'est un constat, pas une preuve).
- **`--version` nomme la source, il ne la date pas** : `vikicad-cli --version` renvoie la
  version du projet CMake et le SHA court du commit compilé (dérivés depuis `t_84c86f43` ;
  avant, il répondait `0.1.0` codé en dur). Il dit donc QUEL commit est dans le binaire,
  jamais s'il est plus récent que les sources. La preuve d'une build à jour reste la DATE des
  trois binaires (`build/debug/cli/vikicad-cli`, `build/debug/gui/vikicad`,
  `build/debug/tests/vikicad-tests`) comparée à la source la plus récente.
- La parente ne dit rien de l'**ergonomie** : c'est le travail de la fille, avec un humain
  devant l'écran.

## 7. Emplacement et copies

| Où | Quoi | Pour qui |
|---|---|---|
| `docs/GABARIT-carte-prealable.md` (ce fichier) | source de vérité, versionnée | `vivi-programmer-vikicad` et `bigb-programmer-vikicad-02` |
| `docs/AGENT.md` §1e | pointeur d'une page : la passe existe, la carte a un gabarit | tout agent qui lit le guide |
| `_2_Dossiers/_AGENTS/vivi-agents/gabarits/` (vault) | même contenu, frontmatter vault | demandeurs distants (Pi, BigB), Lex, ZCode |
| corps du §3 | texte prêt à coller | `kanban_create --body`, `fleetd`, un humain pressé |

**fleetd** crée les cartes à distance avec le corps qu'on lui donne : il ne lit pas ce
dépôt. Pour une carte créée depuis BigB/Pi, coller le §3 rempli dans `--body` (ou dans le
fichier de demande du canal) — c'est pour ça que le gabarit existe aussi dans le vault.

## 8. Exemple réellement créé

Carte **`t_45ff5b0c`** (board de Vivi, 2026-11-30), `todo` tant que la carte produit
`t_84c86f43` (`vikicad-cli --version` dérivé du CMake) n'a pas atterri :

- titre : *« PRÉALABLE Vivi — pull jusqu'à origin/main post-`--version` + rebuild + preuve
  ratsnest (edge(s) sur P0005P), avant la vérification praticien V3 »* — créée quelques minutes
  avant que l'horodatage n'entre dans la règle du §2 ; la prochaine le portera ;
- parent : `t_84c86f43` — la passe ne part qu'une fois le correctif produit fusionné ;
- invocation dans le corps : `scripts/vikicad-maj.sh --proof "PCBRATSNEST => edge\(s\)"
  --doc …/P0005P.PcbDoc --report /tmp/maj-$(date +%Y%m%d-%H%M).txt` ;
- fille : la vérification praticien V3, à créer par Lex / `vivi-dessinateur`.

Le gabarit n'est utile que s'il a servi une fois ; celui-ci a servi le jour où il a été écrit.

```sh
hermes kanban create "PRÉALABLE Vivi — pull jusqu'à origin/main post-<jalon> + rebuild \
+ preuve <FONCTION>, avant <carte fille>" \
  --assignee vivi-programmer-vikicad \
  --body "<corps du §3 rempli>" \
  --parent <carte produit qui doit atterrir avant> --priority 55
```
