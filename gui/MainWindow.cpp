#include "MainWindow.h"

#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QRegularExpression>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QSysInfo>
#include <QLabel>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPixmap>
#include <QPoint>
#include <QStatusBar>
#include <QApplication>
#include <QLineEdit>
#include <QShortcut>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QTabWidget>
#include <QTabBar>
#include <QLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "Version.h"
#include "canvas/CanvasWidget.h"
#include "cmd/Keymap.h"
#include "doc/NewDocument.h"
#ifdef VIKICAD_HAS_DXF
#include "io/DwgExporter.h"
#include "io/DxfExporter.h"
#include "io/DxfImporter.h"
#include "io/EagleImporter.h"
#endif
#include "io/ClipboardIo.h"
#include "io/ExcellonWriter.h"
#include "io/FileOpen.h"
#include "io/GerberKit.h"
#include "io/GerberKitWriter.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/SchDocIo.h"
#include "io/ObjIo.h"
#include "io/StepIo.h"
#include "io/StlIo.h"
#include "io/QueryJson.h"
#include "ipc/RpcServer.h"
#include "occview/OcctViewWidget.h"
#include "pcb/CrossSelect.h"
#include "render/HitTest.h"
#include "panels/AssemblyPanel.h"
#include "panels/CommandBar.h"
#include "panels/BoardSetupPanel.h"
#include "panels/LayerPanel.h"
#include "panels/DrcPanel.h"
#include "panels/NetPanel.h"
#include "panels/LibraryPanel.h"
#include "panels/PasserellePanel.h"
#include "panels/RuleInspectorPanel.h"
#include "panels/PropertiesPanel.h"
#include "pcb/Inspect.h"
#include "query/Mask.h"
#include "panels/TimelinePanel.h"
#include "solid/FeatureParams.h"
#include "solid/SolidEntity.h"
#include "solid/SolidOps.h"

#include <QFileInfo>
#include "panels/ToolPanels.h"

namespace viki {
namespace {

// COPYCLIP/PASTECLIP transport over the real system clipboard, under the
// VikiCAD MIME type — this is what lets entities travel between two running
// VikiCAD windows. Headless front ends leave the hook unset and fall back
// to the process-local buffer.
class SystemClipboardHook : public ClipboardHook {
public:
    void setData(const QByteArray& bytes) override
    {
        auto* mime = new QMimeData; // the clipboard takes ownership
        mime->setData(QLatin1String(kClipboardMimeType), bytes);
        QGuiApplication::clipboard()->setMimeData(mime);
    }
    QByteArray data() const override
    {
        const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
        return mime ? mime->data(QLatin1String(kClipboardMimeType)) : QByteArray();
    }
};

SystemClipboardHook& systemClipboardHook()
{
    static SystemClipboardHook hook;
    return hook;
}

// t_59a9787d — THE DROP GATE. The same set of paths loadFile() dispatches on
// (the card's "même table d'extensions"): a DIRECTORY is a Gerber kit, the known
// suffixes go to their importer, and a fab file under any other extension is
// recognized by its content (the same sniff loadFile() falls back on). Anything
// else is not a drop this window can honour, so the drag cursor says "no"
// instead of promising a load that would end in "unsupported file type".
bool pathLooksOpenable(const QString& path)
{
    if (path.isEmpty())
        return false;
    if (QFileInfo(path).isDir())
        return true;
    static const char* const kSuffixes[] = {
        ".vkd",  ".dxf", ".dwg",  ".step", ".stp", ".igs", ".iges", ".stl",
        ".brd",  ".sch", ".lbr",  ".pcbdoc", ".schdoc",
        // Fabrication outputs: one layer per file, or a drill report (.txt).
        ".gtl",  ".gbl", ".gts",  ".gbs", ".gto", ".gbo", ".gtp", ".gbp",
        ".gko",  ".gm1", ".gm13", ".gm15", ".gm16", ".gpt", ".gpb",
        ".gbr",  ".txt", ".drl",  ".tap",
    };
    for (const char* suffix : kSuffixes)
        if (path.endsWith(QLatin1String(suffix), Qt::CaseInsensitive))
            return true;
    return looksLikeGerberOrExcellon(path);
}

// The LOCAL paths a drag payload carries. A remote URL (http, ftp) is not a file
// this process can open, so it is not part of the list.
QStringList localPathsFromMime(const QMimeData* mime)
{
    QStringList paths;
    if (!mime || !mime->hasUrls())
        return paths;
    for (const QUrl& url : mime->urls()) {
        const QString local = url.toLocalFile();
        if (url.isLocalFile() && !local.isEmpty() && !paths.contains(local))
            paths << local;
    }
    return paths;
}

} // namespace

MainWindow::MainWindow()
{
    // t_bd5a0302 — NO NATIVE FILE DIALOGS, ever: that is the property that puts
    // the KIO crash (coredump 3246119) out of reach. It belongs to the WINDOW,
    // not only to gui/main.cpp, because every GUI test binary builds a
    // MainWindow without going through that file — and the card's proof asserts
    // the attribute is true once the window exists. gui/main.cpp sets it too,
    // before QApplication, so no dialog can be created ahead of the window.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    resize(1400, 860);
    // t_59a9787d — accept drops on the whole window. Qt refuses a drop on a
    // widget that never called this, which is why "le drag-drop … ça marche
    // juste pas" for every format: the release went nowhere.
    setAcceptDrops(true);

    m_canvas = new CanvasWidget(this);
    m_viewStack = new QStackedWidget(this);
    m_viewStack->addWidget(m_canvas);
    // t_f8cdf536 — the DOCUMENT TABS, above the pane stack. Lex: « je ne peux
    // pas ouvrir deux fichiers en même temps ». ONE bar for the window: every
    // document shares this canvas (that is what keeps the panels and the 162
    // m_doc references single), so a tab switches WHAT the stack shows instead
    // of owning a widget — a QTabWidget needs one page widget per tab, which a
    // shared canvas cannot give. Same signals, same surface. Hidden while a
    // single document is open: there is nothing to navigate between, and every
    // existing single-document capture keeps the geometry it was validated at.
    m_docTabBar = new QTabBar(this);
    m_docTabBar->setObjectName(QStringLiteral("docTabBar"));
    m_docTabBar->setDocumentMode(true);
    m_docTabBar->setExpanding(false);
    m_docTabBar->setMovable(false);
    m_docTabBar->setTabsClosable(true);
    m_docTabBar->setElideMode(Qt::ElideMiddle);
    m_docTabBar->setUsesScrollButtons(true);
    m_docTabBar->setVisible(false);
    m_docTabBar->setToolTip(
        QStringLiteral("Documents ouverts — Ctrl+Tab / Ctrl+Shift+Tab pour passer "
                       "d'un onglet à l'autre, Ctrl+F4 pour fermer (combinaisons "
                       "Altium, table core/cmd/Keymap.cpp)"));
    connect(m_docTabBar, &QTabBar::currentChanged, this, [this](int index) {
        if (index >= 0 && index != m_activeTab) {
            activateTab(index);
            // t_1e902acf — clicking a tab re-opens (uses) that document.
            recordActiveTabUse();
        }
    });
    connect(m_docTabBar, &QTabBar::tabCloseRequested, this,
            [this](int index) { closeTab(index, /*interactive=*/true); });
    auto* viewHost = new QWidget(this);
    auto* viewLayout = new QVBoxLayout(viewHost);
    viewLayout->setContentsMargins(0, 0, 0, 0);
    viewLayout->setSpacing(0);
    viewLayout->addWidget(m_docTabBar);
    viewLayout->addWidget(m_viewStack, 1);
    // The OCCT view (a native window) is created lazily on the first 3D
    // toggle so no native subsurface exists during plain 2D work.
    // E5: the central area is a splitter so the OTHER side of the link (the
    // schematic beside the board) can sit next to the document being edited.
    // The companion pane only exists once a companion is opened.
    m_split = new QSplitter(Qt::Horizontal, this);
    m_split->setObjectName(QStringLiteral("linkSplit"));
    m_split->setChildrenCollapsible(false);
    m_split->addWidget(viewHost);
    setCentralWidget(m_split);

    m_commandBar = new CommandBar(this);
    auto* commandDock = new QDockWidget(QStringLiteral("Command"), this);
    commandDock->setObjectName(QStringLiteral("commandDock"));
    commandDock->setWidget(m_commandBar);
    commandDock->setFeatures(QDockWidget::DockWidgetMovable |
                             QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::BottomDockWidgetArea, commandDock);

    m_layerPanel = new LayerPanel(this);
    auto* layerDock = new QDockWidget(QStringLiteral("Layers"), this);
    layerDock->setObjectName(QStringLiteral("layerDock"));
    layerDock->setWidget(m_layerPanel);
    layerDock->setFeatures(QDockWidget::DockWidgetMovable |
                           QDockWidget::DockWidgetFloatable |
                           QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, layerDock);

    m_propsPanel = new PropertiesPanel(this);
    auto* propsDock = new QDockWidget(QStringLiteral("Properties"), this);
    propsDock->setObjectName(QStringLiteral("propsDock"));
    propsDock->setWidget(m_propsPanel);
    propsDock->setFeatures(QDockWidget::DockWidgetMovable |
                           QDockWidget::DockWidgetFloatable |
                           QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, propsDock);

    m_assemblyPanel = new AssemblyPanel(this);
    auto* asmDock = new QDockWidget(QStringLiteral("Assembly"), this);
    asmDock->setObjectName(QStringLiteral("assemblyDock"));
    asmDock->setWidget(m_assemblyPanel);
    asmDock->setFeatures(QDockWidget::DockWidgetMovable |
                         QDockWidget::DockWidgetFloatable |
                         QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, asmDock);

    // E4 — Board Setup (the design model: stack, classes, rule sets, clearance
    // matrix, schematic directives) and the EFFECTIVE RULES inspector. Both read
    // the document; every edit they offer is submitted as the command line's own
    // command through the shared processor, so a gesture is one transaction and
    // one UNDO.
    m_boardSetupPanel = new BoardSetupPanel(this);
    auto* boardDock = new QDockWidget(QStringLiteral("Board Setup"), this);
    boardDock->setObjectName(QStringLiteral("boardSetupDock"));
    boardDock->setWidget(m_boardSetupPanel);
    boardDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable
                           | QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, boardDock);

    m_ruleInspectorPanel = new RuleInspectorPanel(this);
    auto* inspectorDock = new QDockWidget(QStringLiteral("Effective rules"), this);
    inspectorDock->setObjectName(QStringLiteral("ruleInspectorDock"));
    inspectorDock->setWidget(m_ruleInspectorPanel);
    inspectorDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable
                               | QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock);

    // The right-side panels stack as TABS of one dock area instead of piling on
    // top of each other; each can still be floated/closed on its own. Properties
    // in front by default.
    // M10 — the Nets tree and the clickable DRC list. Same dock area, one more
    // tab each: the tree is something you keep open while drawing, not a dialog.
    m_netPanel = new NetPanel(this);
    auto* netDock = new QDockWidget(QStringLiteral("Nets"), this);
    netDock->setObjectName(QStringLiteral("netDock"));
    netDock->setWidget(m_netPanel);
    netDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
                         QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, netDock);

    m_drcPanel = new DrcPanel(this);
    auto* drcDock = new QDockWidget(QStringLiteral("DRC"), this);
    drcDock->setObjectName(QStringLiteral("drcDock"));
    drcDock->setWidget(m_drcPanel);
    drcDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
                         QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, drcDock);

    // LIB-13 — the native library browser: symbols, footprints and 3D models,
    // with the trio and a Place button that goes through the ONE processor.
    m_libraryPanel = new LibraryPanel(this);
    auto* libraryDock = new QDockWidget(QStringLiteral("Library"), this);
    libraryDock->setObjectName(QStringLiteral("libraryDock"));
    libraryDock->setWidget(m_libraryPanel);
    libraryDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
                             QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, libraryDock);

    tabifyDockWidget(layerDock, propsDock);
    tabifyDockWidget(propsDock, asmDock);
    tabifyDockWidget(asmDock, boardDock);
    tabifyDockWidget(boardDock, inspectorDock);
    tabifyDockWidget(inspectorDock, netDock);
    tabifyDockWidget(netDock, drcDock);
    tabifyDockWidget(drcDock, libraryDock);

    // PASSERELLE (t_45cbcfde) — a session with the dessinateur agent from INSIDE
    // the window: live context block, commands through the ONE CommandProcessor
    // (undoable), and GitHub issues on Tcherditkothir/vikiCAD. One more tab of
    // the right dock strip, so the `right docks tabified (subset)` invariant holds.
    m_passerellePanel = new PasserellePanel(this);
    auto* passerelleDock = new QDockWidget(QStringLiteral("Passerelle"), this);
    passerelleDock->setObjectName(QStringLiteral("passerelleDock"));
    passerelleDock->setWidget(m_passerellePanel);
    passerelleDock->setFeatures(QDockWidget::DockWidgetMovable |
                                QDockWidget::DockWidgetFloatable |
                                QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::RightDockWidgetArea, passerelleDock);
    tabifyDockWidget(libraryDock, passerelleDock);
    {
        PasserellePanel::Host passerelleHost;
        passerelleHost.contextText = [this] { return passerelleContextText(); };
        passerelleHost.rpc = [this](const QString& method, const QJsonObject& params) {
            return handleRpc(method, params);
        };
        m_passerellePanel->setHost(passerelleHost);
        connect(m_passerellePanel, &PasserellePanel::feedback, this,
                [this](const QString& line) { m_commandBar->appendHistory(line); });
        connect(passerelleDock, &QDockWidget::visibilityChanged, this,
                [this](bool visible) {
                    if (visible && m_passerellePanel)
                        m_passerellePanel->refreshContextPreview();
                });
    }

    // The cross-probe, wired once: a tree row asks the window for a gesture, the
    // window performs it on the board AND on the sheet when the link is open.
    connect(m_netPanel, &NetPanel::netActivated, this, &MainWindow::focusNet);
    connect(m_netPanel, &NetPanel::componentActivated, this, &MainWindow::focusComponent);
    connect(m_netPanel, &NetPanel::objectActivated, this, [this](qint64 id) {
        focusObjects({EntityId(id)});
    });
    connect(m_drcPanel, &DrcPanel::violationActivated, this,
            [this](qint64 a, qint64 b) {
                std::vector<EntityId> ids;
                if (a > 0)
                    ids.push_back(EntityId(a));
                if (b > 0)
                    ids.push_back(EntityId(b));
                focusObjects(ids);
            });
    // LIB-13 — a row asks to PLACE through the ONE CommandProcessor. The panel
    // never mutates a document: the command line, the CLI and the IPC all run
    // the same transaction, so one Place is exactly one UNDO. `footcheck` is
    // the panel's one-click validation of the selected footprint.
    connect(m_libraryPanel, &LibraryPanel::placeRequested, this,
            [this](const QString& kind, const QString& name) {
                // LIB-14 — the button asks for the LAST POINT, the same contract
                // it had in LIB-13; the shared funnel writes the command.
                placeLibraryRow(kind, name, nullptr);
            });
    connect(m_libraryPanel, &LibraryPanel::feedback, this,
            [this](const QString& msg) { m_commandBar->appendHistory(msg); });
    // The layer rows are the board's stack: names must be readable without
    // scrolling or an ellipsis (see LayerPanel's column widths). Sized after
    // the tabification, or the first dock's width is all the area gets.
    // 505 px: what the E1 layer names need. The E4 panels live in the SAME dock
    // area by design (one tab strip, not a second column), and they do not raise
    // this minimum: the canvas would lose 55 px and every refdiff dhash moves with
    // the fit zoom (measured: PCBA1.GBL 172 > 170, PCBB1.GBL 219 → 266). A capture
    // asks for its own size instead (MainWindow::capturePanel).
    resizeDocks({layerDock}, {505}, Qt::Horizontal);
    propsDock->raise();

    connect(m_assemblyPanel, &AssemblyPanel::selectionChanged, this, [this] {
        m_canvas->markDocumentDirty();
        m_propsPanel->refresh(); // show the selected solid's properties
        sync3DView();            // cheap highlight sync (rebuild only if dirty)
    });
    connect(m_assemblyPanel, &AssemblyPanel::featureFocused, this,
            [this](EntityId, int nodeIndex) {
                m_propsPanel->focusFeature(nodeIndex);
            });
    // Every refused panel action gets a one-liner in the history — no silent
    // failures (same contract as PropertiesPanel::feedback).
    connect(m_assemblyPanel, &AssemblyPanel::feedback, this,
            [this](const QString& msg) { m_commandBar->appendHistory(msg); });
    // Panel actions (Combine, Move…) run through the shared processor, exactly
    // as if typed — undo, messages and view refresh come from the same path.
    connect(m_assemblyPanel, &AssemblyPanel::commandRequested, this,
            [this](const QString& line) {
                m_commandBar->appendHistory(QStringLiteral("> %1").arg(line));
                const auto r = m_processor->submit(line, /*strict=*/false);
                if (!r.ok)
                    m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
                refreshPromptAndMessages();
                m_canvas->markDocumentDirty();
                sync3DView();
                m_assemblyPanel->refresh();
            });
    // Opening a sketch from the browser lands in the 2D canvas: the canvas IS
    // the aligned plane view (u,v on the restored work plane).
    connect(m_assemblyPanel, &AssemblyPanel::sketchActivated, this,
            [this] { setView3D(false); });

    // Timeline dock (bottom, hidden by default — View menu shows it): the
    // animation module's GUI half. It only samples core/anim clips; the 3D
    // view displays the parts through its animation overlay.
    m_timelinePanel = new TimelinePanel(this);
    // OUVRIR-FICHIER (t_a27ebb22) — the timeline's pose/avatar pickers use the
    // SAME remembered-folder store and recent list as every other dialog.
    m_timelinePanel->setFileDialogContext(&m_recentFiles, &m_dialogDirs,
                                          [this] { return m_docSourcePath; });
    auto* timelineDock = new QDockWidget(QStringLiteral("Timeline"), this);
    timelineDock->setObjectName(QStringLiteral("timelineDock"));
    timelineDock->setWidget(m_timelinePanel);
    timelineDock->setFeatures(QDockWidget::DockWidgetMovable |
                              QDockWidget::DockWidgetFloatable |
                              QDockWidget::DockWidgetClosable);
    addDockWidget(Qt::BottomDockWidgetArea, timelineDock);
    timelineDock->hide();
    connect(m_timelinePanel, &TimelinePanel::animationReady, this,
            [this](const std::vector<AnimPartDisplay>& parts) {
                setView3D(true); // builds the OCCT view if needed
                if (m_occtView)
                    m_occtView->showAnimation(parts);
            });
    connect(m_timelinePanel, &TimelinePanel::posed, this,
            [this](const std::vector<gp_Trsf>& world) {
                if (m_occtView)
                    m_occtView->poseAnimation(world);
            });
    connect(m_timelinePanel, &TimelinePanel::animationCleared, this,
            [this] {
                if (m_occtView)
                    m_occtView->clearAnimation();
            });
    connect(m_timelinePanel, &TimelinePanel::feedback, this,
            [this](const QString& msg) { m_commandBar->appendHistory(msg); });

    // When a panel is torn off (floating) give it real window chrome so it can
    // be maximized / full-screened, not just a frameless floating box.
    const auto makeFloatMaximizable = [](QDockWidget* dock) {
        connect(dock, &QDockWidget::topLevelChanged, dock, [dock](bool floating) {
            if (floating) {
                dock->setWindowFlags(Qt::Window | Qt::CustomizeWindowHint |
                                     Qt::WindowTitleHint |
                                     Qt::WindowMinimizeButtonHint |
                                     Qt::WindowMaximizeButtonHint |
                                     Qt::WindowCloseButtonHint);
                dock->show();
            }
        });
    };
    makeFloatMaximizable(layerDock);
    makeFloatMaximizable(propsDock);

    // --- menus
    auto* viewMenu0 = new QMenu(QStringLiteral("&View"), this);
    viewMenu0->addAction(layerDock->toggleViewAction());
    viewMenu0->addAction(propsDock->toggleViewAction());
    viewMenu0->addAction(asmDock->toggleViewAction());
    viewMenu0->addAction(timelineDock->toggleViewAction());
    viewMenu0->addAction(commandDock->toggleViewAction());
    viewMenu0->addSeparator();
    // E5 — the link Lex asked for: open the other side BESIDE this document.
    // t_dbb9537f: the same routine is on the mode chip's menu — one surface for
    // the gesture, so the chip can never drift from the menu.
    viewMenu0->addAction(QStringLiteral("Open the &other side of the link..."), this,
                         &MainWindow::openCompanionDialog);
    viewMenu0->addAction(QStringLiteral("&Close the companion view"), this,
                         &MainWindow::closeCompanionFromUi);

    // t_dbb9537f — the 2D/3D rows, read from the keymap TABLE (cmd/Keymap.cpp):
    // rebind `view.3d` in ~/.config/VikiCAD/keymap.json and this menu moves with
    // it. A declared gap is listed disabled with the reason in its tooltip —
    // Altium's `3` is one (during routing `3` is the width source).
    viewMenu0->addSeparator();
    for (const KeyBinding& b : Keymap::active().bindings()) {
        if (b.group != QLatin1String("View"))
            continue;
        // t_7076f11d — the Passerelle entry is the dock's own toggle action
        // (built below with its check mark); skip the generic row here so the
        // chord is claimed by ONE action (two on one chord fire neither).
        if (b.action == QLatin1String("view.passerelle"))
            continue;
        if (b.status == KeyStatus::Gap) {
            QAction* act = viewMenu0->addAction(
                QStringLiteral("%1\t%2").arg(b.label, b.altiumChord));
            act->setEnabled(false);
            act->setToolTip(b.note);
            continue;
        }
        if (b.chord.isEmpty())
            continue;
        QAction* act = viewMenu0->addAction(b.label);
        act->setShortcut(QKeySequence(b.chord));
        act->setShortcutContext(Qt::ApplicationShortcut);
        act->setToolTip(b.note);
        const bool on = b.action != QLatin1String("view.2d")
                        && b.action != QLatin1String("view.2d.keep");
        connect(act, &QAction::triggered, this, [this, on] { setView3D(on); });
    }
    auto* fileMenu = menuBar()->addMenu(QStringLiteral("&File"));
    QAction* newAct = fileMenu->addAction(QStringLiteral("&New"), QKeySequence::New,
                                          this, &MainWindow::newFile);
    // Like Undo/Redo and the tab chords: an ApplicationShortcut fires even
    // when a dock (command bar, panel) holds the focus. Proven by a real
    // Ctrl+N in tests/gui/test_new_kinds.cpp.
    newAct->setShortcutContext(Qt::ApplicationShortcut);
    // t_839cde4f — a sheet or a board from nothing, in the same menu. English
    // labels match the rest of the &File bar; the chip names the result
    // SCHÉMA / PCB. Both are SHELLS: no file picker, no modal (coredump 3246119),
    // just the shared newDocumentTab() routine behind `new --kind` / `connect new`.
    fileMenu->addAction(QStringLiteral("New &Schematic"), this,
                        [this] { newDocumentTab(QStringLiteral("schematic")); });
    fileMenu->addAction(QStringLiteral("New &PCB"), this,
                        [this] { newDocumentTab(QStringLiteral("pcb")); });
    fileMenu->addAction(QStringLiteral("&Open..."), QKeySequence::Open, this,
                        &MainWindow::openFile);
    // t_1e902acf — File > Open recent: a sub-menu rebuilt each time it is
    // raised (a headless open must show up at once), ordered by LAST USE with
    // 1..9 keyboard access, then a separator and the 3 most frequently used.
    m_recentMenu = fileMenu->addMenu(QStringLiteral("Open &recent"));
    connect(m_recentMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildRecentMenu);
    fileMenu->addAction(QStringLiteral("&Save"), QKeySequence::Save, this,
                        &MainWindow::saveFile);
    fileMenu->addAction(QStringLiteral("Save &As..."), QKeySequence::SaveAs, this,
                        &MainWindow::saveFileAs);
    fileMenu->addSeparator();
#ifdef VIKICAD_HAS_DXF
    fileMenu->addAction(QStringLiteral("&Import DXF/DWG..."), this, &MainWindow::importDxfFile);
#endif
    fileMenu->addAction(QStringLiteral("Import EAG&LE board/schematic..."), this,
                        &MainWindow::importEagleFile);
    fileMenu->addAction(QStringLiteral("Open &Gerber kit..."), this,
                        &MainWindow::openGerberKit);
    fileMenu->addAction(QStringLiteral("Insert STEP/STL as &component..."), this,
                        &MainWindow::insertStepComponent);
    // Leaving the .vkd world: export to the planet's formats. The engines
    // existed since M3/M7 (the CLI always could) — the menu was just missing.
    QMenu* exportMenu = fileMenu->addMenu(QStringLiteral("&Export"));
    exportMenu->addAction(QStringLiteral("STEP (3D solids)..."), this,
                          [this] { exportAs(QStringLiteral("step")); });
#ifdef VIKICAD_HAS_DXF
    exportMenu->addAction(QStringLiteral("DXF (2D drawing)..."), this,
                          [this] { exportAs(QStringLiteral("dxf")); });
    exportMenu->addAction(QStringLiteral("DWG (2D drawing, via LibreDWG)..."),
                          this, [this] { exportAs(QStringLiteral("dwg")); });
