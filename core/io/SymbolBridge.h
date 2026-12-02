#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"
#include "sch/SymbolLib.h"

// The two read results the adapters translate. Declared, not included: this
// header is the bridge's, and it does not need either format's structures to
// name the two vocabularies.
namespace viki {
namespace altium {
struct SchLibSymbol;
}
struct KicadSymSymbol;
} // namespace viki

// THE BRIDGE between a symbol read out of a foreign library (Altium `.SchLib`,
// KiCad `.kicad_sym`) and the NATIVE symbol block (sch/SymbolLib.h). One
// geometry model, exactly as io/altium/PcbLibBlock.h does for a footprint: a
// symbol lives in a `BlockDef` whose pins are ordinary `PolylineEntity` records
// tagged `sch.role="pin"`, whose body is ordinary polylines/arcs/circles and
// whose DESIGNATOR / VALUE / FOOTPRINT are ordinary `AttDefEntity` entries.
//
// WHY A NEUTRAL INTERMEDIATE. The two formats state a symbol in their own
// vocabularies (Altium records against 1/100 inch, KiCad s-expressions in mm
// with Y up and a different pin convention). `NativeSymbol` is the small,
// format-neutral picture both can produce and both can consume, so the code
// that builds entities exists ONCE and neither gateway can drift into its own
// idea of what a pin is.
//
// WHAT TRAVELS EXACTLY, AND WHAT DOES NOT (stated, never silent):
//   * PINS travel exactly: number, name, electrical role, the BODY end, the
//     direction in degrees and the length. This is the round-trip contract.
//   * The electrical vocabulary is the native `sch::PinRole`, which carries the
//     eight values Altium and KiCad both know (input, output, bidirectional,
//     tristate, passive, power, open collector, open emitter). A KiCad role
//     with no native counterpart (`free`, `unspecified`, `no_connect`) becomes
//     passive WITH A NOTE.
//   * The drawing travels as GEOMETRY only: shapes are polylines (open or
//     closed), arcs, circles and texts. A rectangle arrives as a closed
//     polyline, an elliptical arc and a Bézier arrive sampled — and the bridge
//     names every such approximation in `notes`. A round trip through the
//     FORMAT is exact (each format file keeps its own record kinds); a round
//     trip through the BLOCK is not, and this is where it says so.
//   * The trio link travels in `BlockDef::meta["symbol"]` AND in the FOOTPRINT
//     AttDef default — the same two carriers a footprint block already uses.
namespace viki {
namespace io {

// The key `BlockDef::meta` stores a symbol's tag bag under.
extern const char* const kSymbolMetaKey; // "symbol"

struct NativePin {
    QString number;   // "1", "A3"
    QString name;     // "VDD" (may be empty)
    sch::PinRole role = sch::PinRole::Passive;
    Vec2d location;         // the BODY end, block frame, mm
    double directionDeg = 0.0; // 0 = +X, positive CCW — away from the body
    double lengthMm = 0.0;
    bool hidden = false;
    bool showName = true;
    bool showDesignator = true;
    int innerEdge = 0; // IEEE decorations (Altium codes; 0 = none)
    int outerEdge = 0;
    int inside = 0;
    int outside = 0;

    Vec2d tip() const;
};

struct NativeShape {
    enum class Kind { Polyline, Polygon, Arc, Circle, Ellipse, Text };
    Kind kind = Kind::Polyline;
    std::vector<Vec2d> points;
    double radius = 0.0;      // Arc radius; Circle radius; Ellipse semi-X
    double radius2 = 0.0;     // Ellipse semi-Y
    double startDeg = 0.0;    // Arc: CCW from +X. Ellipse: parametric angle.
    double sweepDeg = 0.0;    // Arc sweep (CCW). Ellipse uses startDeg/endDeg.
    double endDeg = 0.0;      // Ellipse end parametric angle
    double widthMm = 0.2;
    quint32 color = 0;        // 0 = by layer
    bool filled = false;
    quint32 fillColor = 0;
    QString text;
    double textHeightMm = 2.2;
    int justification = 0;
};

struct NativeSymbol {
    QString name;
    QString description;
    QString designator; // "IC?" / "J?"
    QString value;
    QString footprint;  // ← the trio link, by canonical name
    QString model3d;
    int partCount = 1;
    std::vector<NativePin> pins;
    std::vector<NativeShape> shapes;
    QStringList notes; // what the source had to approximate, by name
};

struct SymbolBridgeResult {
    bool ok = false;
    QString error;
    int pins = 0;
    int strokes = 0;
    int texts = 0;
    QStringList notes;
};

// Fills `block` (a fresh BlockDef) from `sym`: pins as tagged polylines, the
// drawing as entities, DESIGNATOR / VALUE / FOOTPRINT as AttDefs, and the tag
// bag in `meta[kSymbolMetaKey]`. The block's name and base point are set here
// too (base = 0,0: a symbol has its own frame).
SymbolBridgeResult buildSymbolBlock(const NativeSymbol& sym, BlockDef& block);

// The inverse, used by the exporters: reads a native symbol block back into the
// neutral picture. Missing pin tags fall back to the drawn segment (the same
// rule sch::readBlockPins applies), so a hand-made block exports too.
SymbolBridgeResult symbolFromBlock(const BlockDef& block, NativeSymbol& out);

// A `.vkd` FILE STEM for a symbol name: letters, digits, `-`, `_` and `.` are
// kept, everything else becomes `_` (a library file name never carries the
// parentheses of `B3B-PH-SM4-TB(LF)(SN)`).
QString symbolFileStem(const QString& name);

// ------------------------------------------------------------- the adapters
//
// Each format states a symbol in its own vocabulary; these are the two
// translations, and they are in ONE file so the electrical vocabulary, the pin
// convention and the trio link cannot drift between the two gateways.

NativeSymbol nativeFromSchLib(const altium::SchLibSymbol& s);
altium::SchLibSymbol schLibFromNative(const NativeSymbol& s);

NativeSymbol nativeFromKicadSym(const KicadSymSymbol& s);
KicadSymSymbol kicadSymFromNative(const NativeSymbol& s);

// The neutral picture is what the tests compare across the two formats, so its
// pin table gets a digest of its own (sorted by designator: the order of pins
// is the file's, never the contract).
QString nativePinTableDigest(const std::vector<NativePin>& pins);

} // namespace io

} // namespace viki
