# Le clavier de vikiCAD — table de référence (alignée sur Altium 18)

> Document de référence pour Lex. **La source de vérité reste la commande `KEYS`**, qui lit
> la table réellement chargée : `KEYS` (toute la table), `KEYS <action>` (une ligne avec sa
> source), `KEYS RELOAD` (relire le fichier sans redémarrer). Si ce document et `KEYS`
> divergent, c'est `KEYS` qui a raison et ce document qu'il faut corriger.

## Pourquoi

Demande de Lex, 2026-11-29 : « j'avais surtout au routage l'habitude d'utiliser les raccourcis
clavier Altium 18 qui fonctionnent en menu ; si tu es capable de t'aligner sur presque les
mêmes, ce serait super, ma mémoire musculaire va m'aider à reprendre la main. »

Trois règles ont guidé le travail :

1. **Aucune combinaison n'est codée dans un widget.** La table vit dans
   `core/cmd/Keymap.cpp` (défauts livrés) et dans `~/.config/VikiCAD/keymap.json`
   (modifiable par Lex). Le canevas, les menus et la commande `KEYS` lisent la même table :
   rebinder une touche déplace la touche, l'entrée de menu et le geste ensemble, sans
   recompiler.
2. **La liste de référence est lue dans la documentation Altium**, pas récitée de mémoire.
   Chaque ligne cite la page et la combinaison exacte qu'Altium imprime.
3. **Ce qui ne peut pas être repris est un écart nommé, pas un silence.** Une combinaison
   Altium qui n'a pas d'équivalent ici apparaît comme `gap` avec sa raison, dans `KEYS` et
   dans le menu *Route ▸ Altium has them, vikiCAD does not*.

## Le fichier

```
~/.config/VikiCAD/keymap.json          (ou $VIKICAD_KEYMAP)
```

Semé au premier lancement avec les lignes modifiables. Format : un tableau `bindings`, chaque
entrée portant `action` et `key`. `"key": ""` débinde volontairement une action.

```json
{
  "version": 2,
  "bindings": [
    { "action": "pcb.route.width",  "key": "Ctrl+Alt+W" },
    { "action": "pcb.route.props",  "key": "" }
  ]
}
```

Il n'y a **pas** d'ajout d'action depuis le fichier : on rebinde ce que la table connaît, on
n'invente pas une action qui n'aurait pas de comportement derrière. Une action inconnue est
refusée en la nommant.

### Collisions : refus explicite, jamais « le dernier gagne »

Deux actions sur la même combinaison **perdent toutes les deux** la combinaison, et l'erreur
cite les deux (ou les trois) actions :

```
! keymap: 'Ctrl+L' is claimed by 'Take back the last segment' (pcb.route.back) and
  'Cycle the corner mode (45 / 90)' (pcb.route.corner) and 'Choose the routing layer
  (pop-up list)' (pcb.route.layer.choose) — refused: pcb.route.back, pcb.route.corner,
  pcb.route.layer.choose. Two actions on one combination fire NEITHER, so nothing is bound
  until the file gives one of them another key.
```

La raison de cette sévérité est historique : deux `QAction` sur une même combinaison font que
Qt déclare le raccourci ambigu et **n'en déclenche aucun**. C'est le « Ctrl+Z mort » du début
du projet ; une combinaison qui ne fait rien du tout est pire qu'une combinaison absente.

## Les touches

### Pendant le tracé d'une piste (`PCBROUTE` actif)

Ces touches ne s'appliquent **que** pendant le geste : hors geste, elles repartent vers la
barre de commande comme n'importe quel caractère. C'est ce qui permet à `L` de rester l'alias
de `LINE` et à la saisie de ne jamais être cassée.

