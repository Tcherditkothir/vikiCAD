// t_59a9787d — the file drag-and-drop, PROVEN without a mouse.
//
// Lex: « le drag-drop en sch… ça marche juste pas ». The cause was measured, not
// guessed: `grep setAcceptDrops|dropEvent|dragEnterEvent gui/ core/` returned
// ZERO hits, so Qt refused every payload and the release went nowhere — for
// every format, the schematic included. This harness builds the REAL MainWindow
// (that is why the window now lives in libvikicad_gui), posts real
// QDragEnter/QDrop events carrying local-file URLs, and reads the outcome
// through the SAME state an agent reads (`query ui` over the local socket).
//
// Three gestures are the card's three cases, plus the gate:
//   (a) a sheet dropped beside a board -> the COMPANION pane opens, the board
//       stays the edited document;
//   (b) a .vkd dropped -> the document is replaced;
//   (c) three Gerber files dropped -> ONE document, one layer per file;
//   (d) a file we cannot open -> the drag is refused (cursor says "no") and a
//       drop that arrives anyway says WHY instead of doing nothing silently.
// A fifth case drives the IPC "drop" verb, which is what a headless harness
// uses when there is no window manager to drag from.

#include <QtTest>

#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMimeData>
#include <QTemporaryDir>
#include <QUrl>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "doc/Entities.h"
#include "doc/Document.h"
#include "io/NativeStore.h"
#include "ipc/RpcServer.h"
#include "panels/CommandBar.h"

using namespace viki;

namespace {

bool writeFile(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(data) == data.size();
}

// A board: one pad carrying `pcb.*` tags. That is all `pcb::sideOf()` reads —
// the side comes from the tags the importers write, never from a file name.
bool saveBoard(const QString& path)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board fixture"));
    auto pad = std::make_unique<CircleEntity>(Vec2d{0.0, 0.0}, 0.5);
    pad->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    pad->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("R1"));
    pad->setExtraValue(QStringLiteral("pcb.pad"), QStringLiteral("1"));
    pad->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
    doc.addEntity(std::move(pad));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

// The other side of that board: a pin carrying `sch.*` tags.
bool saveSheet(const QString& path)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("sheet fixture"));
    auto pin = std::make_unique<CircleEntity>(Vec2d{5.0, 0.0}, 0.2);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.comp"), QStringLiteral("R1"));
    doc.addEntity(std::move(pin));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

// Neither side: a plain drawing (what a .dxf or a sketch .vkd looks like).
bool saveDrawing(const QString& path)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("drawing fixture"));
    doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

// Minimal RS-274X body (mm, 2.4) with one 10 mm dark draw — the same shape the
// core kit tests use, so these fixtures are known-good.
QByteArray simpleGerber(const QByteArray& extraBody = {})
{
    return "G04 synthetic kit layer*\n"
           "%FSLAX24Y24*%\n"
           "%MOMM*%\n"
           "G01*\n"
           "%ADD10C,0.2*%\n"
           "D10*\n"
           "X0Y0D02*\n"
           "X100000Y0D01*\n" +
           extraBody + "M02*\n";
}

QMimeData* mimeFor(const QStringList& paths)
{
    auto* mime = new QMimeData;
    QList<QUrl> urls;
    for (const QString& path : paths)
        urls << QUrl::fromLocalFile(path);
    mime->setUrls(urls);
    return mime;
}

} // namespace

class TestDrop : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void dropSheetBesideBoardOpensCompanion();
    void dropVkdReplacesTheDocument();
    void dropGerberSelectionIsOneKit();
    void dropUnsupportedFileIsRefused();
    void ipcDropVerbDoesTheSameWithoutAMouse();

private:
    // What an agent asks: the window's own state, over the local socket.
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QString modeDoc();
    QStringList commandLog(int lines);
    // A real drag has TWO halves: ENTER (the cursor's answer) then RELEASE.
    // Returns {enterAccepted, dropAccepted}.
    std::pair<bool, bool> dragAndDrop(MainWindow& window, const QStringList& paths);

    QTemporaryDir m_dir;
    QString m_board;
    QString m_sheet;
    QString m_drawing;
    QString m_gtl;
    QString m_gbl;
    QString m_gts;
};