#endif
    exportMenu->addAction(QStringLiteral("STL (3D-print mesh)..."), this,
                          [this] { exportAs(QStringLiteral("stl")); });
    exportMenu->addAction(QStringLiteral("OBJ (mesh)..."), this,
                          [this] { exportAs(QStringLiteral("obj")); });
    exportMenu->addSeparator();
    // G3: fabrication outputs — the whole kit into a directory
    // (<docname>.GTL/.GBL/... + .TXT drills) or one layer to one file.
    exportMenu->addAction(QStringLiteral("Gerber kit (directory)..."), this,
                          &MainWindow::exportGerberKitDir);
    exportMenu->addAction(QStringLiteral("Gerber/Excellon layer..."), this,
                          &MainWindow::exportGerberLayerFile);
    fileMenu->addSeparator();
    // Output commands (they run through the processor like typed commands).
    fileMenu->addAction(QStringLiteral("Page &Layout..."), this,
                        [this] { onCommandEntered(QStringLiteral("LAYOUT")); });
    fileMenu->addAction(QStringLiteral("&Plot / Print..."), this,
                        [this] { onCommandEntered(QStringLiteral("PLOT")); });
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("&Preferences..."), this,
                        &MainWindow::openPreferences);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("&Quit"), QKeySequence::Quit, this, &QWidget::close);

    // --- Edit menu: the standard commands live HERE, one binding each
    // (duplicated shortcuts made Qt fire neither — see above).
    auto* editMenu = menuBar()->addMenu(QStringLiteral("&Edit"));
    QAction* undoAct = editMenu->addAction(QStringLiteral("&Undo"));
    undoAct->setShortcut(QKeySequence::Undo); // Ctrl+Z
    undoAct->setShortcutContext(Qt::ApplicationShortcut);
    connect(undoAct, &QAction::triggered, this,
            [this] { onCommandEntered(QStringLiteral("UNDO")); });
    QAction* redoAct = editMenu->addAction(QStringLiteral("&Redo"));
    redoAct->setShortcuts({QKeySequence::Redo,               // Ctrl+Shift+Z
                           QKeySequence(QStringLiteral("Ctrl+Y"))});
    redoAct->setShortcutContext(Qt::ApplicationShortcut);
    connect(redoAct, &QAction::triggered, this,
            [this] { onCommandEntered(QStringLiteral("REDO")); });
    editMenu->addSeparator();
    // Ctrl+X/C/V run the clipboard commands through the shared processor.
    // ApplicationShortcut is safe for text fields: a focused QLineEdit /
    // QTextEdit claims these standard keys via ShortcutOverride, so typing
    // in the command bar still cuts/copies/pastes TEXT (the same mechanism
    // that routes Ctrl+Z to a focused line edit's own undo).
    const auto addClipAction = [this, editMenu](const QString& label,
                                                QKeySequence::StandardKey key,
                                                const QString& command) {
        QAction* act = editMenu->addAction(label);
        act->setShortcuts(key);
        act->setShortcutContext(Qt::ApplicationShortcut);
        connect(act, &QAction::triggered, this,
                [this, command] { onCommandEntered(command); });
        return act;
    };
    addClipAction(QStringLiteral("Cu&t"), QKeySequence::Cut,
                  QStringLiteral("CUTCLIP"));
    addClipAction(QStringLiteral("&Copy"), QKeySequence::Copy,
                  QStringLiteral("COPYCLIP"));
    addClipAction(QStringLiteral("&Paste"), QKeySequence::Paste,
                  QStringLiteral("PASTECLIP"));
    editMenu->addSeparator();
    QAction* delAct = editMenu->addAction(QStringLiteral("&Delete selection"));
    delAct->setShortcut(QKeySequence::Delete);
    delAct->setShortcutContext(Qt::ApplicationShortcut);
    connect(delAct, &QAction::triggered, this,
            [this] { onCommandEntered(QStringLiteral("ERASE")); });

    // --- Route menu (E6): the keymap's routing actions, chords visible.
    // Built FROM the table (cmd/Keymap.cpp), never from a list typed here, so a
    // rebind in ~/.config/VikiCAD/keymap.json shows up in this menu at the next
    // start — and so the menu can never disagree with what the keys do. A
    // gesture action is listed with its chord in the shortcut column and greyed
    // outside a route; a window-wide one is a real shortcut on the QAction.
    auto* routeMenu = menuBar()->addMenu(QStringLiteral("&Route"));
    {
        QString lastGroup;
        for (const KeyBinding& b : Keymap::active().bindings()) {
            if (b.status != KeyStatus::Implemented || b.chord.isEmpty())
                continue;
            if (b.installedBy != QLatin1String("keymap"))
                continue; // the standard File/Edit keys are already in those menus
            if (!lastGroup.isEmpty() && b.group != lastGroup)
                routeMenu->addSeparator();
            lastGroup = b.group;
            if (b.scope == KeyScope::Global) {
                QAction* act = routeMenu->addAction(b.label);
                act->setShortcut(QKeySequence(b.chord));
                act->setShortcutContext(Qt::ApplicationShortcut);
                const QString command = b.command;
                connect(act, &QAction::triggered, this, [this, command] {
                    if (m_processor && m_processor->hasActiveCommand()) {
                        m_commandBar->appendHistory(
                            QStringLiteral("! a command is running — finish it (Enter) or "
                                           "cancel it (Esc) before starting another"));
                        return;
                    }
                    onCommandEntered(command);
                });
            } else {
                QAction* act =
                    routeMenu->addAction(QStringLiteral("%1\t%2").arg(b.label, b.chord));
                const QString action = b.action;
                const QString chord = b.chord;
                connect(act, &QAction::triggered, this, [this, action, chord] {
                    if (!m_canvas->routeGestureAction(action))
                        m_commandBar->appendHistory(
                            QStringLiteral("! %1 is a routing-gesture key — start a route "
                                           "first (Ctrl+W), then press %2")
                                .arg(action, chord));
                });
            }
        }
        // The écarts, in the menu: Altium has them, vikiCAD does not, and the reason
        // is one hover away instead of being known only to whoever wrote the code.
        QMenu* gaps = routeMenu->addMenu(QStringLiteral("Altium has them, vikiCAD does not"));
        for (const KeyBinding& b : Keymap::active().bindings()) {
            if (b.status != KeyStatus::Gap)
                continue;
            // Only the ROUTING écarts here: this menu is the Route menu, and the
            // view-mode gap (Altium's bare `3`) is listed — disabled — in the
            // View menu where it belongs (t_dbb9537f).
            if (b.group != QLatin1String("Route"))
                continue;
            QAction* act =
                gaps->addAction(QStringLiteral("%1\t%2").arg(b.label, b.altiumChord));
            act->setEnabled(false);
            act->setToolTip(b.note);
            act->setStatusTip(b.note);
        }
    }

    viewMenu0->addSeparator();
    viewMenu0->addAction(QStringLiteral("&Zoom..."), this,
                         [this] { onCommandEntered(QStringLiteral("ZOOM")); });
    // E4 — the two panels that answer "where do I edit my DRC rules": the dock is
    // closable, so the menu is how it comes back.
    viewMenu0->addSeparator();
    QDockWidget* boardDockRef = findChild<QDockWidget*>(QStringLiteral("boardSetupDock"));
    if (boardDockRef) {
        QAction* a = boardDockRef->toggleViewAction();
        a->setText(QStringLiteral("&Board Setup"));
        viewMenu0->addAction(a);
    }
    QDockWidget* inspectorDockRef = findChild<QDockWidget*>(QStringLiteral("ruleInspectorDock"));
    if (inspectorDockRef) {
        QAction* a = inspectorDockRef->toggleViewAction();
        a->setText(QStringLiteral("&Effective rules"));
        viewMenu0->addAction(a);
    }
    if (auto* pdock = findChild<QDockWidget*>(QStringLiteral("passerelleDock"))) {
        QAction* a = pdock->toggleViewAction();
        a->setText(QStringLiteral("&Passerelle"));
        // t_7076f11d — the chord comes from the keymap TABLE (view.passerelle),
        // never hard-coded here: KEYS prints it, the collision test guards it,
        // and `query ui.menus` publishes what the window really installed.
        if (const KeyBinding* kb =
                Keymap::active().find(QStringLiteral("view.passerelle"));
            kb && !kb->chord.isEmpty()) {
            a->setShortcut(QKeySequence(kb->chord));
            a->setShortcutContext(Qt::ApplicationShortcut);
            a->setToolTip(kb->note);
        }
        // The toggle alone only calls show(): on a tabified strip that brings
        // the dock back WITHOUT making its tab current (measured on Qt 6.10:
        // the neighbour tab stays in front). Raising after a CHECKED trigger is
        // what the IPC verb always did; here it is shared by the menu and the
        // keyboard chord.
        connect(a, &QAction::triggered, this, [this](bool checked) {
            if (checked)
                showPasserelleDock();
        });
        viewMenu0->addAction(a);
    }
    for (const char* name : {"netDock", "drcDock"}) {
        QDockWidget* dock = findChild<QDockWidget*>(QString::fromLatin1(name));
        if (!dock)
            continue;
        QAction* a = dock->toggleViewAction();
        a->setText(QLatin1String(name) == QLatin1String("netDock") ? QStringLiteral("&Nets")
                                                                  : QStringLiteral("&DRC"));
        viewMenu0->addAction(a);
    }
    // CAM stack presets — same BOARDVIEW command as typing it (processor
    // parity): TOP dims the bottom-side layers, BOTTOM dims the top side
    // AND mirrors the view left-right (solder side), ALL restores.
    viewMenu0->addSeparator();
    QMenu* boardMenu = viewMenu0->addMenu(QStringLiteral("&Board view (CAM)"));
    boardMenu->addAction(QStringLiteral("&Top"), this, [this] {
        onCommandEntered(QStringLiteral("BOARDVIEW TOP"));
    });
    boardMenu->addAction(QStringLiteral("&Bottom (mirrored)"), this, [this] {
        onCommandEntered(QStringLiteral("BOARDVIEW BOTTOM"));
    });
    boardMenu->addAction(QStringLiteral("&All layers"), this, [this] {
        onCommandEntered(QStringLiteral("BOARDVIEW ALL"));
    });
    menuBar()->addMenu(viewMenu0);

    // Grouped command menus + the compact tool tab strip above the view
    // (each button = the same command as typing it). One tab per group
    // replaces the old stack of wrap-around toolbars.
    const auto runCommand = [this](const QString& command) {
        onCommandEntered(command);
    };
    buildToolMenus(this, runCommand);
    // "New sketch": THE entry point of a blank 3D project — pick a world
    // plane (Top/Front/Right, named after the standard view that reads the
    // sketch upright), draw the profile on the 2D canvas, ✓ Finish, EXTRUDE.
    // Lives at the top of the Solids menu (the home of the 3D tools); the 3D
    // right-click menu offers the same planes on empty space.
    for (QAction* menuAct : menuBar()->actions()) {
        QMenu* solidsMenu = menuAct->menu();
        if (!solidsMenu ||
            solidsMenu->title() != QLatin1String("Solids"))
            continue;
        auto* sketchMenu = new QMenu(QStringLiteral("New sketch"), solidsMenu);
        sketchMenu->addAction(QStringLiteral("Top (XY)"), this, [this] {
            beginSketchOnPlane(QStringLiteral("XY"));
        });
        sketchMenu->addAction(QStringLiteral("Front (XZ)"), this, [this] {
            beginSketchOnPlane(QStringLiteral("XZ"));
        });
        sketchMenu->addAction(QStringLiteral("Right (YZ)"), this, [this] {
            beginSketchOnPlane(QStringLiteral("YZ"));
        });
        sketchMenu->addSeparator();
        sketchMenu->addAction(QStringLiteral("Offset plane..."), this,
                              &MainWindow::newSketchOffsetDialog);
        QAction* first = solidsMenu->actions().value(0, nullptr);
        solidsMenu->insertMenu(first, sketchMenu);
        solidsMenu->insertSeparator(first);
        break;
    }
    m_toolTabs = buildToolTabs(this, runCommand);
    // Pin an EXPLICIT arrow cursor on the button areas: cursor inheritance
    // near the native GL view occasionally left the pointer invisible over
    // the top buttons.
    m_toolTabs->setCursor(Qt::ArrowCursor);
    menuBar()->setCursor(Qt::ArrowCursor);

    // Big, unmissable "Finish sketch" button (Fusion-style), pinned to the
    // right corner of the tool tab strip while a sketch is open. Finishing a
    // face sketch returns to the 3D view it came from.
    m_finishSketchBtn = new QPushButton(QStringLiteral("✓ Finish sketch"), this);
    m_finishSketchBtn->setStyleSheet(
        QStringLiteral("QPushButton { background: #2e8b57; color: white; "
                       "font-weight: bold; padding: 4px 14px; border-radius: "
                       "3px; } QPushButton:hover { background: #37a469; }"));
    m_finishSketchBtn->setVisible(false);
    m_toolTabs->setCornerWidget(m_finishSketchBtn, Qt::TopRightCorner);
    connect(m_finishSketchBtn, &QPushButton::clicked, this, [this] {
        // Capture BEFORE closing: updateSketchStatus drops the flag as part
        // of the close itself. Fall back on "the document has solids" so the
        // return to 3D never depends on HOW the sketch was entered.
        bool hasSolids = false;
        for (const EntityId eid : m_doc->drawOrder())
            if (dynamic_cast<const SolidEntity*>(m_doc->entity(eid))) {
                hasSolids = true;
                break;
            }
        const bool backTo3d = m_sketchFrom3d || hasSolids;
        m_sketchFrom3d = false;
        onCommandEntered(QStringLiteral("SKETCH CLOSE"));
        if (backTo3d)
            setView3D(true); // back to the model you were sketching on
    });

    // Views tab: standard camera views + fit + grid for the 3D view (the
    // ViewCube itself lives inside the OCCT viewport). Greyed out until the
    // 3D view is active — same reachability as the old "3D views" toolbar.
    QHBoxLayout* viewsRow = addToolTabPage(m_toolTabs, QStringLiteral("Views"));
    m_viewsTabIndex = m_toolTabs->count() - 1;
    const auto addView = [this, viewsRow](const QString& label, const QString& name) {
        QToolButton* btn = addToolButton(viewsRow, label, QString(),
                                         QStringLiteral("%1 view").arg(label));
        btn->setText(label); // single-line: these are view names, not glyphs
        connect(btn, &QToolButton::clicked, this, [this, name] {
            if (m_occtView)
                m_occtView->setStandardView(name);
        });
    };
    addView(QStringLiteral("Top"), QStringLiteral("TOP"));
    addView(QStringLiteral("Front"), QStringLiteral("FRONT"));
    addView(QStringLiteral("Right"), QStringLiteral("RIGHT"));
    addView(QStringLiteral("Iso"), QStringLiteral("ISO"));
    {
        QToolButton* fit = addToolButton(viewsRow, QStringLiteral("Fit"),
                                         QString(), QStringLiteral("Fit all"));
        fit->setText(QStringLiteral("Fit"));
        connect(fit, &QToolButton::clicked, this, [this] {
            if (m_occtView)
                m_occtView->fitView();
        });
        QToolButton* grid =
            addToolButton(viewsRow, QStringLiteral("Grid"), QString(),
                          QStringLiteral("Toggle the 3D grid"));
        grid->setText(QStringLiteral("Grid"));
        grid->setCheckable(true);
        connect(grid, &QToolButton::toggled, this, [this](bool on) {
            if (m_occtView)
                m_occtView->setGridVisible(on);
        });
    }
    m_toolTabs->setTabEnabled(m_viewsTabIndex, false); // enabled with 3D mode

    // Host the strip in a fixed toolbar row so the View menu gets a single
    // show/hide toggle for the whole thing.
    auto* tabStripBar = new QToolBar(QStringLiteral("Tool tabs"), this);
    tabStripBar->setObjectName(QStringLiteral("toolTabsBar"));
    tabStripBar->setMovable(false);
    tabStripBar->addWidget(m_toolTabs);
    addToolBar(Qt::TopToolBarArea, tabStripBar);
    viewMenu0->addSeparator();
    viewMenu0->addAction(tabStripBar->toggleViewAction());

    // --- Help menu (last, per convention)
    auto* helpMenu = menuBar()->addMenu(QStringLiteral("&Help"));
    helpMenu->addAction(QStringLiteral("&About VikiCAD"), this, [this] {
        QMessageBox::about(
            this, QStringLiteral("About VikiCAD"),
            QStringLiteral(
                "<h3>VikiCAD %1</h3>"
                "<p>Build %3 — a 2D/3D CAD application — DXF/DWG drafting and "
                "OpenCASCADE solid modeling (built against OCCT %2).</p>"
                "<p>Copyright © 2026 Lex Richer.<br>"
                "Developed with Claude (Anthropic). Built on Qt, "
                "Open CASCADE Technology, libdxfrw and LibreDWG.</p>"
                "<p>This program is free software: you can redistribute it "
                "and/or modify it under the terms of the GNU General Public "
                "License as published by the Free Software Foundation, "
                "either version 3 of the License, or (at your option) any "
                "later version. It is distributed in the hope that it will "
                "be useful, but WITHOUT ANY WARRANTY; without even the "
                "implied warranty of MERCHANTABILITY or FITNESS FOR A "
                "PARTICULAR PURPOSE. See "
                "<a href=\"https://www.gnu.org/licenses/gpl-3.0.html\">"
                "https://www.gnu.org/licenses/gpl-3.0.html</a>.</p>")
                .arg(QString::fromLatin1(versionString()),
                     QString::fromLatin1(occtVersionString()),
                     QString::fromLatin1(versionSha())));
    });
    helpMenu->addAction(QStringLiteral("About &Qt"),
                        this, [this] { QMessageBox::aboutQt(this); });

    // --- status bar: coords + mode toggles + units
    m_coordLabel = new QLabel(QStringLiteral("0.00, 0.00"), this);
    m_coordLabel->setMinimumWidth(160);
    statusBar()->addWidget(m_coordLabel);

    // E2 — what is under the cursor. The text is the inspector's one-line
    // summary (pcb/Inspect.h): role+pad · layer · net · component. It stays
    // empty on a drawing that is not a board.
    m_hoverLabel = new QLabel(this);
    m_hoverLabel->setObjectName(QStringLiteral("hoverLabel"));
    m_hoverLabel->setMinimumWidth(320);
    statusBar()->addWidget(m_hoverLabel, 1);

    // E2 — the M4 filter entry (Altium F12). One field, three gestures, all
    // routed through the SAME command processor as the command bar:
    //   Enter        QUERY FILTER <expr>  — the rest is dimmed and locked, the
    //                                      matches become the selection
    //   Ctrl+Enter   QUERY SELECT <expr>  — selection only, no mask
    //   Escape       QUERY UNMASK         — back to the initial state
    {
        // Its OWN row: sharing the tool tab strip's line pushed the entry off
        // the right edge of a 1400 px window (measured x=1506 on screen), and a
        // filter field you cannot see is a filter you cannot type into.
        addToolBarBreak(Qt::TopToolBarArea);
        auto* filterBar = addToolBar(QStringLiteral("Filter"));
        filterBar->setObjectName(QStringLiteral("filterBar"));
        filterBar->setMovable(false);
        auto* caption = new QLabel(QStringLiteral("  Filtre "), filterBar);
        caption->setToolTip(QStringLiteral(
            "Requête M4 : Enter = filtrer (le reste est atténué et verrouillé), "
            "Ctrl+Enter = sélectionner, Échap = lever le masque"));
        filterBar->addWidget(caption);
        m_filterEdit = new QLineEdit(filterBar);
        m_filterEdit->setObjectName(QStringLiteral("filterEdit"));
        m_filterEdit->setPlaceholderText(
            QStringLiteral("IsPad And InNet('GND')   — Enter filtre · Ctrl+Enter sélectionne · "
                           "Échap lève"));
        m_filterEdit->setMinimumWidth(420);
        m_filterEdit->setClearButtonEnabled(true);
        filterBar->addWidget(m_filterEdit);
        m_filterClearBtn = new QPushButton(QStringLiteral("Lever le masque"), filterBar);
        m_filterClearBtn->setObjectName(QStringLiteral("filterClear"));
        filterBar->addWidget(m_filterClearBtn);
        m_maskLabel = new QLabel(filterBar);
        m_maskLabel->setObjectName(QStringLiteral("maskLabel"));
        filterBar->addWidget(m_maskLabel);
    }

    // While a sketch is open, its name stays visible here (transient
    // showMessage() texts would hide it).
    m_sketchLabel = new QLabel(this);
    m_sketchLabel->setVisible(false);
    statusBar()->addPermanentWidget(m_sketchLabel);

    // t_dbb9537f — WHICH mode am I in, and how do I get to the other one. The
    // chip sits before the drafting toggles because it answers a question about
    // the whole window, not about the next click. Its text is modeLabel() (the
    // same function the title and `query ui` read) and its menu is the
    // navigation hub: this was the card's real defect — the companion pane
    // existed but was reachable only through View ▸ Open the other side….
    m_modeChip = new QToolButton(this);
    m_modeChip->setObjectName(QStringLiteral("modeChip"));
    m_modeChip->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_modeChip->setPopupMode(QToolButton::InstantPopup);
    m_modeChip->setToolTip(QStringLiteral(
        "Mode courant — cliquer pour changer de vue (2D / 3D) et pour ouvrir "
        "l'autre côté du lien schéma ↔ PCB"));
    m_modeMenu = new QMenu(m_modeChip);
    m_modeMenu->setObjectName(QStringLiteral("modeMenu"));
    connect(m_modeMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildModeMenu);
    m_modeChip->setMenu(m_modeMenu);
    statusBar()->addPermanentWidget(m_modeChip);

    // PASSERELLE (t_7076f11d) — Lex: « je ne vois rien de différent en ouvrant
    // vikicad ». The agent dock was the 9th tab of the 505 px right strip, every
    // label elided to « Pa… », with no button, no shortcut and no command. One
    // visible action whose label is never truncated: the status-bar button calls
    // the same show()+raise() slot as the View menu toggle and the IPC verb.
    m_passerelleButton = new QToolButton(this);
    m_passerelleButton->setObjectName(QStringLiteral("passerelleButton"));
    m_passerelleButton->setText(QStringLiteral("Passerelle"));
    m_passerelleButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_passerelleButton->setToolTip(QStringLiteral(
        "Ouvrir le dock Passerelle (session avec l'agent dessinateur) — Ctrl+Shift+P"));
    statusBar()->addPermanentWidget(m_passerelleButton);
    connect(m_passerelleButton, &QToolButton::clicked, this,
            &MainWindow::showPasserelleDock);

    const auto makeToggle = [this](const QString& text, bool checked,
                                   const std::function<void(bool)>& fn) {
        auto* btn = new QToolButton(this);
        btn->setText(text);
        btn->setCheckable(true);
        btn->setChecked(checked);
        connect(btn, &QToolButton::toggled, this, fn);
        statusBar()->addPermanentWidget(btn);
        return btn;
    };
    auto* snapBtn = makeToggle(QStringLiteral("SNAP"), true,
               [this](bool on) { m_canvas->snapSettings().enabled = on; });
    // Right-click the SNAP button -> per-type object-snap picker (AutoCAD/
    // nanoCAD "Osnap settings"). Each entry toggles one field of the shared
    // SnapSettings the canvas reads on every cursor move.
    snapBtn->setToolTip(
        QStringLiteral("Object snap (F3) — right-click to choose snap types"));
    snapBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(snapBtn, &QToolButton::customContextMenuRequested, this,
            [this, snapBtn](const QPoint& pos) {
                struct Item { const char* label; bool SnapSettings::* field; };
                static const Item kItems[] = {
                    {"Endpoint", &SnapSettings::endpoint},
                    {"Midpoint", &SnapSettings::midpoint},
                    {"Center", &SnapSettings::center},
                    {"Quadrant", &SnapSettings::quadrant},
                    {"Intersection", &SnapSettings::intersection},
                    {"Perpendicular", &SnapSettings::perpendicular},
                };
                QMenu menu(this);
                auto* header = menu.addAction(QStringLiteral("Object snaps"));
                header->setEnabled(false);
                menu.addSeparator();
                for (const Item& it : kItems) {
                    auto* a = menu.addAction(QString::fromLatin1(it.label));
                    a->setCheckable(true);
                    a->setChecked(m_canvas->snapSettings().*(it.field));
                    auto* canvas = m_canvas;
                    const auto field = it.field;
                    connect(a, &QAction::toggled, this,
                            [canvas, field](bool on) {
                                canvas->snapSettings().*field = on;
                            });
                }
                menu.addSeparator();
                const auto setAll = [this](bool on) {
                    SnapSettings& s = m_canvas->snapSettings();
                    s.endpoint = s.midpoint = s.center = s.quadrant =
                        s.intersection = s.perpendicular = on;
                };
                connect(menu.addAction(QStringLiteral("Select all")),
                        &QAction::triggered, this, [setAll] { setAll(true); });
                connect(menu.addAction(QStringLiteral("Clear all")),
                        &QAction::triggered, this, [setAll] { setAll(false); });
                menu.exec(snapBtn->mapToGlobal(pos));
            });
    auto* gridBtn = makeToggle(QStringLiteral("GRID"), false,
                               [this](bool on) { m_canvas->setGridSnap(on); });
    auto* orthoBtn = makeToggle(QStringLiteral("ORTHO"), false,
                                [this](bool on) { m_canvas->setOrtho(on); });
    auto* polarBtn = makeToggle(QStringLiteral("POLAR"), false,
                                [this](bool on) { m_canvas->setPolar(on); });
    m_3dButton = makeToggle(QStringLiteral("3D"), false, [this](bool on) { toggle3D(on); });

    // AutoCAD/nanoCAD function keys.
    const auto bindToggle = [this](Qt::Key key, QToolButton* btn) {
        auto* sc = new QShortcut(QKeySequence(key), this);
        sc->setContext(Qt::ApplicationShortcut);
        connect(sc, &QShortcut::activated, btn, &QToolButton::toggle);
    };
    bindToggle(Qt::Key_F3, snapBtn);
    bindToggle(Qt::Key_F7, gridBtn);
    bindToggle(Qt::Key_F8, orthoBtn);
    bindToggle(Qt::Key_F10, polarBtn);

    // Undo/Redo/Delete live in the EDIT MENU (created with the other menus
    // below) — their shortcuts belong to those QActions. The old duplicate
    // QShortcuts here + the same keys in shortcuts.json made Qt declare the
    // bindings AMBIGUOUS and fire NEITHER: Ctrl+Z was dead since day one.

    m_unitsBtn = new QToolButton(this);
    m_unitsBtn->setText(QStringLiteral("mm"));
    connect(m_unitsBtn, &QToolButton::clicked, this, &MainWindow::toggleUnits);
    statusBar()->addPermanentWidget(m_unitsBtn);

    // --- wiring
    connect(m_commandBar, &CommandBar::commandEntered, this, &MainWindow::onCommandEntered);
    connect(m_canvas, &CanvasWidget::interaction, this, &MainWindow::onInteraction);
    // E6: the canvas context menu runs a command (Ctrl+W, Ctrl+M, SNAP TOGGLE) — it
    // goes through the same entry point as a typed line, history and prompt included.
    connect(m_canvas, &CanvasWidget::commandRequested, this, &MainWindow::onCommandEntered);
    // PASSERELLE (t_7076f11d) — the PASSERELLE command asks the ViewHook (the
    // canvas) to bring a dock forward; the docks belong to the window, so the
    // handler lands on the same slot the button and the menu toggle call.
    m_canvas->setDockHandler([this](const QString& id) {
        if (id == QLatin1String("passerelle")) {
            showPasserelleDock();
            return true;
        }
        return false;
    });
    // Type on the canvas -> characters land in the command bar (empty text
    // = Enter with nothing active = repeat last command).
    connect(m_canvas, &CanvasWidget::typed, this, [this](const QString& text) {
        if (text.isEmpty())
            onCommandEntered(QString());
        else
            m_commandBar->beginTyping(text);
    });
    // Right-click on empty space repeats the last command (AutoCAD gesture).
    connect(m_canvas, &CanvasWidget::repeatLastRequested, this,
            [this] { onCommandEntered(QString()); });
    // Double-click an entity -> inline editor (text for now).
    connect(m_canvas, &CanvasWidget::editEntityRequested, this,
            &MainWindow::editEntity);
    connect(m_commandBar, &CommandBar::cancelRequested, this, [this] {
        if (m_processor->hasActiveCommand())
            m_processor->cancelActive();
        refreshPromptAndMessages();
        m_canvas->update();
    });
    // Space = Enter, except while a command asks for free text.
    m_commandBar->setSpaceSubmits([this] {
        return !(m_processor && m_processor->hasActiveCommand() &&
                 m_processor->currentRequest().kind == InputKind::Text);
    });
    connect(m_canvas, &CanvasWidget::cursorMoved, this, [this](double x, double y) {
        const bool inches = m_doc && m_doc->displayUnits() == DisplayUnits::Inches;
        const double f = inches ? 1.0 / 25.4 : 1.0;
        m_coordLabel->setText(QStringLiteral("%1, %2 %3")
                                  .arg(x * f, 0, 'f', inches ? 4 : 2)
                                  .arg(y * f, 0, 'f', inches ? 4 : 2)
                                  .arg(inches ? QStringLiteral("in") : QStringLiteral("mm")));
    });
    // E2 — the hover readout (status bar) and the filter entry.
    connect(m_canvas, &CanvasWidget::hoverChanged, this, &MainWindow::refreshHoverLabel);
    connect(m_filterEdit, &QLineEdit::returnPressed, this, [this] {
        // Ctrl+Enter = selection only; plain Enter = the full filter (dim+lock
        // the rest, select the matches). Asked from the keyboard state rather
        // than a second widget: one field, two intents, no extra button row.
        applyFilterFromUi(QApplication::keyboardModifiers().testFlag(Qt::ControlModifier));
    });
    connect(m_filterClearBtn, &QPushButton::clicked, this, [this] { clearFilterFromUi(); });
    // Escape inside the field lifts the mask and hands the keyboard back to the
    // canvas: the F12 gesture is "on, look, off", not a mode you can be stuck in.
    {
        auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), m_filterEdit);
        esc->setContext(Qt::WidgetShortcut);
        connect(esc, &QShortcut::activated, this, [this] { clearFilterFromUi(); });
        // Ctrl+F puts the caret in the filter field from anywhere in the
        // window — Altium's F12 has no default shortcut here, and a filter you
        // cannot reach with the keyboard is a filter nobody uses.
        auto* focusFilter = new QShortcut(QKeySequence::Find, this);
        connect(focusFilter, &QShortcut::activated, this, [this] {
            m_filterEdit->setFocus(Qt::ShortcutFocusReason);
            m_filterEdit->selectAll();
        });
    }
    connect(m_layerPanel, &LayerPanel::layersChanged, this, [this] {
        m_canvas->markDocumentDirty();
        m_propsPanel->refresh();
    });
    // E4: a gesture in the Board Setup panel goes through the processor like a
    // typed command, so its messages belong in the command bar and the inspector
    // must re-answer with the new model.
    connect(m_boardSetupPanel, &BoardSetupPanel::feedback, this,
            [this](const QString& msg) { m_commandBar->appendHistory(msg); });
    connect(m_boardSetupPanel, &BoardSetupPanel::designChanged, this, [this] {
        m_ruleInspectorPanel->refresh();
        m_canvas->markDocumentDirty();
    });
    // E1: the Layers panel is also the GUI face of the canvas RENDER filter
    // (PCBVIS object families) — one state, read and written by both.
    m_layerPanel->setCanvas(m_canvas);
    connect(m_propsPanel, &PropertiesPanel::propertiesApplied, this, [this] {
        m_canvas->markDocumentDirty();
        // Colour / transparency / feature edits must reflect in the 3D view
        // too (they change the document, so this is a real rebuild).
        sync3DView();
    });
    connect(m_propsPanel, &PropertiesPanel::feedback, this,
            [this](const QString& msg) { m_commandBar->appendHistory(msg); });
    // S3.3 — an in-place edit hands the keyboard back to the drawing area.
    connect(m_propsPanel, &PropertiesPanel::focusCanvasRequested, this,
            [this] { m_canvas->setFocus(Qt::OtherFocusReason); });

    adoptDocument(std::make_unique<Document>());
    // t_f8cdf536 — the tab shortcuts come from the keymap table (Ctrl+Tab,
    // Shift+Ctrl+Tab, Ctrl+F4), installed once on the window.
    installWindowShortcuts();

    // JSON-RPC server for agents (vikicad-cli connect ...).
    m_rpc = new RpcServer(
        [this](const QString& method, const QJsonObject& params) {
            return handleRpc(method, params);
        },
        this);
    if (m_rpc->start())
        m_commandBar->appendHistory(
            QStringLiteral("IPC: listening on local socket '%1'")
                .arg(RpcServer::socketName()));
    else // never silent: an agent must know this window is not reachable
        m_commandBar->appendHistory(
            QStringLiteral("! IPC: cannot listen on socket '%1' (%2) — this "
                           "window is not remotely drivable")
                .arg(RpcServer::socketName(), m_rpc->lastError()));

    // Issue #6: deferred, coalesced 3D sync for IPC exec bursts (single-shot
    // zero-delay timer = the next event-loop pass, not a busy loop).
    // Issue #7: insertstep shares the timer; its sync is the full
    // refreshAfterAssemblyChange (assembly panel + possible 3D-view switch).
    m_ipc3dSyncTimer = new QTimer(this);
    m_ipc3dSyncTimer->setSingleShot(true);
    m_ipc3dSyncTimer->setInterval(0);
    connect(m_ipc3dSyncTimer, &QTimer::timeout, this, [this] {
        m_ipc3dSyncPending = false;
        if (m_ipc3dSyncRefreshAsm) {
            m_ipc3dSyncRefreshAsm = false;
            refreshAfterAssemblyChange();
        } else {
            sync3DView();
        }
    });

    loadShortcuts();
    loadMousePrefs();
    // t_1e902acf — read recent.json once at startup; a fresh install (no file)
    // is simply an empty store. The failure is reported, never fatal.
    {
        QString error;
        if (!m_recentFiles.load(&error) && !error.isEmpty())
            m_commandBar->appendHistory(
                QStringLiteral("! recent: %1").arg(error));
    }
    // OUVRIR-FICHIER (t_a27ebb22) — dialogdirs.json (remembered folder per
    // file-dialog kind + last visited folders). Missing file = empty store.
    {
        QString error;
        if (!m_dialogDirs.load(&error) && !error.isEmpty())
            m_commandBar->appendHistory(
                QStringLiteral("! dialogdirs: %1").arg(error));
    }
    m_recentMenu->setObjectName(QStringLiteral("recentMenu"));
    refreshModeChip(); // no document yet: the chip reads "AUCUN DOCUMENT" and is disabled
    m_commandBar->focusInput();
}

void MainWindow::toggle3D(bool on)
{
    if (on) {
        if (!m_occtView) {
            m_occtView = new OcctViewWidget(this);
            m_occtView->attach(m_doc.get(), m_processor.get(), &m_selection);
            m_occtView->setMouseBindings(m_mousePrefs.orbitButton(),
                                         m_mousePrefs.panButton(),
                                         m_mousePrefs.zoomInvert);
            connect(m_occtView, &OcctViewWidget::interaction, this,
                    &MainWindow::onInteraction);
            // Type over the 3D view -> characters land in the command bar
            // (no need to click it first), same contract as the 2D canvas.
            connect(m_occtView, &OcctViewWidget::typed, this,
                    [this](const QString& text) {
                        if (text.isEmpty())
                            onCommandEntered(QString());
                        else
                            m_commandBar->beginTyping(text);
                    });
            connect(m_occtView, &OcctViewWidget::picked, this,
                    [this](const QString& info) {
                        m_commandBar->appendHistory(info);
                        // Clicking a bore wall selects THE HOLE, not just the
                        // solid: focus its parameters in Properties and its
                        // node in the Assembly tree.
                        const EntityId id = m_occtView->pickedSolid();
                        const auto* solid =
                            dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                        if (solid && solid->features) {
                            const int node = featureForFace(
                                *solid->features, m_occtView->pickedFace());
                            if (node >= 0) {
                                m_propsPanel->focusFeature(node);
                                m_assemblyPanel->focusFeature(id, node);
                                m_commandBar->appendHistory(
                                    QStringLiteral("→ hole %1 selected — edit it "
                                                   "in Properties")
                                        .arg(node));
                            }
                        }
                    });
            connect(m_occtView, &OcctViewWidget::sketchOnFace, this,
                    &MainWindow::beginSketchOnFace);
            connect(m_occtView, &OcctViewWidget::sketchOnPlane, this,
                    [this](const QString& plane) { beginSketchOnPlane(plane); });
            // Refused context-menu actions explain themselves in the history.
            connect(m_occtView, &OcctViewWidget::feedback, this,
                    [this](const QString& msg) {
                        m_commandBar->appendHistory(msg);
                    });
            connect(m_occtView, &OcctViewWidget::pushPullFace, this,
                    [this](EntityId id, double dist) {
                        const auto* solid =
                            dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                        if (!solid) {
                            m_commandBar->appendHistory(QStringLiteral(
                                "! push/pull: the picked solid no longer exists"));
                            return;
                        }
                        // Push/pull ON A BORE WALL resizes the hole (Fusion
                        // semantics): pushing outward (+) enlarges the
                        // diameter by 2×distance, pulling inward shrinks it.
                        if (solid->features) {
                            const int node = featureForFace(
                                *solid->features, m_occtView->pickedFace());
                            if (node >= 0) {
                                const double old =
                                    solid->features->nodeAt(node).diameter;
                                const double next = old + 2.0 * dist;
                                if (next <= 0.01) {
                                    m_commandBar->appendHistory(QStringLiteral(
                                        "! push/pull: that would close the "
                                        "hole (diameter %1 → %2)")
                                        .arg(old).arg(next));
                                    return;
                                }
                                TransactionScope scope(
                                    *m_doc, QStringLiteral("HOLE RADIUS"));
                                bool ok = false;
                                try {
                                    if (auto* s = dynamic_cast<SolidEntity*>(
                                            m_doc->beginModify(id))) {
                                        ok = featureparams::set(
                                                 *s->features, node,
                                                 QStringLiteral("diameter"),
                                                 next) &&
                                             s->regenerateFeatures();
                                        m_doc->endModify(id);
                                    }
                                    if (ok)
                                        scope.commit();
                                    else
                                        scope.rollback();
                                } catch (const std::exception&) {
                                    scope.rollback();
                                }
                                m_commandBar->appendHistory(
                                    ok ? QStringLiteral(
                                             "Hole %1: diameter %2 → %3")
                                             .arg(node).arg(old).arg(next)
                                       : QStringLiteral(
                                             "! push/pull: hole regeneration "
                                             "failed"));
                                if (ok) {
                                    sync3DView();
                                    m_propsPanel->refresh();
                                }
                                return;
                            }
                        }
                        const auto res = solidops::pushPullFace(
                            solid->shape(), m_occtView->pickedFace(), dist);
                        if (!res.ok) {
                            m_commandBar->appendHistory(
                                QStringLiteral("! push/pull: %1").arg(res.message));
                            return;
                        }
                        TransactionScope scope(*m_doc, QStringLiteral("PUSHPULL"));
                        try {
                            if (auto* s = dynamic_cast<SolidEntity*>(m_doc->beginModify(id))) {
                                s->setShape(res.shape);
                                m_doc->endModify(id);
                            }
                            scope.commit();
                        } catch (const std::exception& ex) {
                            scope.rollback();
                            m_commandBar->appendHistory(
                                QStringLiteral("! push/pull: %1")
                                    .arg(QString::fromUtf8(ex.what())));
                            return;
                        }
                        m_occtView->refreshFrom(*m_doc);
                        m_commandBar->appendHistory(
                            QStringLiteral("Push/Pull: %1 by %2")
                                .arg(dist > 0 ? QStringLiteral("boss")
                                              : QStringLiteral("pocket"))
                                .arg(dist));
                    });
            connect(m_occtView, &OcctViewWidget::splitByFace, this, [this]() {
                const EntityId id = m_occtView->pickedSolid();
                const auto* solid =
                    dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                if (!solid) {
                    m_commandBar->appendHistory(QStringLiteral(
                        "! split: the picked solid no longer exists"));
                    return;
                }
                // Planar face -> split by its (infinite) plane. CURVED face ->
                // try the face itself as the splitting tool: it works wherever
                // the surface actually crosses the solid, and we only report
                // failure when it truly doesn't make sense (undo covers the
                // rest).
                const auto wp = solidops::planeFromFace(m_occtView->pickedFace());
                const auto pieces =
                    wp ? solidops::splitByPlane(solid->shape(),
                                                gp_Pln(wp->origin, wp->normal))
                       : solidops::splitSolid(solid->shape(),
                                              m_occtView->pickedFace());
                if (pieces.size() < 2) {
                    m_commandBar->appendHistory(QStringLiteral(
                        "! split: this face does not cut through the solid"));
                    return;
                }
                // Every piece inherits the split solid's fields.
                const int64_t layerId = solid->layerId();
                const ColorSpec color = solid->color();
                const QString component = solid->component;
                const double transparency = solid->transparency;
                TransactionScope scope(*m_doc, QStringLiteral("SPLIT"));
                try {
                    m_doc->removeEntity(id);
                    for (const TopoDS_Shape& piece : pieces) {
                        auto e = std::make_unique<SolidEntity>(piece);
                        e->setLayerId(layerId);
                        e->setColor(color);
                        e->component = component;
                        e->transparency = transparency;
                        m_doc->addEntity(std::move(e));
                    }
                    scope.commit();
                } catch (const std::exception& ex) {
                    scope.rollback();
                    m_commandBar->appendHistory(
                        QStringLiteral("! split: %1").arg(QString::fromUtf8(ex.what())));
                    return;
                }
                m_occtView->refreshFrom(*m_doc);
                m_commandBar->appendHistory(
                    QStringLiteral("Split: %1 pieces").arg(pieces.size()));
            });
            // One shared "replace the solid's shape in a transaction" path for
            // the multi-element context-menu operations.
            const auto replaceShape = [this](EntityId id,
                                             const solidops::SolidResult& res,
                                             const QString& tx,
                                             const QString& okMsg) {
                if (!res.ok) {
                    m_commandBar->appendHistory(
                        QStringLiteral("! %1").arg(res.message));
                    return;
                }
                TransactionScope scope(*m_doc, tx);
                try {
                    if (auto* s = dynamic_cast<SolidEntity*>(m_doc->beginModify(id))) {
                        s->setShape(res.shape);
                        m_doc->endModify(id);
                    }
                    scope.commit();
                } catch (const std::exception& ex) {
                    scope.rollback();
                    m_commandBar->appendHistory(
                        QStringLiteral("! %1: %2").arg(tx).arg(QString::fromUtf8(ex.what())));
                    return;
                }
                sync3DView();
                m_commandBar->appendHistory(okMsg);
            };
            connect(m_occtView, &OcctViewWidget::filletSelectedEdges, this,
                    [this, replaceShape](EntityId id, double radius) {
                        const auto* s =
                            dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                        if (!s) {
                            m_commandBar->appendHistory(QStringLiteral(
                                "! fillet: the picked solid no longer exists"));
                            return;
                        }
                        replaceShape(
                            id,
                            solidops::filletEdges(s->shape(),
                                                  m_occtView->pickedEdges(), radius),
                            QStringLiteral("FILLET3D"),
                            QStringLiteral("Fillet: %1 edge(s), r=%2")
                                .arg(m_occtView->pickedEdges().size())
                                .arg(radius));
                    });
            connect(m_occtView, &OcctViewWidget::chamferSelectedEdges, this,
                    [this, replaceShape](EntityId id, double dist) {
                        const auto* s =
                            dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                        if (!s) {
                            m_commandBar->appendHistory(QStringLiteral(
                                "! chamfer: the picked solid no longer exists"));
                            return;
                        }
                        replaceShape(
                            id,
                            solidops::chamferEdges(s->shape(),
                                                   m_occtView->pickedEdges(), dist),
                            QStringLiteral("CHAMFER3D"),
                            QStringLiteral("Chamfer: %1 edge(s), d=%2")
                                .arg(m_occtView->pickedEdges().size())
                                .arg(dist));
                    });
            connect(m_occtView, &OcctViewWidget::shellOpenFaces, this,
                    [this, replaceShape](EntityId id, double thickness) {
                        const auto* s =
                            dynamic_cast<const SolidEntity*>(m_doc->entity(id));
                        if (!s) {
                            m_commandBar->appendHistory(QStringLiteral(
                                "! shell: the picked solid no longer exists"));
                            return;
                        }
                        replaceShape(
                            id,
                            solidops::shellSolid(s->shape(), thickness,
                                                 m_occtView->pickedFaces()),
                            QStringLiteral("SHELL"),
                            QStringLiteral("Shell: t=%1, %2 face(s) open")
                                .arg(thickness)
                                .arg(m_occtView->pickedFaces().size()));
                    });
            // Right-click "Move solid…" / "Move by two points" run through the
            // shared processor, exactly as if typed.
            connect(m_occtView, &OcctViewWidget::commandRequested, this,
                    [this](const QString& line) {
                        m_commandBar->appendHistory(QStringLiteral("> %1").arg(line));
                        onCommandEntered(line);
                    });
            // Right-click on a bore wall: edit THAT hole (parametric).
            const auto editHole = [this](EntityId id, int node,
                                         const std::vector<std::pair<QString, double>>&
                                             params,
                                         const QString& tx) {
                TransactionScope scope(*m_doc, tx);
                bool ok = false;
                QString error = QStringLiteral("regeneration rejected");
                try {
                    if (auto* s = dynamic_cast<SolidEntity*>(m_doc->beginModify(id))) {
                        ok = s->features != nullptr;
                        for (const auto& p : params)
                            ok = ok && featureparams::set(*s->features, node,
                                                          p.first, p.second);
                        ok = ok && s->regenerateFeatures();
                        m_doc->endModify(id);
                    }
                } catch (const std::exception& ex) {
                    ok = false;
                    error = QString::fromUtf8(ex.what());
                }
                if (ok) {
                    scope.commit();
                    sync3DView();
                    m_propsPanel->refresh();
                    m_assemblyPanel->refresh();
                    m_commandBar->appendHistory(QStringLiteral("%1: done").arg(tx));
                } else {
                    scope.rollback();
                    m_commandBar->appendHistory(
                        QStringLiteral("! %1 failed (%2)").arg(tx).arg(error));
                }
            };
            connect(m_occtView, &OcctViewWidget::moveHoleRequested, this,
                    [editHole](EntityId id, int node, double cx, double cy) {
                        editHole(id, node,
                                 {{QStringLiteral("center x"), cx},
                                  {QStringLiteral("center y"), cy}},
                                 QStringLiteral("MOVE HOLE"));
                    });
            connect(m_occtView, &OcctViewWidget::holeDiameterRequested, this,
                    [editHole](EntityId id, int node, double d) {
                        editHole(id, node, {{QStringLiteral("diameter"), d}},
                                 QStringLiteral("HOLE DIAMETER"));
                    });
            m_viewStack->addWidget(m_occtView);
        }
        // The Views tab (built in the constructor) is only usable while the
        // 3D view is active — same reachability as the old "3D views" bar.
        if (m_toolTabs && m_viewsTabIndex >= 0) {
            m_toolTabs->setTabEnabled(m_viewsTabIndex, true);
            m_toolTabs->setCurrentIndex(m_viewsTabIndex);
        }
        m_occtView->refreshFrom(*m_doc);
        m_viewStack->setCurrentWidget(m_occtView);
        if (!m_occtView->isReady())
            m_commandBar->appendHistory(
                QStringLiteral("3D view unavailable (no OpenGL/X11 in this session)"));
    } else {
        if (m_toolTabs && m_viewsTabIndex >= 0) {
            if (m_toolTabs->currentIndex() == m_viewsTabIndex)
                m_toolTabs->setCurrentIndex(0); // back to Draw
            m_toolTabs->setTabEnabled(m_viewsTabIndex, false);
        }
        m_viewStack->setCurrentWidget(m_canvas);
        m_canvas->markDocumentDirty();
    }
    // t_dbb9537f — the chip and the title follow the PANE, from this single exit.
    refreshModeChip();
}

