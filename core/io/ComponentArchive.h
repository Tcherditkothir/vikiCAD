#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Block.h"
#include "io/SymbolBridge.h"
#include "pcb/FootprintLib.h"

// A COMPONENT PACKAGE (card LIB-7) — what UltraLibrarian and SnapEDA actually
// deliver: a ZIP (or the folder it unpacks to) holding ONE component in SEVERAL
// formats at once, plus a STEP and a datasheet PDF. This file is the INVENTORY
// and the CHOICE, not the write:
//
//   openPackage()        what is in there, file by file, format by format;
//   planPackage()        which source is used, by a priority that is WRITTEN
//                        here (Altium `.PcbLib` first, KiCad `.kicad_mod`
//                        second), and which twin is present for comparison;
//   readFootprintSource()/readSymbolSource()
//                        the chosen files, read into the NATIVE block model
//                        through the existing bridges (io/altium/PcbLibBlock.h,
//                        io/kicad/KicadModBlock.h, io/SymbolBridge.h) — this
//                        file adds no geometry model;
//   compareFootprints()  when BOTH formats are shipped: pad count, pad
//                        designators, positions and sizes, with the worst
//                        disagreement named. A vendor whose two formats disagree
//                        is a fact the user must see before trusting either.
//
// WHY THE PRIORITY IS ALTIUM FIRST. It is the order the card states, and it has
// a reason worth writing down: the `.PcbLib` is the format the vendor generates
// FIRST from its own part data (the KiCad file is a translation of it), so when
// the two disagree the Altium one is the reference and the KiCad one is the
// suspicion. That is a PRIORITY, not a proof: the command reports both.
//
// NOTHING IS INVENTED. A package with no `.PcbLib` and no `.kicad_mod` produces
// no footprint: it is REFUSED BY NAME (the inventory says what it does hold —
// EAGLE, PADS, CADSTAR… — and the command stops there). A package with one
// format produces that one, and the entry is then NAMED INCOMPLETE (no twin, no
// symbol, no 3D model) rather than completed with a guess.
namespace viki {
namespace io {

enum class PackageFormat {
    AltiumFootprintLibrary, // .PcbLib — Altium's own footprint library
    AltiumIntegratedLibrary,// .IntLib — a container holding one (and a .SchLib)
    AltiumSymbolLibrary,    // .SchLib
    AltiumBoard,            // .PcbDoc
    AltiumSheet,            // .SchDoc
    AltiumProject,          // .PrjPcb
    KicadFootprint,         // .kicad_mod
    KicadSymbol,            // .kicad_sym
    KicadFootprintLegacy,   // .mod — KiCad 5, NOT read by this build
    Step,                   // .step / .stp
    Stl,
    Wrl,
    Pdf,
    Eagle,                  // .lbr / .brd / .sch
    Other,
};

// "pcblib" | "intlib" | "schlib" | "pcbdoc" | "schdoc" | "prjpcb" | "kicad_mod"
// | "kicad_sym" | "kicad_mod_legacy" | "step" | "stl" | "wrl" | "pdf" | "eagle" |
// "other"
QString packageFormatToken(PackageFormat f);
// The human label, for the inventory: "Altium footprint library (.PcbLib)".
QString packageFormatLabel(PackageFormat f);

bool packageFormatIsAltiumFootprint(PackageFormat f);
bool packageFormatIsKicadFootprint(PackageFormat f);

struct PackageFile {
    QString path;      // absolute path on disk (the folder itself, or the unpacked copy)
    QString entryName; // the path INSIDE the archive, or relative to the folder
    qint64 size = 0;
    PackageFormat format = PackageFormat::Other;
};

// An opened package. A ZIP is unpacked once into a temporary folder this object
// OWNS and removes on destruction; a folder is used in place (nothing is copied,
// nothing is deleted). Move-only, so the ownership is never duplicated.
struct Package {
    bool ok = false;
    QString error;      // the named refusal when ok is false
    QString source;     // the path as the user stated it
    bool zipped = false;
    qint64 bytes = 0;   // the archive's size (a folder counts its files)
    QString folder;     // where the files ARE
    bool ownsFolder = false;
    std::vector<PackageFile> files;
    QStringList warnings;

    Package() = default;
    ~Package();
    Package(Package&& other) noexcept;
    Package& operator=(Package&& other) noexcept;
    Package(const Package&) = delete;
    Package& operator=(const Package&) = delete;

    bool has(PackageFormat f) const;
    int count(PackageFormat f) const;
    std::vector<PackageFile> filesOf(PackageFormat f) const;
    QStringList entryNamesOf(PackageFormat f) const;

