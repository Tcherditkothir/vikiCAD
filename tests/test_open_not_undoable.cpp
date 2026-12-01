// OPENING A FILE IS NOT AN EDIT (card t_f8ea33cf).
//
// Found by measuring the undo contract on the real board (parent card
// t_87f15fd5): after File>Open, the practitioner's first Ctrl+Z did not undo
// their own gesture — it undid the IMPORT and left a blank document. Measured
// before the fix, with the CLI `open` verb, one run per format:
//
//   vkd        entityCount=1    UNDO: nothing to undo
//   dxf        entityCount=2    UNDO: nothing to undo
//   step       entityCount=1    UNDO: nothing to undo
//   stl        entityCount=1    UNDO: nothing to undo
//   pcbdoc     entityCount=0    UNDO: undid Import PcbDoc
//   schdoc     entityCount=0    UNDO: undid Import SchDoc
//   gerberkit  entityCount=0    UNDO: undid GERBERKIT
//
// Three loaders (`PcbDocIo`, `SchDocIo`, `GerberKit`) build their document
// inside a transaction, so the import itself sat at the top of the journal.
// The other four build directly and were already right — which is exactly why
// the rule is NOT "each loader empties its own journal" (it would be written in
// three places, forgotten in the fourth) but a property of ADOPTION:
//
//   a document handed back by openFileAny() — the dispatch shared by the CLI
//   `open` verb, File>Open, the companion pane and a child sheet — has an
//   EMPTY journal and is "as loaded" (stateId 0).
//
// File>Import is a different verb on an already-open document, and its single
// undoable step stays: tests/test_gerberkit.cpp and tests/test_excellon.cpp
// pin `doc.undo() == "GERBERKIT" / "EXCELLONIMPORT"` after calling the importer
// directly, and those assertions are NOT weakened here.
//
// The reference kits live outside the repository: every case that needs one
// SKIPs when the file is absent, and no case goes red for a missing kit.

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <QCryptographicHash>

#include <algorithm>
#include <memory>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/SelectionSet.h"
#include "io/FileOpen.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "pcb/RuleEdit.h"
#include "pcb/RuleSets.h"
#include "solid/SolidOps.h"

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";
const char* kSchRef = "/home/lex/computer/sch-ref";
const char* kKitRef = "/home/lex/computer/pcb-ref";

// The identity tests/test_undo_count.cpp and tests/test_undo_gesture.cpp use:
// entities in draw order PLUS the two document objects a Change::Design can
// carry. `documentDigest` alone ignores the design model (its contract), which
// would make a rule edit — the cheap "real edit" a board accepts — invisible.
QString stateDigest(const Document& doc)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(queryjson::documentDigest(doc).toLatin1());
    hash.addData(pcb::designHash(doc.pcbDesign()).toLatin1());
    hash.addData(QJsonDocument(doc.pcbComponents()).toJson(QJsonDocument::Compact));
    return QString::fromLatin1(hash.result().toHex());
}

// A document just read from disk, the ONE command processor a session would
// build on it, and the selection it needs. The document is owned here: an
// OpenFileResult carries it by unique_ptr and it must outlive every pointer
// taken from it (the PCB-RT1 SIGSEGV).
struct OpenRig {
    std::unique_ptr<Document> doc;
    SelectionSet selection;
    std::unique_ptr<CommandContext> ctx;
    std::unique_ptr<CommandProcessor> proc;

    bool open(const QString& path)
    {
        OpenFileResult r = openFileAny(path);
        INFO("open " << path.toStdString() << " -> " << r.error.toStdString());
        if (!r.ok || !r.document)
            return false;
        doc = std::move(r.document);
        ctx = std::make_unique<CommandContext>(*doc, selection);
        proc = std::make_unique<CommandProcessor>(*ctx);
        registerBuiltinCommands(*proc);
        return true;
    }
    bool run(const QString& line) { return proc->submit(line, true).ok; }
};

QString refPath(const char* dir, const char* name)
{
    return QString::fromLatin1(dir) + QLatin1Char('/') + QLatin1String(name);
}

// A saved .vkd holding one 10 mm box — a native document with geometry, built
// OUTSIDE the open path so the file itself is the only thing under test.
QString writeBoxVkd(const QTemporaryDir& dir)
{
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor proc{ctx};
    registerBuiltinCommands(proc);
    REQUIRE(proc.submit(QStringLiteral("RECT 0,0 10,10"), true).ok);
    EntityId rectId = kInvalidEntityId;
    for (const EntityId id : doc.drawOrder())
        rectId = std::max(rectId, id);
    REQUIRE(proc.submit(QStringLiteral("EXTRUDE 10 %1").arg(rectId), true).ok);
    const QString path = dir.filePath(QStringLiteral("box.vkd"));
    QString error;
    REQUIRE(NativeStore::save(doc, path, error));
    return path;
}