void MainWindow::setView3D(bool on)
{
    if (m_3dButton && m_3dButton->isChecked() != on)
        m_3dButton->setChecked(on); // fires toggled -> toggle3D
    else
        toggle3D(on);
}

// LIB-8 — PCB3D's display half. The composed board (substrate + placed bodies)
// is a VIEW: the command hands over a throwaway document, this window puts the
// 3D pane in front and lets the OCCT widget own the model. Nothing is written
// on the session document, which is why the command can assert its digest did
// not move.
bool MainWindow::showPcb3d(std::unique_ptr<Document> assembly, const QString& caption)
{
    if (!m_doc || !assembly)
        return false;
    // The 3D pane is built on first use, inside toggle3D: create it before
    // handing the model over so the widget can answer for its scene.
    if (!m_occtView)
        setView3D(true);
    if (!m_occtView)
        return false;
    if (!m_occtView->showPcb3d(std::move(assembly), caption))
        return false;
    setView3D(true); // frame it on screen (idempotent)
    m_occtView->fitView();
    if (!caption.isEmpty())
        m_commandBar->appendHistory(caption);
    return true;
}

void MainWindow::clearPcb3d()
{
    if (m_occtView)
        m_occtView->clearPcb3d();
}

bool MainWindow::hasPcb3d() const
{
    return m_occtView && m_occtView->hasPcb3d();
}

int MainWindow::documentSolidCount() const
{
    if (!m_doc)
        return 0;
    int n = 0;
    for (const EntityId id : m_doc->drawOrder())
        if (dynamic_cast<const SolidEntity*>(m_doc->entity(id)))
            ++n;
    return n;
}

void MainWindow::revealSolid3d()
{
    // Called only when a command actually ADDED a solid. Switching on the
    // mere presence of one would yank the pane away on a refused EXTRUDE in
    // a document that already has a body.
    if (is3dView() || documentSolidCount() == 0)
        return;
    setView3D(true); // keeps the button, the chip, the title and `query ui` in step
    // The camera can still be the one left by a PREVIOUS document/view: without
    // a fit the new solid sits off-screen and the "3D reveal" is an empty grey
    // pane (measured on the ux1 before/after captures).
    if (m_occtView)
        m_occtView->fitView();
    m_commandBar->appendHistory(QStringLiteral(
        "3D model — orbit: drag; pan: middle-drag; zoom: wheel. Toggle the 3D "
        "button for the 2D view."));
}

bool MainWindow::documentIsSolidsOnly() const
{
    if (!m_doc)
        return false;
    int solids = 0, flat = 0;
    for (const EntityId id : m_doc->drawOrder()) {
        const Entity* e = m_doc->entity(id);
        if (!e)
            continue;
        if (QLatin1String(e->typeName()) == QLatin1String("solid"))
            ++solids;
        else if (QLatin1String(e->typeName()) != QLatin1String("sticky_note"))
            ++flat;
    }
    return solids > 0 && flat == 0;
}

