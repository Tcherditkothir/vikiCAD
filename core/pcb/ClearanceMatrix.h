#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

// CLEARANCE MATRIX — one table of distances by PAIR of object types, optionally
// restricted to a layer (the second of the three gaps R1 left open against
// KiCad 9; see docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// Altium's single `Clearance` rule carries a matrix: pad/pad, pad/track,
// pad/via, track/track, track/via, via/via — and a clearance may be conditioned
// on the layer. KiCad 9 has one global clearance and custom rules that must be
// written one by one; there is no matrix. This is that matrix, as a first-class
// object, and it is the LAST link of the DRC's resolution chain
// (specificity → rule-set priority → matrix), so adding one never moves a
// measurement that a rule already answered.
//
// OBJECT TYPES. The vocabulary is the one the .PcbDoc reader (S5) already
// writes into `pcb.role` — no concurrent typology is invented:
//
//     "pad" → Pad      "track" | "arc" → Track
//     "via" → Via      "fill"  → Fill
//
// An arc is a Track because that is what the DRC and the file's own rule scopes
// already treat it as (ScopeSubject::isTrack is true for both).
//
// LAYERS. An entry may be restricted to an exact Altium copper layer (1..32) or
// to a KIND of layer: `surface` (TOP and BOTTOM, both of them), `inner`
// (2..31), `bottom` (BOTTOM only). A kind therefore covers several layers
// without duplicating the entry, and a pair whose answer does not depend on the
// layer is written ONCE with no restriction.
//
// SPECIFICITY, and a tie is reported, never averaged: an exact layer outranks a
// kind, which outranks the unrestricted entry. Two entries of the SAME pair at
// the same winning specificity make the answer a CONFLICT: both are named and
// no distance is chosen.
//
// THE DEFAULT is explicit and optional: a matrix may carry a fallback distance
// for every pair it does not name, or may have none (then a pair the matrix does
// not name is not answered at all, and the DRC says so through its existing
// "no rule resolved for this pair" path).
namespace viki {
namespace pcb {

enum class ClearanceObject { Pad = 0, Track = 1, Via = 2, Fill = 3 };

QString clearanceObjectName(ClearanceObject o);          // "pad" | "track" | "via" | "fill"
bool clearanceObjectFromName(const QString& name, ClearanceObject& out);

// The layer kinds an entry can be restricted to, and the classification of a
// copper layer: 1 and 32 are `surface` (32 is ALSO `bottom`), 2..31 are `inner`.
QString clearanceLayerKindName(int layer);                // "" for a non-copper layer
bool clearanceLayerMatches(int layer, const QString& kind); // kind empty = any layer

struct ClearanceEntry {
    ClearanceObject a = ClearanceObject::Pad;
    ClearanceObject b = ClearanceObject::Pad;
    double mm = 0.0;      // the distance this pair must keep
    int layer = 0;        // exact Altium copper layer, 0 = any
    QString layerKind;    // "", "surface", "inner", "bottom"

    // 3 = exact layer, 2 = layer kind, 1 = any layer.
    int specificity() const { return layer > 0 ? 3 : (layerKind.isEmpty() ? 1 : 2); }
    // The pair as it is written and read: lower type first, "pad/track".
    QString pair() const;

    bool sameKey(const ClearanceEntry& o) const;  // pair + layer + kind
    bool matches(ClearanceObject x, ClearanceObject y, int onLayer) const;
};

struct ClearanceMatrix {
    bool hasDefault = false;    // false = a pair the matrix does not name is not answered
    double defaultMm = 0.0;
    std::vector<ClearanceEntry> entries; // insertion order

    bool empty() const { return entries.empty() && !hasDefault; }
    int size() const { return int(entries.size()); }

    // Sets (or replaces in place) the entry for one key: same pair, same layer
    // AND same kind. A different layer or kind is a DIFFERENT entry — that is
    // how one pair gets two distances on two layers.
    void set(ClearanceObject a, ClearanceObject b, double mm, int layer = 0,
             const QString& layerKind = QString());

    // Removes every entry of that pair, or only the ones matching layer/kind
    // when they are given. Returns how many entries went away.
    int remove(ClearanceObject a, ClearanceObject b, int layer = -1,
               const QString& layerKind = QString());
    void clear();

    const ClearanceEntry* find(ClearanceObject a, ClearanceObject b, int layer = 0,
                               const QString& layerKind = QString()) const;

    struct Match {
        bool found = false;      // an entry or the default answered
        bool fromDefault = false;
        bool conflict = false;   // two entries tied at the winning specificity
        double mm = 0.0;
        int specificity = 0;     // 3 exact layer, 2 kind, 1 any; 0 for the default
        int layer = 0;           // the winning entry's restriction (0 = any)
        QString layerKind;
        QStringList tied;        // "pad/track surface" for each tied entry
    };

    // The distance for a pair on a given layer: most specific entry wins; a tie
    // at that specificity is a conflict (both named, nothing chosen); nothing
    // matches → the default, if the matrix has one.
    Match resolve(ClearanceObject a, ClearanceObject b, int layer) const;

    // "pad/track 0.2000 mm", one line per entry, insertion order.
    QStringList describe() const;

    // `{"default":{"mm":0.2},"entries":[{"a":"pad","b":"track","mm":0.2,
    //   "layer":0,"kind":""}]}`. Written only when the matrix is non-empty, so
    // a document that has none keeps the exact shape an earlier build wrote.
    QJsonObject toJson() const;
    static ClearanceMatrix fromJson(const QJsonObject& obj);
};

} // namespace pcb
} // namespace viki
