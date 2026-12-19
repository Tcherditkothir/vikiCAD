// t_f8cdf536 — SEVERAL DOCUMENTS OPEN AT ONCE, proven without a mouse.
//
// Lex: « je ne peux pas ouvrir deux fichiers en même temps (un schéma et son
// PCB associé par exemple), sauf gerbers ». The window keeps ONE checked-out
// session (m_doc/m_selection/m_ctx/m_processor/...) and parks a DocumentTab per
// document; switching tabs parks the outgoing one, restores the target and
// re-runs the wiring adoption already did. This harness builds the REAL
// MainWindow (vikicad_gui) and drives the IPC verbs an agent uses, so each
// claim below is read from the window's own state:
//
//   (a) opening a second document ADDS a tab — the first one is still there;
//   (b) switching away and back restores the SELECTION and the CAMERA (the
//       centre and the scale the tab left), not a re-fit;
//   (c) closing a MODIFIED tab over IPC is REFUSED with the reason (no dialog
//       can hang a headless session), and closing it once saved succeeds;
//   (d) the last tab closes onto a fresh empty document (the window always has
//       one), and `query ui` publishes tabs + the chords read from the keymap.

#include <QtTest>

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "cmd/Keymap.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "io/NativeStore.h"
#include "ipc/RpcServer.h"

using namespace viki;

namespace {

// A drawing of a KNOWN size: the fit zoom differs between the two fixtures, so
// "the tab got its camera back" is a difference a test can measure.
bool saveDrawing(const QString& path, double width, double height)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("drawing fixture"));
    doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{width, 0.0}));
    doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{0.0, height}));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

} // namespace

class TestTabs : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void openingASecondDocumentAddsATab();
    void switchingBackRestoresSelectionAndCamera();
    void closingAModifiedTabIsRefusedOverIpc();
    void closingTheOnlyTabLeavesAFreshDocument();
    void keymapOwnsTheTabChords();
    void ctrlTabCyclesTabs();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonArray tabs();
    int activeTab();
    QJsonObject view();
    QJsonArray selection();
    qint64 firstEntityId();

    QTemporaryDir m_dir;
    QString m_small;
    QString m_large;
};

void TestTabs::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-tabs-tests"));
    QVERIFY2(m_dir.isValid(), "temporary fixture directory");
    // Its OWN socket: a test must never drive (or collide with) a running GUI
    // nor another worker's harness on the same machine.
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-tabs-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
    m_small = m_dir.filePath(QStringLiteral("small.vkd"));
    m_large = m_dir.filePath(QStringLiteral("large.vkd"));
    QVERIFY(saveDrawing(m_small, 10.0, 6.0));
    QVERIFY(saveDrawing(m_large, 80.0, 50.0));
}

QJsonObject TestTabs::rpc(const QString& method, const QJsonObject& params)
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

QJsonObject TestTabs::ui()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonArray TestTabs::tabs() { return ui().value(QStringLiteral("tabs")).toArray(); }
int TestTabs::activeTab() { return ui().value(QStringLiteral("activeTab")).toInt(-1); }
QJsonObject TestTabs::view()
{
    // `query view` is the canvas's own world->screen map: centre and px/mm.
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("view")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("view"))
        .toObject();
}

QJsonArray TestTabs::selection()
{
    return ui().value(QStringLiteral("selection")).toArray();
}

qint64 TestTabs::firstEntityId()
{
    const QJsonObject reply = rpc(QStringLiteral("query"),
                                  {{QStringLiteral("kind"), QStringLiteral("entities")}});
    const QJsonArray entities = reply.value(QStringLiteral("result"))
                                    .toObject()
                                    .value(QStringLiteral("entities"))
                                    .toArray();
    if (entities.isEmpty())
        return -1;
    return qint64(entities.first().toObject().value(QStringLiteral("id")).toDouble());
}

