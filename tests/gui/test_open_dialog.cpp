// OUVRIR-FICHIER (t_a27ebb22) — File > Open dialog: start folder, readable
// places sidebar, path entry button/Ctrl+L, IPC state, and a real QFileDialog
// photograph (no exec()) under the vikiCAD dark theme.
//
// Every config store is redirected to a temporary directory (VIKICAD_RECENT,
// VIKICAD_DIALOG_DIRS): this harness never writes in ~/.config/VikiCAD.

#include <QtTest>

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QLocalSocket>
#include <QPixmap>
#include <QPushButton>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTreeView>

#include "FileDialog.h"
#include "MainWindow.h"
#include "TestIsolation.h"
#include "Theme.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "io/DialogDirs.h"
#include "io/NativeStore.h"
#include "io/RecentFiles.h"
#include "ipc/RpcServer.h"

using namespace viki;

namespace {

bool saveDrawing(const QString& path, double w)
{
    Document doc;
    doc.beginTransaction(QStringLiteral("dialog fixture"));
    doc.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{w, 0.0}));
    doc.commitTransaction();
    QString error;
    return NativeStore::save(doc, path, error);
}

} // namespace

class TestOpenDialog : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void queryUiPublishesOpenDialogStateAndPlaces();
    void queryOpenDialogIsTheDedicatedState();
    void realQtFileDialogOpensOnStartDirWithReadablePlaces();
    void realQtFileDialogSidebarNavigatesAndShowsGotoPath();
    void screenshotOfTheRealDialog();

private:
    QJsonObject rpc(const QString& method, const QJsonObject& params = {});
    QJsonObject openDialogState(); // `query openDialog`
    QStringList placeLabels(const QJsonObject& state);

    QTemporaryDir m_dir;
    QString m_docDir;
    QString m_otherDir;
    QString m_docFile;
    QString m_otherFile;
    QString m_recentPath;
    QString m_dialogDirsPath;
    QString m_home;
};

void TestOpenDialog::initTestCase()
{
    vikitest::isolateConfigStores(QStringLiteral("vikicad-gui-open-dialog-tests"));
    QVERIFY2(m_dir.isValid(), "temporary fixture directory");
    m_recentPath = m_dir.filePath(QStringLiteral("recent.json"));
    m_dialogDirsPath = m_dir.filePath(QStringLiteral("dialogdirs.json"));
    qputenv("VIKICAD_RECENT", m_recentPath.toLocal8Bit());
    qputenv("VIKICAD_DIALOG_DIRS", m_dialogDirsPath.toLocal8Bit());
    m_home = QDir::homePath();

    m_docDir = m_dir.filePath(QStringLiteral("boarddir"));
    m_otherDir = m_dir.filePath(QStringLiteral("otherdir"));
    QVERIFY(QDir().mkpath(m_docDir));
    QVERIFY(QDir().mkpath(m_otherDir));
    m_docFile = m_docDir + QStringLiteral("/board.vkd");
    m_otherFile = m_otherDir + QStringLiteral("/sheet.vkd");
    QVERIFY(saveDrawing(m_docFile, 10.0));
    QVERIFY(saveDrawing(m_otherFile, 20.0));
    // A few neighbours so the photograph shows a populated folder.
    for (const char* name : {"alpha.vkd", "bravo.vkd", "notes.txt"}) {
        QFile f(m_docDir + QLatin1Char('/') + QLatin1String(name));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("fixture\n");
    }
    // The production dark theme: the dialog proof must show the real look.
    viki::applyDarkTheme(*qApp);
}

QJsonObject TestOpenDialog::rpc(const QString& method, const QJsonObject& params)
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

QJsonObject TestOpenDialog::openDialogState()
{
    return rpc(QStringLiteral("query"),
               {{QStringLiteral("kind"), QStringLiteral("openDialog")}})
        .value(QStringLiteral("result"))
        .toObject();
}

QStringList TestOpenDialog::placeLabels(const QJsonObject& state)
{
    QStringList out;
    for (const QJsonValue& v : state.value(QStringLiteral("places")).toArray())
        out << v.toObject().value(QStringLiteral("label")).toString();
    return out;
}

