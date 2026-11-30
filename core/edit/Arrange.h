#pragma once

#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// M2 (PCB-B3) — ALIGNER et DISTRIBUER une sélection SANS CASSER LE CÂBLAGE.
//
// Verdict praticien du 2026-11-29 (`t_9fec9cf5`, classe n°2, 10-20×/semaine) :
// « 4 colonnes d'aplomb : 2 frappes vs ~20 repositionnements », avec la nuance
// qui commande tout ce fichier : « l'alignement doit préserver les fils
// connectés, sinon contre-gain » — un alignement qui casse le câblage est pire
// que pas d'alignement.
//
// CE QUI EST DÉCIDÉ ICI, ET RIEN D'AUTRE. Ce module ne connaît ni la souris ni
// la ligne de commande : il prend une liste d'ITEMS (un item = une chose qui
// bouge d'un bloc, ses entités et ses bornes), il calcule les translations, et
// il écrit le tout dans UNE transaction. Les deux faces (commande, et demain le
// canevas) appellent ces mêmes fonctions, donc un aperçu et un résultat ne
// peuvent pas diverger.
//
// LA GARANTIE, ET COMMENT ELLE EST PROUVÉE. « Le fil reste connecté » n'est pas
// une intention, c'est une MESURE : avant d'écrire, le plan déplace aussi les
// sommets de fil qui tombent exactement sur la pointe de broche d'un composant
// déplacé (le fil s'étire au lieu de se détacher) ; ensuite, la transaction est
// ouverte, les objets sont écrits, la signature électrique (`ref.broche` → net,
// lue par sch/buildNetlist) est recalculée, et SI ELLE A CHANGÉ LE TOUT EST
// ANNULÉ — le refus nomme alors les broches qui auraient changé de net, l'ancien
// net et le nouveau. Il n'y a donc pas de cas « je crois que ça casse » : il y a
// égalité de signature (écrit) ou différence nommée (rien n'est écrit).
//
// SUR UNE CARTE, la même idée prend la seule mesure que le modèle PCB sait
// fournir : les nets y sont des étiquettes (`pcb.net`), donc déplacer une pièce
// ne change aucun net — ce qui casse, c'est le CUIVRE qui touchait la pièce. Le
// juge est alors `pcb/computeRatsnest` (PCB-A1) : sa TOPOLOGIE (par net, le
// nombre d'objets, d'îlots déjà joints et d'arêtes manquantes) ne bouge pas quand
// on replace une pièce non routée, et elle bouge exactement quand on détache du
// cuivre. La signature comparée est donc cette topologie, jamais les
// coordonnées : un ratsnest qui se contente de suivre la pièce n'est pas une
// rupture. Le message nomme les nets dont les îlots augmentent.
//
// Ce que la vérification ne fait toujours pas, et qui est dit ici plutôt que
// découvert plus tard : elle ne DÉPLACE pas le cuivre attaché (les pistes qui
// aboutissent sur une pastille restent où elles sont). Sur une carte routée,
// ALIGN refuse donc en nommant les nets qu'il défairait ; pour déplacer une
// pièce avec son cuivre, c'est PCBDRAG (geste) et le re-routage.
namespace viki {
namespace arrange {

// ------------------------------------------------------------------ les modes

enum class AlignEdge { Left, Right, Top, Bottom, CenterH, CenterV };

// "left" | "right" | "top" | "bottom" | "center-h" | "center-v" — le vocabulaire
// que la commande, le rapport et un test emploient.
QString alignEdgeName(AlignEdge edge);
bool alignEdgeFromName(const QString& text, AlignEdge* out);

enum class DistributeAxis { Horizontal, Vertical };
enum class DistributeBasis {
    Centers, // écarts égaux entre les CENTRES (défaut, ce qu'Altium fait)
    Edges,   // écarts égaux entre les BORDS (le jour entre deux corps)
};
QString distributeBasisName(DistributeBasis basis);

// ---------------------------------------------------------------- les items
//
// Un item est une chose qui bouge d'un bloc : un composant (toutes ses entités,
// pas seulement celle qui a été cliquée) ou, à défaut d'étiquette de composant,
// un objet seul. Ses bornes sont celles que le document donne (un symbole inséré
// s'étend à travers sa définition de bloc, comme il se dessine).
struct Item {
    QString name;                  // désignateur, ou "object <id>"
    std::vector<EntityId> entities;
    BBox2d bounds;
};

struct ItemSet {
    bool ok = false;
    QString error;   // le refus, nommé (composant inconnu, sélection vide…)
    std::vector<Item> items;
    QStringList notes; // ce que la sélection contenait, en mots
};

// Groupe une SÉLECTION (ids d'entités) en items : une entité qui porte
// `sch.comp` / `pcb.comp` désigne SON composant, et l'item emporte toutes les
// entités de ce composant ; une entité sans étiquette est un item à elle seule.
ItemSet itemsFromSelection(const Document& doc, const std::vector<EntityId>& ids);

// Les items des composants nommés (le chemin de la sélection croisée, M3) :
// `sch.comp`/`pcb.comp` pour une feuille importée, l'attribut DESIGNATOR d'un
// INSERT pour un symbole posé au gabarit (S3.1). Un nom absent est un refus.
ItemSet itemsOfComponents(const Document& doc, const QStringList& refs);

// ---------------------------------------------------------------- le plan

struct Move {
    QString name;
    Vec2d delta;
    std::vector<EntityId> entities; // ce que la translation écrit
    // Bornes AVANT et APRÈS, pour que le rapport dise ce qui a bougé au lieu de
    // le promettre.
    BBox2d before;
    double aligned = 0.0; // la valeur scalaire atteinte sur l'axe d'alignement
};

// Un fil dont des sommets suivent une broche déplacée : le fil s'étire, il ne se
// détache pas.
struct WireFollow {
    EntityId id = kInvalidEntityId;
    std::vector<Vec2d> vertices; // la liste COMPLÈTE après le plan
    int moved = 0;
};

struct Plan {
    bool ok = true;
    QString error;          // le plan n'a pas pu être calculé (nommé)
    QString name;           // le nom de la transaction d'undo ("ALIGN LEFT"…)
    AlignEdge edge = AlignEdge::Left;
    std::vector<Move> moves;
    std::vector<WireFollow> wires;
    QStringList notes;      // ce que le plan a refusé de faire suivre, et pourquoi
    // La ligne d'appui du plan (les deux extrémités), pour un aperçu qui montre
    // exactement ce que le plan va écrire.
    Vec2d lineFrom, lineTo;
    bool hasGuide = false;
};

// ALIGN — every item's chosen edge (or centre) lands on the same coordinate,
// taken from the extreme item in the aligning direction (the LEFT-most item for
// LEFT, the CENTRE of the extreme pair for CENTER-H). The other coordinate is
// never touched. Two items minimum.
Plan planAlign(const Document& doc, const std::vector<Item>& items, AlignEdge edge);

// DISTRIBUTE — the two EXTREME items along the axis stay where they are and the
// others are spaced evenly between them. `basis` says whether the equal spacing
// is between centres or between edges; it is never implicit (the report prints
// it). `gap` > 0 forces that clearance between bodies (EDGES only) instead of
// deriving it from the extremes; `gap` < 0 means "derive it". Three items minimum.
Plan planDistribute(const Document& doc, const std::vector<Item>& items,
                    DistributeAxis axis, DistributeBasis basis, double gap = -1.0);

// ------------------------------------------------------------- l'écriture

struct PinNet {
    QString key;  // "R1/2"
    QString net;  // the net's name, "" when the pin is on no net
};

// La signature électrique d'une feuille : une entrée par broche, triée par clé.
// Publique parce que c'est ce que le test compare, et ce que le rapport cite.
std::vector<PinNet> electricalSignature(const Document& doc);

struct Outcome {
    bool applied = false;
    QString refusal;   // non vide = rien n'a été écrit, et voilà pourquoi
    int items = 0;
    int wires = 0;     // sommets de fil déplacés
    bool wiringChecked = false;
    bool board = false;  // la vérification a porté sur la topologie du ratsnest
    int pinsBefore = 0, pinsAfter = 0;
    int netsBefore = 0, netsAfter = 0;
    QStringList changed; // "R2/1 : 'NetR2_1' → 'GND'" / "net GND : 1 îlot → 2"
    QString signature;   // "nets 7 · broches 22 · identique"

    bool nothingToDo = false;
    QStringList report;
};

// Écrit le plan dans UNE transaction et PROUVE que le câblage a survécu (voir
// l'en-tête). `checkWiring` = false seulement pour un document qui ne porte
// aucune étiquette de schéma (rien à comparer).
Outcome applyPlan(Document& doc, const Plan& plan, bool checkWiring = true);

} // namespace arrange
} // namespace viki