QJsonObject MainWindow::handleRpc(const QString& method, const QJsonObject& params)
{
    if (method == QLatin1String("ping"))
        return {{QStringLiteral("pong"), true}};
    if (method == QLatin1String("export")) {
        const QString path = params[QStringLiteral("path")].toString();
        if (path.isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("export needs a path")}};
        QString message;
        QStringList warnings;
        const bool ok = exportToPath(path, message,
                                     params[QStringLiteral("layer")].toString(),
                                     &warnings);
        if (!ok)
            return {{QStringLiteral("error"), message}};
        QJsonObject reply{{QStringLiteral("ok"), true},
                          {QStringLiteral("message"), message}};
        if (!warnings.isEmpty())
            reply[QStringLiteral("warnings")] =
                QJsonArray::fromStringList(warnings);
        return reply;
    }
    if (method == QLatin1String("exec")) {
        const QString line = params[QStringLiteral("line")].toString();
        const QString key = line.section(QLatin1Char(' '), 0, 0).toUpper();
        const bool extrudeLine = key == QLatin1String("EXTRUDE") ||
                                 key == QLatin1String("EXT");
        const int solidsBefore = documentSolidCount();
        const auto r = m_processor->submit(line, /*strict=*/true);
        // SOLID-UX1 — IPC has the same one-gesture contract as the Solids menu:
        // a successful EXTRUDE leaves the document in the 3D pane. Do this
        // synchronously so the NEXT `query ui` reads the new pane, not a
        // queued timer's future state.
        if (extrudeLine && documentSolidCount() > solidsBefore)
            revealSolid3d();
        // Command output (INSPECT listings, MEASURE results...) goes back to
        // the agent too — capture before refreshPromptAndMessages drains it
        // into the command-bar history.
        QJsonArray messages;
        for (const QString& m : m_ctx->messages())
            messages.append(m);
        refreshPromptAndMessages();
        m_canvas->markDocumentDirty();
        // Commands can change the selection (SELECT) or entity properties:
        // keep the Properties panel live for IPC-driven sessions too. The
        // Layers panel only needs its PCBVIS checkboxes re-read (a full
        // refresh would drop the row selection on every exec).
        m_propsPanel->refresh();
        m_layerPanel->refreshObjectTypes();
        m_netPanel->refresh();
        m_drcPanel->refresh();
        // Issue #6: the reply must not wait on the 3D rebuild. On a real
        // assembly `refreshFrom` (recomputes every shape's selection
        // structures) can exceed the CLI's 10 s read timeout, so the caller
        // sees `E_TIMEOUT` while the mutation is already applied. Defer the
        // visual sync to the event loop (coalesced per burst: a single
        // pending timer collapses into one rebuild) — the reply travels
        // first, the paint follows within a frame. The RPC verbs that
        // OBSERVE the scene (query/pick3d/viewdir/screenshot) flush the
        // pending sync synchronously first (flushIpc3dSync), so a capture
        // can never show a scene older than the document.
        if (!m_ipc3dSyncPending) {
            m_ipc3dSyncPending = true;
            m_ipc3dSyncTimer->start();
        }
        if (!r.ok)
            return {{QStringLiteral("error"), r.error},
                    {QStringLiteral("messages"), messages}};
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("entityCount"), qint64(m_doc->entityCount())},
                {QStringLiteral("messages"), messages}};
    }
    if (method == QLatin1String("recent")) {
        // t_1e902acf — drive the File > Open recent sub-menu headlessly.
        // `show` POPS the real built menu (non-modal QMenu::popup, never exec())
        // so an xvfb root capture can photograph it OPEN; `hide` closes it;
        // `clear` is the menu's "Clear list" over IPC; `shot PATH` grabs the
        // menu WIDGET itself (a legible, pixel-exact capture of the rows, since
        // an override-redirect popup is not composited into xwd -root under
        // Xvfb); no action = raw list.
        const QString action = params.value(QStringLiteral("action")).toString();
        if (action == QLatin1String("clear")) {
            clearRecentFiles();
            return m_recentFiles.toJson();
        }
        if (action == QLatin1String("shot")) {
            const QString path = params.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("recent shot needs a path")}};
            rebuildRecentMenu();
            m_recentMenu->popup(mapToGlobal(QPoint(24, 30)));
            qApp->processEvents(); // let the popup lay out + paint its actions
            qApp->processEvents();
            const QPixmap pm = m_recentMenu->grab();
            const bool ok = pm.save(path);
            m_recentMenu->hide();
            return {{QStringLiteral("ok"), ok},
                    {QStringLiteral("width"), pm.width()},
                    {QStringLiteral("height"), pm.height()},
                    {QStringLiteral("rows"), m_recentMenu->actions().size()}};
        }
        if (action == QLatin1String("show")) {
            rebuildRecentMenu();
            const QPoint at = mapToGlobal(QPoint(24, 30));
            m_recentMenu->popup(at);
        } else if (action == QLatin1String("hide")) {
            m_recentMenu->hide();
        }
        QJsonObject reply = m_recentFiles.toJson();
        reply.insert(QStringLiteral("visible"), m_recentMenu->isVisible());
        reply.insert(QStringLiteral("rows"), m_recentMenu->actions().size());
        return reply;
    }
    if (method == QLatin1String("query")) {
        flushIpc3dSync(); // never observe a scene older than the document
        const QString kind = params[QStringLiteral("kind")].toString();
        QJsonObject result{{QStringLiteral("count"), qint64(m_doc->entityCount())}};
        // t_1e902acf — the raw recent-files list: path/count/lastUsed plus the
        // computed `exists` flag, for a headless proof of the menu's contract.
        if (kind == QLatin1String("recent"))
            return m_recentFiles.toJson();
        // OUVRIR-FICHIER (t_a27ebb22) — what File > Open would open on right
        // now: {kind, startDir, lastDir, docDir, recentDir, recentDirs,
        //   places:[{label,path,role}], lastDirs}. Drives the proof without a
        // modal; also published inside `query ui` as `openDialog`.
        if (kind == QLatin1String("openDialog") || kind == QLatin1String("ui.openDialog"))
            return openDialogJson(FileDialogKind::Open);
        if (kind.isEmpty() || kind == QLatin1String("entities"))
            result[QStringLiteral("entities")] = queryjson::entitiesJson(*m_doc);
        if (kind == QLatin1String("layers"))
            result[QStringLiteral("layers")] = queryjson::layersJson(*m_doc);
        if (kind == QLatin1String("bounds"))
            result[QStringLiteral("bounds")] = queryjson::boundsJson(*m_doc);
        if (kind == QLatin1String("notes"))
            result[QStringLiteral("notes")] = queryjson::notesJson(*m_doc);
        if (kind == QLatin1String("blocks"))
            result[QStringLiteral("blocks")] = queryjson::blocksJson(*m_doc);
        if (kind == QLatin1String("layouts"))
            result[QStringLiteral("layouts")] = queryjson::layoutsJson(*m_doc);
        if (kind == QLatin1String("describe"))
            result[QStringLiteral("describe")] = queryjson::describeJson(*m_doc);
        if (kind == QLatin1String("view")) {
            // World->screen mapping: a headless driver that measures real
            // gestures (scripts/sch-ergo-bench.sh --target vikicad) clicks by
            // world point, not by guessing pixels.
            result[QStringLiteral("view")] = m_canvas->viewMapJson();
        }
        if (kind == QLatin1String("pick")) {
            // What the canvas would pick at a world point (the hit test the click
            // gesture uses), so a driver can CHECK its target before clicking.
            const Vec2d world{params[QStringLiteral("x")].toDouble(),
                              params[QStringLiteral("y")].toDouble()};
            const bool companion = params[QStringLiteral("target")].toString()
                                   == QLatin1String("companion");
            const Document* doc = companion ? m_companionDoc.get() : m_doc.get();
            CanvasWidget* canvas = companion ? m_companionCanvas : m_canvas;
            QString role;
            QString ref;
            QString net;
            qint64 hit = -1;
            if (doc && canvas) {
                // E2 — the CLICK rule, not "nearest": a driver checks its target
                // against the same priority a real click applies, or it is
                // checking a rule the click does not use. (Off a board the two
                // coincide: the stack falls back to distance.)
                const EntityId id = canvas->topPickable(world);
                if (id != kInvalidEntityId) {
                    hit = qint64(id);
                    if (const Entity* e = doc->entity(id)) {
                        role = e->extra().value(QStringLiteral("pcb.role")).toString();
                        if (role.isEmpty())
                            role = e->extra().value(QStringLiteral("sch.role")).toString();
                    }
                    ref = pcb::componentOfEntity(*doc, id);
                    net = pcb::netOfEntity(*doc, id);
                }
            }
            result[QStringLiteral("id")] = hit;
            result[QStringLiteral("role")] = role;
            result[QStringLiteral("ref")] = ref;
            result[QStringLiteral("net")] = net;
        }
        if (kind == QLatin1String("digest")) {
            // The document's identity (see io/QueryJson.h): what "the same state"
            // means across a save, which the SQLite container cannot say.
            result[QStringLiteral("digest")] = queryjson::documentDigest(*m_doc);
        }
        if (kind == QLatin1String("pick")) {
            // E2 — the pick STACK at a world point, computed by the canvas
            // itself: the same rule a real click uses, so a headless proof can
            // say WHY the top-of-stack object was chosen (rank vs distance)
            // instead of only which one it was.
            // Same canvas the click gesture targets (E5's companion included).
            CanvasWidget* pickCanvas =
                params.value(QStringLiteral("target")).toString() == QLatin1String("companion")
                    ? m_companionCanvas
                    : m_canvas;
            if (pickCanvas)
                result[QStringLiteral("pick")] =
                    pickCanvas->pickJson(params.value(QStringLiteral("x")).toDouble(),
                                         params.value(QStringLiteral("y")).toDouble());
        }
        if (kind == QLatin1String("ui")) {
            // Layout self-description for the gui-smoke harness: the tool tab
            // strip and the tabified right-side docks.
            QJsonArray tabs;
            if (m_toolTabs)
                for (int i = 0; i < m_toolTabs->count(); ++i)
                    tabs.append(m_toolTabs->tabText(i));
            result[QStringLiteral("toolTabs")] = tabs;
            // OUVRIR-FICHIER (t_a27ebb22) — the file-dialog state File > Open
            // would use NOW (startDir, places:[{label,path,role}], lastDir).
            result[QStringLiteral("openDialog")] = openDialogJson(FileDialogKind::Open);
            QJsonArray docks;
            if (auto* props =
                    findChild<QDockWidget*>(QStringLiteral("propsDock"))) {
                docks.append(props->windowTitle());
                for (QDockWidget* d : tabifiedDockWidgets(props))
                    docks.append(d->windowTitle());
            }
            result[QStringLiteral("tabbedDocks")] = docks;
            // What the Properties panel currently SHOWS (key/value rows):
            // lets an agent verify the gerber inspector after a SELECT.
            result[QStringLiteral("propRows")] = m_propsPanel->tableRows();
            // M10 — the Nets tree and the DRC list as the WINDOW shows them: the
            // selected net, the search entry, the visible row count, the index's
            // digest and what the last update cost. A headless harness asserts on
            // this instead of on a screenshot of a tree.
            result[QStringLiteral("nets")] = m_netPanel ? m_netPanel->stateJson()
                                                        : QJsonObject{};
            result[QStringLiteral("drc")] = m_drcPanel ? m_drcPanel->stateJson()
                                                       : QJsonObject{};
            // LIB-13 — the browser's own model as the window shows it: counts,
            // the 5 symbols and 2 footprints, the search, the selected row,
            // the resolved trio and the document that Place will act on.
            result[QStringLiteral("library")] = m_libraryPanel ? m_libraryPanel->stateJson()
                                                               : QJsonObject{};
            // PASSERELLE — the agent dock's own state: transport, profile or
            // endpoint (never the key VALUE), running/status/elapsed, transcript,
            // context preview and the last issue URL. t_7076f11d adds `visible`
            // (is the window SHOWING the dock right now?) and `action` (the
            // status-bar button's label and visibility), so a harness proves a
            // fresh window starts closed and one action brings it to the front.
            {
                QJsonObject passerelleState =
                    m_passerellePanel ? m_passerellePanel->stateJson() : QJsonObject{};
                if (auto* pdock =
                        findChild<QDockWidget*>(QStringLiteral("passerelleDock")))
                    passerelleState[QStringLiteral("visible")] = passerelleDockShown();
                passerelleState[QStringLiteral("action")] = QJsonObject{
                    {QStringLiteral("label"),
                     m_passerelleButton ? m_passerelleButton->text() : QString()},
                    {QStringLiteral("visible"),
                     m_passerelleButton && m_passerelleButton->isVisible()}};
                result[QStringLiteral("passerelle")] = passerelleState;
            }
            // LIB-14 — the last library drop as a WORDS line the command bar
            // shows, so `query ui` and the `drop` verb cannot describe the same
            // gesture differently. Empty before any drop.
            result[QStringLiteral("lastDrop")] = m_lastDropMessage;
            // PCB-A3 — the DRAG gesture: what is grabbed right now (object,
            // preview, the transaction the release opens) and what the last drag
            // did (entities moved, followers, ONE undo, the DRC verdict around it).
            result[QStringLiteral("drag")] = m_canvas->dragJson();
            result[QStringLiteral("lastDrag")] = m_canvas->lastDragJson();
            // SCHEMA drag — the sheet's gesture, live and after the release:
            // {kind,target,delta,refused}, the card's headless proof.
            result[QStringLiteral("schDrag")] = m_canvas->schDragJson();
            result[QStringLiteral("lastSchDrag")] = m_canvas->lastSchDragJson();
            // PCB-UX1 — the ratsnest as the canvas is showing it: the edges, and
            // whether that answer is the preview of a pending placement or the
            // committed board, with the cost of the last refresh. "Live" is a
            // number, and this is where the number comes from.
            result[QStringLiteral("ratsnest")] = m_canvas->ratsnestJson();
            // E1: what the PCB canvas is actually showing, and what it costs
            // to paint at the current zoom. `renderMs` is measured on this
            // query (the committed-entity layer is rebuilt), so a latency
            // claim always comes with the camera it was measured at.
            result[QStringLiteral("canvas")] = m_canvas->renderStatsJson();
            // E6: the MENUS as the window really built them (title, text, shortcut,
            // enabled). "Every action reachable by a shortcut shows that shortcut in
            // its menu entry" is a claim, and a claim about a menu is only proven by
            // reading the menu — not by reading the table it was built from.
            QJsonArray menus;
            for (const QAction* topAct : menuBar()->actions()) {
                const QMenu* m = topAct->menu();
                if (!m)
                    continue;
                QJsonArray entries;
                for (const QAction* a : m->actions()) {
                    QJsonObject row{{QStringLiteral("text"), a->text()},
                                    {QStringLiteral("enabled"), a->isEnabled()}};
                    const QKeySequence sc = a->shortcut();
                    if (!sc.isEmpty())
                        row[QStringLiteral("shortcut")] = sc.toString(QKeySequence::PortableText);
                    if (a->menu())
                        row[QStringLiteral("submenu")] = true;
                    entries.append(row);
                }
                menus.append(QJsonObject{{QStringLiteral("title"), m->title()},
                                         {QStringLiteral("entries"), entries}});
            }
            result[QStringLiteral("menus")] = menus;
            // t_1e902acf — the File > Open recent SUB-MENU as the window builds
            // it: force the rebuild (aboutToShow does the same on a real click),
            // then publish every row's label + enabled state. A headless proof
            // reads THESE rows, so "missing file = greyed (introuvable)" is
            // measured on the actual menu, not inferred from the store.
            rebuildRecentMenu();
            QJsonArray recentRows;
            for (const QAction* a : m_recentMenu->actions()) {
                QJsonObject row{{QStringLiteral("text"), a->text()},
                                {QStringLiteral("enabled"), a->isEnabled()},
                                {QStringLiteral("separator"), a->isSeparator()},
                                {QStringLiteral("objectName"), a->objectName()}};
                if (!a->statusTip().isEmpty())
                    row[QStringLiteral("path")] = a->statusTip();
                recentRows.append(row);
            }
            result[QStringLiteral("recentMenu")] = recentRows;
            // E6: what is typed in the command bar right now — the proof that a key
            // which is not a shortcut reached the input field instead of a gesture.
            result[QStringLiteral("commandBar")] = m_commandBar->inputText();
            result[QStringLiteral("prompt")] = m_commandBar->promptText();
            // 48 lines, not 12: this read-out is a HARNESS surface, and a gesture
            // that reports a bundle (ACTIVEROUTE: nets, links, one line per lane,
            // the DRC guardrail around it) prints ~35 lines. A 12-line tail hid the
            // very lines a proof has to assert — the net count and the number of
            // guide vertices received — while still showing the copper's tail.
            result[QStringLiteral("log")] = QJsonArray::fromStringList(
                m_commandBar->historyTail(48));
            // The five object-family switches, read from the view itself (the
            // LayerPanel checkboxes mirror this; an agent asserts on it).
            QJsonObject objectTypes;
            for (const QString& kind : {QStringLiteral("tracks"), QStringLiteral("vias"),
                                        QStringLiteral("pads"), QStringLiteral("texts"),
                                        QStringLiteral("regions")})
                objectTypes.insert(kind, m_canvas->objectKindVisible(kind));
            result[QStringLiteral("objectTypes")] = objectTypes;
            // E2 — the selection, the filter entry, the mask and the status-bar
            // readout, so the harness asserts on what the WINDOW shows rather
            // than on what the command replies said.
            QJsonArray selectionIds;
            for (const EntityId id : m_selection.ids())
                selectionIds.append(qint64(id));
            result[QStringLiteral("selection")] = selectionIds;
            result[QStringLiteral("filter")]
                = m_filterEdit ? m_filterEdit->text() : QString();
            result[QStringLiteral("mask")] = QJsonObject{
                {QStringLiteral("count"), qint64(m_ctx ? m_ctx->mask().size() : 0)},
                {QStringLiteral("digest"),
                 m_ctx ? query::visibilityDigest(*m_doc, m_ctx->mask()) : QString()},
            };
            result[QStringLiteral("hover")] = QJsonObject{
                {QStringLiteral("id"), qint64(m_canvas->hoveredEntity())},
                {QStringLiteral("text"), m_hoverLabel ? m_hoverLabel->text() : QString()},
            };
            result[QStringLiteral("maskLabel")] = m_maskLabel ? m_maskLabel->text() : QString();
            // Which widget holds the Qt keyboard focus, and which window is
            // active. A headless harness that types has to know whether its
            // keystrokes can land at all (no window manager under Xvfb means no
            // X focus and, in Qt, no active window).
            result[QStringLiteral("focusWidget")] = [] {
                if (const QWidget* w = QApplication::focusWidget())
                    return w->objectName().isEmpty() ? QString::fromLatin1(w->metaObject()->className())
                                                     : w->objectName();
                return QStringLiteral("<none>");
            }();
            result[QStringLiteral("windowActive")] = isActiveWindow();
            // Where the filter entry sits on screen, so a driver can CLICK it
            // (and then type) instead of depending on a keyboard shortcut: under
            // Xvfb with no window manager, Qt gets no activation and shortcuts
            // never fire — the click still does.
            if (m_filterEdit) {
                const QPoint tl = m_filterEdit->mapToGlobal(QPoint(0, 0));
                result[QStringLiteral("filterRect")] = QJsonObject{
                    {QStringLiteral("x"), tl.x()},
                    {QStringLiteral("y"), tl.y()},
                    {QStringLiteral("w"), m_filterEdit->width()},
                    {QStringLiteral("h"), m_filterEdit->height()},
                };
            }
            if (m_filterClearBtn) {
                const QPoint tl = m_filterClearBtn->mapToGlobal(QPoint(0, 0));
                result[QStringLiteral("filterClearRect")] = QJsonObject{
                    {QStringLiteral("x"), tl.x()},
                    {QStringLiteral("y"), tl.y()},
                    {QStringLiteral("w"), m_filterClearBtn->width()},
                    {QStringLiteral("h"), m_filterClearBtn->height()},
                };
            }
            // t_dbb9537f — where the mode chip sits on screen, so a driver can
            // CLICK it and read its menu: under Xvfb with no window manager a
            // shortcut never fires, but a click does (the filter entry's lesson).
            if (m_modeChip) {
                const QPoint tl = m_modeChip->mapToGlobal(QPoint(0, 0));
                result[QStringLiteral("modeChipRect")] = QJsonObject{
                    {QStringLiteral("x"), tl.x()},
                    {QStringLiteral("y"), tl.y()},
                    {QStringLiteral("w"), m_modeChip->width()},
                    {QStringLiteral("h"), m_modeChip->height()},
                };
            }
            // E5 — what the link is showing: the two sides, the ordered
            // cross-selection and the digest EACH view would compute, the
            // highlighted net, and the named gap. An agent proves the two views
            // agree by comparing primaryDigest and companionDigest, which are
            // computed from the entities each canvas actually holds.
            result[QStringLiteral("link")] = linkJson();
            // t_dbb9537f — WHICH mode the window is in: the chip's own text, the
            // machine name a harness asserts on (`doc` never a translated label),
            // and the companion pane the chip navigates to. A reader that cannot
            // see the status bar asks this instead.
            QJsonObject companion{
                {QStringLiteral("open"), m_companionDoc != nullptr},
                {QStringLiteral("side"),
                 m_companionDoc
                     ? QLatin1String(pcb::sideName(pcb::sideOf(*m_companionDoc)))
                     : QString()},
                {QStringLiteral("path"), m_companionPath},
            };
            result[QStringLiteral("mode")] = QJsonObject{
                {QStringLiteral("doc"),
                 m_doc ? QLatin1String(pcb::modeDocKey(pcb::sideOf(*m_doc))) : QString()},
                {QStringLiteral("view"),
                 is3dView() ? QStringLiteral("3d") : QStringLiteral("2d")},
                {QStringLiteral("label"), currentModeLabel()},
                {QStringLiteral("companion"), companion},
            };
            // t_f8cdf536 — the DOCUMENT tabs: what each one holds, which one is
            // active, and the chords the window installed for them (read FROM
            // the keymap table, so a rebind shows up here too).
            result[QStringLiteral("tabs")] = tabsJson();
            result[QStringLiteral("activeTab")] = m_activeTab;
            // The window title is NOT capturable under Xvfb without a window
            // manager (there is no decoration to grab). Publish it here so a
            // harness reads the SAME title the chip and the canvas caption
            // derive from pcb::modeLabel().
            result[QStringLiteral("windowTitle")] = windowTitle();
            // The bar appears with the SECOND document (see updateTabBar): a
            // harness asserts the surface exists instead of reading pixels.
            result[QStringLiteral("tabBarVisible")] =
                m_docTabBar && m_docTabBar->isVisible();
            QJsonObject tabKeys;
            for (const char* action : {"doc.tab.next", "doc.tab.prev", "doc.tab.close"}) {
                const KeyBinding* b = Keymap::active().find(QLatin1String(action));
                tabKeys.insert(QLatin1String(action), b ? b->chord : QString());
            }
            result[QStringLiteral("tabKeys")] = tabKeys;
        }
        return result;
    }
    if (method == QLatin1String("new")) {
        // `connect new schematic|pcb` — the IPC twin of File > New Schematic/PCB
        // and `new --kind`. The SAME newDocumentTab() routine opens the tab,
        // and the reply carries the mode from the SAME sideOf() the chip reads.
        const QString newKind = params.value(QStringLiteral("kind")).toString();
        const int index = newDocumentTab(newKind);
        if (index < 0)
            return {{QStringLiteral("error"),
                     m_lastOpenError.isEmpty() ? QStringLiteral("new needs schematic or pcb")
                                               : m_lastOpenError}};
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("mode"),
                 QLatin1String(pcb::modeDocKey(pcb::sideOf(*m_doc)))},
                {QStringLiteral("label"), currentModeLabel()},
                {QStringLiteral("tab"), index},
                {QStringLiteral("entityCount"), qint64(m_doc->entityCount())},
                {QStringLiteral("documentDigest"),
                 queryjson::documentDigest(*m_doc)},
                {QStringLiteral("message"), m_lastOpenMessage.isEmpty()
                                                ? currentModeLabel()
                                                : m_lastOpenMessage}};
    }
    if (method == QLatin1String("open")) {
        // One path, or a "paths" array — the IPC face of File>Open's
        // multi-select: several Gerber/Excellon files open as ONE kit, one
        // layer per file, in a single undo step.
        QStringList paths;
        const QJsonArray list = params.value(QStringLiteral("paths")).toArray();
        for (const QJsonValue v : list)
            if (const QString p = v.toString(); !p.isEmpty())
                paths << p;
        const QString single = params[QStringLiteral("path")].toString();
        if (!single.isEmpty())
            paths << single;
        if (paths.isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("open needs a path")}};
        // Same dispatch as File>Open: .vkd/.dxf/.dwg/.step/.stl, a directory
        // opens as a Gerber kit, a selection of fab files as a multi-layer kit.
        if (!openPaths(paths))
            return {{QStringLiteral("error"),
                     m_lastOpenError.isEmpty()
                         ? QStringLiteral("could not open %1")
                               .arg(paths.join(QStringLiteral(", ")))
                         : m_lastOpenError}};
        QJsonObject reply{{QStringLiteral("ok"), true}};
        // Mirror the CLI "import" JSON: importer warnings (e.g. "valid but
        // empty" fab files) must reach the IPC caller too, not only the
        // command-bar history.
        if (!m_openWarnings.isEmpty())
            reply[QStringLiteral("warnings")] =
                QJsonArray::fromStringList(m_openWarnings);
        // A DXF/DWG open publishes the same facts as the CLI reply (generation,
        // reader, entities, wall time, summary line): the window's headless
        // face answers what its command bar says.
        if (!m_lastDxfOpen.isEmpty())
            reply[QStringLiteral("import")] = m_lastDxfOpen;
        return reply;
    }
    if (method == QLatin1String("drop")) {
        // LIB-14 — a library drop WITHOUT a mouse: `drop library KIND NAME X Y`
        // feeds the SAME funnel a mouse release does, at the given world point,
        // so a headless harness proves the gesture through the command bar line
        // and the +1 entity / 1 undo the window itself reports.
        const QString kind = params.value(QStringLiteral("library")).toString();
        if (!kind.isEmpty()) {
            const QString name = params.value(QStringLiteral("name")).toString();
            const double x = params.value(QStringLiteral("x")).toDouble(0.0);
            const double y = params.value(QStringLiteral("y")).toDouble(0.0);
            if (name.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("drop library needs a name")}};
            const Vec2d world{x, y};
            QString message;
            if (!placeLibraryRow(kind, name, &world, &message))
                return {{QStringLiteral("error"), message}};
            m_lastDropMessage = message;
            m_commandBar->appendHistory(message);
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("message"), message},
                    {QStringLiteral("kind"), kind},
                    {QStringLiteral("name"), name},
                    {QStringLiteral("at"), QJsonArray{x, y}},
                    {QStringLiteral("count"), qint64(m_doc ? m_doc->entityCount() : 0)}};
        }
        // t_59a9787d — the drop WITHOUT a mouse. A headless harness feeds the
        // same path list the window would receive from a file manager, and reads
        // back the very line the command bar shows (plus the new entity count).
        // interactive=false: an IPC drop never opens a modal dialog — it REFUSES
        // a modified document and says why, exactly like the IPC "open".
        QStringList paths;
        const QJsonArray list = params.value(QStringLiteral("paths")).toArray();
        for (const QJsonValue v : list)
            if (const QString p = v.toString(); !p.isEmpty())
                paths << p;
        const QString single = params[QStringLiteral("path")].toString();
        if (!single.isEmpty())
            paths << single;
        if (paths.isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("drop needs a path")}};
        if (!dropPaths(paths, /*interactive=*/false))
            return {{QStringLiteral("error"),
                     m_lastOpenError.isEmpty()
                         ? QStringLiteral("could not drop %1 file(s)").arg(paths.size())
                         : m_lastOpenError}};
        QJsonObject reply{{QStringLiteral("ok"), true},
                          {QStringLiteral("message"), m_lastDropMessage},
                          {QStringLiteral("count"), qint64(m_doc->entityCount())}};
        if (!m_openWarnings.isEmpty())
            reply[QStringLiteral("warnings")] =
                QJsonArray::fromStringList(m_openWarnings);
        return reply;
    }
    if (method == QLatin1String("tab")) {
        // t_f8cdf536 — the document tabs, driven headlessly (the same surface
        // `query ui` publishes): open a second document, switch to it and back,
        // close one. `activate` answers with the selection and the camera the
        // tab came back with, so a restore is a MEASURED claim and not a guess.
        const QString action = params.value(QStringLiteral("action")).toString();
        const auto tabReply = [this](bool ok) {
            QJsonObject reply{{QStringLiteral("ok"), ok},
                              {QStringLiteral("active"), m_activeTab},
                              {QStringLiteral("tabs"), tabsJson()}};
            return reply;
        };
        if (action.isEmpty() || action == QLatin1String("list"))
            return tabReply(true);
        if (action == QLatin1String("open")) {
            const QString path = params.value(QStringLiteral("path")).toString();
            if (path.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("tab open needs a path")}};
            if (!openPaths({path}))
                return {{QStringLiteral("error"),
                         m_lastOpenError.isEmpty()
                             ? QStringLiteral("could not open %1").arg(path)
                             : m_lastOpenError}};
            return tabReply(true);
        }
        if (action == QLatin1String("activate")) {
            const int index = params.value(QStringLiteral("index")).toInt(-1);
            if (index < 0 || index >= int(m_tabs.size()))
                return {{QStringLiteral("error"),
                         QStringLiteral("no tab %1 (the window holds %2)")
                             .arg(index < 0 ? 0 : index + 1)
                             .arg(m_tabs.size())}};
            activateTab(index);
            // t_1e902acf — `tab activate N` re-opens (uses) that document.
            recordActiveTabUse();
            QJsonObject reply = tabReply(true);
            QJsonArray selection;
            for (const EntityId id : m_selection.ids())
                selection.append(qint64(id));
            reply[QStringLiteral("selection")] = selection;
            reply[QStringLiteral("view")] = m_canvas->viewMapJson();
            return reply;
        }
        if (action == QLatin1String("close")) {
            const int index = params.contains(QStringLiteral("index"))
                                  ? params.value(QStringLiteral("index")).toInt()
                                  : m_activeTab;
            if (!closeTab(index, /*interactive=*/false))
                return {{QStringLiteral("error"),
                         m_lastTabError.isEmpty()
                             ? QStringLiteral("could not close tab %1").arg(index + 1)
                             : m_lastTabError}};
            return tabReply(true);
        }
        return {{QStringLiteral("error"),
                 QStringLiteral("unknown tab action: %1 (open, close, activate, list)")
                     .arg(action)}};
    }
    if (method == QLatin1String("save")) {
        QString path = params[QStringLiteral("path")].toString();
        if (path.isEmpty())
            path = m_doc->filePath();
        if (path.isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("no file path")}};
        QString error;
        // Issue #14: the reply now names the container it wrote. A save that
        // answers ok:true used to be silent about writing a .vkd under a
        // .PcbDoc name; the extension check lives in NativeStore::save (the
        // single write path) and this key makes the successful case explicit
        // too, so no caller has to infer the format from the extension.
        if (!NativeStore::save(*m_doc, path, error))
            return {{QStringLiteral("error"), error}};
        m_doc->setFilePath(path);
        m_savedStateId = m_doc->stateId();
        updateWindowTitle();
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("savedTo"), path},
                {QStringLiteral("format"), QStringLiteral("vkd")}};
    }
    if (method == QLatin1String("view3d")) {
        const bool on = params[QStringLiteral("on")].toBool(true);
        setView3D(on);
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("is3d"),
                 m_3dButton ? m_3dButton->isChecked() : false}};
    }
    if (method == QLatin1String("pick3d")) {
        flushIpc3dSync(); // never pick a stale scene
        if (!m_occtView || m_viewStack->currentWidget() != m_occtView)
            return {{QStringLiteral("error"), QStringLiteral("not in 3D view")}};
        // Coords in physical view pixels; default to the view centre.
        const int cx = params[QStringLiteral("x")].toInt(-1);
        const int cy = params[QStringLiteral("y")].toInt(-1);
        const QString info = (cx < 0 || cy < 0) ? m_occtView->pickCenter()
                                                : m_occtView->pickAtPhysical(cx, cy);
        return {{QStringLiteral("ok"), true}, {QStringLiteral("picked"), info}};
    }
    if (method == QLatin1String("viewdir")) {
        // The agent's eyes: aim the 3D camera along a standard view
        // (TOP/BOTTOM/FRONT/BACK/LEFT/RIGHT/ISO) — setStandardView also
        // FitAlls, so a following `screenshot` frames the whole scene.
        flushIpc3dSync(); // never aim the camera at a stale scene
        if (!m_occtView || m_viewStack->currentWidget() != m_occtView)
            return {{QStringLiteral("error"), QStringLiteral("not in 3D view")}};
        const QString name = params[QStringLiteral("name")].toString();
        if (!m_occtView->setStandardView(name))
            return {{QStringLiteral("error"),
                     QStringLiteral("unknown view: %1 (try TOP/BOTTOM/FRONT/"
                                    "BACK/LEFT/RIGHT/ISO)")
                         .arg(name)}};
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("view"), name.toUpper()}};
    }
    if (method == QLatin1String("sketchface")) {
        beginSketchOnFace();
        return {{QStringLiteral("ok"), true}};
    }
    if (method == QLatin1String("insertstep")) {
        // Issue #7: a big mesh (BP3D/Pitt parts run ~6k+ faces) makes this
        // method take longer than the caller's reply wait window, and the
        // caller saw a fake E_TIMEOUT while the insert was proceeding fine.
        // The refresh below is the expensive tail — defer it to the event
        // loop (same coalesced timer the exec verb uses) so the reply only
        // waits on the parse + document transaction itself.
        QString error;
        const int before = m_doc->entityCount();
        if (!insertComponentFile(params[QStringLiteral("path")].toString(), error,
                                 /*refreshView=*/false))
            return {{QStringLiteral("error"),
                     error.isEmpty() ? QStringLiteral("insert failed") : error}};
        if (!m_ipc3dSyncPending) {
            m_ipc3dSyncPending = true;
            m_ipc3dSyncRefreshAsm = true;
            m_ipc3dSyncTimer->start();
        }
        // What landed (issue #7): names + per-solid triangle counts for mesh
        // components, so the agent knows the MESH2SOLID cost BEFORE issuing
        // it (sewing runs ~one face per triangle; see the
        // kMeshToSolidMaxTriangles notes) and can pick the offline path or a
        // raised --timeout instead of a blind timeout error.
        QJsonArray inserted;
        int triangles = 0;
        const auto order = m_doc->drawOrder();
        for (size_t i = before; i < order.size(); ++i) {
            const EntityId id = order[i];
            const auto* solid =
                dynamic_cast<const SolidEntity*>(m_doc->entity(id));
            if (!solid)
                continue;
            QJsonObject row{{QStringLiteral("id"), qint64(id)},
                            {QStringLiteral("name"), solid->component}};
            const int tri = meshTriangleCount(solid->shape());
            if (tri > 0) {
                row[QStringLiteral("triangles")] = tri;
                triangles += tri;
            }
            inserted.append(row);
        }
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("inserted"), inserted},
                {QStringLiteral("entityCount"),
                 qint64(m_doc->entityCount())},
                {QStringLiteral("triangles"), triangles}};
    }
    if (method == QLatin1String("boardsetup")) {
        // The Board Setup panel, for a harness: `state` returns the numbers the
        // screenshot shows, `tab N` shows one tab, `capture` grabs the panel (not
        // the canvas) to a PNG so a proof can cite the screen itself.
        const QString action = params[QStringLiteral("action")].toString(
            QStringLiteral("state"));
        if (action == QLatin1String("state")) {
            if (!m_doc->hasPcbDesign())
                return {{QStringLiteral("ok"), false},
                        {QStringLiteral("error"),
                         QStringLiteral("the open document carries no design model")}};
            m_boardSetupPanel->refresh();
            return m_boardSetupPanel->stateJson();
        }
        if (action == QLatin1String("tab")) {
            m_boardSetupPanel->showTab(params[QStringLiteral("index")].toInt());
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("tab"), params[QStringLiteral("index")].toInt()}};
        }
        if (action == QLatin1String("capture")) {
            const QString path = params[QStringLiteral("path")].toString();
            if (path.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("path required")}};
            m_boardSetupPanel->refresh();
            // A capture is evidence, so the panel gets the room a reader needs even
            // when the session is a bare Xvfb (measured: docks lay out at 284x246
            // there, and the matrix becomes a column of ellipses).
            const QSize want(params[QStringLiteral("width")].toInt(900),
                             params[QStringLiteral("height")].toInt(700));
            QWidget* dock = findChild<QDockWidget*>(QStringLiteral("boardSetupDock"));
            if (!capturePanel(m_boardSetupPanel, dock, path, want))
                return {{QStringLiteral("error"),
                         QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("savedTo"), path},
                    {QStringLiteral("width"), m_boardSetupPanel->width()},
                    {QStringLiteral("height"), m_boardSetupPanel->height()}};
        }
        return {{QStringLiteral("error"),
                 QStringLiteral("unknown boardsetup action: %1 (state, tab, capture)")
                     .arg(action)}};
    }
    if (method == QLatin1String("ruleinspector")) {
        const QString action = params[QStringLiteral("action")].toString(
            QStringLiteral("state"));
        if (action == QLatin1String("state")) {
            m_ruleInspectorPanel->refresh();
            return m_ruleInspectorPanel->stateJson();
        }
        if (action == QLatin1String("capture")) {
            const QString path = params[QStringLiteral("path")].toString();
            if (path.isEmpty())
                return {{QStringLiteral("error"), QStringLiteral("path required")}};
            m_ruleInspectorPanel->refresh();
            const QSize want(params[QStringLiteral("width")].toInt(860),
                             params[QStringLiteral("height")].toInt(320));
            QWidget* dock = findChild<QDockWidget*>(QStringLiteral("ruleInspectorDock"));
            if (!capturePanel(m_ruleInspectorPanel, dock, path, want))
                return {{QStringLiteral("error"),
                         QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("savedTo"), path},
                    {QStringLiteral("width"), m_ruleInspectorPanel->width()},
                    {QStringLiteral("height"), m_ruleInspectorPanel->height()}};
        }
        return {{QStringLiteral("error"),
                 QStringLiteral("unknown ruleinspector action: %1 (state, capture)")
                     .arg(action)}};
    }
    if (method == QLatin1String("companion")) {
        // E5 — the visible half of M3: the OTHER side of the link, beside the
        // document being edited. `path` empty/missing = report what is open;
        // `path` present and empty = close the pane.
        const QString path = params[QStringLiteral("path")].toString();
        if (path.isEmpty() && params.contains(QStringLiteral("path")) &&
            params[QStringLiteral("path")].isString()) {
            closeCompanion();
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("closed"), true},
                    {QStringLiteral("link"), linkJson()}};
        }
        if (!path.isEmpty()) {
            QString error;
            if (!openCompanion(path, error))
                return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), error}};
        }
        return {{QStringLiteral("ok"), true}, {QStringLiteral("link"), linkJson()}};
    }
    if (method == QLatin1String("pick2d")) {
        // E5 — the CLICK gesture at a world point on a named canvas (primary or
        // companion): the same hit test, the same selection rules and the same
        // link propagation as a press/release. A headless driver drives the
        // GESTURE, never the selection set.
        const QString target = params[QStringLiteral("target")].toString();
        const Vec2d world{params[QStringLiteral("x")].toDouble(),
                          params[QStringLiteral("y")].toDouble()};
        const bool keep = params[QStringLiteral("keep")].toBool(false);
        CanvasWidget* canvas =
            target == QLatin1String("companion") ? m_companionCanvas : m_canvas;
        if (!canvas || (target == QLatin1String("companion") && !m_companionDoc))
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"),
                     QStringLiteral("no companion view is open")}};
        if (params[QStringLiteral("double")].toBool(false))
            canvas->simulateDoubleClick(world);
        else
            canvas->simulateClick(world, keep);
        return {{QStringLiteral("ok"), true}, {QStringLiteral("link"), linkJson()}};
    }
    if (method == QLatin1String("drag2d")) {
        // PCB-A3 — the DRAG gesture at two world points on a named canvas
        // (primary or companion): the same press → move → release a hand makes,
        // so a headless driver drives the GESTURE and never edits the document.
        // `snap` applies the canvas's grid snap to the translation, as the
        // toggle does.
        const QString target = params[QStringLiteral("target")].toString();
        CanvasWidget* canvas =
            target == QLatin1String("companion") ? m_companionCanvas : m_canvas;
        if (!canvas || (target == QLatin1String("companion") && !m_companionDoc))
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"),
                     QStringLiteral("no companion view is open")}};
        const Vec2d from{params[QStringLiteral("x")].toDouble(),
                         params[QStringLiteral("y")].toDouble()};
        const Vec2d to{params[QStringLiteral("to_x")].toDouble(),
                       params[QStringLiteral("to_y")].toDouble()};
        const bool snap = params[QStringLiteral("snap")].toBool(false);
        if (!canvas->simulateDrag(from, to, snap))
            return {{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("nothing draggable at (%1, %2)")
                                                  .arg(from.x, 0, 'f', 3)
                                                  .arg(from.y, 0, 'f', 3)},
                    {QStringLiteral("drag"), canvas->dragJson()},
                    {QStringLiteral("schDrag"), canvas->schDragJson()}};
        // A SHEET publishes its own report (kind/target/delta/refused, one
        // transaction); a board keeps the PCB one. Both are the SAME gesture.
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("drag"), canvas->lastDragJson()},
                {QStringLiteral("schDrag"), canvas->schDragJson()},
                {QStringLiteral("lastSchDrag"), canvas->lastSchDragJson()},
                {QStringLiteral("link"), linkJson()}};
    }
    if (method == QLatin1String("screenshot")) {
        const QString path = params[QStringLiteral("path")].toString();
        if (path.isEmpty())
            return {{QStringLiteral("error"), QStringLiteral("path required")}};
        // E5 — WHOLE WINDOW: both panes, the docks, and the captions painted into
        // each canvas. This is the capture the schematic↔PCB link is proved with;
        // the older verbs stay canvas-only (a clean capture must stay geometry).
        if (params[QStringLiteral("window")].toBool(false)) {
            const QPixmap shot = grab();
            if (!shot.save(path))
                return {{QStringLiteral("error"), QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true}, {QStringLiteral("savedTo"), path},
                    {QStringLiteral("width"), shot.width()},
                    {QStringLiteral("height"), shot.height()}};
        }
        // Optional "overlays": false (CLI: `screenshot PATH clean`) captures
        // the 2D document WITHOUT decorations (grid, UCS icon, crosshair,
        // snap glyphs) — geometry-only, for image diffs against reference
        // renderers. By definition a 2D document render, so it applies even
        // while the 3D view is active (it must not be silently ignored).
        // Absent = historic behavior (active-view grab).
        if (!params[QStringLiteral("overlays")].toBool(true)) {
            if (!m_canvas->contentImage().save(path))
                return {{QStringLiteral("error"),
                         QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true}, {QStringLiteral("savedTo"), path}};
        }
        // In 3D, dump the OCCT framebuffer (QWidget::grab can't capture a
        // native GL window). Otherwise grab the 2D canvas.
        flushIpc3dSync(); // a capture must show the document, not the pre-exec scene
        const bool in3d = m_occtView && m_viewStack &&
                          m_viewStack->currentWidget() == m_occtView;
        if (in3d) {
            if (!m_occtView->dumpToFile(path))
                return {{QStringLiteral("error"),
                         QStringLiteral("3D dump failed")}};
            return {{QStringLiteral("ok"), true}, {QStringLiteral("savedTo"), path}};
        }
        const QPixmap shot = m_canvas->grab();
        if (!shot.save(path))
            return {{QStringLiteral("error"), QStringLiteral("cannot write %1").arg(path)}};
        return {{QStringLiteral("ok"), true}, {QStringLiteral("savedTo"), path}};
    }
    // M10 — the Nets tree and the DRC list, driven headlessly (the `anim` verb's
    // precedent): raise the dock, type in the search box, or activate a row.
    // `activate` runs the SAME slot the double-click signal is connected to, so a
    // harness proves the gesture and not a second implementation of it.
    if (method == QLatin1String("nets")) {
        if (!m_netPanel)
            return {{QStringLiteral("error"), QStringLiteral("no nets panel")}};
        if (params.value(QStringLiteral("show")).toBool(false)) {
            if (auto* dock = findChild<QDockWidget*>(QStringLiteral("netDock")))
                dock->raise();
        }
        if (params.contains(QStringLiteral("filter"))) {
            m_netPanel->setFilter(params.value(QStringLiteral("filter")).toString());
        }
        if (params.contains(QStringLiteral("expand")))
            m_netPanel->expandNets(params.value(QStringLiteral("expand")).toBool());
        const QJsonObject activate = params.value(QStringLiteral("activate")).toObject();
        if (!activate.isEmpty()) {
            const QString kind = activate.value(QStringLiteral("kind")).toString();
            const QString key = activate.value(QStringLiteral("key")).toString();
            if (kind == QLatin1String("net"))
                focusNet(key);
            else if (kind == QLatin1String("component"))
                focusComponent(key);
            else if (kind == QLatin1String("object"))
                focusObjects({EntityId(key.toLongLong())});
            else
                return {{QStringLiteral("error"),
                         QStringLiteral("activate.kind must be net, component or object")}};
        }
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("nets"), m_netPanel->stateJson()}};
    }
    if (method == QLatin1String("drc")) {
        if (!m_drcPanel)
            return {{QStringLiteral("error"), QStringLiteral("no DRC panel")}};
        if (params.value(QStringLiteral("show")).toBool(false)) {
            if (auto* dock = findChild<QDockWidget*>(QStringLiteral("drcDock")))
                dock->raise();
        }
        if (params.contains(QStringLiteral("row"))) {
            const QJsonObject state = m_drcPanel->stateJson();
            const QJsonArray rows = state.value(QStringLiteral("violations")).toArray();
            const int row = params.value(QStringLiteral("row")).toInt(-1);
            if (row < 0 || row >= int(rows.size()))
                return {{QStringLiteral("error"),
                         QStringLiteral("no DRC row %1 (the list holds %2)")
                             .arg(row)
                             .arg(rows.size())}};
            const QJsonObject v = rows.at(row).toObject();
            focusObjects({EntityId(qint64(v.value(QStringLiteral("idA")).toDouble())),
                          EntityId(qint64(v.value(QStringLiteral("idB")).toDouble()))});
        }
        return {{QStringLiteral("ok"), true}, {QStringLiteral("drc"), m_drcPanel->stateJson()}};
    }
    if (method == QLatin1String("library")) {
        // LIB-13 — drive the SAME slots a click drives: raise the dock, type in
        // the search, select a row, press Place or FOOTCHECK, or grab the panel
        // to a PNG. `query ui.library` then reads back what the window shows.
        if (!m_libraryPanel)
            return {{QStringLiteral("error"), QStringLiteral("no library panel")}};
        if (params.value(QStringLiteral("show")).toBool(false)) {
            if (auto* dock = findChild<QDockWidget*>(QStringLiteral("libraryDock")))
                dock->raise();
        }
        if (params.contains(QStringLiteral("filter")))
            m_libraryPanel->setFilter(params.value(QStringLiteral("filter")).toString());
        const QJsonObject activate = params.value(QStringLiteral("select")).toObject();
        if (!activate.isEmpty()) {
            const QString kind = activate.value(QStringLiteral("kind")).toString();
            const QString name = activate.value(QStringLiteral("name")).toString();
            if (!m_libraryPanel->select(kind, name))
                return {{QStringLiteral("error"),
                         QStringLiteral("no library row %1 '%2'").arg(kind, name)}};
        }
        if (params.contains(QStringLiteral("expand")))
            m_libraryPanel->expandAll(params.value(QStringLiteral("expand")).toBool());
        if (params.value(QStringLiteral("place")).toBool(false))
            m_libraryPanel->placeSelected();
        if (params.value(QStringLiteral("footcheck")).toBool(false))
            m_libraryPanel->footcheckSelected();
        if (params.value(QStringLiteral("refresh")).toBool(false))
            m_libraryPanel->refresh();
        if (params.contains(QStringLiteral("capture"))) {
            const QString path = params.value(QStringLiteral("capture")).toString();
            const QSize want(params.value(QStringLiteral("width")).toInt(620),
                             params.value(QStringLiteral("height")).toInt(620));
            QWidget* dock = findChild<QDockWidget*>(QStringLiteral("libraryDock"));
            if (!capturePanel(m_libraryPanel, dock, path, want))
                return {{QStringLiteral("error"), QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("savedTo"), path},
                    {QStringLiteral("library"), m_libraryPanel->stateJson()}};
        }
        return {{QStringLiteral("ok"), true},
                {QStringLiteral("library"), m_libraryPanel->stateJson()}};
    }
    if (method == QLatin1String("anim")) {
        // Drive the Timeline panel headlessly (gui-smoke + agents):
        //   anim load POSE AVATAR [CHAIN] / frame N / play / stop /
        //   clear / status.
        const QString action = params[QStringLiteral("action")].toString();
        if (action == QLatin1String("load")) {
            const bool ok = m_timelinePanel->loadFiles(
                params[QStringLiteral("pose")].toString(),
                params[QStringLiteral("avatar")].toString(),
                params[QStringLiteral("chain")].toString());
            QJsonObject reply = m_timelinePanel->statusJson();
            reply.insert(QStringLiteral("ok"), ok);
            reply.insert(QStringLiteral("warnings"),
                         QJsonArray::fromStringList(
                             m_timelinePanel->lastLoadWarnings()));
            if (!ok)
                reply.insert(QStringLiteral("error"),
                             QStringLiteral("load failed — see the "
                                            "command-bar history"));
            return reply;
        }
        if (action == QLatin1String("frame")) {
            m_timelinePanel->seekFrame(
                params[QStringLiteral("frame")].toInt());
            QJsonObject reply = m_timelinePanel->statusJson();
            reply.insert(QStringLiteral("ok"), true);
            return reply;
        }
        if (action == QLatin1String("play")
            || action == QLatin1String("stop")) {
            m_timelinePanel->setPlaying(action == QLatin1String("play"));
            QJsonObject reply = m_timelinePanel->statusJson();
            reply.insert(QStringLiteral("ok"), true);
            return reply;
        }
        if (action == QLatin1String("clear")) {
            m_timelinePanel->clearAnimation();
            return {{QStringLiteral("ok"), true}};
        }
        if (action == QLatin1String("status")) {
            QJsonObject reply = m_timelinePanel->statusJson();
            reply.insert(QStringLiteral("ok"), true);
            return reply;
        }
        return {{QStringLiteral("error"),
                 QStringLiteral("anim wants action load|frame|play|stop|"
                                "clear|status")}};
    }
    if (method == QLatin1String("passerelle")) {
        // PASSERELLE (t_45cbcfde) — drive the dock through the SAME slots the
        // widgets call: choose the transport/profile/endpoint, build the live
        // context preview, send a message, start a new session, grab a PNG.
        // `fake:true` installs the in-process echo backend (no hermes, no
        // network, no gh) so a harness proves the wiring with no external call.
        if (!m_passerellePanel)
            return {{QStringLiteral("error"), QStringLiteral("no Passerelle panel")}};
        if (params.contains(QStringLiteral("transport"))) {
            if (!m_passerellePanel->setTransportChecked(
                    params.value(QStringLiteral("transport")).toString()))
                return {{QStringLiteral("error"),
                         QStringLiteral("transport must be hermes or endpoint")}};
        }
        if (params.contains(QStringLiteral("profile")))
            m_passerellePanel->setProfile(
                params.value(QStringLiteral("profile")).toString());
        if (params.contains(QStringLiteral("session")))
            m_passerellePanel->setSessionName(
                params.value(QStringLiteral("session")).toString());
        if (params.contains(QStringLiteral("baseUrl")))
            m_passerellePanel->setBaseUrl(
                params.value(QStringLiteral("baseUrl")).toString());
        if (params.contains(QStringLiteral("model")))
            m_passerellePanel->setModel(params.value(QStringLiteral("model")).toString());
        if (params.contains(QStringLiteral("apiKeyEnv")))
            m_passerellePanel->setApiKeyEnv(
                params.value(QStringLiteral("apiKeyEnv")).toString());
        if (params.contains(QStringLiteral("joinContext")))
            m_passerellePanel->setJoinContext(
                params.value(QStringLiteral("joinContext")).toBool(true));
        if (params.value(QStringLiteral("newSession")).toBool(false))
            m_passerellePanel->startNewSession();
        if (params.value(QStringLiteral("fake")).toBool(false))
            m_passerellePanel->useFakeBackend();
        if (params.value(QStringLiteral("show")).toBool(false))
            showPasserelleDock();
        if (params.value(QStringLiteral("context")).toBool(false))
            m_passerellePanel->refreshContextPreview();
        if (params.contains(QStringLiteral("send")))
            m_passerellePanel->submitMessage(
                params.value(QStringLiteral("send")).toString());
        if (params.value(QStringLiteral("resend")).toBool(false))
            m_passerellePanel->resendLastMessage();
        if (params.contains(QStringLiteral("capture"))) {
            const QString path = params.value(QStringLiteral("capture")).toString();
            QSize want(params.value(QStringLiteral("width")).toInt(560),
                       params.value(QStringLiteral("height")).toInt(720));
            QWidget* dock = findChild<QDockWidget*>(QStringLiteral("passerelleDock"));
            if (dock)
                dock->show();
            if (!capturePanel(m_passerellePanel, dock, path, want))
                return {{QStringLiteral("error"),
                         QStringLiteral("cannot write %1").arg(path)}};
            return {{QStringLiteral("ok"), true},
                    {QStringLiteral("savedTo"), path},
                    {QStringLiteral("passerelle"), m_passerellePanel->stateJson()}};
        }
        QJsonObject reply{{QStringLiteral("ok"), true},
                          {QStringLiteral("passerelle"),
                           m_passerellePanel->stateJson()}};
        if (params.value(QStringLiteral("context")).toBool(false))
            reply[QStringLiteral("context")] = m_passerellePanel->contextPreviewText();
        return reply;
    }
    return {{QStringLiteral("error"), QStringLiteral("unknown method: %1").arg(method)}};
}

void MainWindow::loadShortcuts()
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/shortcuts.json");
    QFile file(path);
    if (!file.exists()) {
        // Seed a commented-by-example default file.
        const QJsonObject defaults{{QStringLiteral("Ctrl+Z"), QStringLiteral("UNDO")},
                                   {QStringLiteral("Ctrl+Y"), QStringLiteral("REDO")},
                                   {QStringLiteral("Ctrl+Shift+E"), QStringLiteral("ZOOM E")},
                                   {QStringLiteral("F2"), QStringLiteral("ZOOM E")}};
        if (file.open(QIODevice::WriteOnly))
            file.write(QJsonDocument(defaults).toJson(QJsonDocument::Indented));
        file.close();
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_commandBar->appendHistory(
            QStringLiteral("! shortcuts: cannot read %1 — custom shortcuts "
                           "not loaded")
                .arg(path));
        return;
    }
    // Rebuildable: Preferences edits drop the old bindings and re-run this.
    for (QShortcut* sc : m_userShortcuts)
        sc->deleteLater();
    m_userShortcuts.clear();
    // Keys already owned by menu actions: binding them AGAIN would make Qt
    // declare the shortcut ambiguous and fire NEITHER (the historic dead
    // Ctrl+Z). Skip them with a note instead.
    QSet<QString> reserved;
    const auto collect = [&reserved](const QList<QAction*>& actions) {
        for (const QAction* a : actions)
            for (const QKeySequence& k : a->shortcuts())
                if (!k.isEmpty())
                    reserved.insert(k.toString());
    };
    for (const QAction* menuAct : menuBar()->actions())
        if (menuAct->menu())
            collect(menuAct->menu()->actions());
    const QJsonObject map = QJsonDocument::fromJson(file.readAll()).object();
    for (auto it = map.begin(); it != map.end(); ++it) {
        const QString keyText = QKeySequence(it.key()).toString();
        if (reserved.contains(keyText)) {
            m_commandBar->appendHistory(
                QStringLiteral("shortcuts.json: %1 is a built-in menu "
                               "shortcut — entry ignored")
                    .arg(keyText));
            continue;
        }
        const QString commandLine = it.value().toString();
        auto* shortcut = new QShortcut(QKeySequence(it.key()), this);
        shortcut->setContext(Qt::ApplicationShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, commandLine] {
            onCommandEntered(commandLine);
        });
        m_userShortcuts.push_back(shortcut);
    }
}

void MainWindow::loadMousePrefs()
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QFile file(dir + QStringLiteral("/prefs.json"));
    if (!file.open(QIODevice::ReadOnly))
        return; // defaults
    const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    if (o.contains(QStringLiteral("orbit")))
        m_mousePrefs.orbit = o[QStringLiteral("orbit")].toString();
    if (o.contains(QStringLiteral("pan")))
        m_mousePrefs.pan = o[QStringLiteral("pan")].toString();
    m_mousePrefs.zoomInvert = o[QStringLiteral("zoomInvert")].toBool(false);
}

// ---------------------------------------------- t_1e902acf — recent files store
// OUVRIR-FICHIER (t_a27ebb22) — ONE funnel for every file picker in the window:
// shared start-dir policy, readable places sidebar, accepted folder remembered
// per dialog kind.
QStringList MainWindow::runFilePicker(FileDialogRequest& request)
{
    return runFileDialog(this, request, m_recentFiles, m_dialogDirs, m_docSourcePath);
}

QJsonObject MainWindow::openDialogJson(FileDialogKind kind) const
{
    return dialogStateJson(kind, m_docSourcePath, m_recentFiles, m_dialogDirs);
}

void MainWindow::recordRecentOpen(const QString& path)
{
    if (path.isEmpty())
        return;
    m_recentFiles.touch(path);
    QString error;
    if (!m_recentFiles.save(&error) && !error.isEmpty())
        m_commandBar->appendHistory(QStringLiteral("! recent: %1").arg(error));
}

