#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// Altium PCB footprint library reader (.PcbLib and .IntLib).
//
// WHY THIS EXISTS. `comp.add` of the schematic-to-board ECO was refused with a
// named reason: "the pads of a pattern come from a footprint library (.PcbLib),
// which no document here carries" (core/pcb/Eco.cpp). PCB-ECO2 measured that
// exactly ONE entry of S5M0PCBA1 needs that geometry — `comp.add:VREG-5V`, whose
// footprint is `SOT230P700X180-4N` — and this reader is the brick that answers
// it: for every footprint of a library it states the name, the pads with their
// sizes and their positions relative to the anchor, the drawn contour, and the
// anchor itself.
//
// CONTAINER. A .PcbLib is an MS-CFB compound document, read by the existing
// reader (io/altium/Cfb.h). An .IntLib is ALSO an MS-CFB, but the PCB part is
// not a stream of records: each `PCBLib/<n>.pcblib` stream is one prefix byte
// (0x02 on the measured file) followed by a zlib stream that inflates to a
// complete, valid .PcbLib. Measured on
//   LDL1117S50R_.IntLib sha256 7299eeead8ef04f3c222a92ae461d88a58e2fb8a318e59c80ac2298cab107c55
//   `PCBLib/0.pcblib` = 42 760 bytes (02 78 9c …) -> 134 144 bytes of CFB
//   (sha256 0f213a2d721617673a840e7eabe10ff860542d0f1edef45da23079d8943c7032)
// The single prefix byte is not assumed: the inflate is tried at offset 0 and
// at offset 1, and the one that produces a CFB signature wins.
//
// WHERE THE FOOTPRINT LIST LIVES — measured, and it corrects the assumption
// this reader was commissioned with. `Library/Data` is NOT the list of
// footprints: on the measured file it is ONE property record of 91 166 bytes
// (`KIND=Protel_Advanced_PCB_Library`, `V9_MASTERSTACK_*`, the whole layer
// stack). The footprints are the ROOT-LEVEL STORAGES of the container, one
// storage per footprint, each holding `Data` (the records), `Parameters` (the
// same `u32 length + "|KEY=VALUE|…"` frame as Nets6) and `Header` (the record
// count). `Parameters` states `PATTERN=<footprint name>`, `HEIGHT=<height>`
// and `DESCRIPTION=`. So the list is the directory tree, and a reader that
// looked for a table in `Library/Data` would find a layer stack.
//
// RECORDS. `<footprint>/Data` is the same framing the .PcbDoc reader already
// walks (io/PcbDocIo.cpp): a leading length-prefixed record — `u32 length`,
// then `u8 type 0x11`, then the footprint name — followed by records of
// `u8 type` + length-prefixed sub-records, with the type codes of
// altium_parser_pcb.h (KiCad 9, the third-party judge for this format):
// 1 arc, 2 pad (SIX sub-records), 3 via, 4 track, 5 text (TWO sub-records),
// 6 fill, 11 region, 12 model. Field offsets inside the sub-records are the
// ones measured for Pads6/Tracks6/Arcs6/Fills6/Regions6/Texts6 and documented
// in PcbDocIo.h / PcbDocPadStack.h — the library uses the same structures.
//
// MEASURED on `SOT230P700X180-4N` (the acceptance case): 21 records = the name
// record + 4 pads + 2 arcs + 14 tracks + 1 model, and the walk lands exactly on
// the stream size (5 142 bytes) — which is the proof the framing is right.
//   pads, all on Altium layer 1 (top), shape 1 (circle/oval):
//     "1" at (-3.015,  2.300) mm  1.98 x 0.93 mm
//     "2" at (-3.015,  0.000) mm  1.98 x 0.93 mm
//     "3" at (-3.015, -2.300) mm  1.98 x 0.93 mm
//     "4" at ( 3.015,  0.000) mm  1.98 x 3.23 mm   (the wide tab of a SOT-23-4)
//   silkscreen: the body rectangle x [-1.75, 1.75], y [-3.25, 3.25], width
//     0.127 mm, on layer 33 (top overlay), with a pin-1 gap;
//   component body outline: the same rectangle on layer 69 (mechanical 13);
//   courtyard: x [-4.255, 4.255], y [-3.5, 3.5], width 0.05 mm, layer 71;
//   two full circles of radius 0.1 mm at (-5.005, 2.300), the pin-1 markers.
// The ANCHOR is the library origin: every primitive above is stated in that
// frame and the origin is what a placement puts under the component's X/Y, so
// it is exposed as (0, 0) and never invented from a centroid.
//
// WHAT THIS IS NOT. The structures below are a READ RESULT, the same role
// PcbDocImportResult plays for a board: they carry what the file states, field
// by field, and they are NOT a second geometry model. The document has one
// entity model; a footprint lives as a `BlockDef` whose pads are the entities the
// .PcbDoc importer already writes (Pads6) and whose lines/zones are the usual
// entities (card LIB-1, `t_133fd31e`). Everything a BlockDef needs is therefore
// exposed here — name, pads with shape/size/position/layer, tracks/arcs/fills/
// regions, height, the courtyard, the copper side and the 3D model REFERENCE —
// so a bridge can pour it without converting a shape.
//
// WHAT IS NOT MODELLED, and is named rather than left empty: a 3D body's GEOMETRY
// (the file states a name + a GUID and, when embedded, a zlib STEP stream; this
// reader exposes the reference and the stream's location, never a mesh); pad
// per-layer SHAPE tables (a library pad carries the drawn sizes only — the full
// table belongs to a board pad, io/PcbDocPadStack.h); a record type this reader
// does not know stops the footprint and is named in `warnings`, never skipped
// silently. The COURTYARD and the COPPER SIDE are not fields of the format
// either: they are derived, each by a documented rule, and each says so.
namespace viki {

// One pad of a footprint, in the footprint's own frame (millimetres, origin =
// the anchor). `layer` is the Altium layer code (1 = top, 32 = bottom,
// 74 = every copper layer, which is what a through-hole pad states).
struct PcbLibPad {
    QString designator;      // sub-record 1: "1", "A1", …
    Vec2d position;          // sub-record 5 +13
    Vec2d topSize;           // +21
    Vec2d midSize;           // +29
    Vec2d botSize;           // +37
    double holeSize = 0.0;   // +45 (0 = surface-mount)
    int shape = 0;           // +49: 1 circle (oval when the sides differ), 2 rect, 3 octagon
    double rotationDeg = 0.0;// +52
    int layer = 1;           // +0
    bool plated = true;      // +60
    int padMode = 0;         // +62: 0 simple, 1 top/mid/bottom, 2 full stack
    double pasteExpansion = 0.0;  // +86, manual expansion, mm (negative = inset)
    double solderExpansion = 0.0; // +90
    int pasteMode = 0;       // +101: 0 none, 1 rule, 2 manual
    int solderMode = 0;      // +102
    double holeRotationDeg = 0.0; // +110 (0 when the record is the 110-byte form)
    int toLayer = -1;        // >= 120 form only
    int fromLayer = -1;

