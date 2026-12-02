#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// THE KiCad FOOTPRINT READER/WRITER (.kicad_mod) — the SECOND exchange path.
//
// WHY, when Altium is already covered (io/altium/PcbLibIo.h + PcbLibWriter.h).
// The two sources that matter (UltraLibrarian, SnapEDA) ship archives in several
// formats, and KiCad's is the TEXT one: readable, hand-editable, documented, and
// the one the community produces most. It is the fallback when a `.PcbLib` is
// unreadable or of a version our reader does not cover — not a duplicate.
//
// WHAT THIS FILE IS, and what it is not. The structures below are a READ RESULT,
// the same role `PcbLibFootprint` plays for Altium and `PcbDocImportResult` for
// a board: they state what the file says, field by field, in the file's own
// vocabulary (KiCad pad kinds and shapes, KiCad layer NAMES, drill, model
// reference). They are NOT a second geometry model: the document keeps one, and
// a footprint lives there as a `BlockDef` (pcb/FootprintLib.h) built by
// io/kicad/KicadModBlock.h. Keeping the file's vocabulary in the read result is
// what makes the round trip exact — a shape the document cannot hold (a
// round-rect pad, a trapezoid) is still read and written back faithfully, and
// the BRIDGE is where the limitation is named.
//
// ------------------------------------------------------------------ SYNTAX
// Both generations of the format are read, and which one a file uses is a fact
// the read result states (`version`):
//
//   legacy   `(module NAME (layer F.Cu) (tedit …) …)`   version = 0
//   KiCad 6+ `(footprint "NAME" (version 20211014) …)`
//
// A `(footprint …)` whose `(version N)` is not one of the versions KiCad has
// shipped is REFUSED BY NAME, never guessed at: a newer grammar can carry
// semantics this reader would silently drop. The known versions are listed in
// kicadModKnownVersions().
//
// COORDINATES. KiCad writes a footprint in a Y-DOWN frame (the reference text of
// a SOT-23 sits at y = -2.4, i.e. above the part). vikiCAD draws Y UP, so every
// POINT is flipped (x, -y) exactly once, at the boundary — the same rule
// io/KicadSchIo.cpp applies to a sheet. ANGLES ARE NOT FLIPPED: measured against
// KiCad 9's own SVG plot, a pad stated `(at 0 0 30)` is drawn 30° counter-
// clockwise on screen, which is what the document's rotation means too.
//
// ARCS are normalised to three points (start, mid, end) at read time. KiCad 5
// states an arc as `(start CENTRE) (end POINT) (angle SWEEP)`, KiCad 6+ as
// `(start) (mid) (end)`; both become the same three points, so the two
// generations compare equal and the writer only ever emits one form.
//
// WHAT IS REFUSED, BY NAME (never a silently weaker footprint):
//   * a top-level list that is neither `(footprint …)` nor `(module …)`;
//   * a `(footprint …)` with no `(version …)` or with one this reader does not
//     know (the message names the versions it does);
//   * a pad whose kind this reader does not model (`custom`) or whose shape it
//     cannot state (`trapezoid` is read, but see the bridge), and a pad whose
//     `(layers …)` states no copper at all;
//   * an `fp_poly` whose `(pts …)` is not a list of `(xy x y)` — including a
//     point that refers to a nested list instead of a coordinate, and a ring
//     that revisits its own first vertex before closing (a degenerate, self-
//     referring ring has no area; the message says which);
//   * a numeric field that is not a plain number in millimetres (a value like
//     "1.5mm" states no unit the format defines — this is the "missing unit"
//     refusal: nothing is assumed);
//   * a file that states no footprint at all.
//
// WHAT IS NOT MODELLED and is COUNTED, not dropped silently: an element this
// reader does not know (`(uuid …)`, `(tstamp …)`, `(zone …)`, `(group …)`,
// `(embedded_files …)`, board-only attributes) increments `skipped`, and the
// first few are named in `warnings`.
namespace viki {

// ---------------------------------------------------------------- the layers
// KiCad names a layer, the document numbers it. This is the ONE table between
// the two, used by both directions. `code` 0 means "no layer in the document":
// the name is still carried (a graphic keeps it) but nothing is guessed onto a
// mechanical layer.
//
// The three conventions worth stating, because they are CHOICES:
//   * F.CrtYd/B.CrtYd -> 71 (Mechanical 15) — the layer Altium's own template
//     and our `.PcbLib` reader use for a courtyard, so a footprint imported from
//     KiCad and one imported from Altium say the same thing;
//   * F.Fab/B.Fab -> 69 (Mechanical 13) — the layer the measured Altium library
//     draws the component body outline on;
//   * the KiCad user layers (Dwgs.User/User.Drawings, Cmts.User, Eco1/Eco2,
//     Margin) -> the mechanical layers 14/16/1/2 and the keep-out layer, because
//     that is what a mechanical layer IS in this model.
struct KicadLayerMap {
    QString name;   // the KiCad name, spelled the way the current format does
    QString legacy; // the older spelling, when it differs (KiCad 5 names)
    int code;
};
const std::vector<KicadLayerMap>& kicadLayerTable();
int kicadLayerCode(const QString& name);   // 0 when the name means no layer
QString kicadLayerName(int code);          // "" when the code has no KiCad name
QStringList kicadModKnownVersions();       // the `(version N)` this reader accepts

// ------------------------------------------------------------------ the pads
enum class KicadPadKind { Smd, ThroughHole, NpThroughHole, Connect };
QString kicadPadKindToken(KicadPadKind k);
bool kicadPadKindFromToken(const QString& t, KicadPadKind& out);

// The shapes a `.kicad_mod` can state. NOT the document's four (pcb/PadStack.h):
// the read result keeps the file's own vocabulary, and the bridge says what the
// document cannot hold.
enum class KicadPadShape { Circle, Rect, Oval, RoundRect, Trapezoid };
QString kicadPadShapeToken(KicadPadShape s);

struct KicadModPad {
    QString number;                        // "1", "A1", … (the pad's own name)
    KicadPadKind kind = KicadPadKind::Smd;
    KicadPadShape shape = KicadPadShape::Rect;
    Vec2d position;                        // WORLD frame (Y already flipped)
    double rotationDeg = 0.0;              // CCW, as the file states it
    Vec2d size;                            // full extent, mm
    // The drill. `drillY` 0 means a round drill of `drillX`; both non-zero is
    // KiCad's oval drill. 0/0 = surface mount.
    double drillX = 0.0;
    double drillY = 0.0;
    Vec2d drillOffset;                     // (offset x y) inside the pad
    QStringList layers;                    // the KiCad names, verbatim, in order
    int copperLayer = 0;                   // the pad's copper code: 1, 32 or 74
    double roundrectRatio = 0.0;           // (roundrect_rratio …)
    double rectDeltaX = 0.0;               // (rect_delta x y) of a trapezoid
    double rectDeltaY = 0.0;

