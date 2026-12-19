// OUVRIR-FICHIER (t_a27ebb22) — file-dialog start folder, remembered folders
// and sidebar places, proved with temporary directories (no ~/.config touched).
//
// Contract under test:
//   * resolveDialogStartDir(): doc folder > most recent EXISTING recent.json
//     entry > remembered folder for this kind > home, never the process cwd;
//   * vanished recent entries are skipped, a directory entry is its own folder;
//   * the remembered folder persists per dialog kind and the MRU list is
//     bounded/deduplicated; $VIKICAD_DIALOG_DIRS overrides the store path;
//   * buildDialogPlaces(): 4 mounted-volume rows with their readable labels,
//     home, doc folder and last visited folders (deduplicated, stable order);
//   * dialogStateJson() publishes {startDir, lastDir, places, recentDirs}.

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStorageInfo>
#include <QTemporaryDir>

#include <set>

#include "io/DialogDirs.h"
#include "io/RecentFiles.h"

using namespace viki;

namespace {

QString makeDir(const QTemporaryDir& root, const QString& rel)
{
    const QString path = root.path() + QLatin1Char('/') + rel;
    REQUIRE(QDir().mkpath(path));
    return path;
}

QString makeFile(const QString& dir, const QString& name)
{
    const QString path = dir + QLatin1Char('/') + name;
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("x");
    f.close();
    return path;
}

std::set<QString> placePaths(const QVector<DialogPlace>& places)
{
    std::set<QString> out;
    for (const DialogPlace& p : places)
        out.insert(p.path);
    return out;
}

} // namespace

TEST_CASE("dialogs: resolve start dir follows doc > recent existing > last kind > home",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString homeDir = makeDir(root, QStringLiteral("home"));
    const QString docDir = makeDir(root, QStringLiteral("doc"));
    const QString recentDir = makeDir(root, QStringLiteral("recent"));
    const QString lastDir = makeDir(root, QStringLiteral("last"));

    const QString docFile = makeFile(docDir, QStringLiteral("board.vkd"));
    const QString recentFile = makeFile(recentDir, QStringLiteral("other.vkd"));

    RecentFiles rec(root.path() + QStringLiteral("/recent.json"));
    rec.touch(recentFile);
    DialogDirStore store(root.path() + QStringLiteral("/dialogdirs.json"));
    store.remember(FileDialogKind::Open, lastDir);

    // (a) the active document's folder wins over everything else.
    CHECK(resolveDialogStartDir(FileDialogKind::Open, docFile, rec, store, homeDir)
          == QDir::cleanPath(docDir));
    // A directory path (a Gerber kit opened as a document) is its own folder.
    CHECK(resolveDialogStartDir(FileDialogKind::Open, recentDir, rec, store, homeDir)
          == QDir::cleanPath(recentDir));

    // (b) no document -> the most recent EXISTING recent.json entry's folder.
    CHECK(resolveDialogStartDir(FileDialogKind::Open, QString(), rec, store, homeDir)
          == QDir::cleanPath(recentDir));

    // (c) recent entries all gone -> the folder remembered for THIS kind.
    QFile::remove(recentFile);
    CHECK(resolveDialogStartDir(FileDialogKind::Open, QString(), rec, store, homeDir)
          == QDir::cleanPath(lastDir));
    // ... and only for this kind: another kind has nothing remembered -> home.
    CHECK(resolveDialogStartDir(FileDialogKind::SaveAs, QString(), rec, store, homeDir)
          == QDir::cleanPath(homeDir));

    // (d) nothing at all -> home, NEVER the process cwd.
    const QString cwdDir = makeDir(root, QStringLiteral("cwd"));
    const QString oldCwd = QDir::currentPath();
    REQUIRE(QDir::setCurrent(cwdDir));
    const QString resolved =
        resolveDialogStartDir(FileDialogKind::Export, QString(), rec, store, homeDir);
    QDir::setCurrent(oldCwd);
    CHECK(resolved == QDir::cleanPath(homeDir));
    CHECK(resolved != QDir::cleanPath(cwdDir));
}