    // True when the pad's drawn shape is a stadium: Altium writes "circle" for
    // both a round pad and an oval one, and only the two sides tell them apart
    // (the same rule the .PcbDoc reader applies, PcbDocIo.h).
    bool isOval() const { return shape == 1 && std::abs(topSize.x - topSize.y) > 1e-9; }
};

// One straight drawn segment of the footprint's contour (silkscreen, courtyard,
// assembly outline): layer + width + the two ends.
struct PcbLibTrack {
    Vec2d start, end;
    double width = 0.0;
    int layer = 0;
};

// One drawn arc. Angles are DEGREES; start == end means a full circle (the
// pin-1 markers of the measured footprint are of that kind).
struct PcbLibArc {
    Vec2d center;
    double radius = 0.0;
    double startDeg = 0.0;
    double endDeg = 0.0;
    double width = 0.0;
    int layer = 0;
};

// One filled rectangle (Altium "fill"): the two opposite corners, axis-aligned
// after the record's own rotation (kept, not dropped).
struct PcbLibFill {
    Vec2d corner1, corner2;
    double rotationDeg = 0.0;
    int layer = 0;
};

// One filled region: its outline ring (closed implicitly) and its hole count.
// Vertices are in the same 1/10 000 mil unit as everything else, read as
// doubles (the .PcbDoc reader's rule: the file keeps fractional vertices).
struct PcbLibRegion {
    std::vector<Vec2d> outline;
    int holes = 0;
    int layer = 0;
};

// One text of the footprint (pin-1 markers, silkscreen words). `height` is the
// cap height in millimetres, `rotationDeg` counter-clockwise — the fields the
// .PcbDoc reader measured against the plotted .GTO/.GBO.
struct PcbLibText {
    QString text;
    Vec2d position;
    double height = 0.0;
    double rotationDeg = 0.0;
    int layer = 0;
};

// One 3D body of the footprint, as the file states it: Altium keeps the MODEL AS
// A NAME + a GUID, never as geometry, and an embedded body is a zlib STEP stream
// beside the model table. `streamPath` / `streamBytes` say whether the body
// travelled with the file (`Library/Models/<n>`, zlib) — the bytes are NOT parsed
// here, because nothing in this reader places or meshes a model.
struct PcbLibModel {
    QString name;          // MODEL.NAME ("step_temp.STEP")
    QString id;            // MODELID GUID
    bool embedded = false; // MODEL.EMBED
    quint32 checksum = 0;  // MODEL.CHECKSUM
    Vec2d offset2d;        // MODEL.2D.X / .Y
    double rotation2d = 0.0;
    double rotX = 0.0, rotY = 0.0, rotZ = 0.0; // MODEL.3D.ROTX/Y/Z, degrees
    double dz = 0.0;       // MODEL.3D.DZ, mm
    int modelType = 0;     // MODEL.MODELTYPE
    QString streamPath;    // "Library/Models/0" when the body is in the file
    int streamBytes = 0;
    bool streamCompressed = false; // the body stream starts with a zlib header
    // The body's bytes EXACTLY as the container holds them (zlib-deflated when
    // `streamCompressed`). Nothing here parses them — no caller places or meshes
    // a model — but they are carried so the writer can put the same body back:
    // the reference alone is all a record states, and dropping the bytes would
    // make a written library a weaker file than the one it came from.
    QByteArray body;
};

// The extent of the artwork DRAWN on one Altium layer (tracks, arcs, fills,
// regions — pads are copper, not artwork). This is what a courtyard has to be
// built from: see PcbLibFootprint::courtyard().
struct PcbLibLayerExtent {
    int layer = 0;
    Vec2d min, max;
    int items = 0;
};

// WHERE a courtyard came from (card LIB-10). The format has no courtyard field:
// Altium draws a rectangle on a mechanical layer, and WHICH layer is the
// vendor's choice, not the format's. Two conventions are measured on real
// libraries, and both must be read:
//   * Altium's own default template draws the courtyard on Mechanical 15
//     (code 71) and the body on Mechanical 13 — the real `LDL1117S50R_.IntLib`
//     is exactly that (15 = x[-4.255,4.255] y[-3.5,3.5], body on 69);
//   * UltraLibrarian draws the BODY on Mechanical 15 and the COURTYARD on
//     Mechanical 16 (code 72) — measured on three real packages, where 15 is
//     exactly the KiCad twin's `F.Fab` and 16 exactly its `F.CrtYd`.
// So the rectangle is READ, not assumed: Mechanical 15 wins when it can be a
// courtyard for this footprint (it contains the pads), Mechanical 16 is the
// fallback when 15 is drawn but the pads fall outside it, and `rejectedLayer`
// records that fallback so the caller can SAY which layer it did not use.
struct PcbLibCourtyard {
    bool found = false;
    int layer = 0;              // 71 (Mechanical 15) or 72 (Mechanical 16)
    Vec2d min, max;             // the rectangle read from `layer`
    int rejectedLayer = 0;      // 0 = no fallback; else the layer tried first
};

struct PcbLibFootprint {
    QString name;         // the storage name (how a library names a pattern)
    QString statedPattern;// Parameters PATTERN (warned about when it differs)
    QString description;  // Parameters DESCRIPTION
    double heightMm = 0.0;// Parameters HEIGHT (0 when the file states none)