    bool hasDrill() const { return drillX > 0.0 || drillY > 0.0; }
    bool ovalDrill() const { return drillX > 0.0 && drillY > 0.0; }
    // Human form used by the reports: "1 smd rect 1.47x0.48 @ -2.150,0.975 F.Cu"
    QString describe() const;
};

// -------------------------------------------------------------- the graphics
enum class KicadGraphicKind { Line, Arc, Circle, Rect, Poly };
QString kicadGraphicKindToken(KicadGraphicKind k);

struct KicadModGraphic {
    KicadGraphicKind kind = KicadGraphicKind::Line;
    // Line: start, end. Arc: start, mid, end (normalised at read time).
    // Circle: centre, a point on the rim. Rect: the two opposite corners.
    // Poly: the ring (the file's points, in order; not repeated).
    std::vector<Vec2d> pts;
    double width = 0.0;
    bool filled = false;
    QString layerName;
    int layer = 0;
    // A legacy `(fp_arc (start CENTRE) (end POINT) (angle A))` was converted to
    // its three points; this records that the DETECTION happened so a report can
    // say so. The writer only ever emits the three-point form.
    bool legacyArc = false;
};

// ----------------------------------------------------------------- the texts
struct KicadModText {
    QString text;
    QString kind;     // "reference" | "value" | "user" | a property name
    Vec2d position;
    double rotationDeg = 0.0;
    double height = 1.0;    // font size, first number
    double width = 1.0;     // font size, second number
    double thickness = 0.15;
    QString layerName;
    int layer = 0;
    bool hidden = false;
};

// ------------------------------------------------------------- the 3D model
// KiCad states a model as a PATH plus a placement — never geometry. The read
// result carries it verbatim; nothing here parses a STEP (card LIB-5 owns that).
struct KicadModModel {
    QString path;
    double scaleX = 1.0, scaleY = 1.0, scaleZ = 1.0;
    double offsetX = 0.0, offsetY = 0.0, offsetZ = 0.0;
    double rotateX = 0.0, rotateY = 0.0, rotateZ = 0.0;
};

// -------------------------------------------------------------- the footprint
struct KicadModFootprint {
    bool ok = false;
    QString error;              // the NAMED refusal, when ok is false
    QString name;
    int version = 0;            // 0 = the legacy `(module …)` form
    QString generator;
    QString layerName;          // the footprint's own layer ("F.Cu")
    int layer = 0;
    QString attr;               // "smd" | "through_hole" | "board_only" | …
    QString descr;
    QString tags;
    // The height. THE FORMAT STATES NONE — KiCad derives it from the 3D model's
    // bounding box. We carry it as `(property "Height" "…")`, which KiCad parses
    // and preserves verbatim (measured against kicad-cli 9.0.8), and a file that
    // states none reads as 0 — never as a plausible number.
    double heightMm = 0.0;
    Vec2d position;             // the footprint's own (at …), normally (0,0)
    std::vector<KicadModPad> pads;
    std::vector<KicadModGraphic> graphics;
    std::vector<KicadModText> texts;
    std::vector<KicadModModel> models;
    int skipped = 0;
    QStringList warnings;

