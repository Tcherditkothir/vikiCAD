// t_1e902acf — the recent-files store, proved with a TEMPORARY config
// directory (no ~/.config touched). Every claim below is about the JSON the
// store reads/writes on disk and the order/counters it returns in memory.
//
// Contract under test:
//   * add / increment: touch() counts real opens and stamps lastUsed;
//   * order: entries() is lastUsed DESC (most recent first), strict even when
//     two opens land in the same millisecond;
//   * bounding: the 16th distinct path evicts the least-recently-used one;
//   * persistence: save() then load() in a FRESH store keeps everything;
//   * a missing file is RETAINED and marked exists=false (never removed);
//   * frequent(): count DESC, lastUsed DESC tie-break, limited;
//   * clear(): empty and stays empty on disk;
//   * a corrupt / hand-grown file degrades safely and is re-bounded.

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <set>

#include "io/RecentFiles.h"

using namespace viki;

namespace {

// A real file on disk, so pathExists() answers true. The file's contents do
// not matter: a recent entry names a PATH, not a document we parse here.
QString makeFile(const QTemporaryDir& dir, const QString& name)
{
    const QString path = dir.path() + QStringLiteral("/") + name;
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("x");
    f.close();
    return path;
}

QJsonObject readRaw(const QString& path)
{
    QFile f(path);
    REQUIRE(f.open(QIODevice::ReadOnly));
    return QJsonDocument::fromJson(f.readAll()).object();
}

} // namespace

TEST_CASE("recent: a real open adds an entry, re-opening increments and reorders",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("a.vkd"));
    const QString b = makeFile(dir, QStringLiteral("b.vkd"));
    const QString c = makeFile(dir, QStringLiteral("c.vkd"));
    const QString store = dir.path() + QStringLiteral("/recent.json");

    RecentFiles rf(store);
    REQUIRE(rf.entries().empty());

    rf.touch(a);
    REQUIRE(rf.entries().size() == 1);
    CHECK(rf.entries()[0].path == QFileInfo(a).absoluteFilePath());
    CHECK(rf.entries()[0].count == 1);

    rf.touch(b);
    rf.touch(c);
    REQUIRE(rf.entries().size() == 3);
    // most recent first
    CHECK(rf.entries()[0].path == QFileInfo(c).absoluteFilePath());
    CHECK(rf.entries()[1].path == QFileInfo(b).absoluteFilePath());
    CHECK(rf.entries()[2].path == QFileInfo(a).absoluteFilePath());

    // Re-open 'a': it jumps to the FRONT, count goes to 2.
    rf.touch(a);
    REQUIRE(rf.entries().size() == 3);
    CHECK(rf.entries()[0].path == QFileInfo(a).absoluteFilePath());
    CHECK(rf.entries()[0].count == 2);
    CHECK(rf.entries()[1].path == QFileInfo(c).absoluteFilePath());
    CHECK(rf.entries()[2].path == QFileInfo(b).absoluteFilePath());

    // Strict monotonic stamp: a burst of opens in one ms must stay ordered.
    const qint64 t0 = rf.entries()[0].lastUsedMs;
    const qint64 t1 = rf.entries()[1].lastUsedMs;
    CHECK(t0 > t1);
}

TEST_CASE("recent: a file selected but refused never enters the list",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("a.vkd"));
    RecentFiles rf(dir.path() + QStringLiteral("/recent.json"));

    // The GUI only calls touch() on a SUCCESSFUL open; a refused selection
    // calls nothing. Asserting the empty path is ignored documents that the
    // store itself cannot fabricate an entry from a cancelled picker.
    rf.touch(QString());
    CHECK(rf.entries().empty());
    rf.touch(a);
    CHECK(rf.entries().size() == 1);
}