TEST_CASE("dialogs: vanished recent entries are skipped, the next existing wins",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString homeDir = makeDir(root, QStringLiteral("home"));
    const QString dirA = makeDir(root, QStringLiteral("a"));
    const QString dirB = makeDir(root, QStringLiteral("b"));
    const QString dirC = makeDir(root, QStringLiteral("c"));
    const QString fileA = makeFile(dirA, QStringLiteral("a.vkd"));
    const QString fileB = makeFile(dirB, QStringLiteral("b.vkd"));
    const QString fileGone = makeFile(dirC, QStringLiteral("gone.vkd"));
    // A Gerber kit is a DIRECTORY entry: its folder is itself.
    const QString kitDir = makeDir(root, QStringLiteral("kit"));

    RecentFiles rec(root.path() + QStringLiteral("/recent.json"));
    rec.touch(fileA);
    rec.touch(kitDir);
    rec.touch(fileB);
    rec.touch(fileGone); // most recent, then vanishes from disk
    QFile::remove(fileGone);

    DialogDirStore store(root.path() + QStringLiteral("/dialogdirs.json"));
    // Most recent existing entry is b.vkd (the vanished gone.vkd is skipped).
    CHECK(resolveDialogStartDir(FileDialogKind::Open, QString(), rec, store, homeDir)
          == QDir::cleanPath(dirB));

    // Remove b.vkd too: the directory entry (kit) is the next existing one and
    // its folder is the directory itself.
    QFile::remove(fileB);
    CHECK(resolveDialogStartDir(FileDialogKind::Open, QString(), rec, store, homeDir)
          == QDir::cleanPath(kitDir));

    // Everything vanished (a.vkd and the kit directory too) -> home.
    QFile::remove(fileA);
    QDir().rmdir(kitDir);
    CHECK(resolveDialogStartDir(FileDialogKind::Open, QString(), rec, store, homeDir)
          == QDir::cleanPath(homeDir));
}

TEST_CASE("dialogs: remembered folder is per kind, persists, MRU bounded; env override",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString storePath = root.path() + QStringLiteral("/nested/dialogdirs.json");
    const QString openDir = makeDir(root, QStringLiteral("open"));
    const QString saveDir = makeDir(root, QStringLiteral("save"));
    const QString dxfDir = makeDir(root, QStringLiteral("dxf"));

    {
        DialogDirStore store(storePath);
        store.remember(FileDialogKind::Open, openDir);
        store.remember(FileDialogKind::SaveAs, saveDir);
        store.remember(FileDialogKind::ImportDxf, dxfDir);
        CHECK(store.lastDir(FileDialogKind::Open) == QDir::cleanPath(openDir));
        CHECK(store.lastDir(FileDialogKind::SaveAs) == QDir::cleanPath(saveDir));
        CHECK(store.lastDir(FileDialogKind::ImportDxf) == QDir::cleanPath(dxfDir));
        // MRU most-recent-first.
        REQUIRE(store.recentDirs().size() == 3);
        CHECK(store.recentDirs().at(0) == QDir::cleanPath(dxfDir));
        CHECK(store.recentDirs().at(1) == QDir::cleanPath(saveDir));
        CHECK(store.recentDirs().at(2) == QDir::cleanPath(openDir));
        // Remembering an already-visited folder moves it to the front, no dup.
        store.remember(FileDialogKind::Open, openDir);
        CHECK(store.recentDirs().size() == 3);
        CHECK(store.recentDirs().at(0) == QDir::cleanPath(openDir));
        REQUIRE(store.save());
    }
    {
        // Persistence: a fresh store reads the same file back.
        DialogDirStore fresh(storePath);
        REQUIRE(fresh.load());
        CHECK(fresh.lastDir(FileDialogKind::Open) == QDir::cleanPath(openDir));
        CHECK(fresh.lastDir(FileDialogKind::SaveAs) == QDir::cleanPath(saveDir));
        REQUIRE(fresh.recentDirs().size() == 3);
        CHECK(fresh.recentDirs().at(0) == QDir::cleanPath(openDir));
    }
}