| Touche | Action | Effet mesuré | Altium | État |
|---|---|---|---|---|
| `Backspace` | Retirer le dernier segment | le dernier objet posé est retiré, la route continue | Backspace | implémenté |
| `+` / `*` (pavé) | Couche suivante, **avec un via** | via 1-32 posé, segment suivant sur la couche 32 | `+ or * (numeric keypad)` | implémenté |
| `-` (pavé) | Couche précédente, avec un via | second via 1-32, retour sur TOP | `- (numeric keypad)` | implémenté |
| `Ctrl+L` | Choisir la couche de routage | menu des couches cuivre **du tableau**, le choix pose le via | `Ctrl+L` | implémenté |
| `Shift+Space` | Mode d'angle | le hop suivant devient deux segments alignés sur les axes | `Shift+Spacebar` | implémenté (45/90 ; voir écarts) |
| `Shift+W` | Largeur de piste | la piste posée fait 0,3500 mm (lu dans l'entité) | `Shift+W` | implémenté |
| `3` | Source de la largeur | passe à Rule Minimum : 0,1016 mm (la valeur de la règle) | `3` | implémenté |
| `Tab` | Propriétés sans quitter le geste | largeur / angle / couche / net réglables, la route continue | `Tab` | implémenté |
| `Shift+R` | Mode de résolution de conflit | cycle `STOP → WALKAROUND → PUSHSHOVE → CROSS → IGNORE` ; le mode courant est dans le prompt | `Shift+R` | implémenté (PCB-C1, CROSS en PCB-RT1) |
| `Ctrl+Shift+G` | Gloss de la route **en cours** | le cuivre du geste est retracé sur place (4 → 1 segment, 2 → 0 coin mesurés sur `S5M0PCBA1`) et la route CONTINUE ; `Tab` élargit le scope au net, puis à ses autres couches | `Ctrl+Shift+G` | implémenté (PCB-C2) |
| `Shift+E` | Snap électrique | bascule le collage aux objets | `Shift+E` | implémenté |
| `Shift+F1` | Liste des touches valides à cette étape | lit la table chargée, donc un rebind s'y voit | `Shift+F1` | implémenté |

Le clavier d'un portable n'a pas de pavé numérique : sans Verr. Num, X11 livre `KP_Add`
comme un `+` ordinaire. Pendant un geste, vikiCAD accepte donc `+`, `-`, `*` comme leurs
jumeaux du pavé — la mémoire musculaire passe, et hors geste rien n'est volé.

### Au schéma — aligner et espacer la sélection (M2 / PCB-B3)

Le besoin mesuré par le praticien : « 4 colonnes d'aplomb : 2 frappes vs ~20 repositionnements ».
Ces six combinaisons sont celles d'Altium pour l'**éditeur de schéma**, lues sur la page
`documentation/altium-designer/shortcut-keys/schematic-editors` (2026-11-30) — une page
**différente** de celle du PCB, et c'est pour ça que la table porte deux URLs.

| Touche | Action | Effet mesuré | Altium | État |
|---|---|---|---|---|
| `Ctrl+Shift+L` | Aligner sur les bords gauches | les quatre arêtes gauches tombent sur la même X (1e-9), les Y ne bougent pas | `Shift+Ctrl+L` | implémenté (PCB-B3) |
| `Ctrl+Shift+R` | Aligner sur les bords droits | même chose sur `max.x`, référence = le bord droit extrême | `Shift+Ctrl+R` | implémenté |
| `Ctrl+Shift+T` | Aligner sur les bords hauts | `max.y` commun | `Shift+Ctrl+T` | implémenté |
| `Ctrl+Shift+B` | Aligner sur les bords bas | `min.y` commun | `Shift+Ctrl+B` | implémenté |
| `Ctrl+Shift+H` | Écarts horizontaux égaux | jeux égaux entre **corps** (le « spacing » d'Altium) ; deux extrêmes fixes | `Shift+Ctrl+H` | implémenté |
| `Ctrl+Shift+V` | Écarts verticaux égaux | idem sur l'axe Y | `Shift+Ctrl+V` | implémenté |

**Ce que les touches ne disent pas, et que la commande dit** : la touche lance
`DISTRIBUTE H EDGES` (l'égalité des **jeux** — le mot exact de la page Altium) ; `CENTERS` et un
`GAP <mm>` explicite s'obtiennent en tapant la commande. `ALIGN CENTER-H` / `ALIGN CENTER-V`
existent aussi, **sans** combinaison : la page du schéma imprime six combinaisons d'alignement et
aucune ne centre, en inventer une serait mentir dans la table.

**Le câblage est préservé ou la commande refuse** — ce n'est pas une promesse, c'est la transaction
qui est annulée quand la signature `broche → net` change (voir `AGENT.md`, M2). Les six lignes sont
`Implemented` : plus aucun de ces gestes n'apparaît dans « Altium has them, vikiCAD does not ».

### `Shift+R` — les cinq modes de conflit (PCB-C1, `CROSS` en PCB-RT1)

`Shift+R` cycle le mode dans l'ordre d'Altium **avec `CROSS` inséré après `PUSHSHOVE`**
(les deux premiers pas de la main ne bougent pas, et `IGNORE` reste le dernier avant la
boucle parce que c'est le seul mode qui écrit une violation), et le mode courant est écrit
dans le prompt (`Next point on … · conflict PUSHSHOVE`), donc lisible par `query ui` sans
capture :

| Mode | Ce que le routeur fait d'un segment qui casse la clearance |
|---|---|
| `STOP` (défaut) | il est **refusé**, rien n'est écrit — le comportement historique, à l'octet près |
| `WALKAROUND` | la route passe **autour** de l'obstacle (chien de fusil latéral + deux raccords, chaque morceau mesuré avant écriture) ; rien d'existant ne bouge |
| `PUSHSHOVE` | la piste obstacle est **décalée perpendiculairement** de la valeur mesurée, ses deux extrémités restant ancrées (deux épaulements) ; si le décalage ne peut pas aboutir, refus **nommé** (objet + règle) et tracé intact |
| `CROSS` | la route passe **au travers** : le chien de fusil est réessayé des deux côtés à 1×, 1,5×, 2×, 3×, 4× l'enveloppe des règles (jamais au-delà de 25 mm) ; si aucun décalage latéral n'est libre, un **couple de vias** fait plonger le tracé sur une autre couche cuivre du tableau, puis le fait remonter — mesuré sur `S5M0PCBA1` : 38 franchissements par changement de couche, 34 par détour élargi, 435 refus nommés sur les 507 cas que `STOP` **et** `WALKAROUND` refusent |
| `IGNORE` | le segment est écrit malgré la sonde, et `PCBDRC` nomme la violation |

Limites nommées (elles sont dans `pcb/Route.h`, pas seulement ici) : le shove ne déplace que
des pistes droites à deux sommets (ni pad, ni via, ni zone, ni coude), et un obstacle qui
**traverse** le segment ne peut pas être écarté par un déplacement latéral (il faudrait le
fendre autour de la tête du tracé) — refus nommé ; le contournement est un chien de fusil, pas
un suivi de contour, et au-delà de 25 mm il est refusé plutôt que dessiné.

**Un fichier `keymap.json` semé avant PCB-C1** contient `{"status":"gap","key":""}` pour
`pcb.route.conflict`. Cette entrée est ignorée quand la table livrée implémente désormais la
ligne : sans ça, la touche serait morte dans l'application alors qu'elle marche dans le code —
c'est précisément l'écart que la carte devait supprimer. Un `"unbind"` explicite (ou une
entrée sans champ `status`) reste la façon de refuser la touche.

### `Ctrl+Shift+G` — le gloss en direct (PCB-C2)

Altium retrace au passage : « après le routage manuel d'un bus, un geste remet les traces au
propre ». En vikiCAD, `Ctrl+Shift+G` **pendant** un `PCBROUTE` glosse le cuivre du geste **sans
quitter la route** — le net, la couche, la largeur, le mode d'angle, le mode de conflit et le
point atteint sont inchangés, et le clic suivant pose le segment suivant. L'algorithme est celui
de `PCBGLOSS` (`pcb/Gloss.h`, carte M7) : chaque corde est sondée par la chaîne de règles du
tableau avant d'être écrite, les nœuds ancrés (pad, via, arc, fill, autre piste) ne bougent pas.

Le **scope** est celui du geste, puis s'élargit avec `Tab` — l'ordre d'Altium, qui boucle :

| Scope | Ce qui est glossé | Comment y aller |
|---|---|---|
| `ROUTE` (défaut) | le cuivre que **ce** geste a posé | `Ctrl+Shift+G` |
| `NET` | tout le net sur la couche du routage | `Tab` |
| `LAYERS` | tout le net, toutes couches | `Tab` (2ᵉ) |
| puis retour à `ROUTE` | — | `Tab` (3ᵉ) |

Le scope courant est écrit dans le prompt (`Next point on … · gloss NET (Tab widens)`), donc
lisible par `query ui` sans capture. `Tab` ne joue ce rôle que **tant que le gloss est la
dernière chose faite** : poser un segment, changer de largeur ou de couche rend `Tab` au panneau
des propriétés, exactement comme avant. Pour l'ouvrir tout de suite, taper `PROPERTIES`.

**Le journal.** Le cuivre posé jusqu'ici est **validé avant** le gloss, qui tourne dans sa propre
transaction : **un seul `UNDO` ramène donc le tracé tel qu'il a été dessiné** (digest identique),
et un second enlève la route. C'est le seul cas où un `PCBROUTE` coûte plus d'un `Ctrl+Z` — et
`Échap` reste ce qu'il était : il **abandonne la route entière**, y compris le cuivre déjà
validé par le gloss (mesuré : le digest revient à celui d'avant le premier segment).

Hors geste, la touche ne fait rien (c'est une touche de geste, comme `Shift+R`) et le menu Route
le dit ; `PCBGLOSS` sur la sélection est inchangé.

### Partout dans la fenêtre

| Touche | Action | Altium | État |
|---|---|---|---|
| `Ctrl+W` | Démarrer un routage (`PCBROUTE`) | `Ctrl+W` | implémenté |
| `Ctrl+M` | Mesurer une distance (`DIST`) | `Ctrl+M` | implémenté |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo | `Ctrl+Z` / `Ctrl+Y` | déjà en place (menu Edit) |
| `Ctrl+X` / `Ctrl+C` / `Ctrl+V` | Couper / copier / coller | idem | déjà en place |
| `Suppr` | Effacer la sélection | `Delete` | déjà en place |
| `Échap` | Annuler le geste en cours | `Esc (or Right-Click)` | déjà en place |

Les touches du menu Edit restent installées par `MainWindow` (elles y sont listées dans la
table pour que `KEYS` soit complet et pour qu'un rebind dessus soit refusé **en nommant
l'action qui les possède**, au lieu de produire un raccourci mort).

### Changer de vue — 2D / 3D (le chip de mode, 2026-12-02)

Demande de Lex : « je ne vois pas comment savoir dans quel mode je suis (2D, schéma, PCB,
3D), ni comment naviguer d'un à l'autre ». Le **chip de mode** de la barre d'état (avant
SNAP) NOMME le mode — `DESSIN`, `SCHÉMA`, `PCB`, `3D — PCB` — et son menu est le hub :
`2D`, `3D`, `Ouvrir l'autre côté du lien…`, `Fermer le panneau compagnon`, et le nom des
deux fichiers quand le lien est ouvert. Le titre de la fenêtre porte le même mot :
`VikiCAD — PCB — board.vkd`.

| Touche | Action | Altium | État |
|---|---|---|---|
| `2` | Revenir au canevas 2D | `2` (*2D Layout Mode*) | implémenté |
| `Ctrl+Alt+2` | Idem, en gardant la vue | `Ctrl+Alt+2` | implémenté (vikiCAD garde de toute façon la caméra 2D) |
| `Ctrl+Alt+3` | Passer au panneau 3D | `Ctrl+Alt+3` | implémenté |
| `3` | Passer au panneau 3D | `3` (*3D Layout Mode*) | **écart** — voir ci-dessous |

Les trois combinaisons implémentées sont **lues** dans la section « Viewing the Board » de la
page PCB (2026-12-02), pas récitées. Le chip et le menu View sont l'autre chemin : le chip
est un `QToolButton` à menu, cliquable là où un raccourci ne peut pas l'être.

**Pourquoi `3` n'est pas lié** (et pourquoi ce n'est pas un oubli). Deux raisons qui se
cumulent : (a) pendant `PCBROUTE`, `3` est le **cyclage de la source de largeur**
(`pcb.route.width.mode`, implémenté et mesuré — voir le tableau du routage), et la table a
**un seul espace de noms** : deux lignes sur une combinaison font que Qt n'en déclenche
**aucune** (la leçon du `Ctrl+Z` mort). (b) Une touche chiffre seule appartient à la barre
de commande quand elle a le focus. `Ctrl+Alt+3` est la combinaison qu'Altium documente pour
le même geste, et elle est libre : c'est elle qui est liée. `KEYS view.3d.plain` porte
l'écart avec sa raison, et le menu View l'affiche grisé.

### Ouvrir la Passerelle — `Ctrl+Shift+P` (t_7076f11d, 2026-12-18)

Demande de Lex : « je ne vois rien de différent en ouvrant vikicad sur bigb ». Le dock
« Passerelle » existait mais c'était le **9ᵉ onglet** du strip droit de 505 px, tous les
libellés éllipsés en « Pa… », sans bouton, sans raccourci et sans commande — seul
`View ▸ Passerelle` (témoin sans combinaison) ou l'IPC `connect passerelle show` y
menaient.

| Touche | Action | Altium | État |
|---|---|---|---|
| `Ctrl+Shift+P` | Ouvrir / élever le dock Passerelle (l'agent dessinateur) | — aucune : Altium n'a pas de dock agent ; la colonne dit « none printed » au lieu d'inventer une combinaison | implémenté |

- La combinaison vit dans la table (`core/cmd/Keymap.cpp`, ligne `view.passerelle`) : elle est
  **libre** de toutes les autres lignes du tableau (le test de collision la scanne),
  `KEYS view.passerelle` l'affiche, et le menu `View ▸ Passerelle` installe ce chord sur
  l'action témoin du dock (le menu et `query ui.menus` lisent la même valeur — pas de
  combinaison recopiée dans le widget). Comme `view.3d` et les touches standard, la ligne
  est **installée par le menu** (`installedBy: mainwindow`) : un rebind depuis `keymap.json`
  est refusé en la nommant, il ne la vole pas en silence.
- Le déclenchement de l'action témoin appelle aussi `raise()` après un `show()` : mesuré sur
  Qt 6.10, le toggle seul ramène un dock tabifié **derrière** l'onglet courant. Le raccourci,
  le menu, le bouton « Passerelle » de la barre d'état et la commande `PASSERELLE` finissent
  tous sur le même slot (`MainWindow::showPasserelleDock`).
- Pourquoi pas un onglet lisible : les neuf libellés du strip droit ne tiennent pas dans les
  505 px du dock (chacun est éllipsé à l'ouverture, « Effective rules » et « Board Setup »
  compris) ; élargir le strip enlève de la largeur au canevas et déplace le zoom
  d'ajustement de toutes les captures de référence Gerber (le refdiff est sensible à ce
  changement). L'action visible est donc le bouton de la barre d'état, libellé complet
  « Passerelle », jamais tronqué — `Properties` reste l'onglet au premier plan à
  l'ouverture, le strip et l'invariant `EXPECTED_DOCKS` (9 noms) sont inchangés.

### Le menu

- **Route** — toutes les actions ci-dessus, avec leur combinaison dans la colonne de droite.
  Les actions de geste y sont grisées tant qu'aucune route ne tourne (le message dit alors
  « démarrez une route avec Ctrl+W »).
- **Altium has them, vikiCAD does not** (sous-menu de Route) — les écarts, grisés, avec la
  raison en infobulle.
- **Menu contextuel** — la touche Menu ou `Shift+F10` dans le canevas ouvre le menu des
  actions valides **à l'étape où vous êtes**, combinaisons affichées. Le clic droit, lui,
  reste « Entrée » (le geste AutoCAD que le schéma et le routage utilisent) : le menu
  contextuel est celui du clavier, pas celui de la souris.

### Les gestes de la souris (PCB)

Une presse n'est pas une combinaison : elle n'est pas dans `keymap.json`. Ces trois
lignes sont donc écrites ici, et la commande qui les mesure est `PCBDRAG PICK`.

| Geste | Ce que ça prend | Pourquoi |
|---|---|---|
| clic (presse + relâche sans déplacer) | ce que le **clic** sélectionne : la pastille, le net s'allume | c'est le geste de tous les jours ; le seuil de 4 px laisse la main trembler |
| glisser | **la même chose** : une pièce se déplace, un segment se déplace, une extrémité s'étire | deux gestes sur le même objet ne peuvent pas se contredire |
| **`Shift`+glisser** | l'**EXTRÉMITÉ de piste** sous le pointeur, même si une pastille la couvre | une piste se termine presque toujours DANS une pastille : sans ce modificateur, l'étirement est inatteignable là où il sert le plus (issue #20) |

`Shift`+clic (sans déplacer) reste « ajouter à la sélection » : c'est le relâchement qui
décide, et le modificateur ne change que la presse qui DÉPLACE. Quand les deux prétentions
sont présentes, le rapport de la presse nomme celle qu'elle n'a pas prise — « net MCLR ends
here at (164.925, 49.250): Shift+drag stretches it ».

## Écarts assumés

Ces combinaisons existent dans Altium et **ne sont pas** reprises ici. Chacune est dans
`KEYS` et dans le menu Route avec la raison ci-dessous.

| Altium | Ce que ça fait dans Altium | Pourquoi pas ici |
|---|---|---|
| `2` | Poser un via **sans** changer de couche | un via de vikiCAD **est** un changement de couche (`pcb::placeVia` joint deux couches) ; un via qui joint une couche à elle-même n'a pas de sens dans le modèle |
| `4` | Cyclage des tailles de via (Min/Préf/Max/User) | la règle `RoutingVias` résout **un** diamètre et **un** perçage ; ses bornes Min/Max ne sont pas exposées par `pcb::ViaStyle`, donc il n'y a pas de source à cycler |
| `6` | Cyclage des types de via (aveugle/enterré) | vikiCAD ne pose que des vias traversants (`pcb/Route.h`), la pile de couches ne modélise pas les autres |
| `Espace` | Basculer le sens de l'épaulement | sur ce canevas `Espace` = « accepter / terminer l'étape » (le contrat AutoCAD que S3.3 et E3 testent) ; le retirer casserait la saisie et la fin de commande. Cliquer le point suivant du côté voulu |
| `1` | Mode « look-ahead » | le routeur engage un point par clic et dessine son aperçu dans une autre couleur ; il n'y a pas de second segment sous le curseur à regarder |
| `Shift+D` | Suppression automatique des boucles | aucune passe de suppression de boucles |
| `L` | Panneau View Configuration | une **lettre seule** appartient à la barre de commande : `L` est l'alias de `LINE`. Le lier volerait `L` à la saisie. Le même panneau est le dock Couches (menu View) |
| `L` | Retourner l'objet en cours de pose | même conflit de lettre seule, et il n'y a pas de « mode pose » hors commande |
| `Espace` (schéma) | Faire tourner l'objet en cours de pose | `Espace` répète la dernière commande / accepte l'étape ; la rotation est la commande `ROTATE`. L'édition en place de S3.3 et `Ctrl+Z` sont inchangés |
| `3` (vue 3D) | Passer le PCB en *3D Layout Mode* | pendant `PCBROUTE`, `3` est déjà la source de largeur (`pcb.route.width.mode`) et une combinaison ne peut pas servir deux actions (aucune ne partirait). `Ctrl+Alt+3`, le chip de mode et View ▸ 3D font le geste |

## Sources

Les combinaisons ont été **lues** (2026-11-30), pas récitées :

1. <https://www.altium.com/documentation/altium-designer/shortcut-keys/pcb-editors>
   — table « PCB Editor & PCB Library Editor Shortcuts » : *Layer Switching* (`+`, `-`,
   `*` du pavé, `Shift+Ctrl+Mouse Wheel`), *Routing* (`Shift+R`, `Shift+D`, `Ctrl+W`,
   `Shift+W`, `Shift+V`, `3`, `4`, `+`/`*`/`-` « dropping a via », `Ctrl+L`, `1-9`, `2`, `6`,
   `8`, `Tab`, `Backspace`, `1`, `Shift+F1`, `Ctrl+M`, `F1`), *Placing* (`Shift+Spacebar`,
   corner modes), *General Editing* (`Ctrl+Z`, `Ctrl+Y`, `Delete`), *Miscellaneous*
   (`Tab`, `Esp`/clic droit, `Espace`).
2. <https://www.altium.com/documentation/altium-designer/shortcut-keys/schematic-editors>
   — table de l'**éditeur de schéma**, lue pour M2 (2026-11-30) : § *Aligning* (`Shift+Ctrl+L`,
   `Shift+Ctrl+R`, `Shift+Ctrl+H`, `Shift+Ctrl+T`, `Shift+Ctrl+B`, `Shift+Ctrl+V` — le libellé
   exact d'`H`/`V` est « Make the horizontal/vertical spacing of selected objects equal »),
   § *Moving/Editing* (`Ctrl+Shift+Arrows`, `Shift+Ctrl+D`) et § *Rotating* (`Spacebar`).
3. <https://www.altium.com/documentation/altium-designer/pcb/routing/interactive>
   — *Interactive Routing* : § « Snapping to Objects » (`Shift+E` cycle les trois états du
   snap objet), § « Changing the Routing Layer » (le changement de couche **pose un via**),
   § « How the router forms the corners » (`Shift+Spacebar` cycle les cinq styles).
4. <https://www.altium.com/documentation/altium-designer/shortcut-keys/pcb-editors> (§
   **Viewing the Board**, lue le 2026-12-02) — `1` *Board Planning Mode*, `2` *2D Layout
   Mode*, `3` *3D Layout Mode*, `Ctrl+Alt+2` / `Ctrl+Alt+3` les mêmes modes « and see the
   same location and orientation of the board as you switch », `Ctrl+F` flip, `Shift+S`
   single-layer modes, `Ctrl+PgDn` fit.

> La documentation Altium n'est plus versionnée depuis AD18 ; les pages lues sont la
> documentation courante, qui a conservé ces combinaisons. C'est écrit ici plutôt que de
> laisser croire à une page AD18 qui n'existe plus.

## Preuves

- **Mode 2D/3D (chip, titre, `query ui`)** — `tests/test_crossselect.cpp` cas
  `t_dbb9537f` : les six libellés (`None/Sheet/Board` × 2D/3D) plus `modeDocKey`, 13
  assertions. Côté fenêtre : `scripts/gui-mode-chip-proof.sh` (Xvfb 1600×1000, socket
  privé) — **17 vérifications** : `query ui` publie
  `mode{doc,view,label,companion{open,side,path}}` conforme sur **quatre** fixtures réelles
  (planche `.vkd`, feuille `.SchDoc`, dessin `.dxf`, planche en 3D), le **titre lu dans X**
  (`xdotool getwindowname`) est `VikiCAD — PCB — board.vkd`, `VikiCAD — SCHÉMA —
  S5M0PCBA1.SchDoc *`, `VikiCAD — DESSIN — drawing.dxf *` et `VikiCAD — 3D — PCB —
  board.vkd`, le retour 3D → 2D ramène l'étiquette `PCB`, le chip est **cliqué** (le
  pointeur marche sous Xvfb, un raccourci non) et les deux captures
  (`statusbar.png`, `mode-menu-crop.png`) sont jointes au résultat de la carte.

- **Table** : `tests/test_keymap.cpp` — 5 cas : chaque ligne livrée cite une URL Altium,
  aucune combinaison n'est réclamée deux fois, les orthographes d'Altium (`Spacebar`, `Esc`,
  `keypad +`, `num*`) sont lues, une collision est refusée en nommant les deux actions et
  **ni l'une ni l'autre ne garde la touche**, un rebind/un débind s'appliquent, une action
  inconnue est nommée, une combinaison illisible est nommée avec le texte fautif, une touche
  de menu ne peut pas être volée.
- **Geste** : `tests/test_pcb_route.cpp` — `WIDTH`, `WIDTH NEXT`, `ANGLE`, `PROPS`,
  `HOTKEYS`, `NEXTLAYER` mesurés sur le document (largeur de l'entité, nombre de segments,
  alignement sur les axes, via 1-32, couche du segment), et le refus nommé d'une carte à une
  seule couche de cuivre.
- **Gestes réels** : `scripts/pcb-keymap-bench.sh` (Xvfb, socket IPC privé, `xdotool`) —
  35 vérifications vertes, dont sept touches réellement enfoncées dans la fenêtre, chacune
  vérifiée sur l'**état du document** (`query entities` : largeur, couche, via, nombre de
  segments) et non sur une capture. Le harnais lit aussi `query ui` pour le prompt, la barre
  de commande, le journal et les **menus** tels que la fenêtre les a construits.
- **Alignement (`Ctrl+Shift+L/R/T/B/H/V`)** : `tests/test_sch_align.cpp` — 12 cas. Quatre pièces
  désalignées → `ALIGN LEFT` met les arêtes gauches sur une X à 1e-9 et laisse les Y intacts ;
  `RIGHT`/`TOP`/`BOTTOM` prennent l'extrême mesuré sur le dessin, `CENTER-H` le centre de la boîte
  de la sélection ; `DISTRIBUTE H CENTERS` égalise les écarts de centres à 1e-6, `EDGES` égalise les
  jeux sur des corps de **deux largeurs différentes**, `GAP 5` ancre le premier ; la netlist est
  comparée avant/après (`ref.pin → net`) et un alignement qui sépare deux broches liées est
  **refusé en nommant** `R1/2`, `R2/1` et `NetC1`, sans rien écrire ; sur une carte synthétique,
  le cuivre attaché fait refuser en nommant le net et le même déplacement passe quand rien n'est
  routé (topologie du ratsnest identique) ; un seul `UNDO` par commande, et un `ALIGN` sans effet
  n'ouvre aucune étape. Gestes : `scripts/sch-align-gestures.sh` — **18 lignes / 151 caractères**
  à la main (4 `MOVE` + 3 `STRETCH` d'extrémités de fil) contre **2 lignes / 24 caractères**
  (`SELECT` + `ALIGN LEFT`), même netlist ; sans les `STRETCH` la netlist **casse** (contre-gain
  mesuré). Sur `S5M0PCBA1`, `ALIGN LEFT` sur D9+D10 est refusé en nommant `+5V_reg` et `NetD8_4`.
- **Conflits (`Shift+R`)** : `tests/test_pcb_pushshove.cpp` — 8 cas : `STOP` refuse et le
  digest ne bouge pas, `PUSHSHOVE` décale la piste de la valeur mesurée (0,0501 mm) en gardant
  ses deux extrémités ancrées puis `PCBDRC` reste à 0 violation, un shove impossible est refusé
  **en nommant le pad et la règle** sans rien modifier, `WALKAROUND` contourne un pad en trois
  morceaux sans le déplacer, `IGNORE` écrit et `PCBDRC` compte exactement une violation, la
  ligne de table est `Implemented` avec `Shift+R`, l'entrée `gap` d'un `keymap.json` ancien
  n'éteint plus la touche, et sur `S5M0PCBA1` un segment refusé en `STOP` déplace une vraie
  piste en `PUSHSHOVE` avec `PCBDRC` à 0 violation et un seul `UNDO`.
  Côté fenêtre : `scripts/pcb-c1-conflict-gui.sh` (Xvfb + IPC) lit le menu Route
  (« Cycle the conflict resolution mode  Shift+R », actif), le mode dans le journal publié par
  `query ui`, et vérifie qu'un `UNDO` ramène le digest. `Shift+R` **n'y est pas tapé** : sans
  gestionnaire de fenêtres sous Xvfb, aucun raccourci Qt ne reçoit de touche synthétique —
  la chaîne touche → action → mot-clé est prouvée par les tests unitaires, pas par une capture.
- **Gloss en direct (`Ctrl+Shift+G`)** : `tests/test_pcb_gloss_live.cpp` — 7 cas. Sur un
  corridor de synthèse, le geste glosse **son** cuivre (4 segments / 2 coins / 10,600 mm →
  1 / 0 / 10,018 mm), la route continue et pose le segment suivant, et le journal se relit :
  un `UNDO` ramène le tracé tel qu'il a été dessiné, un second enlève la route. `Tab` fait
  passer le scope `ROUTE → NET → LAYERS → ROUTE` (mesuré sur le nombre de pistes de chaque
  couche : la couche 32 d'un même net n'est touchée qu'au 2ᵉ `Tab`), `PROPERTIES` rouvre le
  panneau, et `Échap` après un gloss **abandonne la route entière** (digest d'avant le premier
  segment). Les refus sont nommés (rien de posé, mot de scope inconnu). La ligne de table est
  `Implemented`, `KEYS pcb.route.gloss` dit `status : implemented` et ne la classe plus en
  écart, et l'entrée `{"status":"gap","key":""}` d'un `keymap.json` ancien ne tue pas la touche.
  Sur **`S5M0PCBA1`** : route réelle à deux virages en angle, `Ctrl+Shift+G` →
  **4 → 1 segment, 2 → 0 coin, 4,545 → 4,080 mm, `PCBDRC` 0 → 0**, un `UNDO` ramène le tracé
  dessiné, un second l'enlève. Côté fenêtre : `scripts/pcb-c2-gloss-gui.sh` (Xvfb + IPC,
  socket et keymap privés) **tape réellement `ctrl+shift+g`** dans la fenêtre et lit le
  résultat sur le document (4 segments/2 coins/4,533 mm → 1/0/4,085 mm), `PCBDRC` 0, puis
  `Tab` trois fois en lisant le scope dans le prompt, `UNDO` ramenant le digest d'avant le
  gloss, et `KEYS` à `0 issue(s)`. `Tab` y est tapé aussi : c'est le seul endroit où la
  chaîne clavier complète (touche → keymap → geste) est exercée sur une touche que Qt donne
  d'ordinaire à la navigation de focus.
