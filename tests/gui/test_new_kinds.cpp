// t_839cde4f — File > New Schematic / New PCB, proof without a mouse.
//
// The real MainWindow is built and driven two ways: by TRIGGERING the very
// QActions the File menu shows (the wiring, not a copy of the slot), and by the
// `connect new KIND` verb an agent uses. Both must land in the same routine:
// a NEW TAB, a declared kind read by pcb::sideOf(), the chip/title from
// pcb::modeLabel(), and `query ui.mode.doc` from pcb::modeDocKey(). Ctrl+N stays
// a bare DESSIN document, and a refused kind adds no tab and raises no modal.

#include <QtTest>

#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMenuBar>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "ipc/RpcServer.h"

using namespace viki;

namespace {

QJsonObject replyResult(const QJsonObject& reply)
{
    return reply.value(QStringLiteral("result")).toObject();
}

} // namespace

class TestNewDocKinds : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void menuCreatesTypedTabsWithoutDiscarding();
    void ipcNewRepliesWithTheModeAndTheDigest();
    void ctrlNStillCreatesADrawing();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonArray tabs();
};

void TestNewDocKinds::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-new-kinds-tests"));
    // Its OWN socket: never drive a running GUI or another worker's harness.
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-new-kinds-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
}

QJsonObject TestNewDocKinds::rpc(const QString& method, const QJsonObject& params)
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

QJsonObject TestNewDocKinds::ui()
{
    const QJsonObject reply = rpc(QStringLiteral("query"),
                                  {{QStringLiteral("kind"), QStringLiteral("ui")}});
    const QJsonObject result = replyResult(reply);
    return result.contains(QStringLiteral("mode"))
               ? result
               : result.value(QStringLiteral("ui")).toObject();
}

QJsonArray TestNewDocKinds::tabs() { return ui().value(QStringLiteral("tabs")).toArray(); }

void TestNewDocKinds::menuCreatesTypedTabsWithoutDiscarding()
{
    MainWindow window;
    window.show();
    QCOMPARE(tabs().size(), 1);
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("doc")).toString(),
             QStringLiteral("drawing"));

    // The action is found on the REAL menu bar and triggered, so a missing
    // cabling (or a duplicate shortcut) fails this test instead of passing on
    // a direct call to the slot.
    QAction* schematic = nullptr;
    QAction* pcb = nullptr;
    for (QAction* action : window.menuBar()->actions()) {
        if (!action->menu())
            continue;
        for (QAction* child : action->menu()->actions()) {
            QString text = child->text();
            if (text.remove(QLatin1Char('&')) == QStringLiteral("New Schematic"))
                schematic = child;
            if (text.remove(QLatin1Char('&')) == QStringLiteral("New PCB"))
                pcb = child;
        }
    }
    QVERIFY2(schematic, "File > New Schematic exists");
    QVERIFY2(pcb, "File > New PCB exists");

    schematic->trigger();
    QCOMPARE(tabs().size(), 2);
    QCOMPARE(ui().value(QStringLiteral("activeTab")).toInt(), 1);
    QCOMPARE(tabs().at(0).toObject().value(QStringLiteral("mode")).toString(),
             QStringLiteral("drawing")); // the open document is untouched
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("doc")).toString(),
             QStringLiteral("schematic"));
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("label")).toString(),
             QStringLiteral("SCHÉMA"));
    QVERIFY(window.windowTitle().contains(QStringLiteral("SCHÉMA")));
    QVERIFY(ui().value(QStringLiteral("windowTitle")).toString()
                .contains(QStringLiteral("SCHÉMA")));

    pcb->trigger();
    QCOMPARE(tabs().size(), 3);
    QCOMPARE(ui().value(QStringLiteral("activeTab")).toInt(), 2);
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("doc")).toString(),
             QStringLiteral("pcb"));
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("label")).toString(),
             QStringLiteral("PCB"));
    QVERIFY(window.windowTitle().contains(QStringLiteral("PCB")));
    QVERIFY(ui().value(QStringLiteral("windowTitle")).toString()
                .contains(QStringLiteral("PCB")));
    // Both typed documents are EMPTY: no placeholder entity was invented.
    for (int i = 1; i < 3; ++i)
        QCOMPARE(tabs().at(i).toObject().value(QStringLiteral("entities")).toInt(), 0);
}

void TestNewDocKinds::ipcNewRepliesWithTheModeAndTheDigest()
{
    MainWindow window;
    window.show();
    const QJsonObject sheet = replyResult(rpc(QStringLiteral("new"),
                                              {{QStringLiteral("kind"), QStringLiteral("schematic")}}));
    QCOMPARE(sheet.value(QStringLiteral("mode")).toString(), QStringLiteral("schematic"));
    QCOMPARE(sheet.value(QStringLiteral("label")).toString(), QStringLiteral("SCHÉMA"));
    QCOMPARE(sheet.value(QStringLiteral("tab")).toInt(), 1);
    QCOMPARE(sheet.value(QStringLiteral("entityCount")).toInt(), 0);
    const QString digest = sheet.value(QStringLiteral("documentDigest")).toString();
    const QJsonObject live = replyResult(rpc(QStringLiteral("query"),
                                             {{QStringLiteral("kind"), QStringLiteral("digest")}}));
    QCOMPARE(live.value(QStringLiteral("digest")).toString(), digest);

    const QJsonObject board = replyResult(rpc(QStringLiteral("new"),
                                              {{QStringLiteral("kind"), QStringLiteral("pcb")}}));
    QCOMPARE(board.value(QStringLiteral("mode")).toString(), QStringLiteral("pcb"));
    QCOMPARE(board.value(QStringLiteral("label")).toString(), QStringLiteral("PCB"));
    QCOMPARE(tabs().size(), 3);
    QCOMPARE(ui().value(QStringLiteral("mode")).toObject()
                 .value(QStringLiteral("doc")).toString(),
             QStringLiteral("pcb"));

    // A refusal is named, adds no tab, and raises no dialog (which would hang
    // a headless caller forever).
    const QJsonObject bad = rpc(QStringLiteral("new"),
                                {{QStringLiteral("kind"), QStringLiteral("board")}});
    QVERIFY(bad.contains(QStringLiteral("error")));
    QVERIFY(bad.value(QStringLiteral("error")).toObject()
                .value(QStringLiteral("message")).toString()
                .contains(QStringLiteral("schematic or pcb")));
    QCOMPARE(tabs().size(), 3);
}

void TestNewDocKinds::ctrlNStillCreatesADrawing()
{
    MainWindow window;
    window.show();
    window.activateWindow();
    // Let the platform finish activation before sending the keystroke: an
    // unprocessed show/activate makes Qt drop the shortcut (measured here).
    QCoreApplication::processEvents();
    QTest::keyClick(&window, Qt::Key_N, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QCOMPARE(tabs().size(), 2);
    QCOMPARE(ui().value(QStringLiteral("activeTab")).toInt(), 1);
    const QJsonObject mode = ui().value(QStringLiteral("mode")).toObject();
    QCOMPARE(mode.value(QStringLiteral("doc")).toString(), QStringLiteral("drawing"));
    QCOMPARE(mode.value(QStringLiteral("label")).toString(), QStringLiteral("DESSIN"));
    QVERIFY(window.windowTitle().contains(QStringLiteral("DESSIN")));
    QVERIFY(ui().value(QStringLiteral("windowTitle")).toString()
                .contains(QStringLiteral("DESSIN")));
}

int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestNewDocKinds tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_new_kinds.moc"
