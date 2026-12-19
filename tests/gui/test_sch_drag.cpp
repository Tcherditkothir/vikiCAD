// t_c6b2fa73 — DRAG A COMPONENT (or a wire, a label) ON A SCHEMATIC SHEET,
// proven without a mouse.
//
// Lex: « pour le drag and drop, je parlais de la sélection d'une composante
// puis de cliquer pour le glisser (pour le déplacer) ». The board already had
// the gesture (pcb/Drag.h); a SHEET had none. This harness builds the REAL
// MainWindow (vikicad_gui), creates a real sheet through the one
// CommandProcessor, and drives the SAME press → move → release the hand makes
// through the `drag2d` IPC verb. Every claim is read from the window's own
// state, not from a picture:
//
//   (a) a symbol dragged by 5.08 mm MOVES (its bounds change), the report says
//       one transaction and no refusal;
//   (b) `query ui` publishes the gesture under "lastSchDrag" (kind/target/
//       delta/refused), the card's headless proof;
//   (c) ONE UNDO puts the symbol back where it was (bounds identical);
//   (d) a REFUSED drag (a destination that would change the wiring) writes
//       nothing and names the reason — the "jamais un demi-geste" contract.

#include <QtTest>

#include <QApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#include "MainWindow.h"
#include "TestIsolation.h"
#include "ipc/RpcServer.h"

using namespace viki;

namespace {

// Bounds [minx,miny,maxx,maxy] of an entity by id, or an empty array.
QJsonArray boundsOf(const QJsonArray& entities, qint64 id)
{
    for (const QJsonValue& v : entities) {
        const QJsonObject o = v.toObject();
        if (qint64(o.value(QStringLiteral("id")).toDouble()) == id)
            return o.value(QStringLiteral("bounds")).toArray();
    }
    return {};
}

qint64 insertIdOf(const QJsonArray& entities, const QString& ref)
{
    for (const QJsonValue& v : entities) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("type")).toString() != QStringLiteral("insert"))
            continue;
        // InsertEntity::geomToJson writes its attribute map under "attrs",
        // nested inside the "geom" object Entity::toJson() builds.
        const QJsonObject attrs = o.value(QStringLiteral("geom"))
                                       .toObject()
                                       .value(QStringLiteral("attrs"))
                                       .toObject();
        if (attrs.value(QStringLiteral("DESIGNATOR")).toString() == ref)
            return qint64(o.value(QStringLiteral("id")).toDouble());
    }
    return -1;
}

} // namespace

class TestSchDrag : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void aSymbolDraggedBy5_08MmMovesInOneUndo();
    void queryUiPublishesTheGesture();
    void aRefusedDragWritesNothingAndNamesTheReason();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonObject exec(const QString& line);
    QJsonArray entities();
    void makeSheet();
};

void TestSchDrag::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-sch-drag-tests"));
    // Its OWN socket: a test must never drive (or collide with) a running GUI
    // nor another worker's harness on the same machine.
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-sch-drag-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
}

QJsonObject TestSchDrag::rpc(const QString& method, const QJsonObject& params)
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

QJsonObject TestSchDrag::ui()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonObject TestSchDrag::exec(const QString& line)
{
    return rpc(QStringLiteral("exec"), {{QStringLiteral("line"), line}});
}

QJsonArray TestSchDrag::entities()
{
    return rpc(QStringLiteral("query"),
               {{QStringLiteral("kind"), QStringLiteral("entities")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("entities"))
        .toArray();
}

// A REAL sheet: a wire (sch.role=wire) makes sideOf() answer Sheet, and a
// library symbol placed at (30,0) far from the wire so the drag is a pure
// translation of an unconnected part (no wiring to break).
void TestSchDrag::makeSheet()
{
    exec(QStringLiteral("SNAP OFF"));
    exec(QStringLiteral("GRIDSNAP OFF"));
    QVERIFY2(exec(QStringLiteral("WIRE 0,0 20,0")).contains(QStringLiteral("result")),
             "the wire command must be understood");
    const QJsonObject sym = exec(QStringLiteral("SYMBOL R 30,0 0 NONE R1"));
    QVERIFY2(sym.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(sym).toJson())));
    QVERIFY2(insertIdOf(entities(), QStringLiteral("R1")) > 0,
             qPrintable(QString::fromUtf8(QJsonDocument(entities()).toJson())));
}

