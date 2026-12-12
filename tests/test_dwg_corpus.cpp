#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "doc/Document.h"
#include "io/DwgNativeReader.h"
#include "io/DwgRoute.h"
#include "io/DxfImporter.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"

using namespace viki;
using Catch::Approx;

// ---------------------------------------------------------------------------
// DWG-C5 — the non-regression bench.
//
// docs/DWG_NATIF.md §6 and tests/dwg/README.md tell the story; the short
// version is that every number this file asserts is FROZEN in
// tests/dwg/corpus.json, measured once through the product (`import --save-as`
// then `query --describe`), and that any change to a counter is meant to show
// up here as a failing assertion rather than as a surprise in production.
//
// Two populations:
//
//  * versioned fixtures (tests/golden/dwg/) — one DWG per generation the
//    product reads (R2000, R2004, R2007, R2010, R2013, R2018), all written by
//    GNU LibreDWG 0.15's dxf2dwg from the SAME hand-written DXF
//    (native-eed.dxf), so the four generations the native reader decodes must
//    render one and the same document (same content digest);
//  * the reference corpus in Lex's vault (/mnt/ssd120), referenced by relative
//    path + size + sha256 and NEVER copied into the public tree. The case is
//    SKIPped when the folder is absent (another machine) and SKIPped with both
//    digests when a file changed — a different input cannot be judged against
//    frozen counters.
//
// The bench is bounded: the fast cases import, save and reload a corpus of
// ~120 Ko of fixtures plus four real plans of 1,4/8,5/10/35 Mo in about ten
// seconds. The four large plans (75/496/545/594 Mo) are the hidden `[.big]`
// case, run on demand:
//     ./build/debug/tests/vikicad-tests "[.big]"
// ---------------------------------------------------------------------------
namespace {

QJsonObject manifest()
{
    static const QJsonObject loaded = [] {
        QFile f(QStringLiteral(VIKICAD_DWG_CORPUS_DIR "/corpus.json"));
        if (!f.open(QIODevice::ReadOnly))
            return QJsonObject{};
        return QJsonDocument::fromJson(f.readAll()).object();
    }();
    return loaded;
}

QJsonArray rows(const char* key)
{
    return manifest().value(QLatin1String(key)).toArray();
}

QString goldenPath(const QString& name)
{
    return QStringLiteral(VIKICAD_GOLDEN_DIR "/dwg/") + name;
}

// The vault is Lex's working corpus, outside the tree. The manifest stores
// paths RELATIVE to its root so no machine-specific path is frozen in the JSON;
// VIKICAD_DWG_VAULT points the bench at another copy of the same corpus.
QString vaultRoot()
{
    const QString override =
        QString::fromLocal8Bit(qgetenv("VIKICAD_DWG_VAULT"));
    if (!override.isEmpty())
        return override;
    return manifest().value(QStringLiteral("vaultRoot")).toString();
}

QString sha256File(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&f);
    return QString::fromLatin1(hash.result().toHex());
}

QStringList sortedStrings(const QJsonArray& array)
{
    QStringList out;
    for (const QJsonValue& v : array)
        out.append(v.toString());
    out.sort();
    return out;
}

QStringList sortedLayerNames(const Document& doc)
{
    QStringList out;
    for (const Layer& l : doc.layers())
        out.append(l.name);
    out.sort();
    return out;
}

// The unknownObjects list as a stable "TYPE:count" set, so the assertion reads
// the same whatever order the reader met the objects in.
QStringList unknownTypes(const QJsonArray& array)
{
    QStringList out;
    for (const QJsonValue& v : array) {
        const QJsonObject o = v.toObject();
        out.append(o.value(QStringLiteral("type")).toString() + QLatin1Char(':') +
                   QString::number(o.value(QStringLiteral("count")).toInt()));
    }
    out.sort();
    return out;
}

QStringList frozenUnknowns(const QJsonObject& row)
{
    return unknownTypes(row.value(QStringLiteral("unknownObjects")).toArray());
}

QStringList skippedTypesOf(const DxfImportResult& imp)
{
    QStringList got = imp.skippedTypes;
    got.sort();
    return got;
}

QStringList describedLayerNames(const QJsonObject& described)
{
    QStringList names;
    for (const QJsonValue& l : described.value(QStringLiteral("layers")).toArray())
        names.append(l.toObject().value(QStringLiteral("name")).toString());
    names.sort();
    return names;
}

