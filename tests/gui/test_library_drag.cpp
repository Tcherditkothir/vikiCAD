// LIB-14 — dragging an entry out of the LibraryPanel onto the canvas, PROVEN
// with real posted Qt drag events and with the `drop library` IPC verb.
//
// The gesture is two halves, exactly like a hand makes: ENTER (the cursor's
// answer) then RELEASE at a point. The payload is produced by the panel's own
// tree through `mimeData()` — the test does not invent a MIME type — and the
// window maps the release point through the canvas camera to a world point,
// then calls the SAME command funnel the Place button uses.
//
//   (a) drag symbol R onto a SHEET -> +1 insert, 1 UNDO takes it away, and the
//       placed entity sits at the world point the drop named;
//   (b) drag footprint R_0603 onto a BOARD -> entities added, 1 UNDO restores;
//   (c) the drop is REFUSED outside the editable canvas (a panel), nothing
//       written;
//   (d) `query ui.library.lastDrag` names the payload the tree carried and
//       `query ui.lastDrop` names what the window did — the two channels cannot
//       describe the same gesture differently;
//   (e) the headless `drop library ... X Y` verb uses the same funnel, so an
//       agent proves the gesture without a mouse.

#include <QtTest>

#include <QApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMimeData>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QWidget>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "io/ClipboardIo.h"
#include "io/NativeStore.h"
#include "ipc/RpcServer.h"
#include "panels/LibraryPanel.h"

using namespace viki;

namespace {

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

// The panel's OWN tree produces the payload — the same QTreeWidget the user
// grabs. Finding it by object name is what the harness shares with the user.
LibraryTreeWidget* libraryTree(MainWindow& window)
{
    for (QTreeWidget* t : window.findChildren<QTreeWidget*>())
        if (t->objectName() == QStringLiteral("libraryTree"))
            return qobject_cast<LibraryTreeWidget*>(t);
    return nullptr;
}

// Select a row the way a click would, then ask the TREE for the MIME data a
// QDrag would carry — no payload is invented by the harness.
QMimeData* dragPayloadFor(MainWindow& window, const QString& kind, const QString& name)
{
    auto* panel = window.findChild<LibraryPanel*>();
    if (!panel || !panel->select(kind, name))
        return nullptr;
    LibraryTreeWidget* tree = libraryTree(window);
    if (!tree || tree->selectedItems().isEmpty())
        return nullptr;
    return tree->dragMimeData(tree->selectedItems());
}

} // namespace

class TestLibraryDrag : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void dragSymbolOntoSheetOneUndoAndWorldPoint();
    void dragFootprintOntoBoardOneUndo();
    void dropOutsideCanvasIsRefused();
    void queryUiPublishesBothHalvesOfTheGesture();
    void ipcDropVerbUsesTheSameFunnel();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonObject exec(const QString& line);
    QJsonArray entities();
    int insertCount();
    // A real drag: ENTER then RELEASE at `global`, both posted to the window.
    // Returns {enterAccepted, dropAccepted}.
    std::pair<bool, bool> dragAndDrop(MainWindow& window, QMimeData* mime,
                                      const QPointF& global);
    QPointF canvasPoint(MainWindow& window);

    QTemporaryDir m_dir;
    QString m_board;
};

void TestLibraryDrag::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-library-drag-tests"));
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-library-drag-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
    m_board = m_dir.filePath(QStringLiteral("board.vkd"));
    QVERIFY2(saveBoard(m_board), "the board fixture must be written");
}

QJsonObject TestLibraryDrag::rpc(const QString& method, const QJsonObject& params)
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
        QCoreApplication::processEvents();
        if (socket.bytesAvailable() > 0 || socket.waitForReadyRead(20))
            line += socket.readAll();
    }
    socket.disconnectFromServer();
    return QJsonDocument::fromJson(line).object().value(QStringLiteral("result")).toObject();
}

QJsonObject TestLibraryDrag::ui()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}});
}

QJsonObject TestLibraryDrag::exec(const QString& line)
{
    return rpc(QStringLiteral("exec"), {{QStringLiteral("line"), line}});
}

QJsonArray TestLibraryDrag::entities()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("entities")}})
        .value(QStringLiteral("entities")).toArray();
}

int TestLibraryDrag::insertCount()
{
    int n = 0;
    for (const QJsonValue& v : entities())
        if (v.toObject().value(QStringLiteral("type")).toString() == QStringLiteral("insert"))
            ++n;
    return n;
}

QPointF TestLibraryDrag::canvasPoint(MainWindow& window)
{
    Q_UNUSED(window)
    // The canvas CENTER in global pixels, read from the window's own view map.
    // Dropping there makes the expected world point the camera center — no
    // guessed toolbar/dock offsets, no assumption about where the canvas sits.
    const QJsonObject view = rpc(QStringLiteral("query"),
                                 {{QStringLiteral("kind"), QStringLiteral("view")}})
                                 .value(QStringLiteral("view")).toObject();
    const QJsonObject c = view.value(QStringLiteral("canvas")).toObject();
    return QPointF(c.value(QStringLiteral("x")).toDouble()
                       + c.value(QStringLiteral("w")).toDouble() * 0.5,
                   c.value(QStringLiteral("y")).toDouble()
                       + c.value(QStringLiteral("h")).toDouble() * 0.5);
}

std::pair<bool, bool> TestLibraryDrag::dragAndDrop(MainWindow& window, QMimeData* mime,
                                                    const QPointF& global)
{
    const QPoint local = window.mapFromGlobal(global.toPoint());
    QDragEnterEvent enter(local, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &enter);
    QDragMoveEvent move(local, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &move);
    QDropEvent drop(global, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &drop);
    return {enter.isAccepted(), drop.isAccepted()};
}