    // The library origin. Fixed at (0,0) by construction — this is not a
    // measurement of the file but the frame every primitive above is stated in.
    Vec2d anchor;

    std::vector<PcbLibPad> pads;
    std::vector<PcbLibTrack> tracks;
    std::vector<PcbLibArc> arcs;
    std::vector<PcbLibFill> fills;
    std::vector<PcbLibRegion> regions;
    std::vector<PcbLibText> texts;
    std::vector<PcbLibModel> models; // the 3D bodies' REFERENCES (never their geometry)
    int skippedRecords = 0;

    int padCount() const { return int(pads.size()); }
    // Bounding box of the PADS (mm, footprint frame). False when it has none.
    bool padBounds(Vec2d& min, Vec2d& max) const;
    // Bounding box of the pads AND all the drawn artwork — the footprint's own
    // extent. False when the footprint draws nothing.
    bool drawnBounds(Vec2d& min, Vec2d& max) const;
    // Per-layer extent of the artwork, one entry per Altium layer that carries
    // any. The honest raw form of "what is the footprint's enclosure".
    std::vector<PcbLibLayerExtent> layerExtents() const;
    // The courtyard. THE FORMAT HAS NO COURTYARD FIELD: Altium draws a rectangle
    // on a mechanical layer, and the layer is the vendor's convention. This is
    // the READ answer (card LIB-10): Mechanical 15 (code 71, Altium's own
    // template) when it contains the pads, Mechanical 16 (code 72,
    // UltraLibrarian's courtyard) when 15 is drawn but the pads fall outside it.
    // False when the footprint draws nothing on either layer, so a caller can
    // say "no courtyard stated" instead of getting a zero-sized one.
    PcbLibCourtyard courtyardRect() const;
    // The same answer reduced to the rectangle (`courtyardRect().found`).
    bool courtyard(Vec2d& min, Vec2d& max) const;
    // THE COPPER SIDE. The format states no per-footprint layer either: the PADS
    // state theirs (1 top, 32 bottom, 74 every copper layer) and a library
    // footprint draws them on one side. This returns 1 or 32 from the pads that
    // do name a side — derived, and the reason it is a method and not a field.
    int referenceLayer() const;
    // The pads as one string a human reads in a report: "1 1.98x0.93 @ -3.015,2.300"
    QStringList padDescription() const;
};

struct PcbLibStats {
    int footprints = 0;
    int pads = 0;
    int tracks = 0;
    int arcs = 0;
    int fills = 0;
    int regions = 0;
    int texts = 0;
    int models = 0;
    int skippedRecords = 0;
    // .IntLib only: streams inflated, and the sizes involved (bytes).
    int inflatedStreams = 0;
    int compressedBytes = 0;
    int inflatedBytes = 0;
};

struct PcbLibLibrary {
    bool ok = false;
    QString error;
    QStringList warnings;
    QString path;
    PcbLibStats stats;
    std::vector<PcbLibFootprint> footprints;

