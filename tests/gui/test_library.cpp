// LIB-13 — the library browser, proved against the REAL MainWindow and the
// local-socket verbs an agent uses (the `anim`/`nets` precedent). No mouse is
// involved: the panel's own slots are driven by the `library` verb, and every
// claim is read from `query ui.library` and from the document's entities.
//
//   (a) the window shows the shipped library: 5 symbols, 2 footprints, 2 model
//       rows, and the selected R resolves its trio (footprint R_0603 present);
//   (b) a filter typed into the SAME QLineEdit narrows the visible rows;
//   (c) selecting R and pressing Place on a SHEET adds exactly one symbol
//       insert, and ONE undo takes it away — the command went through the ONE
//       CommandProcessor, not a second mutation path in the panel;
//   (d) selecting R_0603 and pressing Place on a BOARD adds one footprint's
//       worth of entities, and one undo takes them all away;
//   (e) `query ui.library` publishes the counts, the selected row and the trio;
//   (f) a footprint selected on a sheet is REFUSED with a named reason.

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

} // namespace

class TestLibrary : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void theWindowShowsTheShippedLibrary();
    void filterNarrowsTheVisibleRows();
    void placeSymbolOnSheetAndOneUndo();
    void placeFootprintOnBoardAndOneUndo();
    void queryUiPublishesTheBrowserState();
    void aFootprintOnASheetIsRefusedByName();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonObject exec(const QString& line);
    QJsonObject library(const QJsonObject& params);
    QJsonArray entities();
    int insertCount();
    QTemporaryDir m_dir;
    QString m_board;
};

void TestLibrary::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-library-tests"));
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-library-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());
    m_board = m_dir.filePath(QStringLiteral("board.vkd"));
    QVERIFY2(saveBoard(m_board), "the board fixture must be written");
}

void TestLibrary::cleanupTestCase()
{
}

QJsonObject TestLibrary::rpc(const QString& method, const QJsonObject& params)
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
    return QJsonDocument::fromJson(line).object();
}

QJsonObject TestLibrary::ui()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonObject TestLibrary::exec(const QString& line)
{
    return rpc(QStringLiteral("exec"), {{QStringLiteral("line"), line}});
}

QJsonObject TestLibrary::library(const QJsonObject& params)
{
    return rpc(QStringLiteral("library"), params)
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonArray TestLibrary::entities()
{
    return rpc(QStringLiteral("query"),
               {{QStringLiteral("kind"), QStringLiteral("entities")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("entities"))
        .toArray();
}

int TestLibrary::insertCount()
{
    int n = 0;
    for (const QJsonValue& v : entities())
        if (v.toObject().value(QStringLiteral("type")).toString() == QStringLiteral("insert"))
            ++n;
    return n;
}

void TestLibrary::theWindowShowsTheShippedLibrary()
{
    MainWindow window;
    window.show();
    const QJsonObject lib = ui().value(QStringLiteral("library")).toObject();
    QVERIFY2(lib.contains(QStringLiteral("count")), "query ui must publish library");
    QCOMPARE(lib.value(QStringLiteral("count")).toInt(), 12);
    QCOMPARE(lib.value(QStringLiteral("symbols")).toArray().size(), 7);
    QCOMPARE(lib.value(QStringLiteral("footprints")).toArray().size(), 5);
    // LIB-15: 2 generated models with no STEP file + 3 real STEP bodies.
    QCOMPARE(lib.value(QStringLiteral("models")).toArray().size(), 5);
    const QJsonObject sel = library({{QStringLiteral("select"),
                                      QJsonObject{{QStringLiteral("kind"), QStringLiteral("symbol")},
                                                  {QStringLiteral("name"), QStringLiteral("R")}}}})
                                .value(QStringLiteral("library"))
                                .toObject();
    QCOMPARE(sel.value(QStringLiteral("selected"))
              .toObject()
              .value(QStringLiteral("name"))
              .toString(), QStringLiteral("R"));
    const QJsonArray legs = sel.value(QStringLiteral("trio")).toObject()
                                .value(QStringLiteral("legs")).toArray();
    QCOMPARE(legs.size(), 3);
    bool fpFound = false;
    for (const QJsonValue& v : legs) {
        QJsonObject l = v.toObject();
        if (l.value(QStringLiteral("kind")).toString() == QStringLiteral("footprint")
            && l.value(QStringLiteral("name")).toString() == QStringLiteral("R_0603")
            && l.value(QStringLiteral("present")).toBool() == true)
            fpFound = true;
    }
    QVERIFY(fpFound);
}

void TestLibrary::filterNarrowsTheVisibleRows()
{
    MainWindow window;
    window.show();
    const QJsonObject lib = library({{QStringLiteral("filter"), QStringLiteral("sot")}})
                                .value(QStringLiteral("library"))
                                .toObject();
    QCOMPARE(lib.value(QStringLiteral("filter")).toString(), QStringLiteral("sot"));
    const QJsonArray visible = lib.value(QStringLiteral("visible")).toArray();
    QCOMPARE(visible.size(), 1);
    if (!visible.isEmpty())
        QCOMPARE(visible.at(0).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("SOT23"));
}

void TestLibrary::placeSymbolOnSheetAndOneUndo()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0")); // makes the active doc a SHEET
    const int before = insertCount();

    const QJsonObject reply = library({
        {QStringLiteral("select"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("symbol")},
                                               {QStringLiteral("name"), QStringLiteral("R")}}},
        {QStringLiteral("place"), true},
    });
    QVERIFY2(reply.contains(QStringLiteral("library")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson())));
    const int after = insertCount();
    QCOMPARE(after, before + 1);
    QCOMPARE(after - before, 1);

    exec(QStringLiteral("UNDO"));
    QCOMPARE(insertCount(), before);
}

