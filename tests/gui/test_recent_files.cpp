// t_1e902acf — File > Open recent, proven headlessly against the REAL
// MainWindow (vikicad_gui) and the local-socket IPC verbs an agent uses.
//
// The store lives in a TEMPORARY config file (VIKICAD_RECENT), so this harness
// never touches ~/.config and a "restart" is a fresh MainWindow reading the
// same file. Every claim is read from the window's own state:
//
//   (a) opening 3 files -> `query recent` shows 3 entries, most recent first,
//       each count == 1 and exists == true;
//   (b) re-opening one of them -> count == 2 and it jumps to the FRONT;
//   (c) a RESTART (fresh MainWindow, same file) -> the list is still there,
//       with the same counters and order (persistence);
//   (d) deleting a file from disk -> the entry is RETAINED but marked
//       exists == false, and `query ui`'s recentMenu shows it GREYED with the
//       "(introuvable)" label; it is never silently removed;
//   (e) `query ui` recentMenu has the 1..9 numbered rows, a separator and a
//       "Frequently used" section (the menu contract, read from the actions).

#include <QtTest>

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "io/NativeStore.h"
#include "ipc/RpcServer.h"

using namespace viki;

namespace {

bool saveDrawing(const QString& path, double w)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("recent fixture"));
    doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{w, 0.0}));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

} // namespace

class TestRecentFilesGui : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void openingThreeThenReopeningOneKeepsOrderAndCounters();
    void restartKeepsTheList();
    void aVanishedFileIsRetainedGreyedAndMarkedIntrouvable();
    void recentMenuHasNumberingSeparatorAndFrequentlyUsed();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject recent();          // `query recent` -> the raw store
    QJsonArray recentMenu();       // `query ui` -> recentMenu rows
    QJsonArray entries();          // recent()["entries"]
    int countOf(const QString& path);
    bool existsOf(const QString& path);

    QTemporaryDir m_dir;
    QString m_a;
    QString m_b;
    QString m_c;
    QString m_recentPath;
};

void TestRecentFilesGui::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-recent-tests"));
    QVERIFY2(m_dir.isValid(), "temporary fixture directory");
    // Its OWN socket AND its OWN recent.json: a test must never drive a running
    // GUI nor pollute the user's config. Both stay constant across the several
    // MainWindows this harness builds (the "restart" proof).
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-recent-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
    m_recentPath = m_dir.filePath(QStringLiteral("recent.json"));
    qputenv("VIKICAD_RECENT", m_recentPath.toLocal8Bit());

    m_a = m_dir.filePath(QStringLiteral("alpha.vkd"));
    m_b = m_dir.filePath(QStringLiteral("bravo.vkd"));
    m_c = m_dir.filePath(QStringLiteral("charlie.vkd"));
    QVERIFY(saveDrawing(m_a, 10.0));
    QVERIFY(saveDrawing(m_b, 20.0));
    QVERIFY(saveDrawing(m_c, 30.0));
}

QJsonObject TestRecentFilesGui::rpc(const QString& method, const QJsonObject& params)
{
    QLocalSocket socket;
    socket.connectToServer(RpcServer::socketName());
    QElapsedTimer timer;
    timer.start();
    while (!socket.waitForConnected(20)) {
        if (timer.elapsed() > 5000)
            return {};
        QCoreApplication::processEvents();
    }
    const QJsonObject req{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                          {QStringLiteral("id"), 1},
                          {QStringLiteral("method"), method},
                          {QStringLiteral("params"), params}};
    socket.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();
    QByteArray line;
    while (!line.endsWith('\n') && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(); // the SERVER answers from this thread
        if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(20))
            line += socket.readAll();
    }
    socket.disconnectFromServer();
    return QJsonDocument::fromJson(line).object();
}

QJsonObject TestRecentFilesGui::recent()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("recent")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonArray TestRecentFilesGui::entries()
{
    return recent().value(QStringLiteral("entries")).toArray();
}

QJsonArray TestRecentFilesGui::recentMenu()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("recentMenu"))
        .toArray();
}

int TestRecentFilesGui::countOf(const QString& path)
{
    for (const QJsonValue& v : entries()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("path")).toString() == path)
            return o.value(QStringLiteral("count")).toInt(-1);
    }
    return -1;
}

bool TestRecentFilesGui::existsOf(const QString& path)
{
    for (const QJsonValue& v : entries()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("path")).toString() == path)
            return o.value(QStringLiteral("exists")).toBool(false);
    }
    return false;
}

