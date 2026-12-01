#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Entity.h"
#include "geom/Vec2d.h"

// PAD STACK — the copper a pad has ON EACH LAYER (M9, PCB-B5).
//
// The practitioner's verdict of 2026-11-29 (t_9fec9cf5) put M9 in class 5 and
// reformulated it, and the reformulation is the whole card: "the frequent case
// is not the exotic shape — it is THE SAME SHAPES WITH DIFFERENT DIMENSIONS PER
// LAYER (antipad, thermal relief, surface vs plane)". So this is not a Crosspad:
// it is the annular pad whose diameter on the inner plane is not its diameter
// on the surface, and whose connection to that plane is either cleared (antipad)
// or made through a thermal relief.
//
// THE MODEL, and what it deliberately is not
//
//   * A pad's copper on the layer it is DRAWN on is the entity's own geometry.
//     That never moves: a document that carries no per-layer table is exactly
//     the document it was before this file existed, digest included.
//   * A PadStack is the table of the OTHER layers: per copper layer, a size
//     that overrides the drawn one, and/or the plane connect style (an antipad
//     gap, or a thermal relief with its spoke width and air gap).
//   * An entry with no size means "the drawn size, but this plane behaviour" —
//     the normal case for a through-hole pad whose annular ring is the same on
//     every layer and only the plane connection differs.
//
// WHERE IT LIVES. As one extra key on the pad entity (`kExtraKey`), a compact
// JSON object. Entity::toJson() starts from the extra bag, so the .vkd already
// persists it and NativeStore already reads it back — no schema change, and a
// pad that has no stack simply has no key (the compatibility the card asks for,
// by construction rather than by a version field).
//
// THE GEOMETRY IS BUILT IN ONE PLACE (padGeometry): the .PcbDoc reader, the DRC
// and the per-layer measurement all call it, so "the pad on layer 5" cannot mean
// three different outlines. padFrame() is its inverse — it recovers the centre,
// the rotation, the shape and the size from a drawn pad, which is what the
// commands need in order to build another layer's outline without storing a
// second copy of the pad's placement.
namespace viki {
namespace pcb {

// The shapes the DOCUMENT can hold. The .PcbDoc reader maps Altium's codes onto
// these four and draws anything else as a rectangle — see PcbDocIo.cpp. An
// oval is a stadium: a capsule whose core is a segment along the long side.
enum class PadShape { Circle, Rect, Octagon, Oval };

QString padShapeToken(PadShape s);              // "circle" | "rect" | "octagon" | "oval"
bool padShapeFromToken(const QString& t, PadShape& out);

// Millimetres, both sides. A pad's size is the full extent, not half of it.
struct PadSize {
    double w = 0.0;
    double h = 0.0;
};

// What a pad is, independently of its vertices: where it sits, which way it is
// turned, what shape it is and how big. Recovered from the drawn entity.
struct PadFrame {
    Vec2d centre;
    double rotation = 0.0; // radians, CCW
    PadShape shape = PadShape::Circle;
    PadSize size;
    int altiumLayer = 0; // the pad's own code: 1..32, or 74 = every copper layer
};

// Reads a pad entity's frame. False when the entity is not a pad, or is a
// polyline whose vertex count is not one the reader draws (4 rect, 8 octagon,
// 34 oval) — the caller must say so rather than guess.
bool padFrame(const Entity& e, PadFrame& out);

// A pad's outline at a given size. `circle` is set when the result is a circle
// (radius in `radius`, `outline` empty); otherwise `outline` is the closed
// boundary, already rotated and translated, with NO repeated first point.
struct PadGeometry {
    bool circle = false;
    Vec2d centre;
    double radius = 0.0;
    std::vector<Vec2d> outline;
};
PadGeometry padGeometry(const Vec2d& centre, const PadSize& size, double rotationRad,
                        PadShape shape);

// The SHAPE an Altium shape code means, given the drawn size: code 1 = circle —
// which is an OVAL (a stadium) when the two sides differ —, 2 = rect, 3 =
// octagon; a round pad of any non-rect code is a circle. THE ONE PLACE this
// mapping lives: the .PcbDoc reader (io/PcbDocIo.cpp), the pad's mask apertures
// and the .PcbLib bridge (io/altium/PcbLibBlock.cpp) all call it, so "what shape
// is this pad" cannot answer differently depending on who asks.
PadShape padShapeFromAltium(const Vec2d& size, int shapeCode);

// One layer of the stack. Every field is optional, so the entry can say all of
// "same size, cleared by an antipad" without repeating the pad.
struct PadLayerEntry {
    bool hasSize = false; // false = the pad's DRAWN size applies on this layer
    PadSize size;
    bool hasAntipad = false;
    double antipad = 0.0;   // mm of clearance between the pad edge and the plane
    bool thermal = false;   // connected to the plane through a thermal relief
    double spoke = 0.0;     // mm, a spoke's width
    double gap = 0.0;       // mm, the air gap around the spoke (the relief)

    bool empty() const { return !hasSize && !hasAntipad && !thermal; }
    // Two entries are the same when every stated field matches: what the
    // commands compare against to say "nothing changed" and skip an undo step.
    bool same(const PadLayerEntry& o) const;
};

// The per-layer table of ONE pad. Keys are Altium copper layer numbers (1..32):
// the same vocabulary `pcb.layer` already uses, so a stack and a tag can be read
// side by side without a mapping table. One extra key, kInnerLayer (0), means
// EVERY INNER LAYER (2..31) — Altium's own "mid" size, and the reason a
// top/middle/bottom pad is one entry instead of thirty identical ones. An exact
// layer always outranks it.
class PadStack {
public:
    static constexpr int kInnerLayer = 0;

    bool empty() const { return m_layers.empty(); }
    void clear() { m_layers.clear(); }
    QStringList tokens() const; // "TOP", "MID2", "INNER", ... in ascending layer order

    bool hasEntry(int layer) const;
    const PadLayerEntry* entry(int layer) const;
    // The entry that applies to a real copper layer: the exact one, else INNER,
    // else null.
    const PadLayerEntry* entryFor(int layer) const;
    // Writes (or replaces) an entry; an EMPTY entry is a removal, so the stack
    // never grows dead rows.
    void setEntry(int layer, const PadLayerEntry& e);
    void removeEntry(int layer);
    std::vector<int> layers() const;

    // The size that applies on `layer`: the entry's when it states one, else the
    // pad's drawn size (`base`).
    PadSize sizeOn(int layer, const PadSize& base) const;

    // JSON on the entity: {"version":1,"layers":{"2":{"w":..,"h":..,
    // "antipad":..,"thermal":[spoke,gap]}, ...}}. Only stated fields are
    // written, so a plane-only entry stays readable in a diff.
    QJsonObject toJson() const;
    static PadStack fromJson(const QJsonObject& o);

private:
    // Ordered so tokens() and the report are stable without a sort per call.
    std::vector<std::pair<int, PadLayerEntry>> m_layers;
};

// The entity extra key this table lives under. Absent = no table = the pad is
// mono-dimensional, exactly as every pad of every board read before M9.
extern const char* const kExtraKey;

PadStack padStackOf(const Entity& e);
// Writes the stack on the entity. An empty stack REMOVES the key: "no table"
// and "an empty table" must never be two different documents.
void setPadStack(Entity& e, const PadStack& s);

// Human report of one pad: the drawn geometry, then one line per layer, then
// the plane behaviour. `field` is the pad's printed name ("R102.2").
QString padStackToText(const PadFrame& frame, const PadStack& s, const QString& field);

} // namespace pcb
} // namespace viki