    int padCount() const { return int(pads.size()); }
    QStringList padDescription() const;
    // Bounding box of the PADS (world frame). False when there are none.
    bool padBounds(Vec2d& min, Vec2d& max) const;
    // The courtyard: KiCad is the one format that STATES it (F.CrtYd/B.CrtYd).
    // False when the footprint draws nothing there: "no courtyard" is a fact.
    bool courtyard(Vec2d& min, Vec2d& max) const;
    // The copper side (1 top, 32 bottom) from the pads that state one — derived
    // from the pads when the footprint does not state a side of its own.
    int referenceLayer() const;
};

// The footprint's IDENTITY as the reader states it: every field at the
// resolution the format can hold (lengths to 1 nm, angles to 1e-4 degree),
// folded with sha256. Same job as pcbLibFootprintDigest: "the file reads back as
// it was written" becomes one string comparison.
//
// The SYNTAX GENERATION is deliberately NOT folded: `(module …)` (KiCad 5) and
// `(footprint …)` (KiCad 6+) state the same footprint, and our writer only emits
// the modern form, so a legacy file re-written by us must still digest equal.
// `generator` and `legacyArc` are file facts too, and are excluded for the same
// reason.
QString kicadModFootprintDigest(const KicadModFootprint& fp);
QStringList kicadModFootprintDigestLines(const KicadModFootprint& fp);

// Cheap sniff: the file starts with `(footprint` or `(module` after a BOM and
// whitespace.
bool looksLikeKicadMod(const QString& path);

KicadModFootprint readKicadMod(const QString& path);
// The same read from text already in memory. `pathForMessages` only labels the
// warnings and the error.
KicadModFootprint readKicadModText(const QString& text,
                                   const QString& pathForMessages = QString());

} // namespace viki