void TestOpenDialog::queryUiPublishesOpenDialogStateAndPlaces()
{
    QFile::remove(m_recentPath);
    QFile::remove(m_dialogDirsPath);
    MainWindow window;
    window.show();

    // Open a real document: its folder becomes the File > Open start folder.
    const QJsonObject reply =
        rpc(QStringLiteral("open"), {{QStringLiteral("path"), m_docFile}});
    QVERIFY2(reply.contains(QStringLiteral("result")),
             qPrintable(QString::fromUtf8(
                 QJsonDocument(reply).toJson(QJsonDocument::Compact))));

    const QJsonObject ui =
        rpc(QStringLiteral("query"), {{QStringLiteral("kind"), QStringLiteral("ui")}})
            .value(QStringLiteral("result"))
            .toObject();
    const QJsonObject state = ui.value(QStringLiteral("openDialog")).toObject();
    QCOMPARE(state.value(QStringLiteral("kind")).toString(), QStringLiteral("open"));
    QCOMPARE(state.value(QStringLiteral("startDir")).toString(), m_docDir);
    QCOMPARE(state.value(QStringLiteral("docDir")).toString(), m_docDir);

    const QStringList labels = placeLabels(state);
    QVERIFY2(labels.contains(QStringLiteral("Accueil — %1").arg(m_home)),
             qPrintable(labels.join(QStringLiteral(" | "))));
    bool hasDoc = false;
    for (const QString& label : labels) {
        if (label.startsWith(QStringLiteral("Document — "))
            && label.endsWith(QStringLiteral("/boarddir")))
            hasDoc = true;
    }
    QVERIFY2(hasDoc, qPrintable(labels.join(QStringLiteral(" | "))));
    if (QFileInfo(QStringLiteral("/mnt/ssd120")).isDir()) {
        bool hasSsd120 = false;
        for (const QString& label : labels) {
            if (label == QStringLiteral("LSB — /mnt/ssd120"))
                hasSsd120 = true;
        }
        QVERIFY2(hasSsd120, qPrintable(labels.join(QStringLiteral(" | "))));
    }

    // The isolated recent.json (not ~/.config/VikiCAD) received the entry.
    QVERIFY(QFileInfo::exists(m_recentPath));
    RecentFiles isolated(m_recentPath);
    QVERIFY(isolated.load());
    QCOMPARE(int(isolated.entries().size()), 1);
    QCOMPARE(isolated.entries().front().path, QFileInfo(m_docFile).absoluteFilePath());
}

void TestOpenDialog::queryOpenDialogIsTheDedicatedState()
{
    QFile::remove(m_recentPath);
    QFile::remove(m_dialogDirsPath);
    // Pre-seed a remembered per-kind folder and MRU list the window reads at start.
    {
        DialogDirStore seed(m_dialogDirsPath);
        seed.remember(FileDialogKind::SaveAs, m_otherDir);
        seed.remember(FileDialogKind::Open, m_docDir);
        QVERIFY(seed.save());
    }
    MainWindow window;
    window.show();

    const QJsonObject state = openDialogState();
    QCOMPARE(state.value(QStringLiteral("startDir")).toString(), m_docDir);
    QCOMPARE(state.value(QStringLiteral("lastDir")).toString(), m_docDir);
    QCOMPARE(state.value(QStringLiteral("lastDirs")).toObject()
                 .value(QStringLiteral("save_as")).toString(),
             m_otherDir);
    QCOMPARE(state.value(QStringLiteral("recentDirs")).toArray().size(), 2);
    const QStringList labels = placeLabels(state);
    bool hasRecent = false;
    for (const QString& label : labels) {
        if (label.startsWith(QStringLiteral("Dernier dossier — ")))
            hasRecent = true;
    }
    QVERIFY2(hasRecent, qPrintable(labels.join(QStringLiteral(" | "))));
}

