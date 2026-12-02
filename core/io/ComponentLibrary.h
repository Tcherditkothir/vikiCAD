#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "io/ComponentArchive.h"
#include "io/SymbolBridge.h"
#include "pcb/FootprintLib.h"

// WRITING A COMPONENT ENTRY INTO A NATIVE LIBRARY (card LIB-7) — the last leg
// of the import: one footprint `.vkd`, one symbol `.vkd`, the 3D body beside
// them, and the trio index that says which three go together.
//
// THE LAYOUT, and why it has subfolders:
//
//   <library>/index.json                  the trio index (merged, never rewritten blind)
//   <library>/footprints/<NAME>.vkd       the footprint block
//   <library>/symbols/<NAME>.vkd          the symbol block
//   <library>/3d/<NAME>.step              the body the footprint references
//
// THE MODEL PATH IS RELATIVE TO THE `.vkd` (pcb/FootprintLib.h), so the reference
// an imported footprint stores is `../3d/<leaf>`: the documents live one folder
// below the body, and resolving the path any other way would point at nothing.
//
// A footprint library and a symbol library are scanned by two different readers
// (pcb/FootprintLib.h, sch/SymbolLib.h), and each one loads EVERY `*.vkd` of a
// root. Flat, the two kinds would read each other's files and each would warn
// about a block of the other kind; one folder each, and each reader sees only
// its own. Both readers accept a file named BY the index (relative to the root),
// which is how `footprints/X.vkd` is found from `<library>/index.json`.
//
// THE INDEX IS DERIVED, NEVER GUESSED: each entry is built by RE-READING the
// `.vkd` just written (the rule tools/footprints-gen.cpp already follows), so an
// index that disagrees with its documents cannot be produced here.
namespace viki {
namespace io {

// A `.vkd` FILE STEM for a footprint name: letters, digits, `-`, `_` and `.` are
// kept, everything else becomes `_` (the same rule io::symbolFileStem applies to
// a symbol, stated here for the board half).
QString libraryFileStem(const QString& name);

struct NativeFootprintWrite {
    QString path;
    QString name;
    int entities = 0;
    int pads = 0;
    QString modelRef; // "3d/<leaf>" when a model was bound, "" otherwise
};

struct NativeSymbolWrite {
    QString path;
    QString name;
    int entities = 0;
    int pins = 0;
    QString pinDigest; // io::nativePinTableDigest of the pins read BACK
};

// Writes one footprint as a native library document under
// `<folder>/footprints/`, with `model` (when stated) as its 3D reference, then
// RE-READS it: the pad count and the model path must come back identical, or
// nothing is reported as written. The footprint is taken by NON-CONST reference
// because a block's entities are unique_ptrs: the write CONSUMES them (what the
// caller keeps is `out`, and the footprint's name for its reports).
bool writeFootprintDocument(NativeFootprint& footprint, const QString& folder,
                            const pcb::FootprintModelRef& model, NativeFootprintWrite* out,
                            QString* error);

// The same for a symbol, under `<folder>/symbols/`: written, re-read, and the
// pin table compared by digest (a lost pin refuses the write).
bool writeSymbolDocument(const NativeSymbol& symbol, const QString& folder,
                         NativeSymbolWrite* out, QString* error);

// The index entry of a footprint, read back from its `.vkd`. `file` is the
// document ON DISK (read back here), `statedFile` the path the index must state
// (relative to the library root — the two differ, and conflating them was a bug
// this file found: a relative path is not loadable from the current directory).
// `symbolName` and `model3dName` are the TRIO links, by canonical name ("" when
// absent).
QJsonObject footprintIndexEntry(const QString& file, const QString& statedFile,
                                const QString& name, const QString& symbolName,
                                const QString& model3dName, QString* error);

// The index entry of a symbol, read back from its `.vkd` (`file` on disk,
// `statedFile` as the index states it). `footprintName` is the trio link to state
// when the symbol's own block names none.
QJsonObject symbolIndexEntry(const QString& file, const QString& statedFile,
                             const NativeSymbol& symbol, const QString& footprintName,
                             QString* error);

// Merges one component into `<folder>/index.json`: an entry of the same name is
// REPLACED, arrays stay sorted by name, and everything the file already held
// (another component, another generator's keys) is kept. A trio entry replaces
// the one with the same `component`.
bool mergeLibraryIndex(const QString& folder, const QJsonObject& footprintEntry,
                       const QJsonObject& symbolEntry, const QJsonObject& trioEntry,
                       QString* error);

} // namespace io
} // namespace viki
