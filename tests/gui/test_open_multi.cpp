// t_bd5a0302 — File > Open with SEVERAL files: routed by CONTENT, never by
// CARDINALITY, and no modal anywhere under a file picker.
//
// The crash this card repairs was measured, not guessed: `coredumpctl info
// 3246119` (2026-12-06 14:53:12, build/release/gui/vikicad) shows
// KJob::kill <- libKF6KIOGui <- QDialog::exec <- MainWindow::loadGerberKitFiles
// <- MainWindow::openFile. Lex had picked TWO DOCUMENTS (a .vkd and a .SchDoc);
// openPaths() sent any selection of size > 1 to the Gerber kit importer, which
// refused, and the QMessageBox raised right after the (native, KIO-backed) file
// dialog ran its event loop over a job whose owner had just been destroyed.
//
// This harness builds the REAL MainWindow and drives the verbs an agent uses, so
// each claim is read from the window's own state:
//
//   (a) native dialogs are OFF at startup (Qt::AA_DontUseNativeDialogs) — the
//       KIO job the crash killed cannot exist at all;
//   (b) two DOCUMENTS -> two tabs, in selection order, nothing replaced;
//   (c) three Gerber files -> ONE tab, one layer per file (unchanged contract);
//   (d) a mixed selection -> the good document opens, the bad member is REFUSED
//       BY NAME in the command bar and the open document is intact — no modal;
//   (e) a .txt that is not a drill file does not turn a Gerber selection into a
//       kit: the gate is the content sniff, not the suffix table.

#include <QtTest>

#include <QApplication>
#include <QDir>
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

bool writeFile(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(data) == data.size();
}

// A drawing with ONE line: the entity count is what "nothing was replaced"
// measures.
bool saveDrawing(const QString& path, bool pcbTags = false)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("open-multi fixture"));
    if (pcbTags) {
        auto pad = std::make_unique<CircleEntity>(Vec2d{0.0, 0.0}, 0.5);
        pad->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
        pad->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("R1"));
        pad->setExtraValue(QStringLiteral("pcb.pad"), QStringLiteral("1"));
        pad->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
        doc.addEntity(std::move(pad));
    } else {
        doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}));
    }
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

// Minimal RS-274X (mm, 2.4) with one 10 mm dark draw — the shape the core kit
// tests use, so these fixtures are known-good.
QByteArray simpleGerber(const QByteArray& comment = "synthetic kit layer")
{
    return "G04 " + comment + "*\n"
           "%FSLAX24Y24*%\n"
           "%MOMM*%\n"
           "G01*\n"
           "%ADD10C,0.2*%\n"
           "D10*\n"
           "X0Y0D02*\n"
           "X100000Y0D01*\n"
           "M02*\n";
}

} // namespace

class TestOpenMulti : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void nativeDialogsAreDisabledAtStartup();
    void twoDocumentsOpenAsTwoTabs();
    void aRealSheetOpensBesideABoard();
    void fabSelectionIsOneKit();
    void mixedSelectionNamesTheRefusal();
    void fabSuffixIsNotTheOpenGate();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject ui();
    QJsonArray tabs();
    int activeTab();
    QStringList commandLog();
    int entityCount();
    int layerCount();

    QTemporaryDir m_dir;
    QString m_board;
    QString m_sheet;
    QString m_drawing;
    QString m_gtl;
    QString m_gbl;
    QString m_gts;
    QString m_junk;
};

void TestOpenMulti::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-open-multi-tests"));
    QVERIFY2(m_dir.isValid(), "temporary fixture directory");
    // Its OWN socket: a test must never drive (nor collide with) Lex's GUI nor
    // another worker's harness on the same machine.
    qputenv("VIKICAD_SOCKET",
            QStringLiteral("vikicad-open-multi-tests-%1")
                .arg(QCoreApplication::applicationPid())
                .toLocal8Bit());

    m_board = m_dir.filePath(QStringLiteral("board.vkd"));
    m_sheet = m_dir.filePath(QStringLiteral("sheet.vkd"));
    m_drawing = m_dir.filePath(QStringLiteral("drawing.vkd"));
    m_gtl = m_dir.filePath(QStringLiteral("kit.GTL"));
    m_gbl = m_dir.filePath(QStringLiteral("kit.GBL"));
    m_gts = m_dir.filePath(QStringLiteral("kit.GTS"));
    m_junk = m_dir.filePath(QStringLiteral("notes.xyz"));

    QVERIFY(saveDrawing(m_board, /*pcbTags=*/true));
    QVERIFY(saveDrawing(m_sheet));
    QVERIFY(saveDrawing(m_drawing));
    QVERIFY(writeFile(m_gtl, simpleGerber("top")));
    QVERIFY(writeFile(m_gbl, simpleGerber("bottom")));
    QVERIFY(writeFile(m_gts, simpleGerber("soldermask")));
    QVERIFY(writeFile(m_junk, QByteArray("not a CAD file\n")));
}

