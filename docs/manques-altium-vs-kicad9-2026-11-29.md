# Manques Altium vs KiCad 9 — inventaire hiérarchisé (fonctionnel + ergonomie)

Mandat : t_6196d18b (vikiCAD, arbitrage A — modèle natif léger ratifié par Lex 2026-11-29).
Postulat : « natif » = engagement que vikiCAD finit supérieur à KiCad 9 (schéma + PCB).
Cible mesurée : KiCad 9.0.x (doc officielle révision 152cd19e, « based on KiCad 9.0.9 » ; harnais S3 mesuré contre eeschema 9.0.8).
Cadre licence : KiCad GPLv3 (code lisible — non lu dans ce budget, docs suffisent) ; Altium = comportement documenté uniquement.
Réutilisation : les 10 comportements d'ergonomie schéma de t_99918b33 (comment 1144) ne sont pas re-détaillés — rappelés en tête de l'axe 1.

## Méthode et limites d'honnêteté

- Chaque item : comportement Altium issu de la doc officielle Altium lue (référence exacte ci-dessous), état KiCad 9.0 issu de la doc officielle 9.0 / release notes / issues GitLab.
- « Absent de KiCad 9 » = absence constatée dans les docs et release notes lues +, quand dispo, issues GitLab ouvertes. Une absence est plus difficile à prouver qu'une présence : les items absents portent le niveau de confiance le plus juste possible.
- Aucune décompilation, aucun binaire Altium. Témoignages forums = perspective (vécu), jamais seul pour un « confirmé ».

---

## TABLEAU — Manques réels de KiCad 9.0 (triés : impact Lex décroissant, effort croissant en tie-break)