void requireBounds(const BBox2d& box, const QJsonArray& expected, double margin)
{
    REQUIRE(expected.size() == 4);
    REQUIRE(box.min.x == Approx(expected.at(0).toDouble()).margin(margin));
    REQUIRE(box.min.y == Approx(expected.at(1).toDouble()).margin(margin));
    REQUIRE(box.max.x == Approx(expected.at(2).toDouble()).margin(margin));
    REQUIRE(box.max.y == Approx(expected.at(3).toDouble()).margin(margin));
}

// One corpus row, end to end: identity (size + sha256), the route the product
// decides, the import counters, then — when `save` is asked — the same facts
// read back from the .vkd the import wrote, which is the container a user
// actually keeps.
void verifyRow(const QJsonObject& row, const QString& path, bool save)
{
    const QString name = row.value(QStringLiteral("name")).toString();
    INFO(name.toStdString());
    REQUIRE(QFile::exists(path));

    // 1. The corpus is VERSIONED: the file is the one the numbers were
    //    measured on, or it is not the corpus.
    REQUIRE(QFileInfo(path).size() == qint64(row.value(QStringLiteral("bytes")).toInteger()));
    REQUIRE(sha256File(path) == row.value(QStringLiteral("sha256")).toString());

    const QString signature = row.value(QStringLiteral("version")).toString();
    const QString label = row.value(QStringLiteral("label")).toString();
    const QString reader = row.value(QStringLiteral("reader")).toString();
    REQUIRE(dwgNativeVersion(path) == signature);

    // 2. The ONE routing table decides, and the row cannot disagree with it.
    const DwgRoute route = dwgRoute(path);
    REQUIRE(dwgReaderName(route.reader) ==
            row.value(QStringLiteral("route")).toString());
    REQUIRE(route.label() == label);

    // 3. What the import places, names and counts.
    const DxfImportResult imp = importDwg(path);
    INFO(imp.error.toStdString());
    INFO(imp.detail.toStdString());
    REQUIRE(imp.ok);
    REQUIRE(imp.error.isEmpty());
    REQUIRE(imp.dwgVersion == label);
    REQUIRE(imp.reader == reader);
    REQUIRE(imp.imported == row.value(QStringLiteral("entities")).toInt());
    REQUIRE(imp.skipped == row.value(QStringLiteral("named")).toInt());
    REQUIRE(imp.imported + imp.skipped > 0);
    REQUIRE(sortedStrings(row.value(QStringLiteral("namedTypes")).toArray()) ==
            skippedTypesOf(imp));
    // Per-type counts are published by the in-tree reader only; the converter
    // chain has never counted by type, and the row says so (`types: null`).
    const QJsonValue types = row.value(QStringLiteral("types"));
    if (types.isObject()) {
        QHash<QString, int> expected;
        const QJsonObject o = types.toObject();
        for (auto it = o.constBegin(); it != o.constEnd(); ++it)
            expected.insert(it.key(), it.value().toInt());
        REQUIRE(imp.typeCounts == expected);
    } else {
        REQUIRE(imp.typeCounts.isEmpty());
    }

    REQUIRE(imp.document != nullptr);
    REQUIRE(qint64(imp.document->entityCount()) == qint64(imp.imported));
    REQUIRE(qint64(imp.document->layers().size()) ==
            row.value(QStringLiteral("layers")).toInteger());
    REQUIRE(sortedLayerNames(*imp.document) ==
            sortedStrings(row.value(QStringLiteral("layerNames")).toArray()));

    // 4. The import's provenance: the container named, and the format. The
    //    converter chain still publishes none (docs/DWG_NATIF.md §6).
    if (row.contains(QStringLiteral("container"))) {
        REQUIRE(imp.importReport.value(QStringLiteral("container")).toString() ==
                row.value(QStringLiteral("container")).toString());
        REQUIRE(imp.importReport.value(QStringLiteral("format")).toString() == signature);
    }
    // Block policy is part of the frozen contract of a row that carries it:
    // the drawing's INSERT-referenced definitions and their entities must stay
    // materialised, and the ceiling must stay the arbitrated one.
    for (const char* key : {"blockReferencedDefinitions",
                            "blockEntitiesToInstantiate",
                            "blockEntitiesInstantiated", "blockOwnedEntities",
                            "blockInstantiationCeiling"}) {
        const QString k = QLatin1String(key);
        if (row.contains(k))
            REQUIRE(imp.importReport.value(k).toInteger() ==
                    row.value(k).toInteger());
    }

    if (!save)
        return;

    // 5. import --save-as then query --describe: the .vkd alone must answer
    //    what the source DWG said, provenance included.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString vkd = dir.filePath(QStringLiteral("corpus.vkd"));
    QString error;
    REQUIRE(NativeStore::save(*imp.document, vkd, error));
    INFO(error.toStdString());
    const auto loaded = NativeStore::load(vkd, error);
    INFO(error.toStdString());
    REQUIRE(loaded != nullptr);

    const QJsonObject described = queryjson::describeJson(*loaded);
    REQUIRE(described.value(QStringLiteral("entityCount")).toInteger() ==
            row.value(QStringLiteral("entities")).toInteger());
    REQUIRE(described.value(QStringLiteral("layerCount")).toInteger() ==
            row.value(QStringLiteral("layers")).toInteger());
    REQUIRE(describedLayerNames(described) ==
            sortedStrings(row.value(QStringLiteral("layerNames")).toArray()));

    REQUIRE(frozenUnknowns(row) ==
            unknownTypes(described.value(QStringLiteral("unknownObjects")).toArray()));

    if (row.contains(QStringLiteral("container"))) {
        const QJsonObject import =
            described.value(QStringLiteral("import")).toObject();
        REQUIRE(import.value(QStringLiteral("container")).toString() ==
                row.value(QStringLiteral("container")).toString());
        REQUIRE(import.value(QStringLiteral("format")).toString() == signature);
    } else {
        // Nothing pretends otherwise: a chain import carries no report.
        REQUIRE_FALSE(described.contains(QStringLiteral("import")));
    }

    // 6. Bounds, in millimetres, as the product measures them.
    requireBounds(loaded->extents(), row.value(QStringLiteral("bounds")).toArray(),
                  row.value(QStringLiteral("boundsMargin")).toDouble(1e-6));

    // 7. The document's identity: two imports of the same drawing are the same
    //    state, whichever container carried them.
    const QString digest = row.value(QStringLiteral("contentDigest")).toString();
    if (!digest.isEmpty())
        REQUIRE(queryjson::contentDigest(*loaded) == digest);
}

} // namespace