QJsonObject TestOpenMulti::rpc(const QString& method, const QJsonObject& params)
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

QJsonObject TestOpenMulti::ui()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QJsonArray TestOpenMulti::tabs() { return ui().value(QStringLiteral("tabs")).toArray(); }
int TestOpenMulti::activeTab() { return ui().value(QStringLiteral("activeTab")).toInt(-1); }

QStringList TestOpenMulti::commandLog()
{
    QStringList out;
    for (const QJsonValue v : ui().value(QStringLiteral("log")).toArray())
        out << v.toString();
    return out;
}

int TestOpenMulti::entityCount()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("entities")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("count"))
        .toInt();
}

int TestOpenMulti::layerCount()
{
    return rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("layers")}})
        .value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("layers"))
        .toArray()
        .size();
}

// (a) The property that puts the KIO crash out of reach. Qt consults it before
// delegating a QFileDialog to the platform theme, so a window that has it set
// can never own the job that died in coredump 3246119.
void TestOpenMulti::nativeDialogsAreDisabledAtStartup()
{
    MainWindow window; // the whole startup path a GUI test can walk
    window.show();
    QVERIFY2(QApplication::testAttribute(Qt::AA_DontUseNativeDialogs),
             "the window must disable native file dialogs (coredump 3246119)");
    // And no modal is up: a modal here would block THIS function forever, so a
    // passing test is already the proof — this names it.
    QCOMPARE(QApplication::activeModalWidget(), nullptr);
}

// (b) Two DOCUMENTS = two tabs, in selection order, nothing replaced. This is
// Lex's gesture: « je ne peux pas ouvrir deux fichiers en même temps ».
void TestOpenMulti::twoDocumentsOpenAsTwoTabs()
{
    MainWindow window;
    window.show();
    QCOMPARE(tabs().size(), 1); // the window always holds one (untitled) document
    const int baseline = entityCount();
    QCOMPARE(baseline, 0);

    QVERIFY2(window.openPaths({m_drawing, m_sheet}),
             qPrintable(commandLog().join(QStringLiteral(" | "))));
    QCOMPARE(tabs().size(), 3); // untitled + 2 documents
    QCOMPARE(activeTab(), 2);

    const QJsonArray list = tabs();
    QCOMPARE(list.at(0).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("untitled"));
    QCOMPARE(list.at(1).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("drawing.vkd"));
    QCOMPARE(list.at(1).toObject().value(QStringLiteral("path")).toString(), m_drawing);
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("sheet.vkd"));
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("path")).toString(), m_sheet);
    // The document that was open is INTACT: its tab still holds its own (empty)
    // document, not the last file that was opened over it.
    QCOMPARE(entityCount(), 1);
    QVERIFY(rpc(QStringLiteral("tab"),
                {{QStringLiteral("action"), QStringLiteral("activate")},
                 {QStringLiteral("index"), 0}})
                .contains(QStringLiteral("result")));
    QCOMPARE(entityCount(), baseline);
}