// (a) Opening a second document ADDS a tab: the first document is still open
// (that is the request — before this card, opening replaced it).
void TestTabs::openingASecondDocumentAddsATab()
{
    MainWindow window;
    window.show();
    // The window starts with ONE empty document (tab 0, "untitled").
    QCOMPARE(tabs().size(), 1);
    QCOMPARE(activeTab(), 0);

    QJsonObject reply = rpc(QStringLiteral("tab"),
                            {{QStringLiteral("action"), QStringLiteral("open")},
                             {QStringLiteral("path"), m_small}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QCOMPARE(tabs().size(), 2);
    QCOMPARE(activeTab(), 1);

    reply = rpc(QStringLiteral("tab"),
                {{QStringLiteral("action"), QStringLiteral("open")},
                 {QStringLiteral("path"), m_large}});
    QVERIFY(reply.contains(QStringLiteral("result")));
    QCOMPARE(tabs().size(), 3);
    QCOMPARE(activeTab(), 2);

    const QJsonArray list = tabs();
    QCOMPARE(list.at(0).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("untitled"));
    QCOMPARE(list.at(1).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("small.vkd"));
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("large.vkd"));
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("path")).toString(), m_large);
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("active")).toBool(), true);
    QCOMPARE(list.at(1).toObject().value(QStringLiteral("active")).toBool(), false);
    // Every tab is a plain drawing (no pcb.*/sch.* tags): the `mode` field is
    // the machine name, never a translated label.
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("mode")).toString(),
             QStringLiteral("drawing"));
}

// (b) Away and back: the tab returns with the SAME selection and the SAME
// camera (the room a reader had made for themselves), not a fresh fit.
void TestTabs::switchingBackRestoresSelectionAndCamera()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_small})); // tab 1: small.vkd (the fit is wide)
    QCOMPARE(activeTab(), 1);

    const qint64 id = firstEntityId();
    QVERIFY2(id > 0, "the fixture must carry an entity");
    QJsonObject exec = rpc(QStringLiteral("exec"),
                           {{QStringLiteral("line"),
                             QStringLiteral("SELECT %1").arg(id)}});
    QVERIFY2(exec.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(exec).toJson(QJsonDocument::Compact))));
    QCOMPARE(selection().size(), 1);

    const QJsonObject before = view();
    const double scaleBefore =
        before.value(QStringLiteral("pixels_per_mm")).toDouble();
    QVERIFY(scaleBefore > 0.0);
    // Change the framing deliberately: ZOOM on a window would be another path,
    // so the camera is parked as it is and compared exactly after the round trip.
    QVERIFY(window.openPaths({m_large})); // tab 2: the LARGE drawing, a smaller fit
    QCOMPARE(activeTab(), 2);
    const double scaleOther = view().value(QStringLiteral("pixels_per_mm")).toDouble();
    QVERIFY2(scaleOther < scaleBefore,
             qPrintable(QStringLiteral("the two fixtures must fit differently: %1 vs %2")
                            .arg(scaleOther)
                            .arg(scaleBefore)));

    const QJsonObject back =
        rpc(QStringLiteral("tab"),
            {{QStringLiteral("action"), QStringLiteral("activate")},
             {QStringLiteral("index"), 1}});
    QVERIFY2(back.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(back).toJson(QJsonDocument::Compact))));
    QCOMPARE(activeTab(), 1);
    // The reply carries the tab's own state — the proof is these two numbers.
    const QJsonObject result = back.value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("selection")).toArray().size(), 1);
    QCOMPARE(qint64(result.value(QStringLiteral("selection"))
                        .toArray()
                        .first()
                        .toDouble()),
             id);
    const QJsonObject restored = result.value(QStringLiteral("view")).toObject();
    QCOMPARE(restored.value(QStringLiteral("pixels_per_mm")).toDouble(), scaleBefore);
    QCOMPARE(restored.value(QStringLiteral("center")).toObject(), before.value(QStringLiteral("center")).toObject());
}