void MainWindow::recordActiveTabUse()
{
    // A user-made tab activation (mouse click on the bar, Ctrl+Tab, or IPC
    // `tab activate`) is a USE of that document. Only these three sites call
    // this — the internal activateTab() calls (closeTab recovery, etc.) do not,
    // so a tab CLOSE never inflates a count. m_docSourcePath is the just-pulled
    // path; an untitled document has none and is ignored by recordRecentOpen.
    recordRecentOpen(m_docSourcePath);
}

void MainWindow::clearRecentFiles()
{
    m_recentFiles.clear();
    QString error;
    if (!m_recentFiles.save(&error) && !error.isEmpty())
        m_commandBar->appendHistory(QStringLiteral("! recent: %1").arg(error));
    m_commandBar->appendHistory(QStringLiteral("recent: liste effacée"));
    // Defer the rebuild: this slot runs from the "Clear list" action's OWN
    // triggered() signal, and rebuildRecentMenu() clears (deletes) that very
    // action. A zero-timer lets the emission unwind before the menu is reset;
    // aboutToShow rebuilds it anyway on the next raise.
    QTimer::singleShot(0, this, [this] { rebuildRecentMenu(); });
}

void MainWindow::openRecentEntry(const QString& path)
{
    // The menu's action: open ONE remembered path through the SAME funnel as
    // File > Open. A dead path is refused by loadFile() with a command-bar line
    // (never a modal) — the entry stays in the list for Lex to see.
    if (path.isEmpty())
        return;
    openPaths({path});
}

void MainWindow::rebuildRecentMenu()
{
    if (!m_recentMenu)
        return;
    m_recentMenu->clear();

    const auto& entries = m_recentFiles.entries();
    // 1..9 keyboard access on the LAST-USED rows (most recent first).
    for (int i = 0; i < int(entries.size()); ++i) {
        const RecentEntry& e = entries[size_t(i)];
        const bool exists = RecentFiles::pathExists(e.path);
        QString label = QFileInfo(e.path).fileName();
        if (i < 9)
            label = QStringLiteral("&%1  %2").arg(i + 1).arg(label);
        if (!exists)
            label += QStringLiteral(" (introuvable)");
        QAction* act = m_recentMenu->addAction(label);
        act->setObjectName(QStringLiteral("recent_%1").arg(i));
        if (!exists) {
            // Greyed, but NEVER silently removed: Lex sees what disappeared.
            act->setEnabled(false);
            act->setToolTip(e.path);
        } else {
            const QString path = e.path;
            connect(act, &QAction::triggered, this,
                    [this, path] { openRecentEntry(path); });
        }
        act->setStatusTip(e.path);
    }

    if (entries.empty()) {
        QAction* empty = m_recentMenu->addAction(QStringLiteral("(aucun fichier récent)"));
        empty->setEnabled(false);
    }

    m_recentMenu->addSeparator();
    // "Frequently used" — a header (disabled) then the 3 highest counts.
    QAction* header = m_recentMenu->addAction(QStringLiteral("Frequently used"));
    header->setEnabled(false);
    const auto frequent = m_recentFiles.frequent(3);
    if (frequent.empty()) {
        QAction* none = m_recentMenu->addAction(QStringLiteral("  (aucun)"));
        none->setEnabled(false);
    }
    for (const RecentEntry& e : frequent) {
        const bool exists = RecentFiles::pathExists(e.path);
        QString label = QStringLiteral("  %1  (%2)")
                            .arg(QFileInfo(e.path).fileName())
                            .arg(e.count);
        if (!exists)
            label += QStringLiteral(" (introuvable)");
        QAction* act = m_recentMenu->addAction(label);
        if (!exists) {
            act->setEnabled(false);
            act->setToolTip(e.path);
        } else {
            const QString path = e.path;
            connect(act, &QAction::triggered, this,
                    [this, path] { openRecentEntry(path); });
        }
        act->setStatusTip(e.path);
    }

    m_recentMenu->addSeparator();
    m_recentMenu->addAction(QStringLiteral("&Clear list"), this,
                            &MainWindow::clearRecentFiles);
}

void MainWindow::openPreferences()
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    // Current shortcuts, straight from the file the bindings were built from.
    QJsonObject shortcuts;
    {
        QFile file(dir + QStringLiteral("/shortcuts.json"));
        if (file.open(QIODevice::ReadOnly))
            shortcuts = QJsonDocument::fromJson(file.readAll()).object();
    }
    PreferencesDialog dialog(m_mousePrefs, shortcuts, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    // Persist + apply the mouse mapping.
    m_mousePrefs = dialog.mousePrefs();
    {
        QFile file(dir + QStringLiteral("/prefs.json"));
        if (file.open(QIODevice::WriteOnly)) {
            const QJsonObject o{
                {QStringLiteral("orbit"), m_mousePrefs.orbit},
                {QStringLiteral("pan"), m_mousePrefs.pan},
                {QStringLiteral("zoomInvert"), m_mousePrefs.zoomInvert}};
            file.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
        }
    }
    if (m_occtView)
        m_occtView->setMouseBindings(m_mousePrefs.orbitButton(),
                                     m_mousePrefs.panButton(),
                                     m_mousePrefs.zoomInvert);
    // Persist + rebuild the keyboard shortcuts.
    {
        QFile file(dir + QStringLiteral("/shortcuts.json"));
        if (file.open(QIODevice::WriteOnly))
            file.write(QJsonDocument(dialog.shortcuts())
                           .toJson(QJsonDocument::Indented));
    }
    loadShortcuts();
    m_commandBar->appendHistory(QStringLiteral("Preferences applied"));
}

MainWindow::~MainWindow() = default;

// =============================================================== E5 — the link
//
// Lex's question, verbatim: "je ne vois pas comment je peux faire le lien entre
// le schéma et le PCB". M3 answered it in a terminal (SELECTPCB, digests,
// REPOSITION); nothing was VISIBLE. This is the visible half:
//
//   * the board stays the editable document; the sheet opens beside it in a
//     second, read-only canvas (a QSplitter — no second window, no second
//     processor, no second document model);
//   * ONE cross-selection (core/pcb/CrossSelect, M3's CrossSelection) drives both
//     canvases: a click in either one is turned into a net or a component by
//     core/pcb/CrossSelect::linkPick, then mirrored into both selections;
//   * what each view is showing (side, file, highlighted net, the named gap) is
//     PAINTED INTO the canvas, so a screenshot carries the evidence;
//   * the gap the drawings really have (VREG-5V on the sheet, VREG_5V on the
//     board) is badged in both views instead of dying in a log line.

// The LinkHook the commands call. It touches nothing but the window's own
// fields; the CORRESPONDENCE (which entities, which net, which gap) was already
// computed by core/pcb/CrossSelect before any of this runs.
class MainWindow::LinkBridge : public LinkHook {
public:
    explicit LinkBridge(MainWindow* w) : m_w(w) {}
    const Document* linkCompanion() const override
    {
        return m_w->m_companionDoc ? m_w->m_companionDoc.get() : nullptr;
    }
    void linkSelect(const QStringList& refs) override { m_w->applyCrossSelection(refs); }
    void linkNet(const QString& net, int primary, int companion) override
    {
        m_w->applyLinkNet(net, primary, companion);
    }
    bool linkFocus(const QString& ref) override { return m_w->linkFocusOn(ref); }

private:
    MainWindow* m_w;
};

bool MainWindow::openCompanion(const QString& path, QString& error)
{
    OpenFileResult opened = openFileAny(path);
    if (!opened.ok || !opened.document) {
        error = opened.error.isEmpty() ? QStringLiteral("cannot read %1").arg(path) : opened.error;
        return false;
    }
    return adoptCompanion(std::move(opened.document), path, error);
}

bool MainWindow::adoptCompanion(std::unique_ptr<Document> doc, const QString& path,
                                QString& error)
{
    const pcb::DocSide side = pcb::sideOf(*doc);
    if (side == pcb::DocSide::None) {
        error = QStringLiteral("%1 carries neither sch.* nor pcb.* tags — it is not a sheet "
                               "or a board")
                    .arg(QFileInfo(path).fileName());
        return false;
    }
    // Refuse to link a board to a board (or a sheet to a sheet): the companion is
    // the OTHER side, and quietly accepting the same side would make the whole
    // pane a slow second view of the same thing.
    if (m_doc && pcb::sideOf(*m_doc) == side) {
        error = QStringLiteral("%1 is a %2 like the open document — the companion must be the "
                               "other side")
                    .arg(QFileInfo(path).fileName(), QLatin1String(pcb::sideName(side)));
        return false;
    }

    if (!m_companionCanvas) {
        auto* pane = new QWidget(m_split);
        pane->setObjectName(QStringLiteral("companionPane"));
        auto* layout = new QVBoxLayout(pane);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        // No header label: the caption PAINTED into the canvas already says which
        // side this is, which file, what is selected and what the gap is — and a
        // painted caption survives a canvas screenshot, a QLabel does not.
        m_companionCanvas = new CanvasWidget(pane);
        m_companionCanvas->setObjectName(QStringLiteral("companionCanvas"));
        m_companionCanvas->setReadOnly(true); // it shows, it does not edit
        layout->addWidget(m_companionCanvas, 1);
        m_split->addWidget(pane);
        m_split->setStretchFactor(0, 1);
        m_split->setStretchFactor(1, 1);
        connect(m_companionCanvas, &CanvasWidget::clicked, this,
                [this] { linkFromClick(/*fromCompanion=*/true); });
        connect(m_companionCanvas, &CanvasWidget::interaction, this,
                [this] { refreshLinkBadges(); });
        // Double-click in the companion = "go to the same part on the other
        // side" — the cross-navigation of the card, in the sheet→board direction.
        connect(m_companionCanvas, &CanvasWidget::editEntityRequested, this,
                [this](EntityId id) {
                    if (!m_companionDoc)
                        return;
                    const pcb::LinkPick pick = pcb::linkPick(*m_companionDoc, id);
                    const QString ref = pick.target == pcb::LinkTarget::Component
                                            ? pick.ref
                                            : pcb::componentOfEntity(*m_companionDoc, id);
                    if (!ref.isEmpty())
                        linkFocusOn(ref);
                });
        // Same gesture from the editable side: double-click a board object goes
        // to the sheet. (The text editor keeps priority for an editable text.)
        connect(m_canvas, &CanvasWidget::clicked, this,
                [this] { linkFromClick(/*fromCompanion=*/false); });
    }

    m_companionDoc = std::move(doc);
    m_companionPath = path;
    m_companionSelection.clear();
    m_companionCanvas->attach(m_companionDoc.get(), /*processor=*/nullptr,
                              &m_companionSelection);
    m_companionCanvas->setMask(nullptr); // the query mask is the edited document's
    m_companionCanvas->zoomExtents();
    m_linkNet.clear();
    m_split->setSizes({width() / 2, width() / 2});
    refreshLinkBadges();
    refreshModeChip(); // the chip's menu names both files while the link is open
    // t_1e902acf — the companion is a REALLY opened file (drop of the other
    // side, or the IPC `companion` verb). adoptCompanion is the one funnel both
    // take, so record it here on success (never on a refusal above).
    recordRecentOpen(path);
    return true;
}

void MainWindow::closeCompanion()
{
    m_companionDoc.reset();
    m_companionPath.clear();
    m_companionSelection.clear();
    m_linkNet.clear();
    if (m_companionCanvas) {
        m_companionCanvas->attach(nullptr, nullptr, nullptr);
        if (auto* pane = m_companionCanvas->parentWidget()) {
            pane->setParent(nullptr);
            pane->deleteLater();
        }
        m_companionCanvas = nullptr;
    }
    refreshLinkBadges();
    refreshModeChip();
}

void MainWindow::applyCrossSelection(const QStringList& refs)
{
    if (!m_ctx || !m_doc)
        return;
    m_linkSyncing = true;
    m_ctx->crossSelection().set(refs);
    const QStringList ordered = m_ctx->crossSelection().refs();
    m_selection.clear();
    for (const QString& ref : ordered) {
        for (const EntityId id : pcb::entitiesOfComponent(*m_doc, ref))
            m_selection.add(id);
    }
    if (m_companionCanvas && m_companionDoc) {
        m_companionSelection.clear();
        for (const QString& ref : ordered) {
            for (const EntityId id : pcb::entitiesOfComponent(*m_companionDoc, ref))
                m_companionSelection.add(id);
        }
        m_companionCanvas->markDocumentDirty();
    }
    m_linkNet.clear();
    m_canvas->markDocumentDirty();
    m_propsPanel->refresh();
    m_linkSyncing = false;
    refreshLinkBadges();
    statusBar()->showMessage(QStringLiteral("%1 entities — %2 selected")
                                 .arg(m_doc->entityCount())
                                 .arg(m_selection.size()),
                             5000);
}

void MainWindow::linkFromClick(bool fromCompanion)
{
    if (m_linkSyncing)
        return;
    const Document* doc = fromCompanion ? m_companionDoc.get() : m_doc.get();
    const SelectionSet& selection = fromCompanion ? m_companionSelection : m_selection;
    if (!doc || selection.isEmpty()) {
        applyCrossSelection({}); // an empty click clears the link, both sides
        return;
    }

    QStringList refs;
    QString net;
    for (const EntityId id : selection.ids()) {
        const pcb::LinkPick pick = pcb::linkPick(*doc, id);
        if (pick.target == pcb::LinkTarget::Net) {
            net = pick.net; // a conductor: the daily gesture is the net
        } else if (pick.target == pcb::LinkTarget::Component && !refs.contains(pick.ref)) {
            refs.push_back(pick.ref);
        }
    }
    if (!net.isEmpty()) {
        applyLinkNet(net, 0, 0);
        return;
    }
    applyCrossSelection(refs);
    if (refs.size() > 1)
        m_commandBar->appendHistory(
            QStringLiteral("link: %1 component(s) cross-selected — digest %2")
                .arg(refs.size())
                .arg(m_ctx->crossSelection().digest()));
}

void MainWindow::applyLinkNet(const QString& net, int primaryObjects, int companionObjects)
{
    if (!m_ctx || !m_doc)
        return;
    m_linkSyncing = true;
    m_linkNet = net;
    // PCB-A1: a highlighted net keeps its own ratsnest and drops the others'
    // edges — the view shows what the highlighted net still misses, not the
    // whole board's list. Set on BOTH canvases, so the companion view obeys the
    // same rule.
    if (m_canvas)
        m_canvas->setHighlightedNet(net);
    if (m_companionCanvas)
        m_companionCanvas->setHighlightedNet(net);
    m_ctx->crossSelection().clear();
    m_selection.clear();
    m_companionSelection.clear();
    if (!net.isEmpty()) {
        // The counts are resolved in core; the view only paints what it is given.
        const pcb::NetHit here = pcb::sideOf(*m_doc) == pcb::DocSide::Sheet
                                     ? pcb::netOnSheet(*m_doc, net)
                                     : pcb::netOnBoard(*m_doc, net);
        for (const EntityId id : here.entities)
            m_selection.add(id);
        primaryObjects = here.objects();
        if (m_companionCanvas && m_companionDoc) {
            const pcb::NetHit there =
                pcb::sideOf(*m_companionDoc) == pcb::DocSide::Sheet
                    ? pcb::netOnSheet(*m_companionDoc, net)
                    : pcb::netOnBoard(*m_companionDoc, net);
            for (const EntityId id : there.entities)
                m_companionSelection.add(id);
            companionObjects = there.objects();
            m_companionCanvas->markDocumentDirty();
        }
    }
    m_canvas->markDocumentDirty();
    m_propsPanel->refresh();
    m_linkSyncing = false;
    refreshLinkBadges();
    statusBar()->showMessage(QStringLiteral("%1 entities — %2 selected")
                                 .arg(m_doc->entityCount())
                                 .arg(m_selection.size()),
                             5000);
    if (!net.isEmpty())
        m_commandBar->appendHistory(
            QStringLiteral("net %1: %2 object(s) highlighted here, %3 on the companion")
                .arg(net)
                .arg(primaryObjects)
                .arg(m_companionDoc ? QString::number(companionObjects)
                                    : QStringLiteral("—")));
}

bool MainWindow::linkFocusOn(const QString& ref)
{
    if (!m_doc || ref.isEmpty())
        return false;
    const QString wanted = ref;
    auto frame = [&wanted](CanvasWidget* canvas, const Document& doc) {
        const BBox2d box = pcb::boundsOfEntities(
            doc, pcb::entitiesOfComponent(doc, wanted));
        if (!box.isValid())
            return false;
        // A little air around the part: a footprint framed edge-to-edge is a
        // black square, and the point of the gesture is to SEE where it is.
        const double mx = std::max(box.width() * 0.5, 2.0);
        const double my = std::max(box.height() * 0.5, 2.0);
        const BBox2d view(box.min - Vec2d{mx, my}, box.max + Vec2d{mx, my});
        canvas->zoomWindow(view);
        return true;
    };
    const bool here = frame(m_canvas, *m_doc);
    const bool there = (m_companionCanvas && m_companionDoc)
                           ? frame(m_companionCanvas, *m_companionDoc)
                           : false;
    refreshLinkBadges();
    return here || there;
}

// M10 — the cross-probe. One net: the E5 funnel does the whole job on both
// sides (core resolves netOnBoard / netOnSheet, the views only paint), then the
// board is framed on what was selected.
void MainWindow::focusNet(const QString& net)
{
    if (!m_doc || !m_ctx || !m_canvas)
        return;
    applyLinkNet(net, 0, 0);
    const std::vector<EntityId> ids = m_selection.ids();
    if (ids.empty()) {
        m_commandBar->appendHistory(
            QStringLiteral("net %1 — nothing to centre (no object on this side)")
                .arg(net.isEmpty() ? QStringLiteral("(none)") : net));
        return;
    }
    const BBox2d box = pcb::boundsOfEntities(*m_doc, ids);
    if (box.isValid()) {
        const double mx = std::max(box.width() * 0.5, 1.0);
        const double my = std::max(box.height() * 0.5, 1.0);
        m_canvas->zoomWindow(BBox2d(box.min - Vec2d{mx, my}, box.max + Vec2d{mx, my}));
    }
    m_netPanel->followSelection(net);
    m_propsPanel->refresh();
    m_canvas->update();
}

// A component: the same funnel the schematic link already uses (designator
// selection mirrored both sides), plus the framed board.
void MainWindow::focusComponent(const QString& designator)
{
    if (!m_doc || designator.isEmpty())
        return;
    applyCrossSelection({designator});
    const std::vector<EntityId> ids = m_selection.ids();
    if (ids.empty()) {
        m_commandBar->appendHistory(
            QStringLiteral("component %1 — no entity on this side").arg(designator));
        return;
    }
    const BBox2d box = pcb::boundsOfEntities(*m_doc, ids);
    if (box.isValid() && m_canvas) {
        const double mx = std::max(box.width() * 0.5, 2.0);
        const double my = std::max(box.height() * 0.5, 2.0);
        m_canvas->zoomWindow(BBox2d(box.min - Vec2d{mx, my}, box.max + Vec2d{mx, my}));
    }
    m_propsPanel->refresh();
    refreshLinkBadges();
    if (m_canvas)
        m_canvas->update();
}

// One object (or the two of a clearance pair): select, light its net on both
// sides, centre. This is what a DRC row click and a tree leaf both land on.
void MainWindow::focusObjects(const std::vector<EntityId>& ids)
{
    if (!m_doc || !m_canvas || ids.empty())
        return;
    m_selection.clear();
    QString net;
    bool sameNet = true;
    bool first = true;
    for (const EntityId id : ids) {
        if (!m_doc->entity(id))
            continue;
        m_selection.add(id);
        const QString n = m_ctx ? m_ctx->netIndex().netOf(id) : QString();
        if (first) {
            net = n;
            first = false;
        } else if (n != net) {
            sameNet = false;
        }
    }
    if (m_selection.ids().empty())
        return;
    if (sameNet && !net.isEmpty()) {
        m_linkNet = net;
        m_canvas->setHighlightedNet(net);
        if (m_companionCanvas)
            m_companionCanvas->setHighlightedNet(net);
    }
    const BBox2d box = pcb::boundsOfEntities(*m_doc, m_selection.ids());
    if (box.isValid()) {
        const double mx = std::max(box.width() * 0.5, 1.0);
        const double my = std::max(box.height() * 0.5, 1.0);
        m_canvas->zoomWindow(BBox2d(box.min - Vec2d{mx, my}, box.max + Vec2d{mx, my}));
    }
    m_netPanel->followSelection(sameNet ? net : QString());
    m_propsPanel->refresh();
    refreshLinkBadges();
    m_canvas->update();
}

// The other direction: a click on the board whose objects all sit on one net
// selects that net's row in the tree. Session state only — it emits nothing, so
// a click never loops back into the canvas.
void MainWindow::followCanvasSelection()
{
    if (!m_doc || !m_ctx || !m_netPanel)
        return;
    const std::vector<EntityId>& ids = m_selection.ids();
    if (ids.empty())
        return;
    QString net;
    bool first = true;
    for (const EntityId id : ids) {
        const QString n = m_ctx->netIndex().netOf(id);
        if (n.isEmpty())
            return; // an object off any net: the tree keeps its row
        if (first) {
            net = n;
            first = false;
        } else if (n != net) {
            return; // a multi-net selection is not "a net"
        }
    }
    m_netPanel->followSelection(net);
}

void MainWindow::refreshLinkBadges()
{
    if (!m_doc)
        return;
    const pcb::DocSide side = pcb::sideOf(*m_doc);
    const QString here = m_docSourcePath.isEmpty() ? docBaseName()
                                                   : QFileInfo(m_docSourcePath).fileName();
    // t_dbb9537f — the caption names the mode with the SAME word the chip and the
    // title use. It used to say "PCB" for anything that was not a sheet, so a
    // .dxf drawing introduced itself as a board.
    QString title = QStringLiteral("%1 — %2")
                        .arg(pcb::modeLabel(side, false),
                             here.isEmpty() ? QStringLiteral("untitled") : here);

    QString detail;
    bool warn = false;
    if (!m_linkNet.isEmpty()) {
        // XNET with no companion view really does highlight the net on this side
        // only (the command says so, the canvas paints it, the ratsnest keeps
        // only its edges): the caption must not claim two sides that do not
        // exist. (PCB-A1, 2026-11-30.)
        detail = m_companionDoc
                     ? QStringLiteral("net %1 — surligné des deux côtés").arg(m_linkNet)
                     : QStringLiteral("net %1 — surligné sur cette vue").arg(m_linkNet);
    } else if (!m_ctx->crossSelection().empty()) {
        const QStringList refs = m_ctx->crossSelection().refs();
        detail = QStringLiteral("%1 composant(s): %2")
                     .arg(refs.size())
                     .arg(QStringList(refs.mid(0, 8)).join(QLatin1Char(' ')));
        if (refs.size() > 8)
            detail += QStringLiteral(" …");
    }

    // The diagnostic, in BOTH views: the part drawn on one side and not on the
    // other, by the name that side spells.
    if (m_companionDoc) {
        const pcb::DocSide other = pcb::sideOf(*m_companionDoc);
        const bool hereIsSheet = side == pcb::DocSide::Sheet;
        const pcb::LinkGap gap =
            hereIsSheet ? pcb::linkGap(*m_doc, *m_companionDoc)
                        : pcb::linkGap(*m_companionDoc, *m_doc);
        const QStringList missing =
            hereIsSheet ? gap.sheetOnly : gap.boardOnly;
        const QString missingLabel = hereIsSheet ? QStringLiteral("sans empreinte")
                                                 : QStringLiteral("sans symbole");
        QString line = detail;
        if (!missing.isEmpty()) {
            QStringList shown = missing.mid(0, 4);
            if (missing.size() > shown.size())
                shown << QStringLiteral("…");
            const QString badge = QStringLiteral("⚠ %1 %2: %3")
                                      .arg(missing.size())
                                      .arg(missingLabel)
                                      .arg(shown.join(QLatin1Char(' ')));
            detail = line.isEmpty() ? badge
                                    : line + QStringLiteral(" · ") + badge;
            warn = true;
        }
        // The counterpart's own spelling, when the gap is only a hyphen: the
        // draughtsman has to see both, or "VREG-5V is missing" reads as a lost
        // part instead of a naming disagreement.
        for (const pcb::LinkGapPair& p : gap.nearMisses) {
            if (missing.contains(hereIsSheet ? p.sheet : p.board)) {
                detail += QStringLiteral("  (= %1 sur l'autre vue)")
                              .arg(hereIsSheet ? p.board : p.sheet);
                break;
            }
        }
        if (other == side)
            detail += QStringLiteral("  (les deux vues sont du même côté)");
    } else {
        detail = detail.isEmpty() ? QStringLiteral("aucune vue compagne — ouvrir le lien")
                                  : detail + QStringLiteral(" · aucune vue compagne");
    }

    if (m_canvas)
        m_canvas->setCaption(title, detail, warn);
    if (m_companionCanvas && m_companionDoc) {
        const pcb::DocSide other = pcb::sideOf(*m_companionDoc);
        const QString otherFile =
            m_companionPath.isEmpty() ? QStringLiteral("companion")
                                      : QFileInfo(m_companionPath).fileName();
        QString otherTitle =
            QStringLiteral("%1 — %2")
                .arg(pcb::modeLabel(other, false),
                     otherFile.isEmpty() ? QStringLiteral("companion") : otherFile);
        QString otherDetail;
        bool otherWarn = false;
        if (!m_linkNet.isEmpty()) {
            otherDetail = QStringLiteral("net %1 — surligné des deux côtés").arg(m_linkNet);
        } else if (!m_companionSelection.isEmpty()) {
            QStringList refs;
            for (const EntityId id : m_companionSelection.ids()) {
                const QString ref = pcb::componentOfEntity(*m_companionDoc, id);
                if (!ref.isEmpty() && !refs.contains(ref))
                    refs.push_back(ref);
            }
            otherDetail = QStringLiteral("%1 composant(s): %2")
                              .arg(refs.size())
                              .arg(QStringList(refs.mid(0, 8)).join(QLatin1Char(' ')));
        }
        // The same gap, spelled the other way round.
        const bool otherIsSheet = other == pcb::DocSide::Sheet;
        const pcb::LinkGap otherGap = otherIsSheet ? pcb::linkGap(*m_companionDoc, *m_doc)
                                                   : pcb::linkGap(*m_doc, *m_companionDoc);
        const QStringList otherMissing = otherIsSheet ? otherGap.sheetOnly
                                                      : otherGap.boardOnly;
        if (!otherMissing.isEmpty()) {
            QStringList shown = otherMissing.mid(0, 4);
            if (otherMissing.size() > shown.size())
                shown << QStringLiteral("…");
            const QString badge =
                QStringLiteral("⚠ %1 %2: %3")
                    .arg(otherMissing.size())
                    .arg(otherIsSheet ? QStringLiteral("sans empreinte")
                                      : QStringLiteral("sans symbole"))
                    .arg(shown.join(QLatin1Char(' ')));
            otherDetail = otherDetail.isEmpty() ? badge
                                                : otherDetail + QStringLiteral(" · ") + badge;
            otherWarn = true;
        }
        m_companionCanvas->setCaption(otherTitle, otherDetail, otherWarn);
    }
}

QJsonObject MainWindow::linkJson() const
{
    QJsonObject out;
    if (!m_doc)
        return out;
    out[QStringLiteral("primarySide")] = QLatin1String(pcb::sideName(pcb::sideOf(*m_doc)));
    out[QStringLiteral("primaryFile")] =
        m_docSourcePath.isEmpty() ? QString() : QFileInfo(m_docSourcePath).fileName();
    out[QStringLiteral("net")] = m_linkNet;
    if (m_ctx) {
        // Both digests, computed from the entities each view actually has
        // selected: the proof that one gesture reached both sides is that the two
        // hashes agree.
        QJsonArray selected;
        for (const QString& ref : m_ctx->crossSelection().refs())
            selected.append(ref);
        out[QStringLiteral("refs")] = selected;
        out[QStringLiteral("digest")] = m_ctx->crossSelection().digest();
    }
    if (m_companionDoc) {
        out[QStringLiteral("companionSide")] =
            QLatin1String(pcb::sideName(pcb::sideOf(*m_companionDoc)));
        out[QStringLiteral("companionFile")] =
            m_companionPath.isEmpty() ? QString() : QFileInfo(m_companionPath).fileName();
        out[QStringLiteral("companionOpen")] = true;
        QStringList fromCompanion;
        for (const EntityId id : m_companionSelection.ids()) {
            const QString ref = pcb::componentOfEntity(*m_companionDoc, id);
            if (!ref.isEmpty() && !fromCompanion.contains(ref))
                fromCompanion.push_back(ref);
        }
        pcb::CrossSelection asSeenByCompanion;
        asSeenByCompanion.set(fromCompanion);
        out[QStringLiteral("companionDigest")] = asSeenByCompanion.digest();
        out[QStringLiteral("companionRefs")] = QJsonArray::fromStringList(fromCompanion);
        out[QStringLiteral("companionSelected")] =
            qint64(m_companionSelection.size());
        const pcb::DocSide other = pcb::sideOf(*m_companionDoc);
        const pcb::LinkGap gap =
            pcb::sideOf(*m_doc) == pcb::DocSide::Sheet ? pcb::linkGap(*m_doc, *m_companionDoc)
                                                      : pcb::linkGap(*m_companionDoc, *m_doc);
        QJsonObject gaps;
        gaps[QStringLiteral("sheetOnly")] = QJsonArray::fromStringList(gap.sheetOnly);
        gaps[QStringLiteral("boardOnly")] = QJsonArray::fromStringList(gap.boardOnly);
        gaps[QStringLiteral("matched")] = gap.matched;
        QJsonArray near;
        for (const pcb::LinkGapPair& p : gap.nearMisses)
            near.append(QJsonObject{{QStringLiteral("sheet"), p.sheet},
                                    {QStringLiteral("board"), p.board}});
        gaps[QStringLiteral("nearMisses")] = near;
        out[QStringLiteral("gap")] = gaps;
        // Both cameras, so a cross-navigation is a MEASURED claim: the centre
        // and scale each view ended on, before/after `XGOTO`.
        if (m_companionCanvas) {
            const QJsonObject map = m_companionCanvas->viewMapJson();
            out[QStringLiteral("companionCenter")] = map.value(QStringLiteral("center"));
            out[QStringLiteral("companionPixelsPerMm")] =
                map.value(QStringLiteral("pixels_per_mm"));
            out[QStringLiteral("companionCanvas")] = map.value(QStringLiteral("canvas"));
            out[QStringLiteral("companionCaption")] = m_companionCanvas->captionDetail();
        }
        (void)other;
    } else {
        out[QStringLiteral("companionOpen")] = false;
    }
    if (m_canvas) {
        const QJsonObject map = m_canvas->viewMapJson();
        out[QStringLiteral("primaryCenter")] = map.value(QStringLiteral("center"));
        out[QStringLiteral("primaryPixelsPerMm")] = map.value(QStringLiteral("pixels_per_mm"));
        out[QStringLiteral("primaryCaption")] = m_canvas->captionDetail();
        out[QStringLiteral("primaryTitle")] = m_canvas->captionTitle();
    }
    out[QStringLiteral("primarySelected")] = qint64(m_selection.size());
    return out;
}


// ------------------------------------------------ t_f8cdf536 — document tabs
//
// ONE window, MANY documents. Lex: « je ne peux pas ouvrir deux fichiers en
// même temps (un schéma et son PCB associé par exemple) ». The design that keeps
// this small: `m_doc` / `m_selection` / `m_ctx` / `m_processor` /
// `m_savedStateId` / `m_docSourcePath` stay THE ACTIVE DOCUMENT's state, so the
// 160-odd references in this file did not move; every other tab parks its own
// copy of that state (plus the framing it left) in a DocumentTab. Switching is
// park → pull → re-run the wiring adoption already did.

void MainWindow::watchDocument(Document* doc)
{
    if (!doc || m_watchedDocs.count(doc))
        return;
    m_watchedDocs.insert(doc);
    // `doc` is captured so a PARKED document's changes never repaint panels
    // that are showing another document.
    doc->addChangeListener([this, doc] {
        if (doc != m_doc.get())
            return;
        m_docDirty3d = true; // the 3D scene needs a real rebuild on next sync
        m_layerPanel->refresh();
        m_assemblyPanel->refresh();
        m_boardSetupPanel->refresh();
        m_ruleInspectorPanel->refresh();
        // M10: the tree follows the document (its index takes the delta path).
        m_netPanel->refresh();
        updateSketchStatus(); // sketch open/close/rename fires this too
        updateWindowTitle();  // the "*" tracks every commit/undo/redo (and the tab's)
    });
}