// (a) + (b): three real opens, then a re-open of one -> order + counters.
void TestRecentFilesGui::openingThreeThenReopeningOneKeepsOrderAndCounters()
{
    // A clean slate for this test: remove any file a sibling test left.
    QFile::remove(m_recentPath);
    MainWindow window;
    window.show();

    for (const QString& p : {m_a, m_b, m_c}) {
        const QJsonObject reply =
            rpc(QStringLiteral("open"), {{QStringLiteral("path"), p}});
        QVERIFY2(reply.contains(QStringLiteral("result")),
                 qPrintable(QString::fromUtf8(
                     QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    }

    QJsonArray es = entries();
    QCOMPARE(es.size(), 3);
    // Most recent first: charlie, bravo, alpha.
    QCOMPARE(es[0].toObject().value(QStringLiteral("path")).toString(), m_c);
    QCOMPARE(es[1].toObject().value(QStringLiteral("path")).toString(), m_b);
    QCOMPARE(es[2].toObject().value(QStringLiteral("path")).toString(), m_a);
    for (const QJsonValue& v : es) {
        QCOMPARE(v.toObject().value(QStringLiteral("count")).toInt(), 1);
        QCOMPARE(v.toObject().value(QStringLiteral("exists")).toBool(), true);
        QVERIFY(!v.toObject().value(QStringLiteral("lastUsed")).toString().isEmpty());
    }

    // Re-open alpha: count 1 -> 2, and it jumps to the FRONT.
    const QJsonObject reply =
        rpc(QStringLiteral("open"), {{QStringLiteral("path"), m_a}});
    QVERIFY2(reply.contains(QStringLiteral("result")), "re-open must succeed");
    es = entries();
    QCOMPARE(es.size(), 3); // no duplicate entry
    QCOMPARE(es[0].toObject().value(QStringLiteral("path")).toString(), m_a);
    QCOMPARE(countOf(m_a), 2);
    QCOMPARE(countOf(m_b), 1);
    QCOMPARE(countOf(m_c), 1);
}

// (c): a RESTART — destroy the window, build a fresh one reading the SAME file.
void TestRecentFilesGui::restartKeepsTheList()
{
    QFile::remove(m_recentPath); // order-independent: a clean slate
    QJsonArray before;
    {
        MainWindow window;
        window.show();
        for (const QString& p : {m_a, m_b, m_c})
            QVERIFY(rpc(QStringLiteral("open"), {{QStringLiteral("path"), p}})
                        .contains(QStringLiteral("result")));
        QVERIFY(rpc(QStringLiteral("open"), {{QStringLiteral("path"), m_a}})
                    .contains(QStringLiteral("result")));
        before = entries();
        QCOMPARE(before.size(), 3);
        // window dies here; its RpcServer (a child QObject) dies with it.
    }
    // Fresh MainWindow: constructor loads recent.json from disk.
    MainWindow restarted;
    restarted.show();
    const QJsonArray after = entries();
    QCOMPARE(after.size(), before.size());
    QCOMPARE(after[0].toObject().value(QStringLiteral("path")).toString(),
             before[0].toObject().value(QStringLiteral("path")).toString());
    QCOMPARE(countOf(m_a), 2);
    QCOMPARE(countOf(m_b), 1);
}

// (d): a vanished file is RETAINED, exists=false, and greyed "(introuvable)".
void TestRecentFilesGui::aVanishedFileIsRetainedGreyedAndMarkedIntrouvable()
{
    QFile::remove(m_recentPath);
    const QString gone = m_dir.filePath(QStringLiteral("gone.vkd"));
    QVERIFY(saveDrawing(gone, 5.0));
    MainWindow window;
    window.show();
    QVERIFY(rpc(QStringLiteral("open"), {{QStringLiteral("path"), gone}})
                .contains(QStringLiteral("result")));
    QCOMPARE(countOf(gone), 1);
    QVERIFY(QFile::remove(gone)); // it disappears from disk now
    QCOMPARE(existsOf(gone), false);

    // Still present in the store (never silently removed).
    QCOMPARE(countOf(gone), 1);
    QCOMPARE(entries().size(), 1);

    // And still present in the MENU, but greyed + labelled "(introuvable)".
    const QJsonArray rows = recentMenu();
    bool found = false;
    for (const QJsonValue& v : rows) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("path")).toString() != gone)
            continue;
        found = true;
        QVERIFY(o.value(QStringLiteral("text")).toString()
                    .contains(QStringLiteral("introuvable")));
        QCOMPARE(o.value(QStringLiteral("enabled")).toBool(), false);
    }
    QVERIFY2(found, "the dead entry must still be a row of the menu");
}

// (e): the submenu's own shape — 1..9 numbering, separator, "Frequently used".
void TestRecentFilesGui::recentMenuHasNumberingSeparatorAndFrequentlyUsed()
{
    QFile::remove(m_recentPath);
    MainWindow window;
    window.show();
    for (const QString& p : {m_a, m_b, m_c})
        QVERIFY(rpc(QStringLiteral("open"), {{QStringLiteral("path"), p}})
                    .contains(QStringLiteral("result")));
    QVERIFY(rpc(QStringLiteral("open"), {{QStringLiteral("path"), m_b}})
                .contains(QStringLiteral("result")));

    const QJsonArray rows = recentMenu();
    QVERIFY(rows.size() > 6);
    // First three LAST-USED rows carry 1..9 keyboard numbering. QAction text
    // keeps the '&' mnemonic; QtTest reads it verbatim.
    QVERIFY(rows[0].toObject().value(QStringLiteral("text")).toString().startsWith("&1"));
    QVERIFY(rows[1].toObject().value(QStringLiteral("text")).toString().startsWith("&2"));
    QVERIFY(rows[2].toObject().value(QStringLiteral("text")).toString().startsWith("&3"));
    // A separator, then a "Frequently used" header (disabled), then 3 rows.
    bool sep = false;
    bool header = false;
    int frequentRows = 0;
    for (const QJsonValue& v : rows) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("separator")).toBool())
            sep = true;
        if (o.value(QStringLiteral("text")).toString()
            == QStringLiteral("Frequently used"))
            header = true;
        else if (header && o.value(QStringLiteral("text")).toString().startsWith("  ")
                 && !o.value(QStringLiteral("separator")).toBool())
            ++frequentRows;
    }
    QVERIFY(sep);
    QVERIFY(header);
    QCOMPARE(frequentRows, 3);
    // The most frequently used (bravo, count 2) is the first frequent row.
    for (const QJsonValue& v : rows) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("text")).toString().startsWith("  bravo.vkd"))
            QVERIFY(o.value(QStringLiteral("text")).toString().contains("(2)"));
    }
}

QTEST_MAIN(TestRecentFilesGui)
#include "test_recent_files.moc"