| # | Manque (comportement Altium documenté) | État KiCad 9.0.x | Impact pour Lex (S5M0 et suivants) | Effort vikiCAD (appui : modèle A, CommandProcessor, CLI headless) | Vérifiable headless ? | Source(s) |
|---|---|---|---|---|---|---|
| M1 | **Édition multi-objets non modale + Find Similar Objects** : panneau Properties persistant ; Shift+F sélectionne tout ce qui partage une propriété → édition groupée dans le panneau, sans dialogue | E sur symbole = dialogue modal mono-objet (doc : « you can only edit the properties of a single item at one time ») ; Properties Manager docké ne couvre pas tout ; Symbol Fields Table partielle | Éditer les 5 condensateurs de S5M0 : 1 sélection + 5 saisies vs 5 dialogues modaux (mesure SB : 53 gestes / 5 modaux) | **S** — le modèle A expose les champs ; panneau + prédicat « similaire » au-dessus du CommandProcessor | OUI — harnais type sch-ergo-bench (comptage modaux, gestes) ; déjà spécifié SA/SB | Altium placement-editing (t_99918b33 S2) ; eeschema 9.0 (S3) ; GitLab #4423 |
| M2 | **Alignement/distribution multi-objets schéma** : Shift+Ctrl+L/R/T/B et H/V sur sélection N objets | Absent d'eeschema 9.0 (0 occurrence « Distribute » doc 9.0 ; sch_align_tool.cpp post-9.0 ; issue #6769 ouverte) | Remettre 4 colonnes de composants d'aplomb : 2 frappes vs repositionnements manuels | **S** — pur CommandProcessor sur sélection existante | OUI — scénario SA du harnais | t_99918b33 S1/S4 ; GitLab #6769 |
| M3 | **Cross-Select Mode continu + placement piloté par le schéma** : Shift+Ctrl+X = sélection bi-directionnelle dynamique multi-objets ; `Tools » Select PCB Components` (multi-feuilles) ; `Reposition Selected Components` (placement séquentiel DANS L'ORDRE de sélection) ; `Arrange Within Rectangle` ; création d'une classe PCB depuis la sélection schéma | Cross-probing ponctuel oui (sélection et highlight, bidirectionnel) ; pas de mode de sélection synchrone continu multi-objets, pas de placement séquentiel en ordre de sélection, pas de « arranger dans rectangle » piloté du schéma (absent des docs 9.0 lues) | Le placement initial de S5M0 se pilote depuis le schéma : sélectionner le bloc U3+C* dans le schéma → les footprints sont sélectionnés et placés dans le même ordre dans le PCB | **M** — S5 (.PcbDoc/netlist) donne déjà le lien sym↔footprint ; il manque un état de sélection partagé + 3 commandes | OUI — IPC/CLI : sélectionner N refs dans le schéma, lire la sélection PCB (hash de l'ensemble des refs sélectionnées) | Altium cross-probing-selecting ; KiCad 9.0 pcbnew (cross-probing section) |
| M4 | **Filtre par langage de requête (SCH + PCB)** : F12, Query Helper avec auto-complétion et Check Syntax, scopes Selected/Non-selected/Document/Projet, combinaisons Select/Zoom/Deselect/Mask (dim + non-éditable), favoris + historique, requêtes composables (les résultats nourrissent la requête suivante) ; object matrix Net/Comp/Free dans le PCB Filter | Selection filter = types d'objets seulement ; Find = texte ; pas de langage de requête dans la doc 9.0 (ni eeschema ni pcbnew) | Sélectionner « tous les pads du rail 3V3 sur Top, hors zone B » en 1 requête au lieu d'une promenade manuelle ; base de tous les workflows en masse | **M** — le modèle A a Net/Component/Objets (c'est exactement l'object matrix) ; reste un parseur de requêtes + un mode mask | OUI — CLI : requête → liste d'objets (JSON), comparaison à l'attendu ; mask = état de visibilité hashable | Altium query-language ; KiCad 9.0 pcbnew (Selection filter, Find) |
| M5 | **Règles scopées par requête, hiérarchisées par priorité, définies depuis le schéma** : règles séparées des objets, N règles de même type (All → classe → objet), priorité globale entre rule sets, unary/binary, Rule Sets import/exportables, scopes en Custom Query (ex : `InNet('VBAT') And OnLayer('Bottom Layer')`) ; **Constraint Manager** : vue table des contraintes ouverte DEPUIS LE SCHÉMA, contraintes transférées par ECO | Net classes multiples + priorité (9.0) et custom DRC rules s-expression existent ; pas de matrice de clearance par paires d'objets, pas de rule sets réutilisables import/export, et les contraintes ne se définissent pas depuis le schéma (Board Setup = PCB ; directives schéma limitées aux net classes) | « Le rail 5V : 40 mil sur tout le board, 25 mil dans la zone MCU » se pose pendant la CAPTURE, pas après ; l'intention voyage avec le projet | **M** — le modèle A porte déjà net/component ; règles = liste (requête-scope, contraintes, priorité) évaluée par le DRC existant | OUI — hash des règles dans le fichier + DRC : violation volontaire détectée en CLI | Altium defining-scoping-managing-design-rules + sch-pcb (Constraint Manager) ; KiCad 9.0 pcbnew (Design Rules/Net Classes) + release 9.0 |
| M6 | **Matrice de clearance** : une règle Clearance avec valeurs par PAIRES de types d'objets (Minimum Clearance Matrix), + clearances par couche (OnLayer/ExistsOnLayer) | Clearance unique board-wide + exceptions via custom rules une à une ; pas de matrice (doc 9.0) | Le vrai temps perdu : dériver toutes les paires via/pad/B.Courtyard à la main en custom rules | **S-M** — table par paires au-dessus du même moteur DRC | OUI — DRC avec jeu d'essai par paires (CLI) | Altium design-rule-types/electrical ; KiCad 9.0 pcbnew (Constraints) |
| M7 | **Glossing / retracing des routes** : Ctrl+Alt+G sur sélection (Tab étend au net entier, 2e Tab aux autres couches), réduit les coins, raccourcit, répare les entrées de pad, améliore les diff pairs | Pas de gloss dans doc 9.0 ; « Cleanup Tracks & Vias » = batch grossier ; release 9.0 = drag multi-traces seulement | Après le routage manuel d'un bus de S5M0 : un geste remet les traces au propre (c'est le retour migrateur n°1 : « Altium router worlds above ») | **M-L** — algo de simplification géométrique sur le modèle PCB natif (lignes/arcs) | OUI — CLI : avant/après = nb de coins, longueur totale, hash ; jamais de violation DRC introduite | Altium routing/interactive (Gloss Selected) ; KiCad 9.0 pcbnew (router, cleanup) ; forum p.3 (eepete) |
| M8 | **ActiveRoute multi-nets guidé** : routage assisté d'un PAQUET de nets sélectionnés, Route Guide (« rivière ») tracée à la main, gloss auto à l'arrivée, contrôle de méandre, pin swapping optionnel (« not an autorouter ») | Rien d'équivalent : router interactif push-and-shove/walkaround mono-net ou diff pair (doc 9.0) | Routage du paquet de nets du connecteur J1 en une commande au lieu de N× tirage manuel | **L** — exige M7 (gloss) + un moteur multi-nets | OUI — CLI : N nets routés sans violation, comptage coins/longueur | Altium pcb-activeroute-panel + routing/activeroute |
| M9 | **Custom pad stacks par couche** (forme de pad/via variable par layer, au-delà de cercle/rect/oct/rounded-rect) | Absent de 9.0 ; issue #8182 encore ouverte en 10.0.6 (Crosspad 2026) | Connecteurs BGA/connectique exotique de S5M0 : pad annulaire différent au plan vs surface | **M** — modèle de pad par couche | OUI — hash de fichier (.kicad_pcb-like natif) | Crosspad (état importer 2026, #8182) ; KiCad 9.0 pcbnew |
| M10 | **Index de connectivité vécu** : UDM re-compilé après chaque opération ; panneau Projects avec sous-dossiers Components/Nets → cross-probe SCH/PCB depuis l'arbre des nets ; Messages de validation avec cross-probe vers l'erreur | Net Navigator (PCB) et Net Inspector existent en 9.0, mais pas d'arbre projet nets→double-clic vers les deux éditeurs, et la validation ERC/DRC reste à la demande | Chercher « où passe NET13 » : 1 clic dans l'arbre plutôt que highlight au hasard ; l'erreur de connexion saute à l'œil depuis la liste | **M** — S2/S5 produisent déjà la netlist ; il faut l'index live + panneau | OUI — CLI : dump de l'index nets→objets, comparaison au netlist S2 (c'est littéralement la S2 déjà livrée) | Altium cross-probing-selecting + actionforcenetwork (UDM/dynamic compilation) ; KiCad 9.0 pcbnew + 9.0.3 release |
| M11 | **ECO transactionnel avec comparateur configurable** : Project Options = catégories de comparaison cochables ; ECO = liste d'entrées individuelles (enable/disable, Validate Changes → colonne Check, Execute → colonne Done) ; canal de transfert des contraintes du schéma | « Update PCB/Schematic from… » avec cases par type et liste de changements — proche ; pas de catégories de comparaison configurables ni statut check/done par entrée, pas de rôle de transport des contraintes M5 | Rejouer proprement une mise à jour schéma→PCB partielle (« j'accepte les nouveaux nets, je refuse le re-placement ») | **S-M** — la structure de diff existe côté S5 ; ajouter le filtrage par catégorie + statut | OUI — CLI : diff → liste, filtrage, application, hash résultat | Altium sch-pcb (ECO, Project Options) ; KiCad 9.0 eeschema/pcbnew (Update…) |
| M12 | **xNets / xSignals** (contraintes par signal multi-nets : topologie, impédance cumulée, vu dans l'onglet Electrical du Constraint Manager) | Pas d'équivalent documenté en 9.0 [non vérifié : absence déduite des docs lues, pas d'issue ciblée] | DDR/SI de S5M1+ ; sans objet pour S5M0 | **L** | Partiellement (longueurs cumulées mesurables CLI) | Altium sch-pcb (Constraint Manager views) |

### Rappel axe 1 — les 10 comportements ergonomie schéma déjà inventoriés (t_99918b33, ne pas refaire)
1. Align/distribute (M2 ci-dessus) · 2. Édition multi-objets non modale (M1) · 3. Rubber-stamp Ctrl+R (collage répété) — KiCad : re-Ctrl+V · 4. Mémoire de sélection Ctrl+1..8/Alt+n — aucun équivalent 9.0 · 5. Tab pendant placement + auto-incrément designators — ~60 actions sur SA · 6. Smart Paste Shift+Ctrl+V (conversion fils↔bus, coller en tableau) — aucun équivalent · 7. Nudge clavier Ctrl+Flèches (1 grid) / Shift+Ctrl (10 grids) · 8. Surbrillance de net multi-feuilles Alt+Clic · 9. Drag connecté par défaut + snap électrique (Shift+E) · 10. Re-annotation avec ECO révisable avant application.

---

## PIÈGES DE PARITÉ — KiCad 9.0 a déjà comblé (à NE PAS cloner comme « manques »)

Vérifiés sur release notes 9.0.0 + docs 9.0 + témoignages :

| Candidat « manque » | Réalité KiCad 9.0 |
|---|---|
| Classes de composants pour règles | **Component classes** en 9.0 (symbole → footprint ; `A.hasComponentClass(...)`, `memberOfFootprint()`, directive labels sur rule areas) |
| Multi net classes / priorité | 9.0 : plusieurs net classes par net, priorité, fallback Default |
| Back-annotation PCB→schéma | **Existe** : `Tools » Update Schematic From PCB` (designators, values, attributes, footprints, champs, net names ; liage par UUID) — le récit « KiCad ne sait pas » est périmé (pré-6.0) |
| Cross-probing de base | Sélection + highlight, bidirectionnel, auto-centrage (9.0) |
| Couleurs/highlight de nets | Appearance » Nets : couleur et ratsnest par net/classe ; backtick highlight |
| Navigation par net | Net Navigator (panneau) + Net Inspector docké avec filtres/groupes (9.0) |
| Filtrage de sélection par type dans le schéma | Ajouté en 9.0 (comme PCB) |
| Contraintes posées sur une zone du schéma | Net class rule areas (9.0) + directive labels |
| Blocs de schéma réutilisables | Design blocks (9.0) |
| Incrémenter une valeur (B2→B3) | Molette Shift-Alt-Scroll (9.0) |
| Tables dans le schéma | 9.0 |
| Sorties headless par lot | Jobsets CLI/GUI (9.0) — attention : c'est le niveau de headless à AUSSI atteindre chez nous |
| Multi-channel (partiel) | 9.0 = « repeat PCB layout elements » (copie de canal côté PCB) ; le multi-channel SCHEMATIQUE à la Altium (Repeat(), designators R1_CH1, rooms) reste sans équivalent complet : l'importer casse les suffixes de canal (#24861, ouvert en 10.0.6) → trou réel, mais gros (L) |

---

## À REPRENDRE (pas de faux succès — aucune source lue dans ce budget)

- **Undo/redo groupé par opération composite** (axe 5 demandé) : côté KiCad le harnais SC mesure déjà 10 ctrl+z ; côté Altium, aucun document lu ne décrit le modèle d'undo. Non tranché → à instrumenter (harnais) avant d'inscrire un item.
- **Per-via tenting** en 9.0 : la seule source trouvée date de l'ère v4/v5 (#2163/#2402). État 9.0 non vérifié.
- **Commandes 2 lettres (« va » = view area)** : Altium documenté ; KiCad #2031 (chained shortcuts) — statut exact en 9.0 non vérifié.
- **Re-annotation géométrique depuis le PCB** (re-numéroter par position sur le board) : besoin documenté côté KiCad (forum 67565) ; l'équivalent Altium n'a pas été sourcé dans ce budget.
- **Inspection différentielle de schémas** et **copier-coller avec nets préservés** côté Altium : reportés depuis t_99918b33, toujours non tranchés.

## Contexte de version (honnêteté)

KiCad 10.0.0 est sorti en mars 2026 (design-variant import, importeurs Allegro/PADS) et reçoit encore des fixups Altium-importer (10.0.5/10.0.6). La référence de cadrage de cette carte reste KiCad 9.0.x (mesure S3 : eeschema 9.0.8) — mais la fenêtre « supérieur à KiCad 9 » se referme : les items M1-M3, M5-M6 ci-dessus sont ceux que la migration KiCad 10 comblera en premier (align/distribute déjà en HEAD post-9.0).

## SOURCES LUES (principales)

Altium (doc officielle, comportements) :
1. https://www.altium.com/documentation/altium-designer/sch-pcb/cross-probing-selecting (UDM, Cross Probe 2 modes, Cross Select Mode, Select PCB Components, Reposition in selection order, Arrange Within Rectangle, classes depuis sélection)
2. https://www.altium.com/documentation/altium-designer/query-language (F12, SCH/PCB Filter, Query Helper, mask, favoris/historique, object matrix)
3. https://www.altium.com/documentation/altium-designer/sch-pcb (Constraint Manager vues, ECO, Project Options)
4. https://www.altium.com/documentation/altium-designer/pcb/defining-scoping-managing-design-rules (5 principes du système de règles, priorités, unary/binary, Rule Sets, online DRC)
5. https://www.altium.com/documentation/altium-designer/pcb/design-rule-types/electrical (Clearance + Minimum Clearance Matrix, OnLayer/ExistsOnLayer)
6. https://www.altium.com/documentation/altium-designer/pcb/routing/interactive (Gloss Selected Ctrl+Alt+G, Tab=étendre au net)
7. https://www.altium.com/documentation/altium-designer/pcb-activeroute-panel et /pcb/routing/activeroute (ActiveRoute : guided multi-nets, Route Guide, gloss auto, meander, pin swap)
8. https://www.altium.com/documentation/altium-designer/pcb/routing (rules engine interrogée à chaque track)

KiCad 9.0 (état exact) :
9. https://www.kicad.org/blog/2025/02/Version-9.0.0-Released (component classes + expressions, multi-channel repeat, net classes multiples+priorité, selection filtering schéma, design blocks, rule areas, net class colors, tables, custom ERC/DRC, scroll incrément, jobsets)
10. https://docs.kicad.org/9.0/en/pcbnew/pcbnew.html (cross-probing, Appearance Nets, selection filter, Board Setup constraints/net classes, router, Update PCB from Schematic, back-annotation, Net Inspector)
11. https://docs.kicad.org/9.0/en/eeschema/eeschema.html (back-annotation détaillée, UUID linking)
12. https://www.kicad.org/blog/2025/07/KiCad-9.0.3-Release (Net Navigator, fixes)
13. https://docs.kicad.org/9.0/en/introduction/introduction.html (résumé features 9.0)

Issues GitLab KiCad ( GPLv3, lisibles) :
14. #6769 (align/distribute eeschema), #4423 (multi-édition symboles), #8182 (pad stacks), #24861 (multi-channel designators import), #15584 (net-class membership import)
15. https://www.crosspad.co/guides/kicad-altium-import (état importer 2026, anchor 10.0.6 — inventaire des concepts Altium sans équivalent KiCad)

Perspective (témoignages, jamais seuls) :
16. https://forum.kicad.info/t/does-kicad-have-the-features-i-use-in-altium/21467?page=3 (migration 5 ans Altium→KiCad : « router worlds above », glossing, 2-char shortcuts, data lock-in)
17. https://www.makeirl.com/blog/kicad-schematic-parity-check (parité sch/PCB, UUID)
18. t_99918b33 / comment 1144 (les 10 comportements schéma + 4 pièges de parité, dépôt inbox 2026-11-29-altium-ergonomie-schemas)

Budget : 6 recherches web + 2 extractions groupées (≈30 sources touchées, ~18 citées). Arrêt : 5 axes couverts ; les 3 derniers items lus (per-via tenting, 2-char shortcuts, undo Altium) n'ont rien apporté de neuf → critère d'arrêt atteint.