void TestOpenDialog::realQtFileDialogOpensOnStartDirWithReadablePlaces()
{
    QFile::remove(m_recentPath);
    QFile::remove(m_dialogDirsPath);
    DialogDirStore store(m_dialogDirsPath);
    store.remember(FileDialogKind::Open, m_docDir);
    RecentFiles rec(m_recentPath);
    rec.touch(m_otherFile); // most recent existing recent.json entry

    QFileDialog dialog;
    FileDialogRequest req;
    req.kind = FileDialogKind::Open;
    req.mode = FileDialogRequest::Mode::OpenFiles;
    req.title = QStringLiteral("Open drawing");
    req.filters = QStringLiteral("VikiCAD drawings (*.vkd);;All files (*)");
    const QString start =
        setupFileDialog(dialog, req, rec, store, m_docFile);
    QCOMPARE(start, m_docDir);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QCoreApplication::processEvents();

    // The real QFileDialog directory is the active document's folder.
    QCOMPARE(dialog.directory().absolutePath(), m_docDir);
    QVERIFY(dialog.testOption(QFileDialog::DontUseNativeDialog));

    // Sidebar URLs: the places passed through Qt's own sidebarUrls().
    const QList<QUrl> urls = dialog.sidebarUrls();
    QStringList urlPaths;
    for (const QUrl& u : urls)
        urlPaths << u.toLocalFile();
    QVERIFY2(urlPaths.contains(QDir::cleanPath(m_docDir)),
             qPrintable(urlPaths.join(QStringLiteral(" | "))));
    QVERIFY2(urlPaths.contains(QDir::cleanPath(m_home)),
             qPrintable(urlPaths.join(QStringLiteral(" | "))));
    if (QFileInfo(QStringLiteral("/mnt/ssd120")).isDir())
        QVERIFY2(urlPaths.contains(QStringLiteral("/mnt/ssd120")),
                 qPrintable(urlPaths.join(QStringLiteral(" | "))));

    // Readable labels painted by the places delegate (not just "ssd120").
    const QStringList labels = fileDialogSidebarLabels(dialog);
    QVERIFY2(labels.contains(QStringLiteral("Accueil — %1").arg(m_home)),
             qPrintable(labels.join(QStringLiteral(" | "))));
    bool hasDocLabel = false;
    for (const QString& label : labels) {
        if (label.startsWith(QStringLiteral("Document — "))
            && label.endsWith(QStringLiteral("/boarddir")))
            hasDocLabel = true;
    }
    QVERIFY2(hasDocLabel, qPrintable(labels.join(QStringLiteral(" | "))));
    if (QFileInfo(QStringLiteral("/mnt/ssd120")).isDir())
        QVERIFY2(labels.contains(QStringLiteral("LSB — /mnt/ssd120")),
                 qPrintable(labels.join(QStringLiteral(" | "))));

    // The sidebar is wide enough that the PLACE labels (the mounted volumes and
    // home) are not elided. Document/visited rows with a very long path are
    // capped and keep their full path in the tooltip.
    auto* sidebar = dialog.findChild<QListView*>(QStringLiteral("sidebar"));
    QVERIFY(sidebar);
    const QFontMetrics fm(sidebar->font());
    int widestPlace = 0;
    for (const QString& label : labels) {
        if (label.startsWith(QStringLiteral("LSB — "))
            || label.startsWith(QStringLiteral("MODELS — "))
            || label.startsWith(QStringLiteral("Media_and_Games_SSD — "))
            || label.startsWith(QStringLiteral("ssd240-data — "))
            || label.startsWith(QStringLiteral("Accueil — ")))
            widestPlace = qMax(widestPlace, fm.horizontalAdvance(label));
    }
    QVERIFY(widestPlace > 0);
    QVERIFY2(sidebar->minimumWidth() >= widestPlace,
             qPrintable(QStringLiteral("sidebar min %1 < widest place %2")
                            .arg(sidebar->minimumWidth())
                            .arg(widestPlace)));

    // The visible "Aller au chemin… (Ctrl+L)" button exists in the dialog.
    auto* go = dialog.findChild<QPushButton*>(QStringLiteral("gotoPathButton"));
    QVERIFY(go);
    QVERIFY(go->isVisible());
    QVERIFY(go->text().contains(QStringLiteral("Aller au chemin")));
    auto* edit = dialog.findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
    QVERIFY(edit);

    // Clicking it focuses the path entry pre-filled with the current folder.
    QTest::mouseClick(go, Qt::LeftButton);
    QCoreApplication::processEvents();
    QCOMPARE(edit->text(), dialog.directory().absolutePath() + QLatin1Char('/'));
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(edit));

    // Ctrl+L chord does the same (cleared text first).
    edit->clear();
    dialog.activateWindow();
    QTest::keyClick(&dialog, Qt::Key_L, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QCOMPARE(edit->text(), dialog.directory().absolutePath() + QLatin1Char('/'));
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(edit));
}