TEST_CASE("every DWG generation the product reads opens, saves and describes as frozen",
          "[dwg][corpus]")
{
    const QJsonArray fixtures = rows("fixtures");
    REQUIRE_FALSE(fixtures.isEmpty());
    for (const QJsonValue& v : fixtures) {
        const QJsonObject row = v.toObject();
        verifyRow(row, goldenPath(row.value(QStringLiteral("name")).toString()),
                  /*save=*/true);
    }
}

TEST_CASE("the same drawing in four containers is one document", "[dwg][corpus]")
{
    // The versioned fixtures are one hand-written DXF written as six DWG
    // generations. The generations the in-tree reader decodes must produce ONE
    // document — the same entities, layers and geometry — so a container
    // regression cannot hide behind a per-generation expectation.
    QStringList digests;
    QStringList versions;
    for (const QJsonValue& v : rows("fixtures")) {
        const QJsonObject row = v.toObject();
        if (!row.value(QStringLiteral("parity")).toBool())
            continue;
        const DxfImportResult r =
            importDwg(goldenPath(row.value(QStringLiteral("name")).toString()));
        REQUIRE(r.ok);
        REQUIRE(r.document != nullptr);
        REQUIRE(r.skipped == 0);
        versions.append(row.value(QStringLiteral("version")).toString());
        digests.append(queryjson::contentDigest(*r.document));
        // And the digest is the frozen one, not merely equal to its neighbours.
        REQUIRE(digests.last() ==
                row.value(QStringLiteral("contentDigest")).toString());
    }
    REQUIRE(versions.size() >= 4);
    for (const QString& d : digests)
        REQUIRE(d == digests.first());
}

TEST_CASE("R2004 is refused by name and handed to the chain, never read on a guess",
          "[dwg][corpus][refusal]")
{
    // AC1018 shares the sectioned container with R2010+ but not the object
    // header: the in-tree reader must refuse it with its generation named
    // (docs/DWG_NATIF.md §5), and the route must hand it to the historic chain
    // instead of decoding it half-way.
    const QJsonArray refusals = rows("refusals");
    REQUIRE_FALSE(refusals.isEmpty());
    for (const QJsonValue& v : refusals) {
        const QJsonObject row = v.toObject();
        const QString path = goldenPath(row.value(QStringLiteral("name")).toString());
        INFO(path.toStdString());
        REQUIRE(QFile::exists(path));

        const DwgNativeResult native = importDwgNative(path);
        REQUIRE_FALSE(native.ok);
        REQUIRE(native.unsupported);
        REQUIRE(native.document == nullptr);
        REQUIRE(native.error.contains(row.value(QStringLiteral("nativeError")).toString()));

        const DwgRoute route = dwgRoute(path);
        REQUIRE(route.isConverter());
        REQUIRE(route.label() == row.value(QStringLiteral("label")).toString());
        REQUIRE(route.reason.contains(
            row.value(QStringLiteral("routeReason")).toString()));
        // The chain then reads it — asserted with its counters in the corpus
        // row above, so this case only owns the REFUSAL.
    }
}