TEST_CASE("recent: the list is bounded at 15 and evicts the least recently used",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString store = dir.path() + QStringLiteral("/recent.json");
    RecentFiles rf(store);

    std::vector<QString> paths;
    for (int i = 0; i < 16; ++i)
        paths.push_back(makeFile(dir, QStringLiteral("f%1.vkd").arg(i)));
    for (const QString& p : paths)
        rf.touch(p);

    REQUIRE(rf.entries().size() == RecentFiles::kMaxEntries);
    // The first opened (f0) was the LEAST recently used -> evicted.
    for (const RecentEntry& e : rf.entries())
        CHECK(e.path != QFileInfo(paths[0]).absoluteFilePath());
    CHECK(rf.entries().front().path == QFileInfo(paths[15]).absoluteFilePath());

    // Re-touch the oldest survivor; it stays in the list, count increments.
    const QString oldest = rf.entries().back().path;
    rf.touch(oldest);
    CHECK(rf.entries().size() == RecentFiles::kMaxEntries);
    CHECK(rf.entries().front().path == oldest);
}

TEST_CASE("recent: save/load survives a restart with counters and order intact",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("a.vkd"));
    const QString b = makeFile(dir, QStringLiteral("b.vkd"));
    const QString store = dir.path() + QStringLiteral("/recent.json");

    {
        RecentFiles rf(store);
        rf.touch(a);
        rf.touch(b);
        rf.touch(a); // a: count 2, most recent
        QString error;
        REQUIRE(rf.save(&error));
        CHECK(error.isEmpty());
    }

    // A FRESH store: the "restart". It must read the file, not memory.
    RecentFiles fresh(store);
    QString error;
    REQUIRE(fresh.load(&error));
    CHECK(error.isEmpty());
    REQUIRE(fresh.entries().size() == 2);
    CHECK(fresh.entries()[0].path == QFileInfo(a).absoluteFilePath());
    CHECK(fresh.entries()[0].count == 2);
    CHECK(fresh.entries()[0].lastUsedMs > 0);
    CHECK(fresh.entries()[1].path == QFileInfo(b).absoluteFilePath());
    CHECK(fresh.entries()[1].count == 1);

    // The on-disk shape is the human-readable one Lex can edit/delete.
    const QJsonObject raw = readRaw(store);
    CHECK(raw.value(QStringLiteral("version")).toInt() == 1);
    CHECK(raw.value(QStringLiteral("entries")).toArray().size() == 2);
    const QJsonObject first = raw.value(QStringLiteral("entries")).toArray()[0].toObject();
    CHECK(first.value(QStringLiteral("path")).toString()
          == QFileInfo(a).absoluteFilePath());
    CHECK(first.value(QStringLiteral("count")).toInt() == 2);
    CHECK(first.value(QStringLiteral("lastUsed")).toString().isEmpty() == false);
    CHECK(first.value(QStringLiteral("exists")).toBool() == true);
}

TEST_CASE("recent: a vanished file is retained and marked, never silently removed",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("gone.vkd"));
    const QString b = makeFile(dir, QStringLiteral("kept.vkd"));
    const QString store = dir.path() + QStringLiteral("/recent.json");

    RecentFiles rf(store);
    rf.touch(a);
    rf.touch(b);
    REQUIRE(QFile::remove(a)); // the file disappears from disk
    CHECK(RecentFiles::pathExists(a) == false);

    REQUIRE(rf.entries().size() == 2);
    // Still THERE, in its order position.
    CHECK(rf.entries()[1].path == QFileInfo(a).absoluteFilePath());
    // The computed flag says "(introuvable)" without touching the store.
    const QJsonArray arr = rf.toJson().value(QStringLiteral("entries")).toArray();
    bool found = false;
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("path")).toString()
            == QFileInfo(a).absoluteFilePath()) {
            CHECK(o.value(QStringLiteral("exists")).toBool() == false);
            found = true;
        }
    }
    CHECK(found);

    // Persistence of the marker is a READ-TIME computation: after a save +
    // fresh load the dead entry is still present, and still exists=false.
    QString error;
    REQUIRE(rf.save(&error));
    RecentFiles fresh(store);
    REQUIRE(fresh.load(&error));
    REQUIRE(fresh.entries().size() == 2);
    CHECK(fresh.toJson().value(QStringLiteral("entries"))
              .toArray()[1].toObject().value(QStringLiteral("exists")).toBool()
          == false);
}