    // The inventory as lines a command prints before importing anything:
    //   "archive: LIB_X.zip — 64 file(s), 2 079 353 byte(s) uncompressed, ZIP"
    //   "  formats: pcblib 1 — Altium footprint library (.PcbLib), schlib 1, ..."
    //   "  Altium footprint library: 'Altium/X.PcbLib' (149 000 byte(s))"
    //   "  step: '3D/X.stp' (797 087 byte(s))"
    //   "  pdf : 'X/How_To_Use_Models.pdf' (447 170 byte(s))"
    // Deterministic: formats in enum order, files in archive order.
    QStringList inventoryLines() const;
};

// Opens a `.zip` (unpacked to a temp folder) or a folder. Sniffs the content
// rather than the name: a file that starts with `PK\x03\x04` is a ZIP whatever
// its extension says, and a folder is a folder.
Package openPackage(const QString& path);

// WHICH SOURCE, by the priority this file states.
struct PackagePlan {
    PackageFormat primaryFootprint = PackageFormat::Other;
    std::vector<PackageFile> primaryFootprints;
    // The OTHER format, when the package ships both: read and compared, never
    // silently preferred.
    PackageFormat twinFootprint = PackageFormat::Other;
    std::vector<PackageFile> twinFootprints;
    PackageFormat symbol = PackageFormat::Other;
    std::vector<PackageFile> symbols;
    std::vector<PackageFile> steps;
    std::vector<PackageFile> pdfs;
    QStringList notes; // what the package does NOT hold, named

    bool hasFootprintSource() const { return primaryFootprint != PackageFormat::Other; }
};
PackagePlan planPackage(const Package& package);

// The priority, as the one sentence the report quotes:
// "Altium .PcbLib/.IntLib first, KiCad .kicad_mod second (the vendor generates
//  the Altium file first; the KiCad one is a translation of it)".
QString packagePriorityText();

// One footprint read out of a package source, as the NATIVE block it will become.
struct NativeFootprint {
    QString name;
    BlockDef block;
    QString sourceFile;
    QString sourceFormat; // packageFormatToken()
    QString statedModel;  // the 3D reference the SOURCE states ("" = none)
    // The same reference with its PLACEMENT, in the shape the block stores
    // (pcb/FootprintLib.h): a model bound by name alone would lose the offset,
    // the rotation and the scale the vendor states — and place the body wrong.
    pcb::FootprintModelRef statedRef;
    // An `.IntLib` can carry the body itself; inflated here, so the caller has
    // the bytes to write beside the `.vkd`. Empty when no body travelled.
    QByteArray embeddedModelBytes;
    int pads = 0;
    QStringList notes;
};

// Reads every footprint a file holds (a `.PcbLib` may hold several). False with
// a named reason when the source cannot be read at all.
bool readFootprintSource(const QString& file, PackageFormat format,
                         std::vector<NativeFootprint>& out, QString* error);

// Reads every symbol a file holds, in the neutral picture the symbol bridge
// consumes (io/SymbolBridge.h).
bool readSymbolSource(const QString& file, PackageFormat format,
                      std::vector<NativeSymbol>& out, QString* error, QStringList* notes);

// ------------------------------------------------------------ the comparison
// What TWO formats of the same component say. Pad count first (the fact a user
// asks), then the designators, then position and size per shared designator.
struct FootprintComparison {
    QString aName, bName;       // the names the two sources state
    QString aFormat, bFormat;   // tokens ("pcblib", "kicad_mod")
    int aPads = 0, bPads = 0;
    int shared = 0;
    QStringList onlyInA;        // designators the first source has alone
    QStringList onlyInB;
    double maxCentreDeltaMm = 0.0;
    double maxSizeDeltaMm = 0.0;
    QString worstPad;           // the designator of the biggest disagreement
    // THE NUMBERS BEHIND THAT DESIGNATOR: each side's axis-aligned pad extents
    // (mm) and the centre offset — so a report can say what actually differs
    // instead of only naming the pad.
    double worstAWidth = 0.0, worstAHeight = 0.0;
    double worstBWidth = 0.0, worstBHeight = 0.0;
    double worstCentreMm = 0.0;
    double toleranceMm = 0.01;  // stated, printed, and it is the command's default

    bool countsAgree() const { return onlyInA.isEmpty() && onlyInB.isEmpty(); }
    bool agree() const
    {
        return countsAgree() && maxCentreDeltaMm <= toleranceMm
            && maxSizeDeltaMm <= toleranceMm;
    }
    // One verdict word: "agree" | "DISAGREE"
    QString verdict() const { return agree() ? QStringLiteral("agree") : QStringLiteral("DISAGREE"); }
};

FootprintComparison compareFootprints(const NativeFootprint& a, const NativeFootprint& b,
                                      double toleranceMm = 0.01);

} // namespace io
} // namespace viki
