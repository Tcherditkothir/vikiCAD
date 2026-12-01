#pragma once

#include <QByteArray>
#include <QString>

#include <vector>

// MS-CFB (OLE2 compound document) WRITER — the counterpart of Cfb.h.
//
// It exists for one job: hand a .PcbDoc back to the world. vikiCAD read Altium
// boards since S5 and could never write one, so every edit made in the editor
// stayed inside a .vkd; this writer rebuilds the compound document that holds
// the board, with the record streams the reader walked.
//
// Scope and shape, measured on the two reference boards (2026-11-30):
//   * version 3 container: 512-byte sectors, 64-byte mini sectors, the 4096
//     cutoff — what both S5M0 files use (7-Zip reports "Cluster Size = 512");
//   * every stream the caller names is written at its FULL PATH
//     ("Nets6/Data", "Models/14", "FileHeader"), with the storages created on
//     the way, so a .PcbDoc keeps one storage per record type;
//   * the directory is a balanced binary search tree ordered by the CFB
//     comparison rule (name length first, then the upper-cased name), which is
//     how olefile, 7-Zip and the Altium reader find a stream. Nodes are written
//     BLACK; none of those readers re-balances or checks red-black colouring,
//     and a balanced BST is what they traverse. That choice is named here
//     rather than hidden: the tree is a valid SEARCH tree, not a valid
//     red-black tree.
//
// What is NOT claimed: byte-identical output. Sector placement, FAT slack and
// directory order are this writer's own; the CONTRACT is that every stream
// reads back with the same bytes, which is what the round-trip test asserts
// (and what 7-Zip's listing of the two files is compared on).
namespace viki {
namespace altium {

struct CfbStreamBytes {
    QString path; // "Nets6/Data" — the storage(s) are created for the caller
    QByteArray data;
};

// Builds the container. `out` is only touched on success. Errors name the
// reason (empty stream list, a path with an empty component, a name longer
// than the 31 UTF-16 characters the directory can hold).
bool writeCfb(const std::vector<CfbStreamBytes>& streams, QByteArray& out, QString& error);

// The comparison an MS-CFB directory is SEARCHED with: shorter name first, then
// the upper-cased UTF-16 name. Exposed because it is also the order a reader
// gets the entries back in — so a writer that wants its output REPRODUCIBLE
// (write, read, write again to the same bytes) sorts with this rule rather than
// keeping a second copy of it.
int cfbNameCompare(const QString& a, const QString& b);

} // namespace altium
} // namespace viki