void TestSchDrag::aSymbolDraggedBy5_08MmMovesInOneUndo()
{
    MainWindow window;
    window.show();
    makeSheet();

    const QJsonArray before = entities();
    const qint64 id = insertIdOf(before, QStringLiteral("R1"));
    QVERIFY2(id > 0, "the sheet must carry the R1 symbol insert");
    const QJsonArray boxBefore = boundsOf(before, id);
    QCOMPARE(boxBefore.size(), 4);

    // The SAME three steps a hand makes: press (30,0), move (35.08,0), release.
    const QJsonObject reply =
        rpc(QStringLiteral("drag2d"),
            {{QStringLiteral("x"), 30.0}, {QStringLiteral("y"), 0.0},
             {QStringLiteral("to_x"), 35.08}, {QStringLiteral("to_y"), 0.0},
             {QStringLiteral("snap"), false}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson())));
    const QJsonObject report = reply.value(QStringLiteral("result"))
                                   .toObject()
                                   .value(QStringLiteral("lastSchDrag"))
                                   .toObject();
    QCOMPARE(report.value(QStringLiteral("kind")).toString(), QStringLiteral("symbol"));
    QCOMPARE(report.value(QStringLiteral("refused")).toBool(), false);
    QCOMPARE(report.value(QStringLiteral("transactions")).toInt(), 1);
    QCOMPARE(report.value(QStringLiteral("undo")).toString(), QStringLiteral("SCHDRAG"));
    const QJsonArray delta = report.value(QStringLiteral("delta")).toArray();
    QCOMPARE(delta.size(), 2);
    QVERIFY(qAbs(delta.at(0).toDouble() - 5.08) < 1e-6);
    QVERIFY(report.value(QStringLiteral("entities")).toInt() > 0);

    // The symbol really MOVED: its bounds shifted by exactly the delta.
    const QJsonArray boxAfter = boundsOf(entities(), id);
    QCOMPARE(boxAfter.size(), 4);
    QVERIFY(qAbs((boxAfter.at(0).toDouble() - boxBefore.at(0).toDouble()) - 5.08) < 1e-6);
    QVERIFY(qAbs((boxAfter.at(2).toDouble() - boxBefore.at(2).toDouble()) - 5.08) < 1e-6);

    // ONE undo puts it back, to the last bit.
    exec(QStringLiteral("UNDO"));
    const QJsonArray restored = boundsOf(entities(), id);
    QCOMPARE(restored.size(), 4);
    QVERIFY(qAbs(restored.at(0).toDouble() - boxBefore.at(0).toDouble()) < 1e-9);
    QVERIFY(qAbs(restored.at(2).toDouble() - boxBefore.at(2).toDouble()) < 1e-9);
}

void TestSchDrag::queryUiPublishesTheGesture()
{
    MainWindow window;
    window.show();
    makeSheet();

    // BEFORE any drag, `query ui` already exposes the gesture's live state.
    const QJsonObject live = ui().value(QStringLiteral("schDrag")).toObject();
    QVERIFY2(live.contains(QStringLiteral("active")),
             "query ui must publish schDrag even before a gesture");
    QCOMPARE(live.value(QStringLiteral("active")).toBool(), false);

    rpc(QStringLiteral("drag2d"),
        {{QStringLiteral("x"), 30.0}, {QStringLiteral("y"), 0.0},
         {QStringLiteral("to_x"), 32.54}, {QStringLiteral("to_y"), 0.0}});

    const QJsonObject last = ui().value(QStringLiteral("lastSchDrag")).toObject();
    QVERIFY2(last.contains(QStringLiteral("kind")),
             "query ui must publish lastSchDrag after the release");
    QCOMPARE(last.value(QStringLiteral("kind")).toString(), QStringLiteral("symbol"));
    QCOMPARE(last.value(QStringLiteral("target")).toString(), QStringLiteral("R1"));
    QCOMPARE(last.value(QStringLiteral("refused")).toBool(), false);
    // delta is published as {kind,target,delta,refused} — the card's contract.
    QVERIFY(last.value(QStringLiteral("delta")).toArray().size() == 2);
}

void TestSchDrag::aRefusedDragWritesNothingAndNamesTheReason()
{
    MainWindow window;
    window.show();
    // Two symbols touching pin-to-pin: moving R1 away would break that net.
    // The pure plan refuses BY NAME before anything is written.
    exec(QStringLiteral("SNAP OFF"));
    // A wire makes sideOf() answer Sheet (a sheet is recognised by its sch.*
    // tags); it sits far from the two parts so it changes no net.
    exec(QStringLiteral("WIRE 0,20 20,20"));
    exec(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    exec(QStringLiteral("SYMBOL R 10.16,0 0 NONE R2"));

    const QJsonArray before = entities();
    const qint64 id = insertIdOf(before, QStringLiteral("R1"));
    QVERIFY2(id > 0, "R1 must be on the sheet");
    const QJsonArray boxBefore = boundsOf(before, id);

    const QJsonObject reply =
        rpc(QStringLiteral("drag2d"),
            {{QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0},
             {QStringLiteral("to_x"), 50.0}, {QStringLiteral("to_y"), 0.0}});
    const QJsonObject report = reply.value(QStringLiteral("result"))
                                   .toObject()
                                   .value(QStringLiteral("lastSchDrag"))
                                   .toObject();
    QCOMPARE(report.value(QStringLiteral("refused")).toBool(), true);
    QCOMPARE(report.value(QStringLiteral("entities")).toInt(), 0);
    QCOMPARE(report.value(QStringLiteral("transactions")).toInt(), 0);
    const QString error = report.value(QStringLiteral("error")).toString();
    QVERIFY2(error.contains(QStringLiteral("refused")), qPrintable(error));
    QVERIFY2(error.contains(QStringLiteral("CHANGE the wiring")), qPrintable(error));
    QVERIFY(report.value(QStringLiteral("changedPins")).toArray().size() > 0);

    // Nothing was written: the symbol is still at its old bounds.
    const QJsonArray boxAfter = boundsOf(entities(), id);
    QVERIFY(qAbs(boxAfter.at(0).toDouble() - boxBefore.at(0).toDouble()) < 1e-9);
}

int main(int argc, char** argv)
{
    // A GUI proof must not need a screen (nor steal Lex's).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestSchDrag tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_sch_drag.moc"
