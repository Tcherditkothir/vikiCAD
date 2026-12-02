#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// THE ALTIUM SYMBOL-LIBRARY READER AND WRITER (.SchLib) — the schematic half of
// the Altium exchange, and the one hole the library plan left open (card LIB-4b).
//
// A component is a TRIO: a symbol, a footprint and a 3D model. LIB-1..LIB-4
// covered the board half and the 3D reference; the symbol library was missing,
// yet it is exactly what an UltraLibrarian/SnapEDA archive carries next to its
// `.PcbLib`. This file is the read RESULT and the writer, in the file's own
// vocabulary — the same split io/altium/PcbLibIo.h uses for a footprint, and for
// the same reason: a round trip through the FORMAT has to be exact even where
// the native block model has no room for a field. The bridge to `BlockDef`
// lives in io/altium/SchLibBlock.h.
//
// ---------------------------------------------------------------- CONTAINER
// `.SchLib` is an MS-CFB (OLE2) document, like `.SchDoc` and `.PcbDoc`, and the
// same reader (io/altium/Cfb.h) opens it. What differs is the layout:
//
//   FileHeader                 the library header: HEADER=…Library Editor…,
//                              COMPCOUNT=n, LIBREF0.., COMPDESCR0.., PARTCOUNT0..
//   <LIBREFERENCE>/Data        ONE STORAGE PER SYMBOL, holding that symbol's
//                              records: RECORD=1 (component), 41 (parameter),
//                              the drawing records, the binary pin records,
//                              34 (designator), then 44/45/46/48 (the
//                              implementation list that names the footprint)
//   <LIBREFERENCE>/PinPackageLength, PinSymbolLineWidth, PinTextData, PinFrac…
//                              OPTIONAL sidecars; this reader notices them and
//                              reads none of them (see WARNINGS below)
//
// The extension is not a test: `looksLikeSchLib` reads the header, which says
// "Schematic Library Editor Binary File" where a `.SchDoc` says "Schematic
// Capture Binary File".
//
// ------------------------------------------------------------------ FRAMING
// Each record is `u32 header + payload`, where the LOW 24 BITS are the payload
// length and the HIGH byte is the format flag: 0x00 = text (a pipe-separated
// `|KEY=VALUE|…` property list), 0x01 = binary (a packed struct). Reading the
// header as a plain u32 works for every text record — which is why the .SchDoc
// reader never had to know — and breaks exactly at the first pin, where the
// flag byte turns a 38-byte record into a 16 MB one. Measured on the 52
// `.SchLib` of the reference corpus (162 symbols, 2 332 pins): framing the
// flag/length pair this way consumes every stream exactly, 0 bad frames.
//
// ----------------------------------------------------------------- PIN, BINARY
// A pin is the ONLY binary record of a symbol library, and it is a fixed
// struct followed by five Pascal strings (measured against the corpus, and
// cross-checked with the layout KiCad 9's Altium importer uses):
//
//   u8  code = 0x02              u8  description length + bytes
//   i32 owner index              u8  formal type
//   i16 owner part id            u8  electrical type  0 input, 1 IO, 2 output,
//   u8  display mode                 3 open collector, 4 passive, 5 HiZ,
//   u8  inner/outer/inside/          6 open emitter, 7 power
//       outside IEEE symbol      u8  conglomerate: bits 0-1 orientation
//                                    (0 = +x, 1 = +y, 2 = -x, 3 = -y), 0x04
//                                    hidden, 0x08 show name, 0x10 show number,
//                                    0x20 not accessible
//                                i16 pin length, i16 x, i16 y   (1/100 inch)
//                                u32 color                    (BGR COLORREF)
//                                name, designator, swap-id-pin, swap-id-part,
//                                default value            (Pascal strings)
//
// UNITS. 1 unit = 1/100 inch = 0.254 mm, the same unit as the `.SchDoc` record
// stream, origin irrelevant (a symbol has its own frame) and y growing UP.
// `LOCATION` is the BODY END of the pin, not its electrical end — the rule S1
// measured on the sheets: the tip is LOCATION + direction × length.
//
// WHAT IS REFUSED, BY NAME (never a half-read library):
//   * a header that is not an Altium schematic-library header at all;
//   * a header version this reader has not measured (only "Version 5.x" is
//     covered: the corpus is 5.0 and the next major version is allowed to mean
//     a different record set, so it is refused instead of guessed at);
//   * a `.SchLib` whose FileHeader has no COMPCOUNT/LIBREF index;
//   * a pin record whose binary code is not 0x02;
//   * a pin whose electrical type is outside 0..7;
//   * a record whose text framing does not consume its stream exactly.
//
// WHAT IS READ AND NOT MODELLED, NAMED (never silent): the optional pin
// sidecars (PinPackageLength, PinSymbolLineWidth, PinTextData, PinFrac,
// PinDesc, PinMiscData, PinWideText, PinPropagationDelay, PinFunctionData) are
// counted and named; an image record (RECORD=30) and a harness record are
// skipped by name; an implementation whose MODELTYPE is neither PCBLIB nor
// PCB3D is skipped by name.
namespace viki {
namespace altium {

// Electrical role of a pin, in the Altium vocabulary (0..7). The native side
// keeps the same eight values: three of them (open collector, HiZ, open
// emitter) exist in both Altium and KiCad, so collapsing them would make the
// round trip lossy for the 16 pins of the reference corpus that carry them.
enum class PinElec {
    Input = 0,
    InputOutput = 1,
    Output = 2,
    OpenCollector = 3,
    Passive = 4,
    HiZ = 5,
    OpenEmitter = 6,
    Power = 7,
};

QString pinElecName(PinElec e);   // "input", "bidir", "open_collector", …
bool pinElecFromName(const QString& name, PinElec* out); // accepts "tri-state"

struct SchLibPin {
    QString designator;  // the pin NUMBER ("1", "A3")
    QString name;        // "VDD" (may be empty)
    QString description;
    PinElec elec = PinElec::Passive;
    int orientation = 0;      // 0 = +x, 1 = +y, 2 = -x, 3 = -y (away from body)
    Vec2d location;           // mm — the BODY end
    double lengthMm = 0.0;
    bool hidden = false;
    bool showName = true;
    bool showDesignator = true;
    bool notAccessible = false;
    int symbolInnerEdge = 0;  // IeeeSymbol codes, 0 = none
    int symbolOuterEdge = 0;
    int symbolInside = 0;
    int symbolOutside = 0;
    quint32 color = 0;        // Altium COLORREF (BGR, 0 = default)