// The three questions the card asks of EVERY adopted document, plus the two
// that make the answer mean something: an UNDO right after the open changes
// nothing, and the first UNDO after a REAL edit takes back that edit and only
// that edit.
void checkOpenedThenEditable(OpenRig& rig, const QString& editCommand, const char* editName)
{
    Document& doc = *rig.doc;

    // 1. The file read left no journal step and is the "as loaded" state.
    CHECK(doc.undoDepth() == 0);
    CHECK(doc.redoDepth() == 0);
    CHECK(doc.stateId() == 0);
    CHECK_FALSE(doc.canUndo());

    const size_t entitiesOpened = doc.entityCount();
    const QString digestOpened = stateDigest(doc);
    REQUIRE(entitiesOpened > 0);

    // 2. A Ctrl+Z taken the instant the file is open does nothing at all —
    //    not "undoes the import and leaves an empty document".
    CHECK(doc.undo().isEmpty()); // the Document contract: no step, no name
    CHECK(rig.run(QStringLiteral("UNDO"))); // and the command says so calmly
    CHECK(doc.entityCount() == entitiesOpened);
    CHECK(stateDigest(doc) == digestOpened);

    // 3. One real edit is ONE step, and the first Ctrl+Z takes THAT back —
    //    the document lands on the digest it had when the file finished opening.
    REQUIRE(rig.run(editCommand));
    CHECK(doc.undoDepth() == 1);
    CHECK(doc.stateId() != 0);
    CHECK(stateDigest(doc) != digestOpened);

    CHECK(rig.run(QStringLiteral("UNDO")));
    CHECK(doc.undoDepth() == 0);
    CHECK(doc.stateId() == 0);
    CHECK(stateDigest(doc) == digestOpened);
    INFO("first undo after the open was: " << editName);
}

} // namespace

TEST_CASE("open: a .vkd opens with nothing to undo, and the first Ctrl+Z takes back the edit",
          "[open][undo]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString vkd = writeBoxVkd(dir);

    OpenRig rig;
    REQUIRE(rig.open(vkd));
    checkOpenedThenEditable(rig, QStringLiteral("LINE 0,0 100,0 100,50"), "LINE (a real drawing edit)");
}

TEST_CASE("open: a .PcbDoc board opens with nothing to undo — the import is not a step",
          "[open][undo][pcb]")
{
    const QString board = refPath(kPcbRef, "S5M0PCBA1.PcbDoc");
    if (!QFileInfo::exists(board))
        SKIP("real Altium board not present on this machine (pcbdoc-ref)");

    OpenRig rig;
    REQUIRE(rig.open(board));
    // The board itself is proof the open worked: a blanked board would fail
    // these before the journal is even consulted.
    CHECK(rig.doc->entityCount() > 500);
    // The cheap real edit a board accepts: delete the copper of one net
    // (measured on S5M0PCBA1: 2 objects, one journal step). A rule edit would do
    // too, but this board's only set is the importer's own "altium-import", so
    // `PCBRULE SET "board-test"` is refused — an edit that must be refused is a
    // bad witness for "the journal took one step".
    checkOpenedThenEditable(rig, QStringLiteral("PCBTRACKDEL NET NetD10_1"),
                            "PCBTRACKDEL NET NetD10_1 (2 copper objects)");
}

TEST_CASE("open: a .SchDoc sheet opens with nothing to undo — the import is not a step",
          "[open][undo][sch]")
{
    const QString sheet = refPath(kSchRef, "S5M0PCBA1.SchDoc");
    if (!QFileInfo::exists(sheet))
        SKIP("real Altium schematic not present on this machine (sch-ref)");

    OpenRig rig;
    REQUIRE(rig.open(sheet));
    CHECK(rig.doc->entityCount() > 500);
    checkOpenedThenEditable(rig, QStringLiteral("LINE 0,0 20,0"), "LINE (a real drawing edit)");
}

TEST_CASE("open: a Gerber kit opens with nothing to undo — the kit import is not a step",
          "[open][undo][cam]")
{
    const QString kit = refPath(kKitRef, "S5M0PCBA");
    if (!QFileInfo(kit).isDir())
        SKIP("real Gerber kits not present on this machine (pcb-ref)");

    OpenRig rig;
    REQUIRE(rig.open(kit));
    CHECK(rig.doc->entityCount() > 0);
    checkOpenedThenEditable(rig, QStringLiteral("LINE 0,0 20,0"), "LINE (a real drawing edit)");
}
