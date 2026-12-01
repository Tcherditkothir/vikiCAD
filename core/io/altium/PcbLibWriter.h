#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <vector>

#include "io/altium/PcbLibIo.h"

namespace viki {

struct BlockDef; // doc/Block.h — declared, not included: this header is the format's

// THE .PcbLib WRITER — the way BACK OUT of a footprint library.
//
// WHY. The reader (io/altium/PcbLibIo.h) brought Altium's footprints in; without
// a writer the gateway is one-way, and "create a component" could never produce
// a file another tool opens. This is the inverse, and it is deliberately written
// against the READER'S contract rather than against Altium's full record set:
// every field `PcbLibFootprint` exposes is written at the offset the reader
// decodes it from, so a written library reads back with the SAME read result —
// same pad count, same sizes, same positions, same layers, same height, same
// courtyard, same model reference. `pcbLibFootprintDigest` (io/altium/PcbLibIo.h)
// is what "same" is measured with.
//
// WHERE THE RECORDS COME FROM. Two callers, one encoder:
//
//   * `pcbLibFootprintFromBlock` — the INVERSE BRIDGE: a native footprint block
//     (pcb/FootprintLib.h, card LIB-1) back into the read result's shape, so
//     `EXPORTPCBLIB` can turn `share/footprints/*.vkd` into a library Altium
//     reads. Pads come from pcb::padFrame (the same inverse the DRC and the
//     per-layer commands use), tracks/arcs/fills/regions/texts from the tags
//     io/altium/PcbLibBlock.h put on them;
//   * `writePcbLibBytes` — the FORMAT encoder: read result in, container out.
//     It is also what a footprint read from someone else's library goes through,
//     which is how the round-trip is proved (read → write → read → same digest).
//
// WHAT IS WRITTEN, and at what length. A record is written with exactly the
// bytes the reader states — no field is padded with invented values:
//
//   arc     type 1, 45-byte sub-record (layer, centre, radius, start/end, width)
//   pad     type 2 + SIX sub-records; sub-record 5 is the SHORT form, 110 bytes,
//           or 120 when the pad states a hole rotation or a layer range (the
//           reader reads those past 110); sub-records 2/3/4 and 6 are written
//           empty, because the read result does not state them
//   track   type 4, 33-byte sub-record
//   text    type 5, 35-byte object sub-record + the string sub-record
//   fill    type 6, 37-byte sub-record
//   region  type 11, 22-byte header (0 holes, no property block) + the ring
//   model   type 12, 22-byte header + the MODEL properties the read result states
//
// The container is the same shape the reader measures on a real library:
// `FileHeader` ("PCB 6.0 Binary Library File"), `Library/{Header,Data,
// EmbeddedFonts}`, one root storage per footprint holding `Data`, `Parameters`
// and `Header`, and — when a 3D body travels with the footprint — `Library/
// Models/{Data,Header,<n>}` with the body's bytes carried VERBATIM.
//
// WHAT IS REFUSED, BY NAME (never bytes this writer made up):
//   * a footprint with no name, a name the container cannot hold (1..31
//     characters, no '/'), a name that is not Latin-1 (the record's name is
//     Latin-1 while the directory is UTF-16), or two footprints with the same
//     name (a library's storages are unique case-insensitively);
//   * a pad with no designator or a non-positive size, an arc with no radius, a
//     text with no string, a fill/region with fewer than 3/4 vertices;
//   * a REGION that states holes: the read result counts them and does not
//     carry their rings, so writing the ring alone would claim a solid region;
//   * a 3D body marked EMBED without its bytes: the reference is writable, an
//     embedded body that is not there is not (a file that lies about itself);
//   * a name, description or model field containing '|' — the property frame's
//     own separator, which would split one record into two;
//   * the empty footprint list.
//
// WHAT IS NOT CARRIED, and said in `named` on every write: the library's layer
// stack (a real `Library/Data` is 91 kB of V9_MASTERSTACK_* keys our reader
// ignores), the per-layer copper table of a pad (sub-record 6), the fields of
// the record headers the reader does not decode, and any record kind the reader
// itself does not know.

struct PcbLibWriteReport {
    bool ok = false;
    QString error; // the NAMED refusal, when ok is false
    QString path;
    qint64 bytes = 0;
    QString sha256; // of the file's bytes
    int footprints = 0;
    int pads = 0;
    int tracks = 0;
    int arcs = 0;
    int fills = 0;
    int regions = 0;
    int texts = 0;
    int models = 0;
    // The digest of the library as RE-READ from the bytes this writer produced
    // (pcbLibFootprintDigest per footprint, joined). Empty when the re-read
    // failed or the digests disagree.
    QString digest;
    // The fixed-point check: writing the RE-READ result again reproduces the
    // same bytes. True is the proof the file does not depend on the caller's
    // floating-point spelling — it is a function of the read result alone.
    bool verified = false;
    QStringList named;
};

// The container in memory. `named` (optional) receives what was not carried.
// `out` is only touched on success.
bool writePcbLibBytes(const std::vector<PcbLibFootprint>& footprints, QByteArray& out,
                      QString& error, QStringList* named = nullptr);

// One file holding every footprint. The file is re-read after writing and the
// report cannot be `ok` if it does not read back.
PcbLibWriteReport writePcbLibFile(const QString& path,
                                  const std::vector<PcbLibFootprint>& footprints);

// One `<dir>/<NAME>.PcbLib` per footprint — the shape of the card's
// `EXPORTPCBLIB <dossier>`. `dir` is created when missing.
std::vector<PcbLibWriteReport> writePcbLibDirectory(const QString& dir,
                                                    const std::vector<PcbLibFootprint>& footprints);

// THE INVERSE BRIDGE: a native footprint BLOCK becomes the read result's shape.
// Pads come from pcb::padFrame (never from a private copy of the numbers), and
// the altitude comes from the block's own `footprint` metadata
// (pcb::footprintMeta). What the block cannot state is not invented: a pad's
// hole, a 3D body and the per-layer stack have no entity in the document model,
// so they come out at their "not stated" values and are named in `notes`.
struct PcbLibBlockExport {
    bool ok = false;
    QString error;
    QStringList notes;
    PcbLibFootprint footprint;
};

PcbLibBlockExport pcbLibFootprintFromBlock(const BlockDef& block);

} // namespace viki