    // The electrical end: location + direction(orientation) × length.
    Vec2d tip() const;
};

// One drawing record of a symbol, in the file's own vocabulary. Keeping the
// record KIND (not just the drawn vertices) is what makes write→read exact: a
// rectangle and a closed polyline draw the same box and are different records.
enum class ShapeKind {
    Line,          // RECORD=13  LOCATION → CORNER
    Rect,          // RECORD=14  (LOCATION, CORNER), ISSOLID/AREACOLOR
    Polyline,      // RECORD=6   X1..Xn
    Polygon,       // RECORD=7   X1..Xn, ISSOLID/AREACOLOR
    Arc,           // RECORD=12  centre + RADIUS + STARTANGLE/ENDANGLE (deg)
    Ellipse,       // RECORD=8   centre + RADIUS (x) + SECONDARYRADIUS (y)
    Pie,           // RECORD=9   centre + RADIUS + STARTANGLE/ENDANGLE
    RoundRect,     // RECORD=10  (LOCATION, CORNER) + CORNERRADIUS
    EllipticalArc, // RECORD=11  centre + RADIUS/SECONDARYRADIUS + angles
    Bezier,        // RECORD=5   four control points
    Text,          // RECORD=4   label: TEXT at LOCATION, FONTID, JUSTIFICATION
};

QString shapeKindName(ShapeKind k);

struct SchLibShape {
    ShapeKind kind = ShapeKind::Line;
    std::vector<Vec2d> points; // Line/Rect: 2; Polyline/Polygon/Bezier: n
    double radius = 0.0;       // Arc/Pie/Ellipse(x)/EllipticalArc(x) mm
    double radius2 = 0.0;      // Ellipse(y)/EllipticalArc(y) mm; 0 = circle
    double startAngle = 0.0;   // degrees
    double endAngle = 0.0;     // degrees
    double cornerRadius = 0.0; // RoundRect
    double width = 0.0;        // stroke width in mm (LINEWIDTH enum resolved)
    int lineWidthCode = 1;     // the enum itself, so the writer emits it back
    quint32 color = 0;         // COLORREF
    quint32 areaColor = 0;
    bool solid = false;
    bool notAccessible = false;
    // Text
    QString text;
    double textHeight = 2.2225; // mm (em size, ~0.875 × line spacing)
    int fontId = 1;
    int justification = 0;
};

// A RECORD=41 parameter (Name/Value/Manufacturer/…), or the Comment/Value
// pseudo-parameters that carry the symbol's default text.
struct SchLibParameter {
    QString name;
    QString text;
    bool hidden = true;
    Vec2d pos;
    int fontId = 1;
    int justification = 0;
    quint32 color = 0;
};

struct SchLibSymbol {
    QString name;        // LIBREFERENCE — the token a schematic refers to
    QString description; // COMPONENTDESCRIPTION
    QString designator;  // RECORD=34 TEXT: "IC?", "J?"
    QString comment;     // RECORD=41 NAME=Comment TEXT
    QString value;       // RECORD=41 NAME=Value TEXT
    QString footprint;   // RECORD=45 MODELTYPE=PCBLIB MODELNAME  ← the trio link
    QString model3d;     // RECORD=45 MODELTYPE=PCB3D MODELNAME
    QString uniqueId;
    int partCount = 1;
    int displayModeCount = 1;
    std::vector<SchLibParameter> parameters; // the 41 records, minus Comment/Value
    std::vector<SchLibShape> shapes;         // in file order
    std::vector<SchLibPin> pins;             // in file order
};

struct SchLibLibrary {
    std::vector<SchLibSymbol> symbols; // in directory order
    QStringList warnings;
};

struct SchLibReadResult {
    bool ok = false;
    QString error;
    QString header;    // the FileHeader line, verbatim (provenance)
    QString version;   // "5.0"
    SchLibLibrary lib;
    int records = 0;   // records decoded across every symbol
    int skipped = 0;   // records of a kind this reader does not model
    QStringList skippedTypes;
    QStringList sidecars; // the optional streams the file carries
};

bool looksLikeSchLib(const QString& path);

// Reads every symbol of the library. A library with zero symbols is an error,
// not an empty success.
SchLibReadResult readSchLib(const QString& path);
// The same, from bytes already in memory (the writer's fixed-point check and
// the tests use it; nothing else needs to touch a temp file).
SchLibReadResult readSchLibBytes(const QByteArray& bytes);

// A stable digest of ONE symbol's data as this reader states it: pins (number,
// name, electrical, orientation, position, length), shapes, parameters and the
// trio names. Two readings of the same bytes give the same digest; a round trip
// that loses a pin does not. Formatting rounds before printing, so -1e-17 and 0
// cannot split two digests of the same point.
QString schLibSymbolDigest(const SchLibSymbol& s);
// The first fact that differs between two readings of the same symbol, or an
// empty string when they agree. The writers report it, so a refusal names the
// field instead of the symptom.
QString schLibDigestDifference(const SchLibSymbol& a, const SchLibSymbol& b);
// The same for a pin table alone, sorted by designator — what the round-trip
// proof compares (the ORDER of pins is the file's, not the contract).
QString schLibPinTableDigest(const std::vector<SchLibPin>& pins);

// ------------------------------------------------------------------- WRITER
struct SchLibWriteReport {
    bool ok = false;
    QString error;
    QString path;
    int symbols = 0;
    int pins = 0;
    int shapes = 0;
    int bytes = 0;
    // The file, re-read by the SAME reader, states what was handed in
    // (pin-for-pin, shape-for-shape), and writing that reading again gives the
    // same bytes. A writer that cannot claim this is a writer that invents.
    bool verified = false;
    QStringList notes;
};

// Encodes `symbols` as an MS-CFB `.SchLib` (one storage per symbol, records in
// the order Altium writes them). The container is built by
// io/altium/CfbWriter.h — the same writer the `.PcbLib` door uses, so the two
// Altium outputs cannot drift into two different compound documents.
QByteArray schLibBytes(const std::vector<SchLibSymbol>& symbols, QString* error);
SchLibWriteReport writeSchLib(const QString& path, const std::vector<SchLibSymbol>& symbols);

// One line per symbol for a command's status output.
QString schLibSummary(const SchLibReadResult& r);

} // namespace altium
} // namespace viki