void TestDrop::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-drop-tests"));
    QVERIFY2(m_dir.isValid(), "temporary fixture directory");

    // The window listens on a local socket. Give THIS run its own name: a test
    // must never drive (or collide with) a running GUI, nor another worker's
    // harness on the same machine.
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-gui-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());

    m_board = m_dir.filePath(QStringLiteral("board.vkd"));
    m_sheet = m_dir.filePath(QStringLiteral("sheet.vkd"));
    m_drawing = m_dir.filePath(QStringLiteral("drawing.vkd"));
    m_gtl = m_dir.filePath(QStringLiteral("kit.GTL"));
    m_gbl = m_dir.filePath(QStringLiteral("kit.GBL"));
    m_gts = m_dir.filePath(QStringLiteral("kit.GTS"));

    QVERIFY(saveBoard(m_board));
    QVERIFY(saveSheet(m_sheet));
    QVERIFY(saveDrawing(m_drawing));
    QVERIFY(writeFile(m_gtl, simpleGerber()));
    QVERIFY(writeFile(m_gbl, simpleGerber()));
    QVERIFY(writeFile(m_gts, simpleGerber()));
}

QJsonObject TestDrop::rpc(const QString& method, const QJsonObject& params)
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

QString TestDrop::modeDoc()
{
    const QJsonObject reply = rpc(QStringLiteral("query"),
                                  {{QStringLiteral("kind"), QStringLiteral("ui")}});
    return reply.value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("mode"))
        .toObject()
        .value(QStringLiteral("doc"))
        .toString();
}

QStringList TestDrop::commandLog(int lines)
{
    const QJsonObject reply = rpc(QStringLiteral("query"),
                                  {{QStringLiteral("kind"), QStringLiteral("ui")}});
    QStringList out;
    for (const QJsonValue v :
         reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("log")).toArray())
        out << v.toString();
    if (out.size() > lines)
        out = out.mid(out.size() - lines);
    return out;
}

std::pair<bool, bool> TestDrop::dragAndDrop(MainWindow& window, const QStringList& paths)
{
    QMimeData* mime = mimeFor(paths);
    QDragEnterEvent enter(QPoint(50, 50), Qt::CopyAction, mime, Qt::LeftButton,
                          Qt::NoModifier);
    QApplication::sendEvent(&window, &enter);
    QDropEvent drop(QPointF(50, 50), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &drop);
    const std::pair<bool, bool> answer{enter.isAccepted(), drop.isAccepted()};
    delete mime;
    return answer;
}

// (a) A sheet dropped while a board is open opens the COMPANION pane. The board
// must stay the edited document — a drop of the other side is not a replacement.
void TestDrop::dropSheetBesideBoardOpensCompanion()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_board}));
    QCOMPARE(modeDoc(), QStringLiteral("pcb"));

    // The drag is ACCEPTED first (that is what the cursor shows), then released.
    const auto answer = dragAndDrop(window, {m_sheet});
    QVERIFY2(answer.first, "the window must ACCEPT a local .vkd drag");
    QVERIFY2(answer.second, "the drop must be taken, not ignored");

    const QJsonObject ui = rpc(QStringLiteral("query"),
                               {{QStringLiteral("kind"), QStringLiteral("ui")}})
                               .value(QStringLiteral("result"))
                               .toObject();
    const QJsonObject mode = ui.value(QStringLiteral("mode")).toObject();
    QCOMPARE(mode.value(QStringLiteral("doc")).toString(), QStringLiteral("pcb"));
    const QJsonObject companion = mode.value(QStringLiteral("companion")).toObject();
    QCOMPARE(companion.value(QStringLiteral("open")).toBool(), true);
    QCOMPARE(companion.value(QStringLiteral("side")).toString(), QStringLiteral("sheet"));
    QCOMPARE(companion.value(QStringLiteral("path")).toString(), m_sheet);

    const QStringList log = commandLog(8);
    QVERIFY2(log.filter(QStringLiteral("drop: 1 fichier → compagnon (sheet)")).size() == 1,
             qPrintable(log.join(QStringLiteral(" | "))));
}

// (b) A .vkd dropped replaces the document, through the same guard File>Open
// uses (the fixture is unmodified, so the replacement goes through).
void TestDrop::dropVkdReplacesTheDocument()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_board}));
    QCOMPARE(modeDoc(), QStringLiteral("pcb"));

    const auto answer = dragAndDrop(window, {m_drawing});
    QVERIFY(answer.first);
    QVERIFY2(answer.second, "the drop must be taken, not ignored");

    QCOMPARE(modeDoc(), QStringLiteral("drawing"));
    QVERIFY2(window.windowTitle().contains(QStringLiteral("drawing.vkd")),
             qPrintable(window.windowTitle()));
    const QStringList log = commandLog(8);
    QVERIFY2(log.filter(QStringLiteral("drop: 1 fichier → drawing.vkd")).size() == 1,
             qPrintable(log.join(QStringLiteral(" | "))));
}