// (c) A modified tab is REFUSED over IPC (never a dialog that would hang a
// headless session), then closes once saved.
void TestTabs::closingAModifiedTabIsRefusedOverIpc()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_small}));
    QCOMPARE(activeTab(), 1);

    // One real edit: the document no longer matches what is on disk.
    const QJsonObject exec = rpc(QStringLiteral("exec"),
                                 {{QStringLiteral("line"),
                                   QStringLiteral("RECT 1,1 5,4")}});
    QVERIFY(exec.contains(QStringLiteral("result")));
    QCOMPARE(tabs().at(1).toObject().value(QStringLiteral("modified")).toBool(), true);

    QJsonObject reply = rpc(QStringLiteral("tab"),
                            {{QStringLiteral("action"), QStringLiteral("close")},
                             {QStringLiteral("index"), 1}});
    QVERIFY2(reply.contains(QStringLiteral("error")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QVERIFY2(reply.value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("message"))
                 .toString()
                 .contains(QStringLiteral("unsaved changes")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QCOMPARE(tabs().size(), 2); // nothing was discarded

    // Save it (a .vkd, the native container), then the same close goes through.
    const QString saved = m_dir.filePath(QStringLiteral("small-saved.vkd"));
    QVERIFY(rpc(QStringLiteral("save"), {{QStringLiteral("path"), saved}})
                .contains(QStringLiteral("result")));
    QCOMPARE(tabs().at(1).toObject().value(QStringLiteral("modified")).toBool(), false);
    reply = rpc(QStringLiteral("tab"),
                {{QStringLiteral("action"), QStringLiteral("close")},
                 {QStringLiteral("index"), 1}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QCOMPARE(tabs().size(), 1);
    QCOMPARE(activeTab(), 0);
}

// (d) Closing the last tab leaves a fresh empty document: a window with no
// document is not a state the rest of the window supports.
void TestTabs::closingTheOnlyTabLeavesAFreshDocument()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_small}));
    QCOMPARE(tabs().size(), 2);

    QJsonObject reply = rpc(QStringLiteral("tab"),
                            {{QStringLiteral("action"), QStringLiteral("close")},
                             {QStringLiteral("index"), 1}});
    QVERIFY(reply.contains(QStringLiteral("result")));
    QCOMPARE(tabs().size(), 1);

    reply = rpc(QStringLiteral("tab"),
                {{QStringLiteral("action"), QStringLiteral("close")},
                 {QStringLiteral("index"), 0}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QCOMPARE(tabs().size(), 1);
    QCOMPARE(activeTab(), 0);
    QCOMPARE(tabs().at(0).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("untitled"));
    QCOMPARE(rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("entities")}})
                 .value(QStringLiteral("result"))
                 .toObject()
                 .value(QStringLiteral("count"))
                 .toInt(),
             0);
}

// The chords are not invented in the window: they are the keymap TABLE's rows,
// quoted from the Altium "Shortcuts" page, and `query ui` publishes what the
// window actually installed.
void TestTabs::keymapOwnsTheTabChords()
{
    MainWindow window;
    window.show();
    const QJsonObject keys = ui().value(QStringLiteral("tabKeys")).toObject();
    QCOMPARE(keys.value(QStringLiteral("doc.tab.next")).toString(),
             QStringLiteral("Ctrl+Tab"));
    QCOMPARE(keys.value(QStringLiteral("doc.tab.prev")).toString(),
             QStringLiteral("Ctrl+Shift+Tab"));
    QCOMPARE(keys.value(QStringLiteral("doc.tab.close")).toString(),
             QStringLiteral("Ctrl+F4"));
    // The window really installs them: the chord comes from the table (a rebind
    // moves the QShortcut with it — that is why they are not hard-coded here).
    const KeyBinding* next = Keymap::active().find(QStringLiteral("doc.tab.next"));
    QVERIFY(next);
    QCOMPARE(next->installedBy, QStringLiteral("window"));
    QVERIFY(next->source.startsWith(QStringLiteral("https://www.altium.com/documentation/")));
}

// The shortcut itself, pressed for real: the window installs the keymap's
// chord, so Ctrl+Tab must move the active tab (and Shift+Ctrl+Tab move it
// back). A chord that only exists in the table but does nothing on screen is
// exactly the "shortcut you do not have" the keymap's contract forbids.
void TestTabs::ctrlTabCyclesTabs()
{
    MainWindow window;
    window.show();
    window.activateWindow();
    QVERIFY(window.openPaths({m_small})); // tab 1
    QVERIFY(window.openPaths({m_large})); // tab 2
    QCOMPARE(activeTab(), 2);

    QTest::keyClick(&window, Qt::Key_Tab, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QCOMPARE(activeTab(), 0); // forward, wrapping

    QTest::keyClick(&window, Qt::Key_Tab, Qt::ControlModifier | Qt::ShiftModifier);
    QCoreApplication::processEvents();
    QCOMPARE(activeTab(), 2); // backward
}

int main(int argc, char** argv)
{
    // A GUI proof must not need a screen (nor steal Lex's).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestTabs tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_tabs.moc"