    // Case-insensitive lookup, the way Altium and the ECO pair a pattern name.
    const PcbLibFootprint* find(const QString& name) const;
    QStringList names() const;
};

// THE IDENTITY OF A FOOTPRINT, as the reader states it: every field of the read
// result, at the resolution the format can hold (lengths to 1 nm, angles to
// 1e-4 degree, codes as integers), folded with sha256. It exists for one job —
// the writer's round trip (io/altium/PcbLibWriter.h): two reads that agree
// field by field have the same digest, so "the file reads back as it was
// written" is one string comparison instead of a list of assertions that can
// drift away from the struct.
QString pcbLibFootprintDigest(const PcbLibFootprint& fp);

// The lines the digest is folded from, in order. Same contract, but readable:
// when two digests disagree, this says WHICH field moved instead of handing back
// two hashes that differ.
QStringList pcbLibFootprintDigestLines(const PcbLibFootprint& fp);

// The 3D body's BYTES, decompressed. A `.PcbLib` keeps an embedded body as a
// zlib stream (`PcbLibModel::body` with `streamCompressed`); everything that
// wants a STEP file on disk — the native import, a test — needs the inflated
// bytes, and doing it here keeps the zlib framing in ONE file. A stream that is
// not compressed is returned as it is. False with a named reason when the zlib
// stream is broken: a truncated STEP is worse than no STEP.
bool inflatePcbLibModelBody(const PcbLibModel& model, QByteArray& out, QString* error);

// Reads a .PcbLib, or an .IntLib (the zlib-compressed PCB libraries it holds).
// A file that is neither is refused with a named reason.
PcbLibLibrary readPcbLib(const QString& path);

// The same read from bytes already in memory (`looksLike` is not required: the
// container is sniffed here). `pathForMessages` only labels the warnings.
PcbLibLibrary readPcbLibBytes(const QByteArray& bytes, const QString& pathForMessages = QString());

// True when the file is an MS-CFB container that carries a PCB library — a
// .PcbLib ("PCB 6.0 Binary Library File" header) or an .IntLib (`PCBLib/*.pcblib`
// streams). A .PcbDoc and a .SchDoc are refused.
bool looksLikePcbLib(const QString& path);

} // namespace viki
