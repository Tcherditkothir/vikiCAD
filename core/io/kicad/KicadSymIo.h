#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// THE KiCad SYMBOL-LIBRARY READER AND WRITER (.kicad_sym) — the second
// exchange path for symbols, exactly as `.kicad_mod` is the second path for
// footprints (card LIB-4), and written for the same reason: the sources that
// matter (UltraLibrarian, SnapEDA) ship BOTH, and the KiCad file is the text
// one — readable, diffable, and the one a human can check by eye.
//
// A `.kicad_sym` is a LIBRARY: one file, many symbols. The grammar is the same
// s-expression the schematic and footprint readers use (io/SexpRead.h):
//
//   (kicad_symbol_lib (version 20211014) (generator …)
//     (symbol "NAME" (in_bom yes) (on_board yes) (pin_names (offset 0.508))
//       (property "Reference" "IC" (at x y 0) (effects …))
//       (property "Value" "STM32…" …) (property "Footprint" "QFP…" … hide)
//       (symbol "NAME_0_1"                       ← unit 0 = common to all units
//         (rectangle (start …) (end …) (stroke …) (fill (type background)))
//         (polyline (pts (xy …) …) (stroke …) (fill …))
//         (circle (center …) (radius …) …)
//         (arc (start …) (mid …) (end …) …)
//         (text "…" (at x y 0) (effects …))
//         (pin passive line (at x y 90) (length 2.54)
//           (name "VDD" (effects …)) (number "1" (effects …))))
//       (symbol "NAME_1_1" …)))                  ← one sub-symbol per unit
//
// COORDINATES. A symbol frame is Y UP in KiCad — the same direction the document
// draws — so NOTHING is flipped here (unlike `.kicad_mod`, which is Y down).
// Measured against the real file: the body rectangle of the STM32 runs from
// y = +12.7 down to -101.6 and the pins descend with it.
//
// PINS. KiCad states a pin at its ELECTRICAL end, and `angle` is the direction
// the pin body extends FROM that point TOWARDS the body (0 = right, 90 = up).
// The native model (sch/SymbolLib.h) states the opposite end and the opposite
// direction, so the bridge inverts both — verified on the real UltraLibrarian
// pair of the same part: the 144 Altium pins and the 144 KiCad pins agree on
// number, name and position once translated (docs/DEVLOG.md, LIB-4b).
//
// WHAT IS REFUSED, BY NAME:
//   * a top-level list that is not `(kicad_symbol_lib …)`;
//   * a `(version N)` this reader does not know (the versions KiCad has
//     shipped are listed in kicadSymKnownVersions(); a newer grammar can carry
//     semantics this reader would silently drop);
//   * a symbol with no name, or a pin whose `(at …)` is not a pair of numbers;
//   * an `(extends "OTHER")` whose base symbol is not in the same library —
//     a derived symbol read as if it were standalone would be missing its pins.
namespace viki {

struct KicadSymPin {
    QString number;
    QString name;
    QString type;  // input|output|bidirectional|tri_state|passive|free|unspecified|
                   // power_in|power_out|open_collector|open_emitter|no_connect
    QString style; // line|inverted|clock|inverted_clock|… (graphic decoration)
    Vec2d at;           // mm — the ELECTRICAL end of the pin
    double angleDeg = 0.0; // direction the pin body extends from `at` toward the body
    double lengthMm = 0.0;
    bool hidden = false;
};

struct KicadSymShape {
    enum class Kind { Rect, Polyline, Circle, Arc, Text };
    Kind kind = Kind::Polyline;
    std::vector<Vec2d> points; // Rect: 2 opposite corners; Polyline: vertices;
                               // Circle: centre; Arc: start/mid/end; Text: anchor
    double radius = 0.0;       // Circle
    double widthMm = 0.0;      // stroke width; 0 = the file stated none
    QString fillType;          // "none" | "outline" | "background"
    QString text;
    double textHeightMm = 1.27;
    double textAngleDeg = 0.0;
    bool textHidden = false;
};

struct KicadSymProperty {
    QString name;
    QString value;
    Vec2d at;
    double angleDeg = 0.0;
    bool hidden = false;
};

struct KicadSymSymbol {
    QString name;
    QString extends; // non-empty for a derived symbol (refused when unresolvable)
    std::vector<KicadSymProperty> properties;
    std::vector<KicadSymShape> shapes;
    std::vector<KicadSymPin> pins;
    int units = 1; // sub-symbols `<NAME>_<u>_<style>` seen; 1 for a simple part
    bool power = false;
    bool inBom = true;
    bool onBoard = true;
    bool hidePinNumbers = false;
    bool hidePinNames = false;
    double pinNameOffset = 0.508;
};

struct KicadSymLibrary {
    QString version;
    QString generator;
    std::vector<KicadSymSymbol> symbols;
    QStringList warnings;
};

struct KicadSymReadResult {
    bool ok = false;
    QString error;
    KicadSymLibrary lib;
    int records = 0;  // s-expressions of a kind this reader modelled
    int skipped = 0;  // …and of a kind it did not
    QStringList skippedTypes;
};

// The versions this reader knows, and the reason they are listed at all: a
// `(version N)` outside this list is a REFUSAL, never a guess.
QStringList kicadSymKnownVersions();

bool looksLikeKicadSym(const QString& path);

KicadSymReadResult readKicadSym(const QString& path);
KicadSymReadResult readKicadSymText(const QString& text);

// A stable digest of one symbol as the FILE states it (properties, shapes,
// pins) — the round-trip witness for the KiCad side.
QString kicadSymSymbolDigest(const KicadSymSymbol& s);
// The first element that differs between two readings of the same symbol, or an
// empty string when they agree.
QString kicadSymDigestDifference(const KicadSymSymbol& a, const KicadSymSymbol& b);

// ------------------------------------------------------------------- WRITER
struct KicadSymWriteReport {
    bool ok = false;
    QString error;
    QString path;
    int symbols = 0;
    int pins = 0;
    int shapes = 0;
    int bytes = 0;
    bool verified = false; // re-read by the same reader: same digest per symbol,
                           // and writing that reading again gives the same bytes
    QStringList notes;
};

QString kicadSymText(const std::vector<KicadSymSymbol>& symbols, QString* error);
KicadSymWriteReport writeKicadSym(const QString& path,
                                 const std::vector<KicadSymSymbol>& symbols);

QString kicadSymSummary(const KicadSymReadResult& r);

} // namespace viki