void TestOpenDialog::realQtFileDialogSidebarNavigatesAndShowsGotoPath()
{
    if (!QFileInfo(QStringLiteral("/mnt/models")).isDir())
        QSKIP("no /mnt/models mount on this machine (CI container)");
    QFile::remove(m_recentPath);
    QFile::remove(m_dialogDirsPath);
    DialogDirStore store(m_dialogDirsPath);
    RecentFiles rec(m_recentPath);

    QFileDialog dialog;
    FileDialogRequest req;
    req.kind = FileDialogKind::Open;
    req.mode = FileDialogRequest::Mode::OpenFile;
    req.title = QStringLiteral("Open drawing");
    setupFileDialog(dialog, req, rec, store, m_docFile);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QCoreApplication::processEvents();

    auto* sidebar = dialog.findChild<QListView*>(QStringLiteral("sidebar"));
    QVERIFY(sidebar);
    QAbstractItemModel* model = sidebar->model();
    int modelsRow = -1;
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->index(row, 0).data(Qt::UserRole + 1).toUrl().toLocalFile()
            == QStringLiteral("/mnt/models"))
            modelsRow = row;
    }
    QVERIFY2(modelsRow >= 0, "MODELS must be a sidebar place");

    // A click on the place row still navigates the dialog (Qt's own QUrlModel
    // plumbing is intact: only the item delegate paints the readable label).
    const QModelIndex idx = model->index(modelsRow, 0);
    const QRect rect = sidebar->visualRect(idx);
    QTest::mouseClick(sidebar->viewport(), Qt::LeftButton, Qt::NoModifier,
                      rect.center());
    QCoreApplication::processEvents();
    QCOMPARE(dialog.directory().absolutePath(), QStringLiteral("/mnt/models"));
}

void TestOpenDialog::screenshotOfTheRealDialog()
{
    const QByteArray shot = qgetenv("VIKICAD_DIALOG_SHOT");
    if (shot.isEmpty())
        QSKIP("VIKICAD_DIALOG_SHOT not set — screenshot handled by scripts/open-dialog-proof.sh");

    QFile::remove(m_recentPath);
    QFile::remove(m_dialogDirsPath);
    DialogDirStore store(m_dialogDirsPath);
    RecentFiles rec(m_recentPath);
    // VIKICAD_DIALOG_SHOT_DOC lets the proof point the dialog at a real disk
    // (e.g. /mnt/ssd120/LSB/x.vkd) so the capture shows the HD's own files.
    const QString shotDoc = QString::fromUtf8(qgetenv("VIKICAD_DIALOG_SHOT_DOC"));
    const QString docPath = shotDoc.isEmpty() ? m_docFile : shotDoc;

    QFileDialog dialog;
    FileDialogRequest req;
    req.kind = FileDialogKind::Open;
    req.mode = FileDialogRequest::Mode::OpenFiles;
    req.title = QStringLiteral("Open drawing");
    req.filters = QStringLiteral(
        "All supported (*.vkd *.dxf *.dwg *.step *.stp *.stl *.brd *.sch "
        "*.pcbdoc *.schdoc *.gtl *.gbl *.gts *.gbs *.txt *.drl);;"
        "VikiCAD drawings (*.vkd);;All files (*)");
    setupFileDialog(dialog, req, rec, store, docPath);
    dialog.resize(1120, 700);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    // QFileSystemModel populates on its own thread: wait (bounded) for the
    // file list to show rows so the photograph is a populated folder.
    auto* tree = dialog.findChild<QTreeView*>(QStringLiteral("treeView"));
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 4000) {
        QCoreApplication::processEvents();
        if (tree && tree->model() && tree->model()->rowCount(tree->rootIndex()) > 0)
            break;
        QTest::qWait(50);
    }
    QCoreApplication::processEvents();
    QVERIFY(tree);
    QVERIFY2(tree->model()->rowCount(tree->rootIndex()) > 0,
             "the photographed folder must show its files");
    const QPixmap pm = dialog.grab();
    QVERIFY(!pm.isNull());
    const QString shotPath = QString::fromUtf8(shot);
    QVERIFY(QDir().mkpath(QFileInfo(shotPath).absolutePath()));
    QVERIFY2(pm.save(shotPath), qPrintable(shotPath));
    qInfo("dialog screenshot saved: %s (%dx%d)", shot.constData(), pm.width(),
          pm.height());
}

QTEST_MAIN(TestOpenDialog)
#include "test_open_dialog.moc"