TEST_CASE("recent: frequent() sorts by count DESC then lastUsed DESC",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("a.vkd"));
    const QString b = makeFile(dir, QStringLiteral("b.vkd"));
    const QString c = makeFile(dir, QStringLiteral("c.vkd"));
    const QString d = makeFile(dir, QStringLiteral("d.vkd"));
    RecentFiles rf(dir.path() + QStringLiteral("/recent.json"));

    rf.touch(a);
    rf.touch(b);
    rf.touch(c);
    rf.touch(d);
    rf.touch(b); // b: 2
    rf.touch(b); // b: 3
    rf.touch(d); // d: 2

    const auto all = rf.frequent();
    CHECK(all[0].path == QFileInfo(b).absoluteFilePath());
    CHECK(all[0].count == 3);
    // d (2, touched last among the count-2) before a/c (1 each). Among the
    // count-1 entries, c was touched after a -> c first.
    CHECK(all[1].path == QFileInfo(d).absoluteFilePath());
    CHECK(all[2].path == QFileInfo(c).absoluteFilePath());
    CHECK(all[3].path == QFileInfo(a).absoluteFilePath());

    const auto top3 = rf.frequent(3);
    REQUIRE(top3.size() == 3);
    CHECK(top3[0].count == 3);
    CHECK(top3[1].count == 2);
}

TEST_CASE("recent: clear() empties the store, and it stays empty on disk",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString a = makeFile(dir, QStringLiteral("a.vkd"));
    const QString store = dir.path() + QStringLiteral("/recent.json");
    RecentFiles rf(store);
    rf.touch(a);
    REQUIRE(rf.save());
    CHECK(readRaw(store).value(QStringLiteral("entries")).toArray().size() == 1);

    rf.clear();
    CHECK(rf.entries().empty());
    REQUIRE(rf.save());
    CHECK(readRaw(store).value(QStringLiteral("entries")).toArray().size() == 0);

    RecentFiles fresh(store);
    REQUIRE(fresh.load());
    CHECK(fresh.entries().empty());
}

TEST_CASE("recent: a corrupt file is refused by name, not read as fake entries",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString store = dir.path() + QStringLiteral("/recent.json");
    {
        QFile f(store);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("this is not json");
        f.close();
    }
    RecentFiles rf(store);
    QString error;
    CHECK(rf.load(&error) == false);
    CHECK(error.isEmpty() == false);
    CHECK(rf.entries().empty());
}

TEST_CASE("recent: a hand-grown file is re-bounded to 15 on load",
          "[recent]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString store = dir.path() + QStringLiteral("/recent.json");
    QJsonArray arr;
    for (int i = 0; i < 20; ++i) {
        const QString p = makeFile(dir, QStringLiteral("f%1.vkd").arg(i));
        QJsonObject o;
        o.insert(QStringLiteral("path"), p);
        o.insert(QStringLiteral("count"), i + 1);
        o.insert(QStringLiteral("lastUsed"),
                 QStringLiteral("2026-12-06T12:00:%1Z").arg(i, 2, 10, QChar('0')));
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("entries"), arr);
    {
        QFile f(store);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(root).toJson());
        f.close();
    }
    RecentFiles rf(store);
    REQUIRE(rf.load());
    CHECK(rf.entries().size() == RecentFiles::kMaxEntries);
    // Sorted by lastUsed DESC: the LAST five seconds (highest stamps) survive.
    CHECK(rf.entries().front().lastUsedMs >= rf.entries().back().lastUsedMs);
}

TEST_CASE("recent: defaultPath honours $VIKICAD_RECENT and is under VikiCAD/",
          "[recent]")
{
    qputenv("VIKICAD_RECENT", "/tmp/some-custom-recent.json");
    CHECK(RecentFiles::defaultPath() == QStringLiteral("/tmp/some-custom-recent.json"));
    qunsetenv("VIKICAD_RECENT");
    const QString def = RecentFiles::defaultPath();
    CHECK(def.endsWith(QStringLiteral("/VikiCAD/recent.json")));
    CHECK(def.contains(QStringLiteral("VikiCAD")));
}