// (b bis) The exact pair from the crash report: a .vkd + a real Altium .SchDoc.
// The SchDoc lives in Lex's vault; the case names that dependency instead of
// pretending to prove it with a synthetic .vkd.
void TestOpenMulti::aRealSheetOpensBesideABoard()
{
    const QString schDoc =
        QDir::homePath() + QStringLiteral("/computer/sch-ref/S5M0PCBA1.SchDoc");
    if (!QFileInfo::exists(schDoc))
        QSKIP("S5M0PCBA1.SchDoc absent (~/computer/sch-ref) — vault not mounted here");

    MainWindow window;
    window.show();
    QVERIFY2(window.openPaths({m_board, schDoc}),
             qPrintable(commandLog().join(QStringLiteral(" | "))));
    QCOMPARE(tabs().size(), 3);
    QCOMPARE(activeTab(), 2);
    const QJsonArray list = tabs();
    QCOMPARE(list.at(1).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("board.vkd"));
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("title")).toString(),
             QStringLiteral("S5M0PCBA1.SchDoc"));
    // Both are real documents, not one kit: the sheet tab carries its own side.
    QCOMPARE(list.at(2).toObject().value(QStringLiteral("mode")).toString(),
             QStringLiteral("schematic"));
    QVERIFY2(list.at(2).toObject().value(QStringLiteral("entities")).toInt() > 0,
             qPrintable(QString::fromUtf8(
                 QJsonDocument(list.at(2).toObject()).toJson(QJsonDocument::Compact))));
}

// (c) A fab SELECTION is still ONE document: one layer per file, one undo step.
void TestOpenMulti::fabSelectionIsOneKit()
{
    MainWindow window;
    window.show();
    QVERIFY2(window.openPaths({m_gtl, m_gbl, m_gts}),
             qPrintable(commandLog().join(QStringLiteral(" | "))));
    QCOMPARE(tabs().size(), 2); // untitled + the kit
    QCOMPARE(activeTab(), 1);
    QCOMPARE(layerCount(), 3);
    const QStringList log = commandLog();
    QVERIFY2(log.filter(QStringLiteral("Gerber kit: 3 file(s)")).size() == 1,
             qPrintable(log.join(QStringLiteral(" | "))));
}

// (d) One bad member does not cancel the good one, and the refusal is NAMED in
// the command bar — that is the exact gesture that used to raise the modal and
// crash. A modal here would block this test; the assertions name what a reader
// must find afterwards.
void TestOpenMulti::mixedSelectionNamesTheRefusal()
{
    MainWindow window;
    window.show();
    QVERIFY(window.openPaths({m_drawing})); // a document is open (1 entity)
    QCOMPARE(activeTab(), 1);
    const int drawingEntities = entityCount();
    QCOMPARE(drawingEntities, 1);

    // The gesture: one openable document + one file nothing can read.
    QVERIFY2(window.openPaths({m_board, m_junk}),
             qPrintable(commandLog().join(QStringLiteral(" | "))));
    QCOMPARE(QApplication::activeModalWidget(), nullptr);
    QCOMPARE(tabs().size(), 3); // drawing + board + the refused member added NOTHING
    QCOMPARE(activeTab(), 2);

    const QString log = commandLog().join(QStringLiteral(" | "));
    QVERIFY2(log.contains(QStringLiteral("notes.xyz")), qPrintable(log));
    QVERIFY2(log.contains(QStringLiteral("unsupported file type:")), qPrintable(log));

    // The document that was in front is intact — same tab, same entities.
    QVERIFY(rpc(QStringLiteral("tab"),
                {{QStringLiteral("action"), QStringLiteral("activate")},
                 {QStringLiteral("index"), 1}})
                .contains(QStringLiteral("result")));
    QCOMPARE(entityCount(), drawingEntities);
}

// (e) The suffix table is NOT the gate: a .txt that is not a drill report must
// not drag a Gerber selection into the kit importer (which would refuse the
// whole lot). Content decides: the GTL opens as a one-file kit, the .txt is
// refused by name.
void TestOpenMulti::fabSuffixIsNotTheOpenGate()
{
    const QString notes = m_dir.filePath(QStringLiteral("notes.txt"));
    QVERIFY(writeFile(notes, QByteArray("shopping list: solder, flux\n")));

    MainWindow window;
    window.show();
    QVERIFY2(window.openPaths({m_gtl, notes}),
             qPrintable(commandLog().join(QStringLiteral(" | "))));
    QCOMPARE(QApplication::activeModalWidget(), nullptr);
    QCOMPARE(tabs().size(), 2); // untitled + the one-file kit
    QCOMPARE(activeTab(), 1);
    const QString log = commandLog().join(QStringLiteral(" | "));
    QVERIFY2(log.contains(QStringLiteral("notes.txt")), qPrintable(log));
    QVERIFY2(!log.contains(QStringLiteral("Gerber kit import failed")), qPrintable(log));
}

int main(int argc, char** argv)
{
    // A GUI proof must not need a screen (nor steal Lex's).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestOpenMulti tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_open_multi.moc"
