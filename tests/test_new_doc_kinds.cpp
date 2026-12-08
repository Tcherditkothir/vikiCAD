// t_839cde4f — a NEW DOCUMENT can be a sheet or a board without any source
// file. The kind lives in Document::docKind() and is read only through
// pcb::sideOf(); the chip, the title, `query ui.mode.doc`, the CLI reply and
// the IPC reply all quote that one reader. The two headless twins and the menu
// call the same core routine (newDocument).

#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>

#include "doc/Document.h"
#include "doc/NewDocument.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"

using namespace viki;

namespace {

struct KindRow {
    const char* key;
    pcb::DocSide side;
    const char* label;
};

} // namespace

TEST_CASE("new typed documents are empty, typed, and survive a .vkd round trip")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const KindRow rows[] = {
        {"schematic", pcb::DocSide::Sheet, "SCHÉMA"},
        {"pcb", pcb::DocSide::Board, "PCB"},
    };
    for (const KindRow& row : rows) {
        DYNAMIC_SECTION("kind " << row.key)
        {
            NewDocumentResult made = newDocument(QString::fromLatin1(row.key));
            REQUIRE(made.document != nullptr);
            CHECK(made.error.isEmpty());
            CHECK(made.document->docKind() == QString::fromLatin1(row.key));
            CHECK(made.document->entityCount() == 0);
            CHECK(made.document->undoDepth() == 0); // no import step to undo
            CHECK(pcb::sideFromDocKey(made.document->docKind()) == row.side);
            CHECK(pcb::sideOf(*made.document) == row.side);
            CHECK(QString::fromLatin1(pcb::modeDocKey(pcb::sideOf(*made.document)))
                  == QString::fromLatin1(row.key));
            CHECK(pcb::modeLabel(pcb::sideOf(*made.document), false)
                  == QString::fromUtf8(row.label));

            // The type is NOT hidden in geometry: a typed empty document has
            // the same entity digest as a bare one, yet a different mode.
            const Document bare;
            CHECK(queryjson::documentDigest(*made.document)
                  == queryjson::documentDigest(bare));

            const QString path = dir.filePath(QString::fromLatin1(row.key) + QStringLiteral(".vkd"));
            QString error;
            REQUIRE(NativeStore::save(*made.document, path, error));
            const auto loaded = NativeStore::load(path, error);
            REQUIRE(loaded != nullptr);
            CHECK(loaded->docKind() == QString::fromLatin1(row.key));
            CHECK(pcb::sideOf(*loaded) == row.side);
            CHECK(pcb::modeLabel(pcb::sideOf(*loaded), false) == QString::fromUtf8(row.label));
        }
    }
}

TEST_CASE("new typed documents refuse a kind they cannot name")
{
    for (const QString kind : {QStringLiteral("drawing"), QStringLiteral("board"),
                               QStringLiteral(""), QStringLiteral("SCHEMATIC")}) {
        const NewDocumentResult made = newDocument(kind);
        CHECK(made.document == nullptr);
        CHECK(made.error.contains(QStringLiteral("schematic or pcb")));
    }
    CHECK(pcb::sideFromDocKey(QStringLiteral("drawing")) == pcb::DocSide::None);
    CHECK(pcb::sideFromDocKey(QStringLiteral("pcb")) == pcb::DocSide::Board);
    CHECK(pcb::sideFromDocKey(QStringLiteral("schematic")) == pcb::DocSide::Sheet);
}

TEST_CASE("Ctrl+N still creates a plain DESSIN document")
{
    const Document doc;
    CHECK(doc.docKind().isEmpty());
    CHECK(pcb::sideOf(doc) == pcb::DocSide::None);
    CHECK(QString::fromLatin1(pcb::modeDocKey(pcb::sideOf(doc))) == QStringLiteral("drawing"));
    CHECK(pcb::modeLabel(pcb::sideOf(doc), false) == QStringLiteral("DESSIN"));
}
