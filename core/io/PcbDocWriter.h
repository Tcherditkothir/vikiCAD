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
// THE CONTRACT, in two steps — the first is worth the card on its own:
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
//     width, a via's net/position/diameter/layer range, a pad's POSITION, a
//     text's position/height/rotation/string, and a design rule's parameters,
//     scope, priority and enabled flag. A pad position is what a component move
//     changes (`REPOSITION` moves every pad of the part), so a moved part is
//     carried through Pads6 and Texts6 even though the Components6 origin is
//     not rewritten yet.
//
// WHAT IS REFUSED, BY NAME. Silence is the only failure this format does not
// allow:
//   * an object kind this writer cannot rebuild from the reader's model — an
//     edited arc / fill / region: the export REFUSES and names the record,
//     because writing the model back would change the board's shape;
//   * an object the source file has no record for, or a record whose object was
//     deleted (record and entity counts disagree): REFUSED by name — creating
//     and deleting records is not carried yet, and a board that quietly lost or
//     invented an object is worse than a failed export;
//   * a file whose `FileHeaderSix` is not the measured PCB 6.0 frame: REFUSED
//     (an older/newer frame is not guessed);
//   * a document whose design model lost a rule parameter the file has (it
//     would be dropped) — REFUSED naming the parameter.
//
// NOT CARRIED YET, and said out loud in every export: the Components6 origin of
// a moved part, the Classes6 membership, and the Nets6/Polygons6 tables. They
// ride along byte-identical with the source.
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
    int recordsUpdated = 0;   // records rewritten from the document
    // One line per stream that had records rewritten: what was carried.
    QStringList carried;
    // What this export did NOT carry, and why — always populated (a named gap
    // that is always present is not a warning anybody learns to ignore).
    QStringList named;
    qint64 bytes = 0;
    QString outDigest; // sha256 of the bytes written (the file's identity)
};

// Rewrites `sourcePath` (the .PcbDoc `doc` was imported from) to `outPath`,
// patching the records the document changed. `doc` is only READ.
PcbDocWriteResult exportPcbDoc(const Document& doc, const QString& sourcePath,
                               const QString& outPath);

} // namespace viki