TEST_CASE("dialogs: store MRU is bounded and an override path is honoured",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    DialogDirStore store(root.path() + QStringLiteral("/dialogdirs.json"));
    QStringList dirs;
    for (int i = 0; i < DialogDirStore::kMaxRecentDirs + 4; ++i) {
        const QString d = makeDir(root, QStringLiteral("d%1").arg(i));
        dirs << QDir::cleanPath(d);
        store.remember(FileDialogKind::Open, d);
    }
    CHECK(store.recentDirs().size() == DialogDirStore::kMaxRecentDirs);
    CHECK(store.recentDirs().at(0) == dirs.last());

    qputenv("VIKICAD_DIALOG_DIRS", "/tmp/custom-dialogdirs.json");
    CHECK(DialogDirStore::defaultPath() == QStringLiteral("/tmp/custom-dialogdirs.json"));
    qunsetenv("VIKICAD_DIALOG_DIRS");
    const QString def = DialogDirStore::defaultPath();
    CHECK(def.endsWith(QStringLiteral("/VikiCAD/dialogdirs.json")));
    CHECK(def.contains(QStringLiteral("VikiCAD")));
}

TEST_CASE("dialogs: places list has the 4 data volumes, home, doc and recents",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString homeDir = makeDir(root, QStringLiteral("home"));
    const QString docDir = makeDir(root, QStringLiteral("doc"));
    const QString recentDir = makeDir(root, QStringLiteral("recent"));
    const QString ssd120 = makeDir(root, QStringLiteral("mnt/ssd120"));
    const QString models = makeDir(root, QStringLiteral("mnt/models"));
    const QString models489 = makeDir(root, QStringLiteral("mnt/models489"));
    const QString ssd240 = makeDir(root, QStringLiteral("mnt/ssd240-data"));

    const QVector<DialogPlace> volumes{
        {QStringLiteral("LSB — %1").arg(ssd120), ssd120, QStringLiteral("volume")},
        {QStringLiteral("MODELS — %1").arg(models), models, QStringLiteral("volume")},
        {QStringLiteral("Media_and_Games_SSD — %1").arg(models489), models489,
         QStringLiteral("volume")},
        {QStringLiteral("ssd240-data — %1").arg(ssd240), ssd240, QStringLiteral("volume")},
    };
    const QVector<DialogPlace> places =
        buildDialogPlaces(volumes, homeDir, docDir, {recentDir, recentDir});

    REQUIRE(places.size() == 7); // 4 volumes + home + doc + 1 deduped recent
    CHECK(places[0].label == QStringLiteral("LSB — %1").arg(QDir::cleanPath(ssd120)));
    CHECK(places[0].role == QStringLiteral("volume"));
    CHECK(places[1].label.startsWith(QStringLiteral("MODELS — ")));
    CHECK(places[2].label.startsWith(QStringLiteral("Media_and_Games_SSD — ")));
    CHECK(places[3].label.startsWith(QStringLiteral("ssd240-data — ")));
    CHECK(places[4].label == QStringLiteral("Accueil — %1").arg(QDir::cleanPath(homeDir)));
    CHECK(places[4].role == QStringLiteral("home"));
    CHECK(places[5].label.startsWith(QStringLiteral("Document — ")));
    CHECK(places[5].label.endsWith(QStringLiteral("/doc")));
    CHECK(places[5].path == QDir::cleanPath(docDir));
    CHECK(places[5].role == QStringLiteral("document"));
    CHECK(places[6].label.startsWith(QStringLiteral("Dernier dossier — ")));
    CHECK(places[6].label.endsWith(QStringLiteral("/recent")));
    CHECK(places[6].path == QDir::cleanPath(recentDir));
    CHECK(places[6].role == QStringLiteral("recent"));
    const std::set<QString> paths = placePaths(places);
    CHECK(paths.size() == 7);

    // A missing path is dropped, never shown as a dead place.
    const QVector<DialogPlace> withDead =
        buildDialogPlaces(volumes, homeDir, docDir,
                          {root.path() + QStringLiteral("/does-not-exist")});
    CHECK(withDead.size() == 6);
}