void MainWindow::installActiveSession()
{
    if (!m_doc || !m_ctx || !m_processor)
        return;
    // LIB-8 — PCB3D shows a composed board through this window (the 3D pane);
    // that board belongs to the document it came from, so it is dropped here.
    if (m_occtView)
        m_occtView->clearPcb3d();
    // E5: the commands express the link, the window shows it (see LinkBridge).
    if (!m_linkBridge)
        m_linkBridge = std::make_unique<LinkBridge>(this);
    m_ctx->setLink(m_linkBridge.get());
    m_ctx->setClipboard(&systemClipboardHook());
    m_ctx->setPcb3d(this);
    m_commandBar->setCompletions(m_processor->completionEntries());
    m_canvas->attach(m_doc.get(), m_processor.get(), &m_selection);
    // M4: the canvas paints the query mask, which lives in the CommandContext
    // (session state). Re-pointed on every adoption for the same reason the
    // selection is.
    m_canvas->setMask(&m_ctx->mask());
    // E2 — the filter entry describes THIS drawing, never the previous one.
    if (m_filterEdit)
        m_filterEdit->clear();
    refreshMaskLabel();
    refreshHoverLabel(kInvalidEntityId);
    if (m_occtView)
        m_occtView->attach(m_doc.get(), m_processor.get(), &m_selection);
    m_layerPanel->attach(m_doc.get());
    m_boardSetupPanel->attach(m_doc.get(), m_ctx.get(), m_processor.get());
    m_ruleInspectorPanel->attach(m_doc.get(), m_ctx.get());
    m_netPanel->attach(m_doc.get(), m_ctx.get());
    m_drcPanel->attach(m_doc.get(), m_ctx.get());
    m_libraryPanel->attach(m_doc.get());
    m_propsPanel->attach(m_doc.get(), &m_selection);
    m_assemblyPanel->attach(m_doc.get(), &m_selection);
    watchDocument(m_doc.get());
    m_docDirty3d = true;
    updateSketchStatus();
    updateUnitsButton();
    refreshLinkBadges();
    refreshModeChip(); // the chip, then the title (through updateWindowTitle)
    refreshPromptAndMessages();
    updateTabBar();
}

void MainWindow::frameActiveDocument()
{
    // A document that has just been read has no framing yet: it is fitted.
    m_canvas->clearSketchReference();
    m_canvas->setSketchIsolation(false);
    m_canvas->setMirroredX(false); // BOARDVIEW BOTTOM mirror is per-document view state
    if (m_doc)
        m_doc->clearExtraSnapPoints();
    m_canvas->zoomExtents();
    if (m_ctx)
        m_ctx->crossSelection().clear();
    m_linkNet.clear();
    // E5: a new document can be the same side as the open companion (open a
    // board while a board is pinned beside it). The link is between a sheet and
    // a board, so the pane is dropped rather than left lying about the other side.
    if (m_companionDoc && m_doc && pcb::sideOf(*m_companionDoc) == pcb::sideOf(*m_doc))
        closeCompanion();
    refreshLinkBadges();
    // A solids-only drawing (e.g. an imported STEP) is meaningless in the 2D
    // view — it shows only footprint placeholders. Jump straight to 3D.
    if (documentIsSolidsOnly()) {
        setView3D(true);
        m_commandBar->appendHistory(
            QStringLiteral("3D model — orbit: drag; pan: middle-drag; zoom: "
                           "wheel. Toggle the 3D button for the 2D view."));
    } else if (m_3dButton && m_3dButton->isChecked()) {
        setView3D(false); // returning to a 2D drawing
    }
    if (m_activeTab >= 0 && m_activeTab < int(m_tabs.size()))
        m_tabs[size_t(m_activeTab)]->cameraValid = true;
}

void MainWindow::parkActiveTab()
{
    if (m_activeTab < 0 || m_activeTab >= int(m_tabs.size()) || !m_doc)
        return;
    DocumentTab& tab = *m_tabs[size_t(m_activeTab)];
    tab.doc = std::move(m_doc);
    tab.sel = m_selection; // snapshot: the parked ctx keeps pointing at m_selection
    tab.ctx = std::move(m_ctx);
    tab.proc = std::move(m_processor);
    tab.savedStateId = m_savedStateId;
    tab.sourcePath = m_docSourcePath;
    if (m_canvas) {
        tab.cameraCenter = m_canvas->cameraCenter();
        tab.cameraScale = m_canvas->cameraScale();
        tab.cameraMirrored = m_canvas->mirroredX();
        tab.cameraValid = true;
    }
    m_selection.clear();
    m_savedStateId = 0;
    m_docSourcePath.clear();
}

void MainWindow::pullTabState(int index)
{
    m_activeTab = index;
    DocumentTab& tab = *m_tabs[size_t(index)];
    m_doc = std::move(tab.doc);
    m_selection = std::move(tab.sel);
    m_ctx = std::move(tab.ctx);
    m_processor = std::move(tab.proc);
    m_savedStateId = tab.savedStateId;
    m_docSourcePath = tab.sourcePath;
    tab.savedStateId = 0;
    tab.sourcePath.clear();
}

int MainWindow::openDocumentTab(std::unique_ptr<Document> doc, const QString& sourcePath)
{
    if (!doc)
        return -1;
    parkActiveTab(); // the outgoing document keeps its own path and framing
    auto tab = std::make_unique<DocumentTab>();
    tab->doc = std::move(doc);
    tab->sourcePath = sourcePath;
    tab->savedStateId = tab->doc->stateId();
    m_tabs.push_back(std::move(tab));
    const int index = int(m_tabs.size()) - 1;
    pullTabState(index);
    // READING IS NOT AN EDIT (card t_f8ea33cf). An importer builds its document
    // inside a transaction ("Import PcbDoc"), so a board opened here used to
    // arrive with one journal step — and the practitioner's first Ctrl+Z after
    // File>Open blanked the board instead of undoing their own gesture. Adoption
    // is the moment the read document becomes the session document, so this is
    // where the load's journal is dropped (the same rule openFileAny() applies to
    // every other channel). File>Import keeps its single undoable step.
    m_doc->markLoaded();
    // The adopted state IS the on-disk state (fresh doc, or a loaded .vkd).
    // Import paths override with markNeverSaved() right after adoption.
    m_savedStateId = m_doc->stateId();
    m_ctx = std::make_unique<CommandContext>(*m_doc, m_selection, m_canvas);
    m_processor = std::make_unique<CommandProcessor>(*m_ctx);
    registerBuiltinCommands(*m_processor);
    installActiveSession();
    frameActiveDocument();
    updateTabBar();
    updateWindowTitle();
    m_commandBar->appendHistory(
        QStringLiteral("tab: %1 ouvert — %2").arg(index + 1).arg(tabCaption(index)));
    return index;
}

void MainWindow::activateTab(int index)
{
    if (index < 0 || index >= int(m_tabs.size()))
        return;
    if (index == m_activeTab) {
        updateTabBar();
        return;
    }
    // A running command belongs to the document being LEFT: it is cancelled and
    // said so, instead of staying half-open behind an invisible tab.
    if (m_processor && m_processor->hasActiveCommand()) {
        m_processor->cancelActive();
        m_commandBar->appendHistory(
            QStringLiteral("! the running command was cancelled by the tab switch"));
    }
    parkActiveTab();
    pullTabState(index);
    installActiveSession();
    const DocumentTab& tab = *m_tabs[size_t(index)];
    if (tab.cameraValid) {
        // The tab gets back the framing it left — the whole point of parking
        // the camera instead of re-fitting on every switch.
        m_canvas->setCamera(tab.cameraCenter, tab.cameraScale);
        m_canvas->setMirroredX(tab.cameraMirrored);
        m_canvas->clearSketchReference();
        m_canvas->setSketchIsolation(false);
        if (documentIsSolidsOnly())
            setView3D(true);
        else if (m_3dButton && m_3dButton->isChecked())
            setView3D(false);
    } else {
        frameActiveDocument();
    }
    updateTabBar();
    updateWindowTitle();
    m_commandBar->appendHistory(
        QStringLiteral("tab: %1 actif — %2").arg(index + 1).arg(tabCaption(index)));
}

bool MainWindow::closeTab(int index, bool interactive)
{
    m_lastTabError.clear();
    if (index < 0 || index >= int(m_tabs.size())) {
        m_lastTabError = QStringLiteral("no tab %1 (the window holds %2)")
                             .arg(index + 1)
                             .arg(m_tabs.size());
        return false;
    }
    // A background tab is judged on ITS OWN screen: raise it first, so the
    // document a prompt names is the document the reader can see.
    if (index != m_activeTab)
        activateTab(index);
    if (interactive) {
        if (!maybeSaveBeforeDiscard())
            return false;
    } else if (isDocumentModified()) {
        // The IPC face never opens a dialog: it REFUSES and names the document.
        m_lastTabError = QStringLiteral("tab %1 (%2) has unsaved changes")
                             .arg(index + 1)
                             .arg(tabCaption(index));
        m_commandBar->appendHistory(QStringLiteral("! tab close: %1").arg(m_lastTabError));
        return false;
    }
    const QString closedCaption = tabCaption(index);
    {
        const QSignalBlocker blocker(m_docTabBar);
        // Destroy the checked-out session with its slot, in dependency order
        // (processor → context → document): nothing may paint a dead document.
        m_processor.reset();
        m_ctx.reset();
        m_watchedDocs.erase(m_doc.get());
        m_doc.reset();
        m_selection.clear();
        m_savedStateId = 0;
        m_docSourcePath.clear();
        m_tabs.erase(m_tabs.begin() + index);
        m_activeTab = -1;
        if (m_tabs.empty()) {
            // A window with no document is not a state the rest of this file
            // supports (File > New, the sketch flows, the chip): the last tab
            // closes onto a fresh empty one.
            adoptDocument(std::make_unique<Document>());
        } else {
            activateTab(qMin(index, int(m_tabs.size()) - 1));
        }
    }
    updateTabBar();
    updateWindowTitle();
    m_commandBar->appendHistory(QStringLiteral("tab: closed %1").arg(closedCaption));
    return true;
}

void MainWindow::updateTabBar()
{
    if (!m_docTabBar)
        return;
    const QSignalBlocker blocker(m_docTabBar);
    const int want = int(m_tabs.size());
    while (m_docTabBar->count() > want)
        m_docTabBar->removeTab(m_docTabBar->count() - 1);
    while (m_docTabBar->count() < want)
        m_docTabBar->addTab(QString());
    for (int i = 0; i < want; ++i) {
        QString text = tabCaption(i);
        if (tabModified(i))
            text += QStringLiteral(" *");
        m_docTabBar->setTabText(i, text);
        const QString source = tabSourcePath(i);
        m_docTabBar->setTabToolTip(i, source.isEmpty() ? QStringLiteral("untitled") : source);
    }
    if (m_activeTab >= 0 && m_activeTab < want)
        m_docTabBar->setCurrentIndex(m_activeTab);
    // ONE document = nothing to navigate between. The bar appears with the
    // second document, which is also what keeps every single-document capture
    // (gerber reference diffs) at the geometry it was validated at.
    m_docTabBar->setVisible(want > 1);
    // The bar takes height from the canvas: apply the new geometry BEFORE a
    // fresh framing reads size(), or zoomExtents fits a canvas about to shrink.
    if (QWidget* host = m_docTabBar->parentWidget())
        if (QLayout* layout = host->layout())
            layout->activate();
}

Document* MainWindow::tabDocument(int index) const
{
    if (index < 0 || index >= int(m_tabs.size()))
        return nullptr;
    return index == m_activeTab ? m_doc.get() : m_tabs[size_t(index)]->doc.get();
}

QString MainWindow::tabSourcePath(int index) const
{
    if (index < 0 || index >= int(m_tabs.size()))
        return {};
    return index == m_activeTab ? m_docSourcePath : m_tabs[size_t(index)]->sourcePath;
}

quint64 MainWindow::tabSavedStateId(int index) const
{
    if (index < 0 || index >= int(m_tabs.size()))
        return 0;
    return index == m_activeTab ? m_savedStateId : m_tabs[size_t(index)]->savedStateId;
}

bool MainWindow::tabModified(int index) const
{
    const Document* doc = tabDocument(index);
    return doc && doc->stateId() != tabSavedStateId(index);
}

QString MainWindow::tabCaption(int index) const
{
    const Document* doc = tabDocument(index);
    QString source = tabSourcePath(index);
    if (source.isEmpty() && doc)
        source = doc->filePath();
    QString name = source.isEmpty() ? QString() : QFileInfo(source).fileName();
    if (name.isEmpty())
        name = QStringLiteral("untitled");
    return name;
}

QJsonArray MainWindow::tabsJson() const
{
    QJsonArray out;
    for (int i = 0; i < int(m_tabs.size()); ++i) {
        const Document* doc = tabDocument(i);
        out.append(QJsonObject{
            {QStringLiteral("index"), i},
            {QStringLiteral("active"), i == m_activeTab},
            {QStringLiteral("path"), tabSourcePath(i)},
            {QStringLiteral("title"), tabCaption(i)},
            {QStringLiteral("modified"), tabModified(i)},
            // t_bd5a0302 — how much the tab HOLDS. "nothing was replaced" and
            // "the refused member added nothing" are read from this number, not
            // inferred from the tab count alone.
            {QStringLiteral("entities"), doc ? qint64(doc->entityCount()) : qint64(0)},
            {QStringLiteral("mode"),
             doc ? QLatin1String(pcb::modeDocKey(pcb::sideOf(*doc))) : QString()},
        });
    }
    return out;
}

// PASSERELLE (t_7076f11d) — show AND raise the agent dock. One slot behind every
// entry point: the status-bar « Passerelle » button, View ▸ Passerelle
// (Ctrl+Shift+P), `connect passerelle show` and the PASSERELLE command. Qt's
// show() alone leaves a tabified dock behind the current tab on some styles, so
// raise() is part of the gesture.
void MainWindow::showPasserelleDock()
{
    if (auto* dock = findChild<QDockWidget*>(QStringLiteral("passerelleDock"))) {
        dock->show();
        dock->raise();
    }
}

bool MainWindow::passerelleDockShown() const
{
    auto* dock = findChild<QDockWidget*>(QStringLiteral("passerelleDock"));
    if (!dock || dock->isHidden())
        return false;
    if (dock->isFloating())
        return dock->isVisible();
    for (const QTabBar* bar : findChildren<QTabBar*>()) {
        for (int i = 0; i < bar->count(); ++i) {
            if (bar->tabText(i) == dock->windowTitle())
                return bar->currentIndex() == i;
        }
    }
    return false;
}

QString MainWindow::passerelleContextText()
{
    QStringList lines;
    lines << QStringLiteral("## Contexte vikiCAD (vivant, %1)")
                 .arg(QDateTime::currentDateTime().toString(Qt::ISODate));
    lines << QStringLiteral("hôte: %1 · fenêtre: %2")
                 .arg(QSysInfo::machineHostName(), windowTitle());
    lines << QStringLiteral("mode: %1 · vue: %2")
                 .arg(currentModeLabel(),
                      is3dView() ? QStringLiteral("3D") : QStringLiteral("2D"));
    const QString socketName = RpcServer::socketName();
    QString cli = QCoreApplication::applicationDirPath() +
                  QStringLiteral("/../cli/vikicad-cli");
    const QFileInfo cliInfo(cli);
    if (cliInfo.exists() && cliInfo.isExecutable())
        cli = cliInfo.canonicalFilePath();
    else
        cli = QStandardPaths::findExecutable(QStringLiteral("vikicad-cli"));
    if (cli.isEmpty())
        cli = QStringLiteral("vikicad-cli");
    lines << QStringLiteral(
                 "socket IPC: VIKICAD_SOCKET=%1 (QLocalServer ; le nom relatif se "
                 "résout sous TMPDIR — pour piloter cette fenêtre : TMPDIR=/tmp "
                 "VIKICAD_SOCKET=%1 %2 connect ping)")
                 .arg(socketName, cli);
    lines << QStringLiteral("binaire CLI: %1").arg(cli);
    lines << QStringLiteral(
                 "piloter la fenêtre: TMPDIR=/tmp VIKICAD_SOCKET=%1 %2 connect exec "
                 "\"...\" (même CommandProcessor que la barre de commandes — une "
                 "transaction, UNDO l'annule) · query describe · screenshot /tmp/x.png")
                 .arg(socketName, cli);
    lines << QStringLiteral(
                 "issues GitHub: dépôt %1 (gh authentifié, compte Tcherditkothir) — "
                 "gh issue create --repo %1 --title \"...\" --body \"...\" ; jamais de "
                 "secret dans une issue")
                 .arg(passerelleIssueRepo());

    const QJsonArray tabs = tabsJson();
    lines << QStringLiteral("onglets: %1 · actif=%2").arg(tabs.size()).arg(m_activeTab);
    for (const QJsonValue& v : tabs) {
        const QJsonObject t = v.toObject();
        const QString path = t.value(QStringLiteral("path")).toString();
        lines << QStringLiteral("  - [%1]%2 %3 · %4 · %5 · mode=%6 · entités=%7")
                     .arg(t.value(QStringLiteral("index")).toInt())
                     .arg(t.value(QStringLiteral("active")).toBool()
                              ? QStringLiteral(" (actif)")
                              : QString())
                     .arg(path.isEmpty() ? QStringLiteral("(non enregistré)") : path)
                     .arg(t.value(QStringLiteral("title")).toString())
                     .arg(t.value(QStringLiteral("modified")).toBool()
                              ? QStringLiteral("modifié")
                              : QStringLiteral("propre"))
                     .arg(t.value(QStringLiteral("mode")).toString())
                     .arg(t.value(QStringLiteral("entities")).toInt());
    }
    if (m_doc) {
        lines << QStringLiteral("document actif: %1 · mode=%2 · entités=%3 · digest=%4")
                     .arg(tabCaption(m_activeTab), currentModeLabel())
                     .arg(m_doc->entityCount())
                     .arg(queryjson::documentDigest(*m_doc));
    } else {
        lines << QStringLiteral("document actif: aucun");
    }

    QStringList selParts;
    if (m_doc) {
        const auto ids = m_selection.ids();
        int shown = 0;
        for (const EntityId id : ids) {
            if (shown >= 12) {
                selParts << QStringLiteral("… +%1").arg(int(ids.size()) - shown);
                break;
            }
            ++shown;
            QString part = QStringLiteral("id=%1").arg(qint64(id));
            if (const Entity* e = m_doc->entity(id)) {
                part += QStringLiteral(" type=%1").arg(QString::fromLatin1(e->typeName()));
                const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
                if (!role.isEmpty())
                    part += QStringLiteral(" role=%1").arg(role);
                const QString comp = e->extra().value(QStringLiteral("pcb.comp")).toString();
                if (!comp.isEmpty())
                    part += QStringLiteral(" comp=%1").arg(comp);
                const QString net = e->extra().value(QStringLiteral("pcb.net")).toString();
                if (!net.isEmpty())
                    part += QStringLiteral(" net=%1").arg(net);
            }
            selParts << part;
        }
    }
    lines << QStringLiteral("sélection: %1 id(s)%2")
                 .arg(int(m_selection.size()))
                 .arg(selParts.isEmpty()
                          ? QString()
                          : QStringLiteral(" — ") + selParts.join(QStringLiteral("; ")));

    const QStringList log = m_commandBar ? m_commandBar->historyTail(20) : QStringList();
    lines << QStringLiteral("journal (dernières %1 lignes de la barre de commandes):")
                 .arg(log.size());
    for (const QString& line : log)
        lines << QStringLiteral("  > %1").arg(line);
    return lines.join(QLatin1Char('\n'));
}

void MainWindow::installWindowShortcuts()
{
    // The chords come from the keymap TABLE (core/cmd/Keymap.cpp): rebinding
    // doc.tab.next in ~/.config/VikiCAD/keymap.json moves this shortcut with it.
    for (const KeyBinding& b : Keymap::active().bindings()) {
        if (b.installedBy != QLatin1String("window") || b.chord.isEmpty())
            continue;
        auto* shortcut = new QShortcut(QKeySequence(b.chord), this);
        shortcut->setContext(Qt::ApplicationShortcut);
        const QString action = b.action;
        connect(shortcut, &QShortcut::activated, this,
                [this, action] { runWindowAction(action); });
    }
}

void MainWindow::runWindowAction(const QString& action)
{
    const int count = int(m_tabs.size());
    if (count == 0)
        return;
    if (action == QLatin1String("doc.tab.next")) {
        activateTab((m_activeTab + 1) % count);
        recordActiveTabUse(); // t_1e902acf — Ctrl+Tab re-opens that document
        return;
    }
    if (action == QLatin1String("doc.tab.prev")) {
        activateTab((m_activeTab - 1 + count) % count);
        recordActiveTabUse(); // t_1e902acf — Shift+Ctrl+Tab re-opens that document
        return;
    }
    if (action == QLatin1String("doc.tab.close")) {
        closeTab(m_activeTab, /*interactive=*/true);
        return;
    }
    m_commandBar->appendHistory(
        QStringLiteral("! unknown window action: %1").arg(action));
}

bool MainWindow::confirmCloseAllTabs()
{
    QStringList modified;
    for (int i = 0; i < int(m_tabs.size()); ++i)
        if (tabModified(i))
            modified << tabCaption(i);
    if (modified.isEmpty())
        return true;
    const auto choice = QMessageBox::warning(
        this, QStringLiteral("Unsaved changes"),
        QStringLiteral("%1 document(s) have unsaved changes:\n\n%2\n\n"
                       "Save them before closing?")
            .arg(modified.size())
            .arg(modified.join(QStringLiteral("\n"))),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Discard)
        return true;
    // Save each one in turn; a cancelled Save As (an untitled document) keeps
    // the window open instead of discarding what could not be written.
    for (int i = 0; i < int(m_tabs.size()); ++i) {
        if (!tabModified(i))
            continue;
        if (i != m_activeTab)
            activateTab(i);
        saveFile();
        if (isDocumentModified())
            return false;
    }
    return true;
}

void MainWindow::adoptDocument(std::unique_ptr<Document> doc)
{
    if (!doc)
        return;
    if (m_activeTab < 0 || m_activeTab >= int(m_tabs.size())) {
        // Startup, or the first document after a close: a document always
        // lives in a tab.
        openDocumentTab(std::move(doc), m_docSourcePath);
        return;
    }
    // The ACTIVE tab takes this document (the drop gesture's "replace what is
    // open", already behind the unsaved-changes guard): the previous document
    // and its session go, in dependency order.
    m_processor.reset();
    m_ctx.reset();
    m_watchedDocs.erase(m_doc.get());
    m_doc.reset();
    m_selection.clear();
    m_doc = std::move(doc);
    m_doc->markLoaded();
    m_savedStateId = m_doc->stateId();
    m_ctx = std::make_unique<CommandContext>(*m_doc, m_selection, m_canvas);
    m_processor = std::make_unique<CommandProcessor>(*m_ctx);
    registerBuiltinCommands(*m_processor);
    m_tabs[size_t(m_activeTab)]->cameraValid = false; // the framing was the old document's
    installActiveSession();
    frameActiveDocument();
    updateTabBar();
    updateWindowTitle();
}

void MainWindow::onCommandEntered(const QString& line)
{
    // SOLID-UX1 — EXTRUDE is the 2D→3D gesture. Watch the solid count across
    // the submission: it may complete several prompts later (height, mode,
    // Enter), so both the starting line AND an already-active EXTRUDE count.
    const bool extrudeActive =
        m_processor->hasActiveCommand() &&
        QLatin1String(m_processor->activeCommand()->name()) == QLatin1String("EXTRUDE");
    const QString key = line.section(QLatin1Char(' '), 0, 0).toUpper();
    const bool extrudeLine = key == QLatin1String("EXTRUDE") ||
                             key == QLatin1String("EXT");
    const int solidsBefore = documentSolidCount();
    if (line.isEmpty()) {
        if (m_processor->hasActiveCommand()) {
            m_processor->provideInput(InputValue::makeFinish());
        } else if (!m_lastCommand.isEmpty()) {
            // AutoCAD: Enter/Space on an empty prompt repeats the last command.
            m_commandBar->appendHistory(
                QStringLiteral("> %1 (repeat)").arg(m_lastCommand));
            m_processor->submit(m_lastCommand, /*strict=*/false);
        }
        refreshPromptAndMessages();
        m_canvas->update();
        if ((extrudeActive || m_lastCommand == QLatin1String("EXTRUDE")) &&
            documentSolidCount() > solidsBefore)
            revealSolid3d();
        return;
    }
    const bool startsCommand = !m_processor->hasActiveCommand();
    const auto r = m_processor->submit(line, /*strict=*/false);
    if (!r.ok)
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
    else if (startsCommand)
        m_lastCommand = line.section(QLatin1Char(' '), 0, 0).toUpper();
    refreshPromptAndMessages();
    m_canvas->markDocumentDirty(); // typed points can land mid-transaction too
    // Typed 3D commands (HOLE, SHELL, PATTERN3D…) must show up without having
    // to toggle the view off and on again — but only rebuild if they actually
    // changed the document.
    sync3DView();
    if ((extrudeActive || extrudeLine) &&
        documentSolidCount() > solidsBefore)
        revealSolid3d();
    // Give the focus back to the drawing view: leaving it in the command bar
    // made its QLineEdit swallow Ctrl+Z as a TEXT undo (so "undo didn't
    // work"), and typing forwards to the bar from either view anyway.
    if (m_viewStack && m_viewStack->currentWidget())
        m_viewStack->currentWidget()->setFocus();
}

void MainWindow::sync3DView()
{
    if (!m_occtView || m_viewStack->currentWidget() != m_occtView)
        return;
    if (m_docDirty3d) {
        m_docDirty3d = false;
        m_occtView->refreshFrom(*m_doc);
    } else {
        m_occtView->syncHighlight();
    }
}

void MainWindow::flushIpc3dSync()
{
    if (!m_ipc3dSyncPending)
        return;
    m_ipc3dSyncTimer->stop();
    m_ipc3dSyncPending = false;
    if (m_ipc3dSyncRefreshAsm) {
        m_ipc3dSyncRefreshAsm = false;
        refreshAfterAssemblyChange();
    } else {
        sync3DView();
    }
}

void MainWindow::onInteraction()
{
    refreshPromptAndMessages();
    m_propsPanel->refresh();
    // E4: the inspector answers for whatever is now selected on the board.
    if (m_ruleInspectorPanel)
        m_ruleInspectorPanel->refresh();
    // M10: the tree follows the board, and the board follows the tree.
    if (m_netPanel)
        m_netPanel->refresh();
    followCanvasSelection();
    if (m_drcPanel)
        m_drcPanel->refresh();
    // Mouse-driven commands mutate solids too (e.g. HOLE placed by a 3D
    // click): keep the 3D view in sync when it is the active view, and light
    // up the selected solid's row in the Assembly tree.
    if (m_occtView && m_viewStack->currentWidget() == m_occtView) {
        sync3DView();
        m_assemblyPanel->refresh();
    }
}

// E4 — grab a PANEL (not the canvas) for a proof: give it the room a reader needs,
// raise its dock, then capture. False when the pixmap cannot be written.
bool MainWindow::capturePanel(QWidget* panel, QWidget* dockWidget, const QString& path,
                              const QSize& want)
{
    if (!panel)
        return false;
    if (width() < want.width() + 620)
        resize(want.width() + 620, height());
    if (height() < want.height() + 240)
        resize(width(), want.height() + 240);
    if (auto* dock = qobject_cast<QDockWidget*>(dockWidget)) {
        dock->raise();
        resizeDocks({dock}, {want.width()}, Qt::Horizontal);
        resizeDocks({dock}, {want.height()}, Qt::Vertical);
    }
    QCoreApplication::processEvents();
    return panel->grab().save(path);
}

void MainWindow::refreshPromptAndMessages()
{
    for (const QString& m : m_ctx->messages())
        m_commandBar->appendHistory(m);
    m_ctx->clearMessages();
    m_commandBar->setPrompt(m_processor->hasActiveCommand()
                                ? m_processor->currentRequest().prompt
                                : QString());
    statusBar()->showMessage(QStringLiteral("%1 entities — %2 selected")
                                 .arg(m_doc->entityCount())
                                 .arg(m_selection.size()),
                             2000);
    refreshMaskLabel();
}

// E2 — the status-bar readout of the object under the cursor. The text is the
// inspector's summary, so the bar and the Properties dock cannot disagree; on a
// document that is not a board there is nothing board-shaped to say and the
// label stays empty.
void MainWindow::refreshHoverLabel(EntityId id)
{
    if (!m_hoverLabel)
        return;
    if (!m_doc || id == kInvalidEntityId || !m_doc->entity(id) || !pcb::isBoard(*m_doc)) {
        m_hoverLabel->clear();
        return;
    }
    m_hoverLabel->setText(pcb::inspectObject(*m_doc, id).summary());
}

void MainWindow::refreshMaskLabel()
{
    if (!m_maskLabel || !m_ctx)
        return;
    if (m_ctx->mask().isEmpty())
        m_maskLabel->setText(QStringLiteral("aucun masque"));
    else
        m_maskLabel->setText(QStringLiteral("masque : %1 objet(s) atténué(s) et verrouillé(s)")
                                 .arg(m_ctx->mask().size()));
}

// E2 — one field, three gestures, and every one of them goes through the shared
// command processor: the GUI cannot invent an interpretation of the query
// language that the CLI would not produce.
void MainWindow::applyFilterFromUi(bool selectOnly)
{
    const QString expression = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    if (expression.isEmpty()) {
        m_commandBar->appendHistory(
            QStringLiteral("filtre : tape une requête M4, p.ex. IsPad And InNet('GND')"));
        return;
    }
    const QString line = QStringLiteral("%1 %2")
                             .arg(selectOnly ? QStringLiteral("QUERY SELECT")
                                             : QStringLiteral("QUERY FILTER"),
                                  expression);
    m_commandBar->appendHistory(QStringLiteral("> %1").arg(line));
    const auto r = m_processor->submit(line, /*strict=*/true);
    if (!r.ok)
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
    refreshPromptAndMessages();
    m_canvas->markDocumentDirty();
    m_propsPanel->refresh();
    m_canvas->setFocus(Qt::OtherFocusReason);
}

void MainWindow::clearFilterFromUi()
{
    if (!m_ctx || m_ctx->mask().isEmpty()) {
        m_commandBar->appendHistory(QStringLiteral("masque : il n'y en a pas à lever"));
        return;
    }
    const auto r = m_processor->submit(QStringLiteral("QUERY UNMASK"), /*strict=*/true);
    if (!r.ok)
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
    refreshPromptAndMessages();
    m_canvas->markDocumentDirty();
    m_canvas->setFocus(Qt::OtherFocusReason);
}

void MainWindow::updateSketchStatus()
{
    if (!m_sketchLabel || !m_doc)
        return;
    const SketchInfo* info = m_doc->sketchById(m_doc->activeSketch());
    m_sketchLabel->setVisible(info != nullptr);
    m_sketchLabel->setText(
        info ? QStringLiteral("Sketch '%1' — SKETCH Close to finish").arg(info->name)
             : QString());
    if (m_finishSketchBtn)
        m_finishSketchBtn->setVisible(info != nullptr);
    if (!info) {
        m_sketchFrom3d = false; // closed some other way — drop the flag
        if (m_canvas)
            m_canvas->setSketchIsolation(false); // show the whole document again
    }
}

// t_dbb9537f — the mode chip: WHAT the window is showing, and the one place
// that navigates between the panes. The label is a pure core function
// (pcb/CrossSelect::modeLabel) so the chip, the window title and `query ui`
// cannot disagree; the 3D side is read from the PANE STACK, not from the
// button's check state, because the pane is what the reader sees.
bool MainWindow::is3dView() const
{
    return m_occtView && m_viewStack && m_viewStack->currentWidget() == m_occtView;
}

QString MainWindow::currentModeLabel() const
{
    if (!m_doc)
        return QStringLiteral("AUCUN DOCUMENT");
    return pcb::modeLabel(pcb::sideOf(*m_doc), is3dView());
}

// "La planche a des solides" (the card's words): the 3D pane can show the
// document's own solids, or a composed PCB3D board. A SHEET has neither, and a
// drawing with only lines has nothing to extrude — the entry is then disabled
// with the reason in its tooltip instead of switching to an empty black pane.
// A BOARD always qualifies, even with no imported body: PCB3D extrudes its own
// substrate and copper (LIB-8/11/12), and a board whose 3D entry was greyed out
// is a board whose reader concludes the feature does not exist (measured on
// S5M0PCBA1: 1519 entities, not one `solid`).
bool MainWindow::has3dContent() const
{
    if (!m_doc)
        return false;
    if (hasPcb3d())
        return true;
    if (pcb::sideOf(*m_doc) == pcb::DocSide::Board)
        return true;
    for (const EntityId id : m_doc->drawOrder()) {
        const Entity* e = m_doc->entity(id);
        if (e && QLatin1String(e->typeName()) == QLatin1String("solid"))
            return true;
    }
    return false;
}

void MainWindow::refreshModeChip()
{
    if (!m_modeChip)
        return;
    m_modeChip->setText(currentModeLabel());
    m_modeChip->setEnabled(m_doc != nullptr);
    m_modeChip->setToolTip(
        m_doc ? QStringLiteral("Mode courant : %1 — cliquer pour changer de vue (2D / 3D) "
                               "et pour ouvrir l'autre côté du lien schéma ↔ PCB")
                    .arg(currentModeLabel())
              : QStringLiteral("Aucun document — File ▸ Open"));
    // The title carries the same word, so a mode change is a title change; one
    // call site instead of two that can drift.
    updateWindowTitle();
}