TEST_CASE("the vault reference corpus keeps its frozen counters", "[dwg][corpus][ref]")
{
    // The real plans the DWG work exists for: two that used to be lost or
    // truncated in silence, one dense plan, one 34 Mo AC1032. They are NOT
    // copied into the repository (the vault is 97 % full and private); the
    // manifest pins them by path, size and sha256.
    const QJsonArray vault = rows("vault");
    REQUIRE_FALSE(vault.isEmpty());
    const QString root = vaultRoot();
    int judged = 0;
    for (const QJsonValue& v : vault) {
        const QJsonObject row = v.toObject();
        const QString rel = row.value(QStringLiteral("path")).toString();
        const QString path = QDir(root).filePath(rel);
        INFO(path.toStdString());
        if (!QFile::exists(path)) {
            // Another machine: the vault is not there, nothing to judge. The
            // case is SKIPped only if NO reference is available — one missing
            // plan must not hide the three others.
            WARN("vault corpus absent on this machine: " + path.toStdString());
            continue;
        }
        // A CHANGED file is not "absent": it is a different input whose frozen
        // counters no longer describe it. That is a failure with the two
        // digests in the message, because a reference that moved under the
        // bench must be re-frozen deliberately (tests/dwg/README.md), not
        // silently ignored.
        INFO("vault file changed since its figures were frozen: expected sha256 " +
             row.value(QStringLiteral("sha256")).toString().toStdString() + " (" +
             std::to_string(qint64(row.value(QStringLiteral("bytes")).toInteger())) +
             " bytes), found " + sha256File(path).toStdString() + " (" +
             std::to_string(QFileInfo(path).size()) +
             " bytes). Re-measure and re-freeze tests/dwg/corpus.json, or point "
             "VIKICAD_DWG_VAULT at the frozen copy.");
        REQUIRE(QFileInfo(path).size() ==
                qint64(row.value(QStringLiteral("bytes")).toInteger()));
        REQUIRE(sha256File(path) == row.value(QStringLiteral("sha256")).toString());
        verifyRow(row, path, /*save=*/true);
        ++judged;
    }
    if (judged == 0)
        SKIP("no vault reference file is present on this machine");
}

TEST_CASE("the large vault plans keep their frozen counters", "[dwg][corpus][.big]")
{
    // Opt-in (`VIKICAD_DWG_BIG=1`, plus the hidden `[.big]` tag): 75, 496, 545
    // and 594 Mo, ~90 s and ~2,5 Go of RSS in total. They are the files whose
    // failure started this work, and they are measured import-only (a
    // 1,6 M-entity .vkd is not a test artifact). The environment gate — not
    // the tag alone — is what keeps `--tags "[corpus]"` from pulling 90 s into
    // a filtered run: Catch2 includes hidden cases when a tag selects them.
    if (!qEnvironmentVariableIsSet("VIKICAD_DWG_BIG"))
        SKIP("set VIKICAD_DWG_BIG=1 to measure the four large vault plans "
             "(~90 s, ~2,5 Go RSS)");
    const QJsonArray big = rows("big");
    REQUIRE_FALSE(big.isEmpty());
    const QString root = vaultRoot();
    for (const QJsonValue& v : big) {
        const QJsonObject row = v.toObject();
        const QString path = QDir(root).filePath(row.value(QStringLiteral("path")).toString());
        INFO(path.toStdString());
        if (!QFile::exists(path))
            SKIP("vault corpus absent on this machine: " + path.toStdString());
        if (QFileInfo(path).size() != qint64(row.value(QStringLiteral("bytes")).toInteger()) ||
            sha256File(path) != row.value(QStringLiteral("sha256")).toString())
            SKIP("vault file changed since the figures were frozen: " +
                 sha256File(path).left(12).toStdString());
        const DxfImportResult r = importDwg(path);
        INFO(r.error.toStdString());
        REQUIRE(r.ok);
        REQUIRE(r.reader == QStringLiteral("native"));
        REQUIRE(r.dwgVersion == row.value(QStringLiteral("label")).toString());
        REQUIRE(r.imported == row.value(QStringLiteral("entities")).toInt());
        REQUIRE(r.skipped == row.value(QStringLiteral("named")).toInt());
    }
}