// (c) Three fab files are ONE document: one layer per file, one undo step.
void TestDrop::dropGerberSelectionIsOneKit()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_board}));

    const auto answer = dragAndDrop(window, {m_gtl, m_gbl, m_gts});
    QVERIFY(answer.first);
    QVERIFY2(answer.second, "the drop must be taken, not ignored");

    const QJsonObject result = rpc(QStringLiteral("query"),
                                   {{QStringLiteral("kind"), QStringLiteral("layers")}})
                                   .value(QStringLiteral("result"))
                                   .toObject();
    QCOMPARE(result.value(QStringLiteral("layers")).toArray().size(), 3);
    const QStringList log = commandLog(10);
    QVERIFY2(log.filter(QStringLiteral("Gerber kit: 3 file(s)")).size() == 1,
             qPrintable(log.join(QStringLiteral(" | "))));
    QVERIFY2(log.filter(QStringLiteral("drop: 3 fichier(s) → un seul kit")).size() == 1,
             qPrintable(log.join(QStringLiteral(" | "))));
}

// (d) A payload we cannot open is refused AT THE DRAG (cursor says "no"), and a
// drop delivered anyway answers with the reason — never a silence.
void TestDrop::dropUnsupportedFileIsRefused()
{
    MainWindow window;
    window.show();
    const QString junk = m_dir.filePath(QStringLiteral("notes.xyz"));
    QVERIFY(writeFile(junk, QByteArray("not a CAD file\n")));
    QVERIFY(window.openPaths({m_board}));

    // Half one: a payload with NOTHING openable is refused at the DRAG — the
    // cursor says "no", and the release never happens (Qt does not deliver a
    // drop for a drag it refused).
    const auto alone = dragAndDrop(window, {junk});
    QVERIFY2(!alone.first, "an unopenable payload must be ignored by the drag gate");
    QCOMPARE(modeDoc(), QStringLiteral("pcb")); // nothing was replaced

    // Half two: a MIXED payload passes the gate (one member IS openable). Since
    // t_bd5a0302 the routing is by CONTENT, so this is not a kit any more: the
    // openable member opens as a document (the drop contract — "this file
    // replaces what is open") and the other is REFUSED BY NAME in the command
    // bar. Before that card the whole selection was refused by a modal, and the
    // modal's event loop over the dead file dialog killed the process
    // (coredump 3246119).
    const auto mixed = dragAndDrop(window, {m_drawing, junk});
    QVERIFY(mixed.first);
    QCOMPARE(modeDoc(), QStringLiteral("drawing")); // the drawing took the drop
    const QStringList log = commandLog(10);
    const QString text = log.join(QStringLiteral(" | "));
    QVERIFY2(log.filter(QStringLiteral("drop: 2 fichier(s) → 1 onglet(s), 1 refusé(s)"))
                 .size() == 1,
             qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("notes.xyz")), qPrintable(text));
}

// The verb a headless harness uses: same path list, same companion rule, same
// refusal wording, driven over the local socket.
void TestDrop::ipcDropVerbDoesTheSameWithoutAMouse()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_board}));

    QJsonObject reply = rpc(QStringLiteral("drop"),
                            {{QStringLiteral("paths"), QJsonArray{m_sheet}}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
    QCOMPARE(reply.value(QStringLiteral("result"))
                 .toObject()
                 .value(QStringLiteral("message"))
                 .toString(),
             QStringLiteral("drop: 1 fichier → compagnon (sheet) — sheet.vkd"));

    const QJsonObject mode = rpc(QStringLiteral("query"),
                                 {{QStringLiteral("kind"), QStringLiteral("ui")}})
                                 .value(QStringLiteral("result"))
                                 .toObject()
                                 .value(QStringLiteral("mode"))
                                 .toObject();
    QCOMPARE(mode.value(QStringLiteral("companion")).toObject().value(QStringLiteral("open")).toBool(),
             true);

    // A refusal comes back as an ERROR carrying the reason (not a mute `ok`).
    const QString junk = m_dir.filePath(QStringLiteral("notes.xyz"));
    reply = rpc(QStringLiteral("drop"), {{QStringLiteral("paths"), QJsonArray{junk}}});
    QVERIFY2(reply.contains(QStringLiteral("error")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact))));
}

int main(int argc, char** argv)
{
    // A GUI proof must not need a screen (nor steal Lex's): the whole window
    // runs on the offscreen platform, like the CLI's renderer.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestDrop tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_drop.moc"