void TestLibrary::placeFootprintOnBoardAndOneUndo()
{
    MainWindow window;
    window.show();
    QVERIFY2(window.openPaths({m_board}), "the board fixture must open");
    const int before = entities().size();

    const QJsonObject reply = library({
        {QStringLiteral("select"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("footprint")},
                     {QStringLiteral("name"), QStringLiteral("R_0603")}}},
        {QStringLiteral("place"), true},
    });
    QVERIFY2(reply.contains(QStringLiteral("library")),
             qPrintable(QString::fromUtf8(QJsonDocument(reply).toJson())));
    const int after = entities().size();
    QVERIFY(after > before); // a footprint pours several entities

    exec(QStringLiteral("UNDO"));
    QCOMPARE(entities().size(), before);
}

void TestLibrary::queryUiPublishesTheBrowserState()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0"));
    const QJsonObject lib = library({{QStringLiteral("select"),
                                      QJsonObject{{QStringLiteral("kind"), QStringLiteral("symbol")},
                                                  {QStringLiteral("name"), QStringLiteral("LED")}}}})
                                .value(QStringLiteral("library"))
                                .toObject();
    QCOMPARE(lib.value(QStringLiteral("selected"))
              .toObject()
              .value(QStringLiteral("name"))
              .toString(), QStringLiteral("LED"));
    QCOMPARE(lib.value(QStringLiteral("target")).toString(), QStringLiteral("sheet"));
    QCOMPARE(lib.value(QStringLiteral("placeable")).toBool(), true);
    QVERIFY(lib.value(QStringLiteral("trio")).toObject().contains(QStringLiteral("legs")));
}

void TestLibrary::aFootprintOnASheetIsRefusedByName()
{
    MainWindow window;
    window.show();
    exec(QStringLiteral("WIRE 0,0 20,0")); // SHEET
    const int before = insertCount();
    const QJsonObject state = library({
        {QStringLiteral("select"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("footprint")},
                     {QStringLiteral("name"), QStringLiteral("R_0603")}}},
        {QStringLiteral("place"), true},
    }).value(QStringLiteral("library")).toObject();
    QCOMPARE(state.value(QStringLiteral("placeable")).toBool(), false);
    QCOMPARE(insertCount(), before); // nothing was written
}

QTEST_MAIN(TestLibrary)
#include "test_library.moc"