void TestLibraryDrag::dragSymbolOntoSheetOneUndoAndWorldPoint()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0")); // make the active document a SHEET
    const int before = insertCount();

    const QPointF dropGlobal = canvasPoint(window);

    QMimeData* mime = dragPayloadFor(window, QStringLiteral("symbol"), QStringLiteral("R"));
    QVERIFY(mime);
    const auto accepted = dragAndDrop(window, mime, dropGlobal);
    QVERIFY2(accepted.first, "the library drag must be accepted over the canvas");
    QVERIFY2(accepted.second, "the drop must be accepted");

    const int after = insertCount();
    QCOMPARE(after, before + 1);
    QCOMPARE(after - before, 1); // ONE insert, one command, one undo

    // Both channels must name the SAME world point:
    const QJsonObject state = ui();
    const QJsonArray log = state.value(QStringLiteral("log")).toArray();
    QString symbolLine;
    for (const QJsonValue& v : log)
        if (v.toString().contains(QStringLiteral("SYMBOL R at ")))
            symbolLine = v.toString();
    QVERIFY2(!symbolLine.isEmpty(), "the real SYMBOL command must name the drop point");

    // Parse "(x,y)" out of the log line.
    const QRegularExpression re(QStringLiteral("\\((-?[0-9.]+),(-?[0-9.]+)\\)"));
    const QRegularExpressionMatch m = re.match(symbolLine);
    QVERIFY2(m.hasMatch(), qPrintable(symbolLine));

    // Both channels must name the SAME world point: the `drop:` line the
    // library gesture published and the SYMBOL line the command logged. If a
    // second mutation path existed, or the mapping rounded differently, the
    // two would disagree.
    const QString dropLine = state.value(QStringLiteral("lastDrop")).toString();
    const QRegularExpression dropRe(QStringLiteral("posé en (-?[0-9.]+),(-?[0-9.]+)"));
    const QRegularExpressionMatch dm = dropRe.match(dropLine);
    QVERIFY2(dm.hasMatch(), qPrintable(dropLine));
    QCOMPARE(dm.captured(1), m.captured(1));
    QCOMPARE(dm.captured(2), m.captured(2));

    exec(QStringLiteral("UNDO"));
    QCOMPARE(insertCount(), before);
}

void TestLibraryDrag::dragFootprintOntoBoardOneUndo()
{
    MainWindow window;
    window.show();
    QVERIFY2(window.openPaths({m_board}), "the board fixture must open");
    const int before = entities().size();

    QMimeData* mime = dragPayloadFor(window, QStringLiteral("footprint"), QStringLiteral("R_0603"));
    QVERIFY(mime);
    const auto accepted = dragAndDrop(window, mime, canvasPoint(window));
    QVERIFY2(accepted.second, "the footprint drop must be accepted");
    const int after = entities().size();
    QVERIFY2(after > before, "a footprint pours several entities");

    exec(QStringLiteral("UNDO"));
    QCOMPARE(entities().size(), before);
}

void TestLibraryDrag::dropOutsideCanvasIsRefused()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0"));
    const int before = insertCount();

    QMimeData* mime = dragPayloadFor(window, QStringLiteral("symbol"), QStringLiteral("R"));
    QVERIFY(mime);
    // The Library dock lives on the right edge; a point there is NOT the canvas.
    const auto accepted = dragAndDrop(window, mime, window.mapToGlobal(QPoint(1390, 300)));
    QVERIFY2(!accepted.first, "a library drag must be refused outside the canvas");
    QCOMPARE(insertCount(), before);
}

void TestLibraryDrag::queryUiPublishesBothHalvesOfTheGesture()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0"));

    const auto panelBefore = ui().value(QStringLiteral("library")).toObject()
                                 .value(QStringLiteral("lastDrag")).toString();
    QCOMPARE(panelBefore, QString());

    QMimeData* mime = dragPayloadFor(window, QStringLiteral("symbol"), QStringLiteral("LED"));
    QVERIFY(mime);
    dragAndDrop(window, mime, canvasPoint(window));

    const QJsonObject state = ui();
    const QJsonObject lib = state.value(QStringLiteral("library")).toObject();
    QCOMPARE(lib.value(QStringLiteral("lastDrag")).toString(),
             QStringLiteral("symbol\nLED"));
    const QString dropLine = state.value(QStringLiteral("lastDrop")).toString();
    QVERIFY2(dropLine.contains(QStringLiteral("LED")),
             qPrintable(dropLine));
    QVERIFY2(dropLine.contains(QStringLiteral("1 undo")),
             qPrintable(dropLine));
}

void TestLibraryDrag::ipcDropVerbUsesTheSameFunnel()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0"));
    const int before = insertCount();

    const QJsonObject reply = rpc(QStringLiteral("drop"),
                                  {{QStringLiteral("library"), QStringLiteral("symbol")},
                                   {QStringLiteral("name"), QStringLiteral("R")},
                                   {QStringLiteral("x"), 30.0},
                                   {QStringLiteral("y"), 40.0}});
    QVERIFY2(reply.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson())));
    QCOMPARE(insertCount(), before + 1);
    const QString message = reply.value(QStringLiteral("message")).toString();
    QVERIFY(message.contains(QStringLiteral("posé en 30.000,40.000")));
    QCOMPARE(ui().value(QStringLiteral("lastDrop")).toString(), message);

    exec(QStringLiteral("UNDO"));
    QCOMPARE(insertCount(), before);
}

QTEST_MAIN(TestLibraryDrag)
#include "test_library_drag.moc"