void MainWindow::rebuildModeMenu()
{
    if (!m_modeMenu)
        return;
    m_modeMenu->clear();
    const bool is3d = is3dView();
    const bool has3d = has3dContent();
    const bool hasDoc = m_doc != nullptr;

    QAction* act2d = m_modeMenu->addAction(QStringLiteral("&2D — dessin / schéma / PCB"));
    act2d->setCheckable(true);
    act2d->setChecked(!is3d);
    act2d->setEnabled(hasDoc);
    act2d->setToolTip(QStringLiteral("Le canevas 2D (touche 2, ou Ctrl+Alt+2)"));
    connect(act2d, &QAction::triggered, this, [this] { setView3D(false); });

    QAction* act3d = m_modeMenu->addAction(QStringLiteral("&3D"));
    act3d->setCheckable(true);
    act3d->setChecked(is3d);
    // Enabled when there is something to show — or when the pane is already up
    // (so the reader can always come back from a scene that went empty).
    act3d->setEnabled(has3d || is3d);
    act3d->setToolTip(has3d
                          ? QStringLiteral("Le panneau 3D (Ctrl+Alt+3 ; Altium's bare 3 est "
                                           "pris par le routage) — PCB3D pour extruder la planche")
                          : QStringLiteral("Ce document n'a rien de 3D à montrer : aucun solide, "
                                           "et ce n'est pas une planche (PCB3D)"));
    connect(act3d, &QAction::triggered, this, [this] { setView3D(true); });

    m_modeMenu->addSeparator();
    QAction* open = m_modeMenu->addAction(QStringLiteral("Ouvrir l'autre côté du lien…"));
    open->setEnabled(hasDoc);
    connect(open, &QAction::triggered, this, &MainWindow::openCompanionDialog);

    QAction* close = m_modeMenu->addAction(QStringLiteral("Fermer le panneau compagnon"));
    close->setEnabled(m_companionCanvas != nullptr);
    connect(close, &QAction::triggered, this, &MainWindow::closeCompanionFromUi);

    // Both files, by name, while the link is open: the chip is the navigation
    // hub, so it has to say what it is navigating BETWEEN.
    if (m_companionDoc) {
        m_modeMenu->addSeparator();
        const QString hereFile = m_docSourcePath.isEmpty() ? docBaseName()
                                                          : QFileInfo(m_docSourcePath).fileName();
        const QString otherFile = m_companionPath.isEmpty()
                                      ? QStringLiteral("compagnon")
                                      : QFileInfo(m_companionPath).fileName();
        const QString names =
            QStringLiteral("%1 — %2   ↔   %3 — %4")
                .arg(pcb::modeLabel(pcb::sideOf(*m_doc), false), hereFile,
                     pcb::modeLabel(pcb::sideOf(*m_companionDoc), false), otherFile);
        QAction* both = m_modeMenu->addAction(names);
        both->setEnabled(false);
    }
}

// The ONE routine behind View ▸ "Open the other side…" and the mode chip's menu.
void MainWindow::openCompanionDialog()
{
    const QString side = m_doc && pcb::sideOf(*m_doc) == pcb::DocSide::Sheet
                             ? QStringLiteral("board (*.PcbDoc *.brd)")
                             : QStringLiteral("schematic (*.SchDoc *.sch *.vkd)");
    FileDialogRequest req;
    req.kind = FileDialogKind::Companion;
    req.mode = FileDialogRequest::Mode::OpenFile;
    req.title = QStringLiteral("Open the other side beside this document");
    req.filters = QStringLiteral("%1;;All files (*)").arg(side);
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty())
        return;
    const QString path = picked.first();
    QString error;
    if (!openCompanion(path, error)) {
        // Straight after a file picker: a line, never a modal (coredump 3246119).
        m_lastOpenError = error;
        m_commandBar->appendHistory(QStringLiteral("! companion: %1").arg(error));
        statusBar()->showMessage(error, 8000);
        return;
    }
    m_commandBar->appendHistory(
        QStringLiteral("companion: %1 — click a symbol, a wire, a label or a pad to cross-select")
            .arg(QFileInfo(path).fileName()));
}

void MainWindow::closeCompanionFromUi()
{
    if (!m_companionCanvas) {
        m_commandBar->appendHistory(QStringLiteral("companion: nothing is open"));
        return;
    }
    closeCompanion();
    m_commandBar->appendHistory(QStringLiteral("companion: closed"));
}

void MainWindow::updateWindowTitle()
{
    // t_dbb9537f — the title NAMES the mode (Lex: "I can't tell which mode I am
    // in"). Version is gone from the title on purpose: it answered a question
    // nobody asks while drawing; the mode is the one a reader needs.
    if (!m_doc) {
        setWindowTitle(QStringLiteral("VikiCAD"));
        return;
    }
    // An IMPORTED document has no filePath() (a .SchDoc/.dxf is never written
    // back), so the title used to answer "untitled" about a document the reader
    // had just opened by name; m_docSourcePath is the path it came from.
    QString source = m_doc->filePath();
    if (source.isEmpty())
        source = m_docSourcePath;
    const QString file = source.isEmpty() ? QStringLiteral("untitled")
                                          : QFileInfo(source).fileName();
    setWindowTitle(QStringLiteral("VikiCAD — %1 — %2%3")
                       .arg(currentModeLabel(), file,
                            isDocumentModified() ? QStringLiteral(" *")
                                                 : QString()));
    // The tab's title carries the same "*": one place computes both (t_f8cdf536).
    updateTabBar();
}

void MainWindow::updateUnitsButton()
{
    m_unitsBtn->setText(m_doc->displayUnits() == DisplayUnits::Inches
                            ? QStringLiteral("in")
                            : QStringLiteral("mm"));
}

void MainWindow::toggleUnits()
{
    m_doc->setDisplayUnits(m_doc->displayUnits() == DisplayUnits::Inches
                               ? DisplayUnits::Millimeters
                               : DisplayUnits::Inches);
    updateUnitsButton();
    m_commandBar->appendHistory(
        QStringLiteral("Units: %1")
            .arg(m_doc->displayUnits() == DisplayUnits::Inches ? QStringLiteral("inches")
                                                               : QStringLiteral("millimeters")));
}

bool MainWindow::loadFile(const QString& path, OpenMode mode)
{
    m_openWarnings.clear();
    m_lastOpenError.clear();
    m_lastDxfOpen = QJsonObject();
    // t_f8cdf536 — WHICH TAB the document lands in. NewTab (File > Open, the
    // IPC verbs, the imports) keeps the document that is open; ReplaceActive is
    // the drop gesture's delivered contract.
    const auto handOff = [&](std::unique_ptr<Document> doc) {
        // t_1e902acf — the ONE place every loadFile() success passes through:
        // a document was REALLY opened, so it enters recent.json. The picker
        // that was CANCELLED, or a member refused by reportError(), never gets
        // here (reportError returns false before handOff).
        recordRecentOpen(path);
        if (mode == OpenMode::NewTab) {
            openDocumentTab(std::move(doc), path);
            return;
        }
        m_docSourcePath = path; // a named board must not be captioned "untitled"
        adoptDocument(std::move(doc));
    };
    const auto reportError = [&](const QString& msg, const QString& detail = QString()) {
        m_lastOpenError = msg;
        // t_bd5a0302 — a refusal is a LINE, never a modal. The command bar keeps
        // it readable afterwards and the status bar shows it now; a synchronous
        // modal raised on top of the file picker's event loop is where the
        // process died (coredump 3246119 — KJob::kill on the KIO job the
        // destroyed dialog owned). The modal stays for DESTRUCTIVE gestures.
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(msg));
        statusBar()->showMessage(msg, 8000);
        // t_f04545ab — the RAW log behind a refusal (LibreDWG's own dump) never
        // becomes a command-bar line: it goes to the process log where a bug
        // report can quote it, while the sentence above carries the remedy.
        if (!detail.isEmpty())
            qWarning().noquote() << "import detail:" << detail;
        return false;
    };
    const auto ends = [&](const char* ext) {
        return path.endsWith(QLatin1String(ext), Qt::CaseInsensitive);
    };

    // A directory is a Gerber kit (fab outputs, one layer per file) — this is
    // also the headless path (IPC "open"), so gui-smoke can exercise kits.
    if (QFileInfo(path).isDir())
        return loadGerberKit(path, mode);

    if (ends(".vkd")) {
        QString error;
        auto doc = NativeStore::load(path, error);
        if (!doc)
            return reportError(error);
        handOff(std::move(doc));
        return true;
    }
#ifdef VIKICAD_HAS_DXF
    if (ends(".dxf") || ends(".dwg")) {
        DxfImportResult r = ends(".dwg") ? importDwg(path) : importDxf(path);
        if (!r.ok)
            return reportError(r.error, r.detail);
        const qint64 entityCount = r.document ? r.document->entityCount() : 0;
        handOff(std::move(r.document));
        markNeverSaved();
        // One sentence for every channel (core/io/DxfImporter.cpp): counters,
        // the reader that produced them and the types left out by name.
        const QString summary = dxfImportSummary(r, path);
        m_commandBar->appendHistory(summary);
        // ...and the same facts on the IPC reply, so `connect open` answers
        // what the command bar says instead of forcing a caller to re-import
        // through the CLI to learn which reader ran.
        m_lastDxfOpen = QJsonObject{
            {QStringLiteral("dispatch"), ends(".dwg") ? QStringLiteral("dwg")
                                                      : QStringLiteral("dxf")},
            {QStringLiteral("entityCount"), entityCount},
            {QStringLiteral("imported"), r.imported},
            {QStringLiteral("skipped"), r.skipped},
            {QStringLiteral("dwgVersion"), r.dwgVersion},
            {QStringLiteral("reader"), r.reader},
            {QStringLiteral("elapsedMs"), double(r.elapsedMs)},
            {QStringLiteral("message"), summary},
        };
        return true;
    }
#endif
    if (ends(".step") || ends(".stp")) {
        std::unique_ptr<Document> doc;
        const StepResult r = importStep(path, doc);
        if (!r.ok || !doc)
            return reportError(r.error.isEmpty() ? QStringLiteral("STEP import failed")
                                                 : r.error);
        // Fall back to the file name only where the STEP carried no part name
        // of its own — overwriting would throw away what XCAF just recovered.
        const QString comp = QFileInfo(path).completeBaseName();
        for (const EntityId id : doc->drawOrder())
            if (auto* s = dynamic_cast<SolidEntity*>(doc->entity(id)))
                if (s->component.isEmpty())
                    s->component = comp;
        handOff(std::move(doc));
        markNeverSaved();
        QString msg = QStringLiteral("Imported %1 solids from %2 (%3 notes)")
                          .arg(r.solids).arg(path).arg(r.notes);
        // Say what the FILE had, so "everything is grey" is never ambiguous
        // between "no colour in the file" and "colour lost on import".
        msg += r.colored > 0
                   ? QStringLiteral(", %1 with colour").arg(r.colored)
                   : QStringLiteral(", no colour in the file");
        m_commandBar->appendHistory(msg);
        return true;
    }
    if (ends(".igs") || ends(".iges")) {
        std::unique_ptr<Document> doc;
        const StepResult r = importIges(path, doc);
        if (!r.ok || !doc)
            return reportError(r.error.isEmpty() ? QStringLiteral("IGES import failed")
                                                 : r.error);
        const QString comp = QFileInfo(path).completeBaseName();
        for (const EntityId id : doc->drawOrder())
            if (auto* s = dynamic_cast<SolidEntity*>(doc->entity(id)))
                if (s->component.isEmpty())
                    s->component = comp;
        handOff(std::move(doc));
        markNeverSaved();
        m_commandBar->appendHistory(
            QStringLiteral("Imported %1 shape(s) from IGES %2 — surface models "
                           "arrive as one viewable entity")
                .arg(r.solids)
                .arg(path));
        return true;
    }
    if (ends(".stl")) {
        std::unique_ptr<Document> doc;
        const StlResult r = importStl(path, doc);
        if (!r.ok || !doc)
            return reportError(r.error.isEmpty() ? QStringLiteral("STL import failed")
                                                 : r.error);
        // Same component tagging as STEP, so the mesh is named in the assembly
        // tree instead of showing up as an anonymous solid.
        const QString comp = QFileInfo(path).completeBaseName();
        for (const EntityId id : doc->drawOrder())
            if (auto* s = dynamic_cast<SolidEntity*>(doc->entity(id)))
                s->component = comp;
        handOff(std::move(doc));
        markNeverSaved();
        m_commandBar->appendHistory(
            QStringLiteral("Imported a %1-triangle mesh from %2 — MESH2SOLID "
                           "converts it to real geometry if you need booleans")
                .arg(r.triangles)
                .arg(path));
        for (const QString& w : r.warnings) // issue #4: STEP-export warning
            m_commandBar->appendHistory(w);
        return true;
    }
    // EAGLE 6+ XML boards and schematics (.lbr goes through importEagle too,
    // which explains why libraries are refused). Extension first, but the
    // importer sniffs content and names the cure for v5 binaries and for
    // .sch files written by other tools.
    if (ends(".brd") || ends(".sch") || ends(".lbr")) {
        EagleImportResult r = importEagle(path);
        if (!r.ok)
            return reportError(r.error);
        handOff(std::move(r.document));
        markNeverSaved();
        QString msg = QStringLiteral("Imported %1 entities from EAGLE %2 %3")
                          .arg(r.imported)
                          .arg(r.kind)
                          .arg(path);
        if (r.sheets > 1)
            msg += QStringLiteral(" (%1 sheets, side by side)").arg(r.sheets);
        if (r.skipped > 0)
            msg += QStringLiteral(" (%1 skipped: %2)")
                       .arg(r.skipped)
                       .arg(r.skippedTypes.join(QStringLiteral(", ")));
        m_commandBar->appendHistory(msg);
        return true;
    }
    // Altium Designer board (OLE2 container, one storage per record type).
    // Same import as the CLI `open` verb: the board's pads, tracks, vias and
    // pours come in on per-layer layers, and the connectivity rides on each
    // entity's pcb.* tags (NETLIST PCB / NETLIST CROSS <sch> read it back).
    // A .PcbDoc is never written.
    if (ends(".pcbdoc") || looksLikePcbDoc(path)) {
        PcbDocImportResult r = importPcbDoc(path);
        if (!r.ok)
            return reportError(r.error);
        handOff(std::move(r.document));
        markNeverSaved();
        QString msg = QStringLiteral("Imported Altium board %1: %2 net(s), %3 component(s), "
                                     "%4 pad(s)")
                          .arg(path)
                          .arg(r.stats.nets)
                          .arg(r.stats.components)
                          .arg(r.stats.pads);
        if (r.stats.padsWithoutNet > 0)
            msg += QStringLiteral(", %1 pad(s) without net").arg(r.stats.padsWithoutNet);
        msg += QStringLiteral(" — %1 copper object(s)").arg(r.stats.copperObjects);
        m_commandBar->appendHistory(msg);
        m_commandBar->appendHistory(
            QStringLiteral("  connectivity is read from the file: NETLIST PCB, and "
                           "NETLIST CROSS <sch> against the schematic"));
        for (const QString& w : r.warnings)
            m_commandBar->appendHistory(QStringLiteral("  %1").arg(w));
        return true;
    }
    // Altium Designer schematic (OLE2 container, text property records).
    // Same import as the CLI `open` verb; the geometry comes in on named
    // layers and no nets are built (viewing-grade, see docs/AGENT.md).
    if (ends(".schdoc") || looksLikeSchDoc(path)) {
        SchDocImportResult r = importSchDoc(path);
        if (!r.ok)
            return reportError(r.error);
        handOff(std::move(r.document));
        markNeverSaved();
        QString msg = QStringLiteral("Imported Altium schematic %1: %2 entities, "
                                     "%3 component(s), %4 pin(s)")
                          .arg(path)
                          .arg(r.entities)
                          .arg(r.components)
                          .arg(r.pins);
        if (!r.sheetSize.isEmpty())
            msg += QStringLiteral(" — page %1").arg(r.sheetSize);
        if (r.skipped > 0)
            msg += QStringLiteral(" (%1 record(s) not drawn: %2)")
                       .arg(r.skipped)
                       .arg(r.skippedTypes.join(QStringLiteral(", ")));
        m_commandBar->appendHistory(msg);
        for (const QString& w : r.warnings)
            m_commandBar->appendHistory(QStringLiteral("  %1").arg(w));
        return true;
    }
    // A lone Gerber/Excellon file (any extension — .GTL, .TXT drills, .pho…)
    // opens as a one-file kit, exactly like the CLI import path. Content
    // sniff, so it never hijacks the known extensions handled above.
    if (looksLikeGerberOrExcellon(path))
        return loadGerberKit(path);
    return reportError(QStringLiteral("unsupported file type: %1").arg(path));
}

// ----------------------------------------------- t_59a9787d — file drag & drop
// LIB-14 — THE place funnel. One submit, one transaction, one undo whether the
// row arrived from the Place button, a drag release on the canvas, or the IPC
// verb. `at` is the world point when the gesture names one (the drop), else
// nullptr means "use the last canvas point" (the button's LIB-13 contract).
bool MainWindow::placeLibraryRow(const QString& kind, const QString& name,
                                 const Vec2d* at, QString* out)
{
    QString line;
    if (kind == QStringLiteral("symbol") || kind == QStringLiteral("footprint")) {
        const Vec2d p = at ? *at : (m_ctx ? m_ctx->lastPoint() : Vec2d{});
        line = QStringLiteral("%1 %2 %3,%4")
                   .arg(kind == QStringLiteral("symbol") ? QStringLiteral("SYMBOL")
                                                          : QStringLiteral("FOOTPRINT"))
                   .arg(name)
                   .arg(p.x, 0, 'f', 3)
                   .arg(p.y, 0, 'f', 3);
    } else if (kind == QStringLiteral("footcheck")) {
        line = QStringLiteral("FOOTCHECK %1").arg(name);
    }
    if (line.isEmpty()) {
        if (out)
            *out = QStringLiteral("drop: entrée bibliothèque inconnue '%1'").arg(kind);
        return false;
    }

    const CommandProcessor::Result r = m_processor->submit(line, /*strict=*/true);
    for (const QString& m : m_ctx->messages())
        m_commandBar->appendHistory(m);
    m_ctx->clearMessages();
    m_libraryPanel->refresh();

    if (out) {
        if (r.ok)
            *out = QStringLiteral("drop: %1 '%2' posé en %3,%4 (1 commande, 1 undo)")
                       .arg(kind, name)
                       .arg(at ? at->x : (m_ctx ? m_ctx->lastPoint().x : 0.0), 0, 'f', 3)
                       .arg(at ? at->y : (m_ctx ? m_ctx->lastPoint().y : 0.0), 0, 'f', 3);
        else
            *out = QStringLiteral("drop: %1 '%2' refusé — %3").arg(kind, name, r.error);
    }
    return r.ok;
}

bool MainWindow::decodeLibraryMime(const QMimeData* mime, QString& kind, QString& name)
{
    kind.clear();
    name.clear();
    if (!mime || !mime->hasFormat(QLatin1String(kLibraryMimeType)))
        return false;
    const QString payload = QString::fromUtf8(mime->data(QLatin1String(kLibraryMimeType)));
    const QStringList parts = payload.split(QLatin1Char('\n'));
    if (parts.size() != 2)
        return false;
    if (parts.at(0) != QStringLiteral("symbol") && parts.at(0) != QStringLiteral("footprint"))
        return false;
    if (parts.at(1).isEmpty())
        return false;
    kind = parts.at(0);
    name = parts.at(1);
    return true;
}

bool MainWindow::dropLibraryAt(const QMimeData* mime, const QPointF& globalPos, QString* out)
{
    QString kind, name;
    if (!decodeLibraryMime(mime, kind, name))
        return false;
    // Only the EDITABLE canvas accepts a library row. A companion pane shows
    // the other side of a link and is read-only; dropping there would mutate a
    // document the user did not choose to edit.
    if (!m_canvas || !m_canvas->isVisible() || !m_canvas->rect().contains(
                                                   m_canvas->mapFromGlobal(globalPos.toPoint())))
        return false;
    const Vec2d world = m_canvas->globalToWorld(globalPos);
    QString message;
    const bool ok = placeLibraryRow(kind, name, &world, &message);
    m_lastDropMessage = message;
    m_commandBar->appendHistory(message);
    if (out)
        *out = message;
    return ok;
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    // LIB-14 — a library row is a payload of its own: accept it only when the
    // pointer is over the EDITABLE canvas, so the drop cannot land in a panel
    // or the companion (read-only) pane.
    QString kind, name;
    if (decodeLibraryMime(event->mimeData(), kind, name)) {
        const QPointF global = event->position() + QPointF(pos());
        if (m_canvas && m_canvas->isVisible()
            && m_canvas->rect().contains(m_canvas->mapFromGlobal(global.toPoint()))) {
            event->acceptProposedAction();
            return;
        }
        event->ignore();
        return;
    }
    const QStringList paths = localPathsFromMime(event->mimeData());
    for (const QString& path : paths) {
        if (pathLooksOpenable(path)) {
            event->acceptProposedAction();
            return;
        }
    }
    // Refusing HERE is what makes the cursor show "no" instead of promising a
    // load that would end in "unsupported file type".
    event->ignore();
}

void MainWindow::dragMoveEvent(QDragMoveEvent* event)
{
    // The same gate: some platforms deliver only DragMove once the pointer is
    // inside, and a move left ignored would cancel an accepted drag.
    QString kind, name;
    if (decodeLibraryMime(event->mimeData(), kind, name)) {
        const QPointF global = event->position() + QPointF(pos());
        if (m_canvas && m_canvas->isVisible()
            && m_canvas->rect().contains(m_canvas->mapFromGlobal(global.toPoint()))) {
            event->acceptProposedAction();
            return;
        }
        event->ignore();
        return;
    }
    const QStringList paths = localPathsFromMime(event->mimeData());
    for (const QString& path : paths) {
        if (pathLooksOpenable(path)) {
            event->acceptProposedAction();
            return;
        }
    }
    event->ignore();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    // LIB-14 — a library row is placed AT THE POINT of the release; the file
    // path route stays as it was (it opens a document, no world point).
    if (dropLibraryAt(event->mimeData(), event->position() + QPointF(pos())))
        event->acceptProposedAction();
    else if (dropPaths(localPathsFromMime(event->mimeData()), /*interactive=*/true))
        event->acceptProposedAction();
    else
        event->ignore();
}

bool MainWindow::dropPaths(const QStringList& paths, bool interactive)
{
    m_lastOpenError.clear();
    m_lastDropMessage.clear();
    const auto logDrop = [this](const QString& line) {
        m_lastDropMessage = line;
        m_commandBar->appendHistory(line);
    };
    const auto refuse = [&](const QString& why) {
        m_lastOpenError = why;
        logDrop(QStringLiteral("drop: %1 fichier(s) → refusé — %2")
                    .arg(paths.size())
                    .arg(why));
        return false;
    };
    const auto cannotDiscard = [&] {
        m_lastOpenError = QStringLiteral("the open document has unsaved changes");
        logDrop(QStringLiteral("drop: %1 fichier(s) → annulé — le document ouvert a "
                               "des modifications non enregistrées")
                    .arg(paths.size()));
        return false;
    };

    if (paths.isEmpty()) {
        m_lastOpenError = QStringLiteral("the payload carries no local file");
        logDrop(QStringLiteral("drop: aucun fichier local dans le dépôt — rien à ouvrir"));
        return false;
    }

    // RULE OF THE CARD: ONE file that is the OTHER side of the open document
    // opens the COMPANION pane (the sheet beside the board) instead of replacing
    // the document. The side is read from the file's own tags, so the file has
    // to be READ — once: the loaded document is handed to the adoption, never
    // parsed again.
    if (paths.size() == 1 && m_doc) {
        const QString path = paths.first();
        OpenFileResult probe = openFileAny(path);
        if (!probe.ok || !probe.document)
            return refuse(probe.error.isEmpty()
                              ? QStringLiteral("impossible de lire %1").arg(path)
                              : probe.error);
        const pcb::DocSide other = pcb::sideOf(*probe.document);
        const pcb::DocSide here = pcb::sideOf(*m_doc);
        if (other != pcb::DocSide::None && here != pcb::DocSide::None && other != here) {
            QString error;
            if (!adoptCompanion(std::move(probe.document), path, error))
                return refuse(error);
            logDrop(QStringLiteral("drop: 1 fichier → compagnon (%1) — %2")
                        .arg(QLatin1String(pcb::sideName(other)),
                             QFileInfo(path).fileName()));
            return true;
        }
        // A drawing, or a file of the SAME side: it REPLACES the document, with
        // the guard File>Open uses. An IPC drop never prompts (see openPaths):
        // it refuses a modified document and says why.
        if (interactive ? !maybeSaveBeforeDiscard() : isDocumentModified())
            return cannotDiscard();
        m_openWarnings = probe.warnings;
        m_docSourcePath = path;
        adoptDocument(std::move(probe.document));
        // t_1e902acf — a single-file drop that REPLACES the active document is
        // a real open; it bypasses loadFile()/loadGerberKit() (it uses
        // openFileAny directly), so record it here on the success path.
        recordRecentOpen(path);
        if (probe.importedKind())
            markNeverSaved();
        for (const QString& line : probe.messages) // File>Open parity lines
            m_commandBar->appendHistory(line);
        logDrop(QStringLiteral("drop: 1 fichier → %1").arg(QFileInfo(path).fileName()));
        return true;
    }

    // Several files — a Gerber/Excellon selection is ONE kit, one layer per
    // file — or a directory: the SAME entry point File>Open and the command
    // line use, so the three channels cannot drift apart.
    if (interactive ? !maybeSaveBeforeDiscard() : isDocumentModified())
        return cannotDiscard();
    if (!openPaths(paths, OpenMode::ReplaceActive)) {
        return refuse(m_lastOpenError.isEmpty()
                          ? QStringLiteral("impossible d'ouvrir %1 fichier(s)").arg(paths.size())
                          : m_lastOpenError);
    }
    // t_bd5a0302 — the line quotes what openPaths() actually DID: a kit (one
    // layer per file), or N tabs, or N tabs and a refusal — instead of promising
    // "un seul kit" for a selection of documents.
    logDrop(paths.size() == 1
                ? QStringLiteral("drop: 1 fichier → %1").arg(QFileInfo(paths.first()).fileName())
                : QStringLiteral("drop: %1 fichier(s) → %2")
                      .arg(paths.size())
                      .arg(m_lastOpenMessage));
    return true;
}

namespace {
// Fab extensions the EXPORT dispatch recognizes (lone-layer Gerber/Excellon).
// Deliberately NOT the OPEN gate: a selection is one kit when its members SNIFF
// as fab content (see isFabSelection), so a `.txt` drill report passes and a
// notes.txt that merely ends in .txt does not.
bool isFabSuffix(const QString& suffix)
{
    static const QStringList kFab{
        QStringLiteral("gtl"), QStringLiteral("gbl"), QStringLiteral("gts"),
        QStringLiteral("gbs"), QStringLiteral("gto"), QStringLiteral("gbo"),
        QStringLiteral("gtp"), QStringLiteral("gbp"), QStringLiteral("gko"),
        QStringLiteral("gbr"), QStringLiteral("ger"), QStringLiteral("txt"),
        QStringLiteral("drl")};
    return kFab.contains(suffix);
}
} // namespace

bool MainWindow::isFabSelection(const QStringList& paths) const
{
    if (paths.isEmpty())
        return false;
    for (const QString& path : paths) {
        // A directory IS a kit (the importer expands it) — the historical rule,
        // unchanged, so `open KITDIR` keeps meaning one document.
        if (QFileInfo(path).isDir())
            continue;
        // The gate is the CONTENT, the same sniff a lone file passes in
        // loadFile(): a Gerber with an exotic extension still counts, and a
        // .txt that is not a drill report does not.
        if (!looksLikeGerberOrExcellon(path))
            return false;
    }
    return true;
}

bool MainWindow::openDocumentsAsTabs(const QStringList& paths, OpenMode mode)
{
    int opened = 0;
    int refused = 0;
    QString firstError;
    for (const QString& path : paths) {
        // A drop's FIRST document replaces what is open (the gesture's delivered
        // contract); every document after it is a NEW tab beside it. Every other
        // channel passes NewTab and simply adds tabs.
        const OpenMode perFile = opened == 0 ? mode : OpenMode::NewTab;
        if (loadFile(path, perFile)) {
            ++opened;
            continue;
        }
        // loadFile() named this member and its reason in the command bar (and
        // the status bar). ONE bad member never cancels the documents that did
        // open — that all-or-nothing refusal is what a modal used to throw away,
        // and its event loop is where the process died (coredump 3246119).
        ++refused;
        if (firstError.isEmpty())
            firstError = m_lastOpenError;
        m_lastOpenError.clear();
    }
    if (opened == 0) {
        m_lastOpenError = firstError.isEmpty()
                              ? QStringLiteral("none of the %1 file(s) could be opened")
                                    .arg(paths.size())
                              : firstError;
        statusBar()->showMessage(m_lastOpenError, 8000);
        return false;
    }
    m_lastOpenMessage =
        refused == 0
            ? QStringLiteral("%1 onglet(s)").arg(opened)
            : QStringLiteral("%1 onglet(s), %2 refusé(s) — voir la barre de commandes")
                  .arg(opened)
                  .arg(refused);
    return true;
}

bool MainWindow::openPaths(const QStringList& paths, OpenMode mode)
{
    m_lastOpenError.clear();
    m_lastOpenMessage.clear();
    if (paths.isEmpty())
        return false;
    if (paths.size() == 1) {
        if (!loadFile(paths.first(), mode))
            return false;
        m_lastOpenMessage = QFileInfo(paths.first()).fileName();
        return true;
    }
    // t_bd5a0302 — routé par CONTENU, jamais par cardinalité. Two DOCUMENTS used
    // to be handed to the Gerber kit importer purely because there were two of
    // them: it refused, the refusal was a modal on top of the file dialog's
    // event loop, and the process took a SIGSEGV (coredump 3246119).
    if (isFabSelection(paths)) {
        if (!loadGerberKitFiles(paths, mode))
            return false;
        m_lastOpenMessage = QStringLiteral("un seul kit (une couche par fichier)");
        return true;
    }
    return openDocumentsAsTabs(paths, mode);
}

void MainWindow::newFile()
{
    // t_f8cdf536 — a NEW document opens a TAB: nothing is discarded, so the
    // unsaved-changes guard has nothing to guard (the open document keeps its
    // tab). Ctrl+N used to replace the document; that is the defect this card
    // removes. The bare document has NO declared kind: sideOf() says DESSIN.
    openDocumentTab(std::make_unique<Document>(), QString());
}

int MainWindow::newDocumentTab(const QString& kind)
{
    m_lastOpenError.clear();
    NewDocumentResult made = newDocument(kind);
    if (!made.document) {
        m_lastOpenError = made.error;
        m_commandBar->appendHistory(QStringLiteral("! new: %1").arg(made.error));
        statusBar()->showMessage(made.error, 8000);
        return -1;
    }
    const pcb::DocSide side = pcb::sideOf(*made.document);
    const QString label = pcb::modeLabel(side, false);
    const int index = openDocumentTab(std::move(made.document), QString());
    const QString line = QStringLiteral("nouveau %1 — onglet %2")
                             .arg(label)
                             .arg(index + 1);
    m_lastOpenMessage = line;
    m_commandBar->appendHistory(line);
    statusBar()->showMessage(line, 8000);
    return index;
}

void MainWindow::openFile()
{
    // t_f8cdf536 — File > Open ADDS A TAB; the open document keeps its own
    // (that was Lex's request). Nothing is discarded, so there is no guard to
    // pass here — the guard lives where a document actually leaves (tab close,
    // window close, the drop gesture).
    // A dialog is a SHELL: it only picks paths. Which importer runs, whether
    // one file or a whole fab selection, and every refusal decision live in
    // openPaths() — the SAME entry point the CLI (`open A B`) and the IPC
    // (`open` with "paths") use, so the three channels cannot drift apart.
    FileDialogRequest req;
    req.kind = FileDialogKind::Open;
    req.mode = FileDialogRequest::Mode::OpenFiles;
    req.title = QStringLiteral("Open drawing");
    req.filters = QStringLiteral(
            "All supported (*.vkd *.dxf *.dwg *.step *.stp *.igs *.iges *.stl "
            "*.brd *.sch *.lbr *.schdoc *.pcbdoc *.gtl *.gbl *.gts *.gbs *.gto *.gbo *.gtp *.gbp "
            "*.gko *.gm1 *.gm13 *.gm15 *.gm16 *.gpt *.gpb *.gbr *.txt *.drl "
            "*.tap);;"
            "VikiCAD drawings (*.vkd);;"
            "DXF/DWG (*.dxf *.dwg);;"
            "STEP/IGES (*.step *.stp *.igs *.iges);;"
            "STL mesh (*.stl);;"
            "EAGLE (*.brd *.sch *.lbr);;"
            "Altium schematic (*.SchDoc);;"
            "Altium board (*.PcbDoc);;"
            "Gerber/Excellon (*.gtl *.gbl *.gts *.gbs *.gto *.gbo *.gtp *.gbp "
            "*.gko *.gm1 *.gm13 *.gm15 *.gm16 *.gpt *.gpb *.gbr *.txt *.drl "
            "*.tap);;"
            "All files (*)");
    const QStringList paths = runFilePicker(req);
    if (paths.isEmpty())
        return;
    // t_bd5a0302 — the dialog is a SHELL: it picks paths, openPaths() decides.
    // Feedback lands where it can be READ afterwards (command bar) and now
    // (status bar); a modal here ran its event loop on the picker that had just
    // been destroyed and killed the process (coredump 3246119).
    openPaths(paths);
    const QString line = m_lastOpenError.isEmpty() ? m_lastOpenMessage : m_lastOpenError;
    if (!line.isEmpty())
        statusBar()->showMessage(line, 8000);
}

void MainWindow::importDxfFile()
{
#ifdef VIKICAD_HAS_DXF
    // An import is a NEW document: it opens its own tab, nothing is discarded.
    FileDialogRequest req;
    req.kind = FileDialogKind::ImportDxf;
    req.mode = FileDialogRequest::Mode::OpenFile;
    req.title = QStringLiteral("Import DXF/DWG");
    req.filters = QStringLiteral("CAD drawings (*.dxf *.dwg);;All files (*)");
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty())
        return;
    const QString path = picked.first();
    DxfImportResult r = path.endsWith(QLatin1String(".dwg"), Qt::CaseInsensitive)
                            ? importDwg(path)
                            : importDxf(path);
    if (!r.ok) {
        // An import runs right after its own file picker: the reason is a LINE
        // (command bar + status bar), never a modal — coredump 3246119.
        m_lastOpenError = r.error;
        m_commandBar->appendHistory(QStringLiteral("! import: %1").arg(r.error));
        statusBar()->showMessage(r.error, 8000);
        return;
    }
    openDocumentTab(std::move(r.document), path);
    markNeverSaved();
    // t_1e902acf — a direct menu import is a real open too.
    recordRecentOpen(path);
    // Same sentence as File > Open and the CLI: the reader is named, never
    // inferred.
    m_commandBar->appendHistory(dxfImportSummary(r, path));