TEST_CASE("dialogs: live machine exposes every mounted /mnt volume with its label",
          "[dialogs]")
{
    // On a machine with the data disks (BigB): the 4 /mnt volumes are present
    // with readable labels. In a bare CI container there is no /mnt volume and
    // the loop asserts nothing (the pure test above covers the labels).
    const QVector<DialogPlace> vols = mountedDataVolumes();
    for (const DialogPlace& v : vols) {
        CHECK(v.path.startsWith(QLatin1String("/mnt/")));
        CHECK(v.label.contains(QStringLiteral(" — ")));
        CHECK(v.label.endsWith(v.path));
        CHECK(v.role == QStringLiteral("volume"));
    }
    if (QFileInfo(QStringLiteral("/mnt/ssd120")).isDir()) {
        REQUIRE(vols.size() >= 4);
        bool ssd120Found = false;
        bool modelsFound = false;
        bool models489Found = false;
        bool ssd240Found = false;
        for (const DialogPlace& v : vols) {
            if (v.path == QStringLiteral("/mnt/ssd120")) {
                ssd120Found = true;
                CHECK(v.label == QStringLiteral("LSB — /mnt/ssd120"));
            }
            if (v.path == QStringLiteral("/mnt/models")) {
                modelsFound = true;
                CHECK(v.label == QStringLiteral("MODELS — /mnt/models"));
            }
            if (v.path == QStringLiteral("/mnt/models489")) {
                models489Found = true;
                CHECK(v.label
                      == QStringLiteral("Media_and_Games_SSD — /mnt/models489"));
            }
            if (v.path == QStringLiteral("/mnt/ssd240-data")) {
                ssd240Found = true;
                CHECK(v.label == QStringLiteral("ssd240-data — /mnt/ssd240-data"));
            }
        }
        CHECK(ssd120Found);
        CHECK(modelsFound);
        CHECK(models489Found);
        CHECK(ssd240Found);
    }
}

TEST_CASE("dialogs: state publication carries startDir, lastDir and the places",
          "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString homeDir = makeDir(root, QStringLiteral("home"));
    const QString docDir = makeDir(root, QStringLiteral("doc"));
    const QString lastDir = makeDir(root, QStringLiteral("last"));
    const QString docFile = makeFile(docDir, QStringLiteral("board.vkd"));

    RecentFiles rec(root.path() + QStringLiteral("/recent.json"));
    DialogDirStore store(root.path() + QStringLiteral("/dialogdirs.json"));
    store.remember(FileDialogKind::Open, lastDir);

    const QJsonObject state =
        dialogStateJson(FileDialogKind::Open, docFile, rec, store, homeDir);
    CHECK(state.value(QStringLiteral("kind")).toString() == QStringLiteral("open"));
    CHECK(state.value(QStringLiteral("startDir")).toString()
          == QDir::cleanPath(docDir));
    CHECK(state.value(QStringLiteral("lastDir")).toString()
          == QDir::cleanPath(lastDir));
    CHECK(state.value(QStringLiteral("docDir")).toString()
          == QDir::cleanPath(docDir));
    CHECK(state.value(QStringLiteral("recentDirs")).toArray().size() == 1);
    CHECK(state.value(QStringLiteral("lastDirs")).toObject()
              .value(QStringLiteral("open")).toString()
          == QDir::cleanPath(lastDir));
    bool hasDocPlace = false;
    bool hasHomePlace = false;
    const QJsonArray places = state.value(QStringLiteral("places")).toArray();
    for (const QJsonValue& v : places) {
        const QJsonObject p = v.toObject();
        if (p.value(QStringLiteral("role")).toString() == QStringLiteral("document")
            && p.value(QStringLiteral("path")).toString() == QDir::cleanPath(docDir))
            hasDocPlace = true;
        if (p.value(QStringLiteral("role")).toString() == QStringLiteral("home")
            && p.value(QStringLiteral("path")).toString() == QDir::cleanPath(homeDir))
            hasHomePlace = true;
    }
    CHECK(hasDocPlace);
    CHECK(hasHomePlace);
}

TEST_CASE("dialogs: recent forgetMatching drops only the matching entries", "[dialogs]")
{
    QTemporaryDir root;
    REQUIRE(root.isValid());
    const QString keepDir = makeDir(root, QStringLiteral("keep"));
    const QString keepFile = makeFile(keepDir, QStringLiteral("keep.vkd"));
    const QString junkDir = makeDir(root, QStringLiteral("cache/scratch/vikicad-gui-x"));
    const QString junkFile = makeFile(junkDir, QStringLiteral("board.vkd"));
    RecentFiles rec(root.path() + QStringLiteral("/recent.json"));
    rec.touch(keepFile);
    rec.touch(junkFile);
    REQUIRE(rec.entries().size() == 2);
    CHECK(rec.forgetMatching(QStringLiteral("vikicad-gui-")) == 1);
    REQUIRE(rec.entries().size() == 1);
    CHECK(rec.entries().front().path == QFileInfo(keepFile).absoluteFilePath());
    CHECK(rec.forgetMatching(QStringLiteral("no-such-thing")) == 0);
}
