#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "io/kicad/KicadModIo.h"

namespace viki {

struct BlockDef; // doc/Block.h — declared, not included: this header is the format's

// THE `.kicad_mod` WRITER — the way BACK OUT of a footprint, in KiCad's text
// format. The twin of io/altium/PcbLibWriter.h for the second gateway.
//
// Written against the READER'S contract, not against the whole grammar: every
// field `KicadModFootprint` exposes is emitted where the reader reads it, so a
// written file reads back as the SAME read result — same pads, same shapes, same
// sizes, same positions, same layers, same height, same courtyard, same model
// reference. `kicadModFootprintDigest` is what "same" is measured with.
//
// TWO CALLERS, ONE ENCODER:
//   * `kicadModFootprintFromBlock` — the INVERSE BRIDGE: a native footprint block
//     (pcb/FootprintLib.h) back into the read result's shape, so
//     `EXPORTKICADMOD` can turn `share/footprints/*.vkd` into files KiCad opens.
//     Pads come from pcb::padFrame (the same inverse the DRC and the per-layer
//     commands use); lines/arcs/fills/regions/texts from the tags
//     io/kicad/KicadModBlock.h puts on them;
//   * `writeKicadModFile` — the encoder: read result in, text out, then the file
//     is RE-READ and RE-WRITTEN and only identical bytes make the report `ok`
//     (a fixed point, the same discipline LIB-3 applied to `.PcbLib`).
//
// THE SYNTAX WRITTEN is the modern one: `(footprint "NAME" (version 20241229)
// (generator vikicad) …)`, arcs as `(start/mid/end)`, shapes as
// `(stroke (width …) (type solid))` + `(fill yes|no)`. Measured against
// `kicad-cli 9.0.8` (fp upgrade --force, fp export svg), which parses the file,
// re-emits it and keeps our `(property "Height" …)` verbatim.
//
// WHAT IS REFUSED, BY NAME (never a file that lies):
//   * a footprint with no name, or a name carrying a quote / newline (the
//     format's own string escaping would make the file ambiguous);
//   * an OCTAGON pad: KiCad states no octagon — refused rather than squared;
//   * a pad on a layer that is neither 1, 32 nor 74 (nothing to put in
//     `(layers …)`), and a through-hole pad (74) with no drill: the block states
//     no drill, and a `thru_hole` pad without one is not a file KiCad accepts;
//   * a graphic on a layer with no KiCad name (code that has no entry in
//     kicadLayerTable() and no `pcb.kicad_layer` tag);
//   * a round-rect ratio outside (0, 0.5];
//   * a footprint that states nothing at all.
struct KicadModWriteReport {
    bool ok = false;
    QString error;      // the NAMED refusal, when ok is false
    QString path;
    qint64 bytes = 0;
    QString sha256;     // of the file's bytes
    int pads = 0;
    int graphics = 0;
    int texts = 0;
    int models = 0;
    // The digest of the footprint as RE-READ from the text this writer produced.
    QString digest;
    // The fixed-point check: writing the RE-READ result again reproduces the
    // same bytes. This is the proof the file is a function of the read result.
    bool verified = false;
    QStringList named;
};

// The file's text, exactly as `writeKicadModFile` would put it on disk.
QString kicadModText(const KicadModFootprint& fp);

// One file. Refuses (with a reason and without touching the disk) when the
// footprint cannot be written faithfully; removes the file when the fixed-point
// check fails, so a failed export leaves nothing behind.
KicadModWriteReport writeKicadModFile(const QString& path, const KicadModFootprint& fp);

// One `<dir>/<NAME>.kicad_mod` per footprint — the shape of the card's
// `EXPORTKICADMOD <dossier>`. `dir` is created when missing.
std::vector<KicadModWriteReport> writeKicadModDirectory(const QString& dir,
                                                        const std::vector<KicadModFootprint>& fps);

// THE INVERSE BRIDGE: a native footprint BLOCK becomes the read result's shape.
struct KicadModBlockExport {
    bool ok = false;
    QString error;
    QStringList notes;
    KicadModFootprint footprint;
};

KicadModBlockExport kicadModFootprintFromBlock(const BlockDef& block);

} // namespace viki
