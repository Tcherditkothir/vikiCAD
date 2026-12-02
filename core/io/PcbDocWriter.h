#pragma once

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// Altium Designer PCB (.PcbDoc) WRITER — the way back out.
//
// WHY. `PcbDocIo.h` only reads. Every edit the PCB editor makes therefore left
// through a `.vkd` and nowhere else: a board could not be given back to Altium,
// re-read by KiCad/gerbv, or prove that a gesture survived the disk. This is the
// writer, and it is deliberately NOT a "document -> board" renderer: the reader
// is lossy on purpose (an arc becomes a 16-segment polyline, a pad becomes its
// outline, region holes become separate rings), so re-synthesising a file from
// the entity model would produce a different board. It rewrites the FILE
// instead.
//
// THE CONTRACT, in three steps:
//
//  1. ROUND TRIP IDENTICAL. The source container is decompressed into its
//     streams; every stream whose records the document did not change is
//     re-emitted BYTE-FOR-BYTE, and the container is rebuilt around them
//     (altium/CfbWriter.h). Re-imported, the written board yields the SAME
//     document digest — same entities in the same draw order with the same
//     tags, same nets, same rules, same classes, same component table — and the
//     same Gerbers, because the Gerber writer reads the same entities.
//     A stream that cannot be carried identically is NAMED in the result, never
//     silently degraded.
//
//  2. EDITS ARE WRITTEN. For the record kinds whose fields are invertible, the
//     record is patched in place from the document: a track's layer/net/ends/
//     width, a via's net/position/diameter/layer range/drill (Vias6 +25), a pad's
//     POSITION, its NET INDEX and its DRILL (Pads6 sub-record 5 +45 — card
//     LIB-12, the same bytes the reader takes the hole from), a text's
//     position/height/rotation/string, a component's X/Y
//     ORIGIN and rotation, a design rule's parameters, scope, priority and flag,
//     and a net class's MEMBERSHIP (the M0…Mn keys, rebuilt in place in front of
//     the '|SELECTED=' anchor the stream itself writes). A moved part moves its
//     origin, because `pcb_components` carries the origin the record names and
//     the editor keeps it with the copper.
//
//  3. RECORDS ARE CREATED AND DELETED. Records and objects are paired by what
//     they MEAN, not by their position in the file: a record whose drawn object
//     is gone from the document is deleted, an object the file has no record for
//     gets a new record, and the storage's `Header` count follows. A created
//     record is built by CLONING an existing record of the same stream (same
//     layer where one exists) and overwriting only the fields `PcbDocIo.h`
//     documents, so the bytes this writer cannot interpret stay the board's
//     bytes instead of becoming zeros this writer invented. Consequence, stated
//     out loud: a created object is only possible in a stream that already has a
//     record to clone.
//
// WHAT IS REFUSED, BY NAME. Silence is the only failure this format does not
// allow:
//   * an object kind this writer cannot rebuild from the reader's model — an
//     edited arc / fill, or a new one in a stream with nothing to clone: the
//     export REFUSES and names the record, because writing the model back would
//     change the board's shape;
//   * a POUR the file states and the document no longer holds, and a zone the
//     file has no Polygons6 outline for (a pour this document CREATED): the
//     export REFUSES by name rather than resurrect — or invent — a plane. A pour
//     whose fill the document CHANGED (a track or a barrel carved it) IS written,
//     see REGIONS6 below;
//   * a pad or a text added or deleted (a footprint is not a route): REFUSED by
//     name — only copper records (track / via / arc / fill) are created or
//     deleted;
//   * a pad that carries a PER-LAYER COPPER TABLE (M9, pcb/PadStack.h) the RECORD
//     does not state: the Pads6 per-layer bytes are carried unchanged, so an
//     export would ship a file contradicting the board — REFUSED naming the pad,
//     with RESET as the way out. A table that arrived WITH the file matches its
//     own record and rides along in it, byte for byte;
//   * a file whose `FileHeaderSix` is not the measured PCB 6.0 frame: REFUSED
//     (an older/newer frame is not guessed);
//   * a document whose design model lost a rule parameter the file has (it
//     would be dropped) — REFUSED naming the parameter;
//   * a class ADDED or REMOVED in the design model, or a class record with no
//     '|SELECTED=' anchor to insert the M keys in front of — REFUSED by name;
//   * a net that only an ARC or a REGION carries and the file does not have:
//     neither stream's net index is rewritten, so the copper would come back on
//     the wrong net — REFUSED by name.
//
// NET RENAMES. A net is not renamed by writing a name somewhere: every copper
// record refers to it by INDEX. So the writer reads the rename off the objects
// it already paired — if every object that sat on net 7 now names "VCC_3V3",
// then net 7's Nets6 record is rewritten to that name and the index keeps its
// meaning. Two different names claimed for one index (or one name for two
// indices) is ambiguous and REFUSED.
//
// NET RECORDS ARE APPENDED. A net the document names and the file does not have
// (what `ECO APPLY net.add:<net>` leaves behind) gets a record at the END of
// Nets6, so no existing index moves, plus its index on the objects that carry
// it. The record is the stream's own SKELETON — the keys every net record agrees
// on — never a donor clone, whose UNIQUEID and per-net width table would be the
// donor's; the new UNIQUEID is derived (sha256 of the source and the net name)
// and the export says so.
//
// REGIONS6 — THE FILL IS WRITTEN WHEN THE DOCUMENT CHANGED IT. A pour's copper is
// one record per island (`hole count at +14`, the Polygons6 index at +5, the ASCII
// property block, then the rings in 1/10 000 mil). Since PCB-POURS-C/D a track or a
// barrel carves a pour it crosses, and a carve that stayed in the document and not
// in the file came back as copper INSIDE the pour (measured: 1394 objects re-read
// against 1425) — a short the DRC cannot see, because it measures a pour on its
// BOUNDARY. So: a pour whose fill still matches its records is carried BYTE FOR
// BYTE; a pour whose fill changed is rebuilt from the document's islands, each
// record keeping its own property block and a piece the carve ADDED cloning the
// pour's first record; the storage `Header` states the new count. The pour is
// matched to the document's zone by its OUTLINE and its LAYER (a board can pour one
// shape on both sides), never by the zone name, which is this reader's numbering.
//
// NOT CARRIED YET, and said out loud in every export: the Polygons6 pour
// DEFINITIONS. They ride along byte-identical, and that is not a shortcut: the
// document holds no polygon definition (an imported pour's outline lives only in
// that record), so there is nothing to write from — and a CARVE does not move an
// outline, only the fill inside it. Their NET indices stay true under a rename and
// under an appended net, because the file refers to nets by index.
//
// SAFETY. The source path is opened READ-ONLY and is never written: an export
// onto the source itself is refused (`the source is never written`). No `.bak`
// is produced — a failed export leaves no file behind, a successful one leaves
// exactly the file asked for.
namespace viki {

struct PcbDocWriteResult {
    bool ok = false;
    QString error;
    QString sourcePath;
    QString outPath;
    int streams = 0;          // streams written into the container
    int streamsIdentical = 0; // of which carry the source's bytes unchanged
    int recordsUpdated = 0;   // existing records rewritten from the document
    int recordsCreated = 0;   // records the document added (no source record)
    int recordsDeleted = 0;   // records whose object the document no longer has
    // One line per stream that had records rewritten, created or deleted.
    QStringList carried;
    // What this export did NOT carry, and why — always populated (a named gap
    // that is always present is not a warning anybody learns to ignore).
    QStringList named;
    qint64 bytes = 0;
    QString outDigest; // sha256 of the bytes written (the file's identity)
};

// Rewrites `sourcePath` (the .PcbDoc `doc` was imported from) to `outPath`,
// patching, creating and deleting the records the document changed. `doc` is
// only READ.
PcbDocWriteResult exportPcbDoc(const Document& doc, const QString& sourcePath,
                               const QString& outPath);

} // namespace viki