#endif
}

void MainWindow::importEagleFile()
{
    // An import is a NEW document: it opens its own tab, nothing is discarded.
    FileDialogRequest req;
    req.kind = FileDialogKind::ImportEagle;
    req.mode = FileDialogRequest::Mode::OpenFile;
    req.title = QStringLiteral("Import EAGLE board/schematic");
    req.filters = QStringLiteral("EAGLE 6+ XML (*.brd *.sch *.lbr);;All files (*)");
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty())
        return;
    const QString path = picked.first();
    EagleImportResult r = importEagle(path);
    if (!r.ok) {
        // Same rule as every open gesture: a line, never a modal (3246119).
        m_lastOpenError = r.error;
        m_commandBar->appendHistory(QStringLiteral("! import: %1").arg(r.error));
        statusBar()->showMessage(r.error, 8000);
        return;
    }
    openDocumentTab(std::move(r.document), path);
    markNeverSaved();
    // t_1e902acf — a direct menu import is a real open too.
    recordRecentOpen(path);
    QString msg = QStringLiteral("Imported %1 entities from EAGLE %2 %3")
                      .arg(r.imported)
                      .arg(r.kind)
                      .arg(path);
    if (r.sheets > 1)
        msg += QStringLiteral(" (%1 sheets, side by side)").arg(r.sheets);
    if (r.skipped > 0)
        msg += QStringLiteral(" (%1 skipped: %2)")
                   .arg(r.skipped)
                   .arg(r.skippedTypes.join(QStringLiteral(", ")));
    m_commandBar->appendHistory(msg);
}

void MainWindow::openGerberKit()
{
    // A kit is a NEW document (one layer per file): it opens its own tab.
    FileDialogRequest req;
    req.kind = FileDialogKind::GerberKit;
    req.mode = FileDialogRequest::Mode::Directory;
    req.title = QStringLiteral("Open Gerber kit (fabrication output directory)");
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty() || picked.first().isEmpty())
        return;
    const QString dir = picked.first();
    loadGerberKit(dir);
}

bool MainWindow::loadGerberKit(const QString& path, OpenMode mode)
{
    m_lastOpenError.clear();
    auto doc = std::make_unique<Document>();
    const GerberKitResult r = importGerberKit(*doc, path);
    if (!r.ok) {
        // Same rule as loadFile(): a LINE in the command bar and the status bar,
        // never a modal (coredump 3246119). `m_lastOpenError` carries the reason
        // to the IPC "open" reply, which used to read an empty value here.
        m_lastOpenError = r.error.isEmpty() ? QStringLiteral("Gerber kit import failed")
                                            : r.error;
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(m_lastOpenError));
        statusBar()->showMessage(m_lastOpenError, 8000);
        return false;
    }
    // The kit was imported as ONE transaction into the fresh document, so a
    // single Ctrl+Z after adoption restores an empty drawing.
    // t_1e902acf — a Gerber kit (a directory, or one lone fab file) is a real
    // document open; it bypasses loadFile()'s handOff, so record it here.
    recordRecentOpen(path);
    if (mode == OpenMode::NewTab) {
        openDocumentTab(std::move(doc), path);
    } else {
        m_docSourcePath = path;
        adoptDocument(std::move(doc));
    }
    markNeverSaved();
    m_commandBar->appendHistory(
        QStringLiteral("Gerber kit: %1 file(s) -> %2 layer(s), %3 entities from %4")
            .arg(r.files.size())
            .arg(r.layers.size())
            .arg(r.entities)
            .arg(path));
    if (!r.skipped.isEmpty())
        m_commandBar->appendHistory(
            QStringLiteral("  skipped: %1").arg(r.skipped.join(QStringLiteral("; "))));
    if (!r.warnings.isEmpty())
        m_commandBar->appendHistory(
            QStringLiteral("  %1 warning(s), first: %2")
                .arg(r.warnings.size())
                .arg(r.warnings.first()));
    m_openWarnings = r.warnings; // surfaced by the IPC "open" reply
    return true;
}

bool MainWindow::loadGerberKitFiles(const QStringList& paths, OpenMode mode)
{
    // One dispatch for every channel: openFileAny(list) refuses non-fab
    // members BY NAME before touching the current document, then imports the
    // whole selection as one kit (one layer per file, one transaction).
    m_lastOpenError.clear();
    OpenFileResult r = openFileAny(paths);
    if (!r.ok || !r.document) {
        const QString msg =
            r.error.isEmpty()
                ? QStringLiteral("could not open %1 file(s)").arg(paths.size())
                : r.error;
        // The REFUSAL is the line a reader must still find afterwards: this is
        // the very site where the modal used to run its event loop over the dead
        // file dialog and take the process down (coredump 3246119).
        m_lastOpenError = msg;
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(msg));
        statusBar()->showMessage(msg, 8000);
        return false;
    }
    // t_1e902acf — a multi-file fab selection opens as ONE kit: name it after
    // the directory the files share (like a kit opened by directory), never
    // after one layer. That shared directory (or the lone file) is the path
    // remembered in recent.json.
    QString source = paths.first();
    if (paths.size() > 1) {
        const QFileInfo first(paths.first());
        bool sameDir = true;
        for (const QString& p : paths)
            if (QFileInfo(p).absolutePath() != first.absolutePath()) {
                sameDir = false;
                break;
            }
        if (sameDir)
            source = first.absolutePath();
    }
    recordRecentOpen(source);
    if (mode == OpenMode::NewTab) {
        openDocumentTab(std::move(r.document), source);
    } else {
        m_docSourcePath = source;
        adoptDocument(std::move(r.document));
    }
    markNeverSaved();
    for (const QString& m : r.messages) // File>Open parity lines, one per fact
        m_commandBar->appendHistory(m);
    m_openWarnings = r.warnings;
    return true;
}

bool MainWindow::saveTo(const QString& path)
{
    QString error;
    if (!NativeStore::save(*m_doc, path, error)) {
        QMessageBox::warning(this, QStringLiteral("Save failed"), error);
        return false;
    }
    m_doc->setFilePath(path);
    m_savedStateId = m_doc->stateId();
    updateWindowTitle();
    statusBar()->showMessage(QStringLiteral("Saved %1").arg(path), 3000);
    return true;
}

bool MainWindow::isDocumentModified() const
{
    return m_doc && m_doc->stateId() != m_savedStateId;
}

void MainWindow::markNeverSaved()
{
    // An imported document exists nowhere as a .vkd yet: closing it would
    // lose the import, so it starts life modified.
    m_savedStateId = kNeverSaved;
    updateWindowTitle();
}

bool MainWindow::maybeSaveBeforeDiscard()
{
    if (!isDocumentModified())
        return true;
    const auto choice = QMessageBox::warning(
        this, QStringLiteral("Unsaved changes"),
        QStringLiteral("\"%1\" has unsaved changes.\nSave them first?")
            .arg(m_doc->filePath().isEmpty() ? QStringLiteral("untitled")
                                             : m_doc->filePath()),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Discard)
        return true;
    saveFile(); // untitled -> Save As dialog; cancelling it keeps the doc dirty
    return !isDocumentModified();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // t_f8cdf536 — a window close must not discard a document that merely is
    // not the one in front: EVERY tab is asked, in one prompt, before closing.
    if (confirmCloseAllTabs())
        event->accept();
    else
        event->ignore();
}

void MainWindow::saveFile()
{
    if (m_doc->filePath().isEmpty()) {
        saveFileAs();
        return;
    }
    saveTo(m_doc->filePath());
}

void MainWindow::saveFileAs()
{
    // ONE dialog for the native format AND the planet's: picking a non-VKD
    // filter EXPORTS to that format and leaves the open document untouched
    // (path, title, dirty flag) — only a .vkd choice rebinds the working
    // file. Lossy formats must never silently become the current document.
    QStringList filters{QStringLiteral("VikiCAD drawings (*.vkd)"),
                        QStringLiteral("STEP (*.step *.stp)")};
#ifdef VIKICAD_HAS_DXF
    filters << QStringLiteral("DXF drawing (*.dxf)")
            << QStringLiteral("DWG drawing (*.dwg)");
#endif
    filters << QStringLiteral("STL mesh (*.stl)")
            << QStringLiteral("Wavefront OBJ (*.obj)");
    QString selected = filters.first();
    FileDialogRequest req;
    req.kind = FileDialogKind::SaveAs;
    req.mode = FileDialogRequest::Mode::SaveFile;
    req.title = QStringLiteral("Save drawing");
    req.filters = filters.join(QStringLiteral(";;"));
    req.selectedFilter = selected;
    req.initialFileName = docBaseName() + QStringLiteral(".vkd");
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty() || picked.first().isEmpty())
        return;
    QString path = picked.first();
    selected = req.selectedFilter;
    static const QStringList kKnown{
        QStringLiteral("vkd"), QStringLiteral("step"), QStringLiteral("stp"),
        QStringLiteral("dxf"), QStringLiteral("dwg"), QStringLiteral("stl"),
        QStringLiteral("obj")};
    QString suffix = QFileInfo(path).suffix().toLower();
    if (!kKnown.contains(suffix)) {
        // No (or exotic) suffix typed: the chosen filter decides.
        const QString ext = QRegularExpression(QStringLiteral("\\*\\.(\\w+)"))
                                .match(selected)
                                .captured(1)
                                .toLower();
        suffix = ext.isEmpty() ? QStringLiteral("vkd") : ext;
        path += QLatin1Char('.') + suffix;
    }
    if (suffix == QLatin1String("vkd")) {
        saveTo(path);
        return;
    }
    QString message;
    if (exportToPath(path, message)) {
        m_commandBar->appendHistory(message);
        statusBar()->showMessage(message, 4000);
    } else {
        m_commandBar->appendHistory(QStringLiteral("! export: %1").arg(message));
        QMessageBox::warning(this, QStringLiteral("Export failed"), message);
    }
}

void MainWindow::beginSketchOnFace()
{
    if (!m_doc || !m_occtView)
        return;
    const auto wp = solidops::planeFromFace(m_occtView->pickedFace());
    if (!wp) {
        m_commandBar->appendHistory(QStringLiteral("! sketch: pick a FLAT face"));
        return;
    }
    m_sketchFrom3d = true; // "Finish sketch" returns to the 3D view
    documentWorkplane(*m_doc) = *wp;
    // Project the real face outline into the sketch plane so the canvas shows
    // the face (holes and all), not a blank box.
    m_canvas->setSketchReference(
        solidops::faceOutline2d(m_occtView->pickedFace(), *wp));
    // Feed the face's vertices + arc/circle centers to the snap engine so the
    // profile can snap to real face features (see Document::extraSnapPoints).
    m_doc->setExtraSnapPoints(
        solidops::faceSnapPoints2d(m_occtView->pickedFace(), *wp));
    setView3D(false); // back to the 2D canvas to draw the profile
    // Face sketches are always captured as first-class sketches: auto-create
    // one on the plane just set, with a generated unique name, through the
    // shared processor (so CLI/IPC see the exact same state).
    if (!openAutoSketch(QStringLiteral("FaceSketch-%1")
                            .arg(qlonglong(m_occtView->pickedSolid())))) {
        // Never enter a half-broken sketch mode: bail out visibly.
        m_canvas->clearSketchReference();
        m_doc->clearExtraSnapPoints();
        m_sketchFrom3d = false;
        m_commandBar->appendHistory(QStringLiteral(
            "! sketch on face ABORTED (could not open a sketch — see "
            "the message above)"));
        setView3D(true);
        return;
    }
    m_commandBar->appendHistory(QStringLiteral(
        "Sketching on the face (blue dashed outline). Draw a closed profile, "
        "then EXTRUDE. SKETCH Close to finish; WORKPLANE XY resets."));
}

bool MainWindow::openAutoSketch(const QString& base)
{
    if (m_processor->hasActiveCommand())
        m_processor->cancelActive(); // the line below must start SKETCH
    // ONE token only: a multi-word name was split by the tokenizer, so every
    // face sketch ended up named "Sketch" and the SECOND one failed silently
    // — no active sketch, no isolation, untagged entities (the "misalignment
    // that would not die").
    QString name = base;
    for (int n = 2; m_doc->sketchByName(name); ++n)
        name = QStringLiteral("%1-%2").arg(base).arg(n);
    const auto r = m_processor->submit(QStringLiteral("SKETCH NEW %1").arg(name),
                                       /*strict=*/false);
    if (!r.ok)
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
    refreshPromptAndMessages();
    return m_doc->activeSketch() != 0;
}

void MainWindow::beginSketchOnPlane(const QString& plane, double offset,
                                    bool hasOffset)
{
    if (!m_doc)
        return;
    // ✓ Finish returns to 3D when the user started FROM the 3D view (the
    // face-sketch convention); starting from the 2D canvas stays 2D (the
    // hasSolids fallback on the Finish button still catches an extruded doc).
    m_sketchFrom3d = m_occtView && m_viewStack &&
                     m_viewStack->currentWidget() == m_occtView;
    if (m_processor->hasActiveCommand())
        m_processor->cancelActive(); // WORKPLANE below must start fresh
    // Everything through the ONE processor (CLI/IPC parity — no duplicated
    // plane math here). strict=true: WORKPLANE's optional [OFFSET] stage must
    // terminate now, not linger as a pending GUI prompt.
    const QString line =
        hasOffset
            ? QStringLiteral("WORKPLANE %1 OFFSET %2").arg(plane).arg(offset)
            : QStringLiteral("WORKPLANE %1").arg(plane);
    const auto r = m_processor->submit(line, /*strict=*/true);
    refreshPromptAndMessages();
    if (!r.ok) {
        m_sketchFrom3d = false;
        m_commandBar->appendHistory(QStringLiteral("! %1").arg(r.error));
        return;
    }
    // A world plane has no face outline: drop any stale one; the isolation
    // flag below keeps the canvas showing ONLY this sketch (same Fusion
    // behaviour as sketch-on-face).
    m_canvas->clearSketchReference();
    setView3D(false); // draw the profile on the 2D canvas
    QString name;
    for (int n = 1;; ++n) {
        name = QStringLiteral("PlaneSketch-%1").arg(n);
        if (!m_doc->sketchByName(name))
            break;
    }
    if (!openAutoSketch(name)) {
        const bool backTo3d = m_sketchFrom3d;
        m_sketchFrom3d = false;
        m_commandBar->appendHistory(QStringLiteral(
            "! new sketch ABORTED (could not open a sketch — see the "
            "message above)"));
        if (backTo3d)
            setView3D(true);
        return;
    }
    m_canvas->setSketchIsolation(true);
    m_commandBar->appendHistory(QStringLiteral(
        "Sketching on the %1 plane. Draw a closed profile, then EXTRUDE. "
        "✓ Finish (or SKETCH Close) when done.")
                                    .arg(plane));
}

void MainWindow::newSketchOffsetDialog()
{
    bool ok = false;
    const QStringList planes{QStringLiteral("Top (XY)"),
                             QStringLiteral("Front (XZ)"),
                             QStringLiteral("Right (YZ)")};
    const QString choice = QInputDialog::getItem(
        this, QStringLiteral("New sketch on offset plane"),
        QStringLiteral("Base plane:"), planes, 0, /*editable=*/false, &ok);
    if (!ok)
        return;
    const double d = QInputDialog::getDouble(
        this, QStringLiteral("New sketch on offset plane"),
        QStringLiteral("Offset along the plane normal (mm):"), 0.0, -1.0e6,
        1.0e6, 3, &ok);
    if (!ok)
        return;
    // "Top (XY)" -> "XY"
    const QString plane = choice.mid(choice.indexOf(QLatin1Char('(')) + 1, 2);
    beginSketchOnPlane(plane, d, /*hasOffset=*/true);
}

void MainWindow::insertStepComponent()
{
    FileDialogRequest req;
    req.kind = FileDialogKind::InsertStep;
    req.mode = FileDialogRequest::Mode::OpenFiles;
    req.title = QStringLiteral("Insert STEP/STL as component(s)");
    req.filters = QStringLiteral("3D parts (*.step *.stp *.stl);;STEP (*.step *.stp);;"
                                 "STL mesh (*.stl);;All files (*)");
    const QStringList paths = runFilePicker(req);
    if (paths.isEmpty())
        return;
    QStringList failures;
    for (const QString& path : paths) {
        QString error;
        // refreshView=false: one file per assembly part is common (5-20+),
        // and each 3D/assembly-panel refresh is expensive — do it once below
        // instead of once per file.
        if (!insertComponentFile(path, error, /*refreshView=*/false))
            failures << QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(),
                                                      error.isEmpty()
                                                          ? QStringLiteral("STEP import failed")
                                                          : error);
    }
    refreshAfterAssemblyChange();
    if (!failures.isEmpty()) {
        // This runs straight after a file picker: the failures are LINES, never
        // a modal (coredump 3246119).
        m_lastOpenError = failures.join(QLatin1Char('\n'));
        for (const QString& failure : failures)
            m_commandBar->appendHistory(QStringLiteral("! insert: %1").arg(failure));
        statusBar()->showMessage(
            failures.size() == 1
                ? failures.first()
                : QStringLiteral("%1 of %2 file(s) failed — see the command bar")
                      .arg(failures.size())
                      .arg(paths.size()),
            8000);
    }
}

QString MainWindow::docBaseName() const
{
    const QString base =
        m_doc ? QFileInfo(m_doc->filePath()).completeBaseName() : QString();
    return base.isEmpty() ? QStringLiteral("board") : base;
}

bool MainWindow::exportToPath(const QString& path, QString& message,
                              const QString& layer, QStringList* warnings)
{
    const auto reportWarnings = [this, warnings](const QStringList& ws) {
        for (const QString& w : ws)
            m_commandBar->appendHistory(QStringLiteral("! export: %1").arg(w));
        if (warnings)
            *warnings += ws;
    };

    // Gerber kit: a directory target writes <docname>.GTL/... + .TXT drills.
    if (QFileInfo(path).isDir() || path.endsWith(QLatin1Char('/'))) {
        const GerberKitExportResult r =
            exportGerberKit(*m_doc, path, docBaseName());
        if (!r.ok) {
            message = r.error;
            return false;
        }
        reportWarnings(r.warnings);
        for (const QString& s : r.skippedLayers)
            m_commandBar->appendHistory(
                QStringLiteral("export kit: skipped %1").arg(s));
        QStringList names;
        for (const GerberKitExportFile& f : r.files)
            names << QFileInfo(f.path).fileName();
        message = QStringLiteral("Gerber kit: %1 file(s) → %2 (%3)")
                      .arg(r.files.size())
                      .arg(path, names.join(QStringLiteral(", ")));
        return true;
    }

    const QString suffix = QFileInfo(path).suffix().toLower();
    if (isFabSuffix(suffix)) {
        QString layerName = layer;
        if (layerName.isEmpty()) {
            const QStringList candidates = layersForKitExtension(*m_doc, suffix);
            if (candidates.isEmpty()) {
                message = QStringLiteral(
                              "no layer matches .%1 — name the source layer")
                              .arg(suffix);
                return false;
            }
            if (candidates.size() > 1 && (suffix == QLatin1String("txt") ||
                                          suffix == QLatin1String("drl"))) {
                // Several drill layers group into ONE Excellon file.
                const ExcellonExportResult r =
                    exportExcellon(*m_doc, candidates, path);
                if (!r.ok) {
                    message = r.error;
                    return false;
                }
                reportWarnings(r.warnings);
                message = QStringLiteral(
                              "Excellon: %1 hole(s), %2 tool(s) [%3] → %4")
                              .arg(r.holes)
                              .arg(r.tools)
                              .arg(candidates.join(QStringLiteral("+")), path);
                return true;
            }
            if (candidates.size() > 1) {
                message = QStringLiteral("ambiguous .%1 (%2) — name the "
                                         "source layer")
                              .arg(suffix, candidates.join(QStringLiteral(", ")));
                return false;
            }
            layerName = candidates.first();
        }
        const GerberKitExportResult r = exportFabLayer(*m_doc, layerName, path);
        if (!r.ok) {
            message = r.error;
            return false;
        }
        reportWarnings(r.warnings);
        const GerberKitExportFile& f = r.files.front();
        message = f.isDrill
                      ? QStringLiteral("Excellon: %1 hole(s) [%2] → %3")
                            .arg(f.entities)
                            .arg(layerName, path)
                      : QStringLiteral("Gerber: %1 entit%2 [%3] → %4")
                            .arg(f.entities)
                            .arg(f.entities == 1 ? QStringLiteral("y")
                                                 : QStringLiteral("ies"))
                            .arg(layerName, path);
        return true;
    }
    if (suffix == QLatin1String("step") || suffix == QLatin1String("stp")) {
        const StepResult r = exportStep(*m_doc, path);
        message = r.ok ? QStringLiteral("STEP: %1 solid(s), %2 note(s) → %3")
                             .arg(r.solids).arg(r.notes).arg(path)
                       : r.error;
        return r.ok;
    }
#ifdef VIKICAD_HAS_DXF
    if (suffix == QLatin1String("dxf")) {
        const DxfExportResult r = exportDxf(*m_doc, path);
        message = r.ok ? QStringLiteral("DXF: %1 entit%2 exported%3 → %4")
                             .arg(r.exported)
                             .arg(r.exported == 1 ? QStringLiteral("y")
                                                  : QStringLiteral("ies"))
                             .arg(r.skipped
                                      ? QStringLiteral(", %1 skipped (%2)")
                                            .arg(r.skipped)
                                            .arg(r.skippedTypes.join(
                                                QStringLiteral(", ")))
                                      : QString())
                             .arg(path)
                       : r.error;
        return r.ok;
    }
    if (suffix == QLatin1String("dwg")) {
        const DwgExportResult r = exportDwg(*m_doc, path);
        message = r.ok ? QStringLiteral("DWG: %1 entit%2 exported%3 → %4")
                             .arg(r.exported)
                             .arg(r.exported == 1 ? QStringLiteral("y")
                                                  : QStringLiteral("ies"))
                             .arg(r.skipped
                                      ? QStringLiteral(", %1 skipped (%2)")
                                            .arg(r.skipped)
                                            .arg(r.skippedTypes.join(
                                                QStringLiteral(", ")))
                                      : QString())
                             .arg(path)
                       : r.error;
        return r.ok;
    }
#endif
    if (suffix == QLatin1String("stl")) {
        const StlResult r = exportStl(*m_doc, path);
        message = r.ok ? QStringLiteral("STL: %1 solid(s) meshed → %2")
                             .arg(r.solids).arg(path)
                       : r.error;
        return r.ok;
    }
    if (suffix == QLatin1String("obj")) {
        const ObjResult r = exportObj(*m_doc, path);
        message = r.ok ? QStringLiteral("OBJ: %1 solid(s), %2 vertices, %3 "
                                        "faces → %4")
                             .arg(r.solids).arg(r.vertices).arg(r.faces)
                             .arg(path)
                       : r.error;
        return r.ok;
    }
    message = QStringLiteral("unsupported export format: .%1 "
                             "(step/stp, dxf, dwg, stl, obj)").arg(suffix);
    return false;
}

void MainWindow::exportAs(const QString& kind)
{
    QString filter;
    if (kind == QLatin1String("step"))
        filter = QStringLiteral("STEP (*.step *.stp)");
    else if (kind == QLatin1String("dxf"))
        filter = QStringLiteral("DXF drawing (*.dxf)");
    else if (kind == QLatin1String("dwg"))
        filter = QStringLiteral("DWG drawing (*.dwg)");
    else if (kind == QLatin1String("stl"))
        filter = QStringLiteral("STL mesh (*.stl)");
    else
        filter = QStringLiteral("Wavefront OBJ (*.obj)");
    FileDialogRequest req;
    req.kind = FileDialogKind::Export;
    req.mode = FileDialogRequest::Mode::SaveFile;
    req.title = QStringLiteral("Export %1").arg(kind.toUpper());
    req.filters = filter;
    req.initialFileName = docBaseName() + QLatin1Char('.') + kind;
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty() || picked.first().isEmpty())
        return;
    QString path = picked.first();
    if (QFileInfo(path).suffix().isEmpty())
        path += QLatin1Char('.') + kind;
    QString message;
    if (exportToPath(path, message)) {
        m_commandBar->appendHistory(message);
        statusBar()->showMessage(message, 4000);
    } else {
        m_commandBar->appendHistory(QStringLiteral("! export: %1").arg(message));
        QMessageBox::warning(this, QStringLiteral("Export failed"), message);
    }
}

void MainWindow::exportGerberKitDir()
{
    FileDialogRequest req;
    req.kind = FileDialogKind::Export;
    req.mode = FileDialogRequest::Mode::Directory;
    req.title = QStringLiteral("Export Gerber kit — choose a directory");
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty() || picked.first().isEmpty())
        return;
    const QString dir = picked.first();
    QString message;
    if (exportToPath(dir, message)) {
        m_commandBar->appendHistory(message);
        statusBar()->showMessage(message, 4000);
    } else {
        m_commandBar->appendHistory(QStringLiteral("! export: %1").arg(message));
        QMessageBox::warning(this, QStringLiteral("Export failed"), message);
    }
}

void MainWindow::exportGerberLayerFile()
{
    // Fab-mapped layers first (with their kit extension), then the rest.
    QStringList items;
    for (const Layer& l : m_doc->layers()) {
        const QString ext = kitExtensionForLayer(l);
        if (!ext.isEmpty())
            items << QStringLiteral("%1 (%2)").arg(l.name, ext);
    }
    for (const Layer& l : m_doc->layers())
        if (kitExtensionForLayer(l).isEmpty())
            items << l.name;
    if (items.isEmpty())
        return;
    bool okd = false;
    const QString item = QInputDialog::getItem(
        this, QStringLiteral("Export Gerber/Excellon layer"),
        QStringLiteral("Layer:"), items, 0, false, &okd);
    if (!okd || item.isEmpty())
        return;
    const QString layerName = item.section(QStringLiteral(" ("), 0, 0);
    const Layer* layer = m_doc->layerByName(layerName);
    if (!layer)
        return;
    QString ext = kitExtensionForLayer(*layer);
    if (ext.isEmpty())
        ext = QStringLiteral(".GBR");
    FileDialogRequest req;
    req.kind = FileDialogKind::Export;
    req.mode = FileDialogRequest::Mode::SaveFile;
    req.title = QStringLiteral("Export layer %1").arg(layerName);
    req.filters = QStringLiteral("Fabrication files (*.gtl *.gbl *.gts *.gbs *.gto "
                                 "*.gbo *.gtp *.gbp *.gko *.gbr *.txt *.drl);;"
                                 "All files (*)");
    req.initialFileName = docBaseName() + ext;
    const QStringList picked = runFilePicker(req);
    if (picked.isEmpty() || picked.first().isEmpty())
        return;
    const QString path = picked.first();
    QString message;
    if (exportToPath(path, message, layerName)) {
        m_commandBar->appendHistory(message);
        statusBar()->showMessage(message, 4000);
    } else {
        m_commandBar->appendHistory(QStringLiteral("! export: %1").arg(message));
        QMessageBox::warning(this, QStringLiteral("Export failed"), message);
    }
}

bool MainWindow::insertComponentFile(const QString& path, QString& error,
                                     bool refreshView)
{
    if (!m_doc)
        return false;
    // STEP or STL, dispatched on the extension. Both land as tagged solids in
    // the current document, which is how an off-the-shelf part (a sensor, a
    // battery mount) joins an assembly.
    std::unique_ptr<Document> tmp;
    if (path.endsWith(QLatin1String(".stl"), Qt::CaseInsensitive)) {
        const StlResult r = importStl(path, tmp);
        if (!r.ok || !tmp) {
            error = r.error;
            return false;
        }
    } else {
        const StepResult r = importStep(path, tmp);
        if (!r.ok || !tmp) {
            error = r.error;
            return false;
        }
    }
    // Component name = the file's base name; each imported solid gets tagged.
    const QString comp = QFileInfo(path).completeBaseName();
    int added = 0;
    TransactionScope scope(*m_doc, QStringLiteral("INSERT COMPONENT"));
    try {
        for (const EntityId id : tmp->drawOrder()) {
            const Entity* e = tmp->entity(id);
            if (!e)
                continue;
            auto copy = e->clone();
            // Keep the part name the importer recovered from the file; the file
            // name is only the fallback for anonymous solids.
            if (auto* solid = dynamic_cast<SolidEntity*>(copy.get()))
                if (solid->component.isEmpty())
                    solid->component = comp;
            m_doc->addEntity(std::move(copy));
            ++added;
        }
        scope.commit();
    } catch (const std::exception& ex) {
        scope.rollback();
        error = QString::fromUtf8(ex.what());
        return false;
    }
    m_commandBar->appendHistory(
        QStringLiteral("Inserted component '%1' (%2 solid%3)")
            .arg(comp).arg(added).arg(added == 1 ? QString() : QStringLiteral("s")));
    // Issue #4: an STL component is a mesh — STEP export needs MESH2SOLID.
    if (path.endsWith(QLatin1String(".stl"), Qt::CaseInsensitive)) {
        // Re-reading the file just for the advisory is wasteful; the warning
        // is the same for every STL import.
        m_commandBar->appendHistory(
            QStringLiteral(
                "'%1' imported as a MESH: STEP export writes no geometry — "
                "MESH2SOLID <id> first if you need a STEP")
                .arg(comp));
    }
    if (refreshView)
        refreshAfterAssemblyChange();
    return true;
}

// Sync the 3D view + assembly panel after one or more component insertions.
// Shared so a multi-file insert does this ONCE instead of per file (each
// refresh is expensive on real parts, and a double refresh in one call
// crashed some GL drivers — so batching, not repeating, is the fix).
void MainWindow::refreshAfterAssemblyChange()
{
    const bool already3d = m_3dButton && m_3dButton->isChecked();
    if (documentIsSolidsOnly() && !already3d)
        setView3D(true); // switches AND refreshes
    else if (m_occtView && m_viewStack->currentWidget() == m_occtView)
        m_occtView->refreshFrom(*m_doc);
    m_canvas->markDocumentDirty();
    if (m_assemblyPanel)
        m_assemblyPanel->refresh();
}

void MainWindow::editEntity(EntityId id)
{
    if (!m_doc)
        return;
    Entity* probe = m_doc->entity(id);
    if (!probe) {
        m_commandBar->appendHistory(QStringLiteral(
            "! edit: entity %1 no longer exists").arg(qlonglong(id)));
        return;
    }
    // Only text has a bespoke editor; other types fall back to the panel.
    QJsonObject full = probe->toJson();
    if (full[QStringLiteral("type")].toString() != QLatin1String("text")) {
        // E5: with the other side of the link open, a double-click on a board
        // object means "show me the part on the sheet" (and the reciprocal):
        // the reverse of a single click, which lights the net. Without a
        // companion it keeps its old meaning — put the object in the selection.
        if (m_companionDoc) {
            const QString ref = pcb::componentOfEntity(*m_doc, id);
            if (!ref.isEmpty()) {
                linkFocusOn(ref);
                m_commandBar->appendHistory(
                    QStringLiteral("link: %1 — the other view centred on it").arg(ref));
                return;
            }
            const QString net = pcb::netOfEntity(*m_doc, id);
            if (!net.isEmpty()) {
                applyLinkNet(net, 0, 0);
                return;
            }
        }
        m_selection.clear();
        m_selection.toggle(id);
        onInteraction();
        return;
    }
    QJsonObject geom = full[QStringLiteral("geom")].toObject();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Edit text"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* editor = new QPlainTextEdit(geom[QStringLiteral("text")].toString(), &dlg);
    editor->setMinimumSize(360, 160);
    lay->addWidget(editor);
    auto* form = new QFormLayout;
    auto* height = new QDoubleSpinBox(&dlg);
    height->setRange(0.001, 1e7);
    height->setDecimals(3);
    height->setValue(geom[QStringLiteral("height")].toDouble(3.5));
    auto* hAlign = new QComboBox(&dlg);
    hAlign->addItems({QStringLiteral("Left"), QStringLiteral("Center"),
                      QStringLiteral("Right")});
    hAlign->setCurrentIndex(geom[QStringLiteral("halign")].toInt(0));
    auto* vAlign = new QComboBox(&dlg);
    vAlign->addItems({QStringLiteral("Baseline"), QStringLiteral("Top"),
                      QStringLiteral("Middle"), QStringLiteral("Bottom")});
    vAlign->setCurrentIndex(geom[QStringLiteral("valign")].toInt(0));
    form->addRow(QStringLiteral("Height"), height);
    form->addRow(QStringLiteral("H align"), hAlign);
    form->addRow(QStringLiteral("V align"), vAlign);
    lay->addLayout(form);
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    editor->setFocus();
    if (dlg.exec() != QDialog::Accepted)
        return;

    geom[QStringLiteral("text")] = editor->toPlainText();
    geom[QStringLiteral("height")] = height->value();
    geom[QStringLiteral("halign")] = hAlign->currentIndex();
    geom[QStringLiteral("valign")] = vAlign->currentIndex();
    full[QStringLiteral("geom")] = geom;

    m_doc->beginTransaction(QStringLiteral("TEXTEDIT"));
    if (Entity* e = m_doc->beginModify(id)) {
        e->fromJson(full);
        m_doc->endModify(id);
    }
    m_doc->commitTransaction();
    onInteraction();
}

} // namespace viki
