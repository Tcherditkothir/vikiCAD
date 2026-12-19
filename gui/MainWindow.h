#pragma once

#include <memory>
#include <set>
#include <vector>

#include <QMainWindow>
#include <QJsonArray>

#include "PreferencesDialog.h" // MousePrefs
#include "FileDialog.h"
#include "io/DialogDirs.h"
#include "io/RecentFiles.h"
#include "cmd/CommandProcessor.h"
#include "cmd/Pcb3dView.h"
#include "doc/Document.h"
#include "doc/SelectionSet.h"
#include "geom/Vec2d.h"

class QLabel;
class QLineEdit;
class QMenu;
class QMimeData;
class QPushButton;
class QShortcut;
class QSplitter;
class QStackedWidget;
class QTabBar;
class QTabWidget;
class QTimer;
class QToolBar;
class QToolButton;

namespace viki {

class CanvasWidget;
class CommandBar;
class OcctViewWidget;
class BoardSetupPanel;
class RuleInspectorPanel;
class NetPanel;
class DrcPanel;
class LibraryPanel;
class PasserellePanel;
class LayerPanel;
class PropertiesPanel;
class AssemblyPanel;
class TimelinePanel;
class RpcServer;

class MainWindow : public QMainWindow, public Pcb3dView {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;

    // LIB-8 — PCB3D's display half (cmd/Pcb3dView.h): the composed board is a
    // VIEW, so it never touches the document; this window switches to the 3D
    // pane, hands the throwaway assembly to the OCCT widget and frames it.
    bool showPcb3d(std::unique_ptr<Document> assembly, const QString& caption) override;
    void clearPcb3d() override;
    bool hasPcb3d() const override;

    // t_bd5a0302 — `mode` = NewTab for every "open another document" channel
    // (File > Open, the IPC open/tab open verbs, the imports) and ReplaceActive
    // for the drop gesture, whose delivered contract is "this file replaces what
    // is open".
    enum class OpenMode { NewTab, ReplaceActive };
    // Opens any supported path list: the ONE entry point every channel uses
    // (File>Open, a desktop launch, the drop gesture, the IPC verbs).
    //
    // The dispatch is by CONTENT, never by CARDINALITY (coredump 3246119): a
    // selection whose every member is a directory or SNIFFS as Gerber/Excellon
    // is ONE kit, one layer per file; any other selection opens ONE TAB PER
    // DOCUMENT, in the order it was picked, and a member that cannot be opened
    // is REFUSED BY NAME in the command bar instead of cancelling the lot.
    //
    // No open failure ever raises a modal: the reason lands in the command bar
    // and the status bar (`m_lastOpenError`). A dialog is a shell that picks
    // paths; a synchronous modal on top of the (possibly native) file dialog's
    // event loop crashed the process — the modal is reserved for DESTRUCTIVE
    // gestures (close/save), which never run under a file picker.
    //
    // Returns false only when NOTHING was opened.
    bool openPaths(const QStringList& paths, OpenMode mode = OpenMode::NewTab);
    // NEW TYPED DOCUMENTS (card t_839cde4f): `kind` is a canonical mode key
    // ("schematic" | "pcb"). File > New Schematic/PCB, `connect new KIND` and
    // the CLI `new --kind` all build through newDocument() and open a NEW TAB;
    // the open document is never discarded. Returns the tab index, or -1 with
    // the reason in `m_lastOpenError` when the kind is refused.
    int newDocumentTab(const QString& kind);

protected:
    // t_59a9787d — Lex: « le drag-drop en sch… ça marche juste pas ». Qt was
    // never ASKED to take a drop (no setAcceptDrops anywhere), so nothing
    // happened for ANY format. The window now accepts local-file URLs and hands
    // them to the same dispatch File>Open uses. The gate is the extension table
    // of loadFile(): a payload with nothing openable is IGNORED (the drag cursor
    // says "no") instead of silently doing nothing after the release.
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onCommandEntered(const QString& line);
    void onInteraction();
    void newFile();
    void openFile();
    void saveFile();
    void saveFileAs();
    void importDxfFile();
    void importEagleFile(); // EAGLE 6+ XML .brd/.sch, viewing-grade
    void openGerberKit(); // pick a fab-output directory -> one layer per file
    void exportGerberKitDir();   // pick a directory -> <docname>.GTL/... + .TXT
    void exportGerberLayerFile(); // pick one fab layer -> one Gerber/Excellon file
    void insertStepComponent(); // additive STEP/STL import into the current doc (menu)
    void toggleUnits();

private:
    // E4 — grab a panel (not the canvas) for a proof, with the room a reader needs.
    bool capturePanel(QWidget* panel, QWidget* dockWidget, const QString& path,
                      const QSize& want);
    // Load any supported drawing by extension (.vkd/.dxf/.dwg/.step); a
    // DIRECTORY is opened as a Gerber kit. On failure, names the reason in the
    // command bar + the status bar (`m_lastOpenError`) — never a modal, see
    // openPaths().
    bool loadFile(const QString& path, OpenMode mode = OpenMode::NewTab);
    // Gerber kit import (directory or single fab file) into a fresh document.
    bool loadGerberKit(const QString& path, OpenMode mode = OpenMode::NewTab);
    // The same for an explicit multi-file selection (openFileAny(list)): one
    // layer per selected Gerber/Excellon file, single undo step.
    bool loadGerberKitFiles(const QStringList& paths, OpenMode mode = OpenMode::NewTab);
    // t_bd5a0302 — is this SELECTION one fabrication kit? True when every
    // member is a directory or SNIFFS as Gerber/Excellon; the suffix table is
    // not the gate (a .txt drill report and a 3-file .GTL/.GBL/.GTS set both
    // pass, a notes.txt that is not a drill file does not).
    bool isFabSelection(const QStringList& paths) const;
    // t_bd5a0302 — one tab per DOCUMENT, in selection order. A refused member
    // is named in the command bar and the others still open; returns false
    // only when none did.
    bool openDocumentsAsTabs(const QStringList& paths, OpenMode mode);
    // Importer warnings from the last loadFile() call (e.g. "valid but
    // empty" fab files) — surfaced in the IPC "open" reply, mirroring the
    // CLI "import" JSON. Cleared on every loadFile().
    QStringList m_openWarnings;
    // What the last DXF/DWG import published, so the IPC "open" reply carries
    // the SAME numbers as the CLI `open`/`import` JSON (dispatch, generation,
    // reader, entity count, wall time, summary line): the GUI's headless face
    // must not be poorer than its command bar. Cleared on every loadFile().
    QJsonObject m_lastDxfOpen;
    // Why the last open failed, verbatim (a multi-file selection refused by
    // name, a parse error...). The IPC "open" reply carries it instead of the
    // generic "could not open" line, so a headless caller reads the SAME
    // reason the command bar shows. Cleared on every loadFile().
    QString m_lastOpenError;
    // t_bd5a0302 — what the last open DID, in words a person reads: "un seul
    // kit (une couche par fichier)" or "2 onglets". The drop gesture's
    // command-bar line quotes it, so the three channels cannot describe the
    // same open differently.
    QString m_lastOpenMessage;
    // t_59a9787d — the last "drop: N fichier(s) → …" line, verbatim. The command
    // bar shows it and the IPC "drop" reply carries the SAME text, so a headless
    // harness reads what a user would read instead of inferring it.
    QString m_lastDropMessage;
    // t_59a9787d — ONE funnel for a dropped path list, shared by dropEvent() and
    // the IPC "drop" verb (so an agent proves with a verb what a mouse does).
    // A SINGLE file that is the OTHER side of the open document opens the
    // companion pane; anything else REPLACES the document through openPaths(),
    // behind the unsaved-changes guard File>Open uses (interactive=false never
    // prompts: it REFUSES and says why). Always leaves a "drop: …" line.
    bool dropPaths(const QStringList& paths, bool interactive);
    // LIB-14 — the OTHER drop kind: a library row dragged from the LibraryPanel
    // onto the CANVAS. `pos` is a GLOBAL pixel (a drop event's screenPos), which
    // we map into the canvas through its camera, then submit the SAME
    // SYMBOL/FOOTPRINT command the Place button submits — one transaction, one
    // undo, no second mutation path. Returns true only when a row was placed.
    // `out` (when given) says what happened in words the command bar and the
    // IPC proof both quote.
    bool dropLibraryAt(const QMimeData* mime, const QPointF& globalPos, QString* out = nullptr);
    // Decode `kind\nname` from a library MIME payload. Empty kind/name = not a
    // library payload this window honours (the drag cursor then says "no").
    static bool decodeLibraryMime(const QMimeData* mime, QString& kind, QString& name);
    // LIB-14 — THE ONE PLACE a library row becomes a command. The Place button,
    // the canvas drop and the IPC verb all call it with the world point the row
    // is to land on, so there is exactly one command string, one submit and one
    // undo regardless of how the gesture reached the window. `atLastPoint`
    // means "where the last canvas click was" (the button's existing contract).
    bool placeLibraryRow(const QString& kind, const QString& name,
                         const Vec2d* at, QString* out = nullptr);
    // additive, shared by the menu action (multi-select loop) and IPC
    // "insertstep"; refreshView=false skips the 3D/assembly-panel refresh so
    // a multi-file batch can do it once at the end instead of per file.
    // Additive import of one 3D part (.step/.stp/.stl) into the current
    // document, tagged as a named assembly component.
    bool insertComponentFile(const QString& path, QString& error,
                             bool refreshView = true);
    void refreshAfterAssemblyChange(); // shared post-insert 3D/assembly-panel sync
    // Export dispatch by file suffix (.step/.stp, .dxf, .stl, .obj, the fab
    // extensions .gtl/.gbs/.../.gko/.gbr/.txt) or a DIRECTORY (Gerber kit) —
    // shared by the File>Export dialogs and the IPC "export" verb. `layer`
    // names the source layer for a single fab file (else it is resolved from
    // the extension); writer warnings land in *warnings when given AND in the
    // command-bar history.
    bool exportToPath(const QString& path, QString& message,
                      const QString& layer = QString(),
                      QStringList* warnings = nullptr);
    void exportAs(const QString& kind); // "step" | "dxf" | "stl" | "obj"
    QString docBaseName() const; // file base name of the document, or "board"
    void beginSketchOnFace(); // set the work plane to the picked 3D face
    // "New sketch" on a world-aligned plane (the start of a blank 3D
    // project): runs WORKPLANE <XY|XZ|YZ> [OFFSET d] through the shared
    // processor, switches to the 2D canvas and opens an auto-named sketch
    // ("PlaneSketch-N"). Same isolation / ✓ Finish flow as face sketches.
    void beginSketchOnPlane(const QString& plane, double offset = 0.0,
                            bool hasOffset = false);
    void newSketchOffsetDialog(); // small plane+distance dialog -> the above
    // Shared tail of both sketch entries: SKETCH NEW <name> through the
    // processor + the "never enter a half-broken sketch mode" bail-out.
    bool openAutoSketch(const QString& name);
    void editEntity(EntityId id); // double-click editor (text)
    // Adopts `doc` as the ACTIVE tab's document (the tab replaces its content:
    // the drop gesture's "this file replaces what is open", behind the guard).
    // A window with no tab (startup, or the last tab just closed) opens one.
    void adoptDocument(std::unique_ptr<Document> doc);

    // ----------------------------------------- t_f8cdf536 — document tabs
    // ONE open document and the session state that belongs to it. The ACTIVE
    // tab's state is checked out into m_doc / m_selection / m_ctx / m_processor /
    // m_savedStateId / m_docSourcePath — the names the rest of this file has
    // always read, so the 162 references did not move; every other tab keeps its
    // own snapshot parked here, plus the framing it left. Switching tabs = park
    // the active one, restore the target, re-run the wiring adoptDocument() did.
    struct DocumentTab {
        std::unique_ptr<Document> doc;
        SelectionSet sel;
        std::unique_ptr<CommandContext> ctx;
        std::unique_ptr<CommandProcessor> proc;
        quint64 savedStateId = 0;
        QString sourcePath;
        Vec2d cameraCenter;
        double cameraScale = 0.0;
        bool cameraMirrored = false;
        bool cameraValid = false; // framed at least once (a fresh tab has no camera)
    };
    std::vector<std::unique_ptr<DocumentTab>> m_tabs; // index == tab index
    int m_activeTab = -1;
    // Documents whose change listener is already installed. A listener cannot
    // be removed from Document, so it is installed ONCE per Document object —
    // an entry is erased when the window destroys that document (adoption of a
    // replacement, or a tab close), never later.
    std::set<const Document*> m_watchedDocs;
    // A QTabBar, not a QTabWidget: the documents SHARE one canvas / one OCCT
    // stack (that is what keeps the panels and the 162 references single), so
    // there is no per-document page widget to hand a QTabWidget. The bar above
    // the stack is the same surface with the same signals (currentChanged,
    // tabCloseRequested); see docs/DEVLOG.md.
    QTabBar* m_docTabBar = nullptr;
    // Open a NEW tab (File > Open, the IPC `open`/`tab open`, imports). The
    // active tab keeps its document; nothing is discarded, so no guard.
    int openDocumentTab(std::unique_ptr<Document> doc, const QString& sourcePath);
    // Park the checked-out session into its slot / restore a slot's session.
    void parkActiveTab();
    void pullTabState(int index);
    // Switch tabs: cancel a running command on the outgoing document, park it,
    // restore the target, wire it, restore its framing (or frame a fresh one).
    void activateTab(int index);
    // Close ONE tab behind the same guard File > Open uses. interactive=false
    // never prompts: a modified tab is REFUSED and the reason is named.
    bool closeTab(int index, bool interactive);
    // Titles, the active index, and the bar's visibility (one document = no
    // navigation to do; the bar appears with the second document, which also
    // keeps every existing single-document capture at its validated geometry).
    void updateTabBar();
    // The change listener is installed ONCE per document: adoption may happen
    // twice (leave a tab, come back) and a second listener would do the work
    // twice and keep firing for a parked document.
    void watchDocument(Document* doc);
    // Per-tab accessors: the ACTIVE tab's state lives in the member fields, the
    // others in their slot — ONE place that knows the difference.
    Document* tabDocument(int index) const;
    QString tabSourcePath(int index) const;
    quint64 tabSavedStateId(int index) const;
    bool tabModified(int index) const;
    QString tabCaption(int index) const;
    QJsonArray tabsJson() const; // `query ui` -> tabs:[{index,active,path,title,modified,mode}]
    // PASSERELLE — the LIVE context block the « Passerelle » dock prefixes to a
    // message (built at send time from this window, never a stale copy): title,
    // tabs, active document (mode/count/digest), selection, view, the last lines
    // of the command-bar journal, the IPC socket name and the vikicad-cli path.
    QString passerelleContextText();
    // PASSERELLE (t_7076f11d) — the ONE slot that brings the agent dock to the
    // front (show + raise). The status-bar button, View ▸ Passerelle
    // (Ctrl+Shift+P), `connect passerelle show` and the PASSERELLE command all
    // end here.
    void showPasserelleDock();
    // PASSERELLE (t_7076f11d) — is the dock the one the window SHOWS? A
    // tabified QDockWidget keeps isVisible() true behind another tab (measured
    // on Qt 6.10: dock->isVisible() == true on a fresh window while Properties
    // is the front tab). What the user sees is the dock strip's current tab, so
    // the answer comes from the QTabBar that carries the « Passerelle » label.
    bool passerelleDockShown() const;
    // A keymap "window" row (doc.tab.next/prev/close): the table owns the chord,
    // this runs the effect. Installed by installWindowShortcuts().
    void installWindowShortcuts();
    void runWindowAction(const QString& action);
    // The shared wiring body: canvas, OCCT view, the seven panels, the mask,
    // the change listener, the chrome (title, chip, prompt). Never calls
    // markLoaded() — a tab that comes back is not a fresh read.
    void installActiveSession();
    // The fresh-document tail: framing (zoomExtents), link/sketch resets, the
    // 3D jump for a solids-only drawing.
    void frameActiveDocument();
    // Closing the WINDOW asks EVERY tab, not just the visible one.
    bool confirmCloseAllTabs();
    QString m_lastTabError; // why the last IPC `tab close` refused, verbatim
    void refreshPromptAndMessages();
    void updateSketchStatus(); // status-bar label for the open sketch
    void updateWindowTitle();
    void updateUnitsButton();
    bool saveTo(const QString& path);
    // Unsaved-changes tracking: modified = the document's undo stateId no
    // longer matches the one recorded at open/save. Imports record a
    // sentinel no state ever matches — they exist nowhere as a .vkd yet.
    bool isDocumentModified() const;
    void markNeverSaved();
    // Save / Discard / Cancel before an action that would drop the current
    // document (window close, New, Open, imports). false = abort the action.
    // INTERACTIVE paths only — the IPC "open" verb never prompts.
    bool maybeSaveBeforeDiscard();
    void closeEvent(QCloseEvent* event) override;

    // ---------------------------------------------------------------- E5 link
    // The schematic and the board side by side: the companion pane is a second,
    // READ-ONLY canvas on the other document. The correspondence itself lives in
    // core/pcb/CrossSelect — this half only shows it.
    class LinkBridge; // LinkHook: what the commands ask the view to display
    bool openCompanion(const QString& path, QString& error);
    // The tail of openCompanion(): adopt an ALREADY-READ document as the other
    // side. Split out so a drop can learn one file's side without reading it
    // twice (a 100 MB board must not be parsed just to be thrown away).
    bool adoptCompanion(std::unique_ptr<Document> doc, const QString& path,
                        QString& error);
    void closeCompanion();
    // The ONE funnel: an ordered designator selection, mirrored into both views.
    void applyCrossSelection(const QStringList& refs);
    // A click in either canvas, turned into the gesture core/pcb/CrossSelect
    // defines (a net, or a component), then applied to both sides.
    void linkFromClick(bool fromCompanion);
    // Centre both views on one designator; false when neither draws it.
    bool linkFocusOn(const QString& ref);
    // Net highlight on both sides (counts computed in core, shown here).
    void applyLinkNet(const QString& net, int primaryObjects, int companionObjects);
    // M10 — the cross-probe both ways: a row in the Nets tree selects and
    // centres on the board (and on the sheet when the link is open); a click on
    // the board selects the net's row in the tree.
    void focusNet(const QString& net);
    void focusComponent(const QString& designator);
    void focusObjects(const std::vector<EntityId>& ids);
    void followCanvasSelection(); // canvas -> tree
    // The captions + the link row of `query ui`.
    void refreshLinkBadges();
    QJsonObject linkJson() const;

    std::unique_ptr<Document> m_doc;
    SelectionSet m_selection;
    std::unique_ptr<CommandContext> m_ctx;
    std::unique_ptr<CommandProcessor> m_processor;
    quint64 m_savedStateId = 0; // Document::stateId() at last open/save
    static constexpr quint64 kNeverSaved = ~quint64(0);

    CanvasWidget* m_canvas = nullptr;
    CommandBar* m_commandBar = nullptr;
    LayerPanel* m_layerPanel = nullptr;
    BoardSetupPanel* m_boardSetupPanel = nullptr;   // E4: the design model, editable
    RuleInspectorPanel* m_ruleInspectorPanel = nullptr; // E4: the effective rules
    NetPanel* m_netPanel = nullptr;  // M10: the nets/components tree (live index)
    DrcPanel* m_drcPanel = nullptr;  // M10: the clickable DRC list
    LibraryPanel* m_libraryPanel = nullptr; // LIB-13: the native library browser
    PasserellePanel* m_passerellePanel = nullptr; // PASSERELLE: agent session dock
    QToolButton* m_passerelleButton = nullptr;    // t_7076f11d: status-bar one-click access
    PropertiesPanel* m_propsPanel = nullptr;
    AssemblyPanel* m_assemblyPanel = nullptr;
    TimelinePanel* m_timelinePanel = nullptr;
    QLabel* m_coordLabel = nullptr;
    QLabel* m_sketchLabel = nullptr; // "Sketch 'x' — SKETCH Close to finish"
    // E2 — the object under the cursor, named in the status bar (type, layer,
    // net, component) like a CAM tool: you know what a click will grab before
    // you make it.
    QLabel* m_hoverLabel = nullptr;
    // E2 — the M4 filter entry (Altium's F12). Enter applies the filter (mask
    // the rest, select the matches), Ctrl+Enter only selects, Esc lifts it.
    QLineEdit* m_filterEdit = nullptr;
    QPushButton* m_filterClearBtn = nullptr;
    QLabel* m_maskLabel = nullptr; // "masque: N objet(s) atténué(s)"
    void applyFilterFromUi(bool selectOnly);
    void clearFilterFromUi();
    void refreshHoverLabel(EntityId id);
    void refreshMaskLabel();
    QPushButton* m_finishSketchBtn = nullptr; // corner of the tool tab strip
    bool m_sketchFrom3d = false; // face sketch: Finish returns to 3D
    QToolButton* m_unitsBtn = nullptr;
    QToolButton* m_3dButton = nullptr;
    // t_dbb9537f — the mode chip. Lex: "je ne vois pas comment savoir dans quel
    // mode je suis (2D, schéma, PCB, 3D), ni comment naviguer d'un à l'autre".
    // The chip NAMES the mode (core/pcb/CrossSelect::modeLabel, the same pure
    // function the window title and `query ui` read) and its menu is the
    // navigation hub: 2D / 3D / the companion side / closing it.
    QToolButton* m_modeChip = nullptr;
    QMenu* m_modeMenu = nullptr;
    bool is3dView() const;    // the PANE on screen, not the button's state
    void refreshModeChip();   // text + 3D availability, from the document and the pane
    void rebuildModeMenu();   // on aboutToShow: the two panes, the link, the two files
    QString currentModeLabel() const;
    // Can the 3D pane show anything? A board always has something to extrude
    // (substrate + copper, PCB3D); a drawing needs an actual solid entity; a
    // sheet has neither. Named as the card asks: "the board has solids".
    bool has3dContent() const;
    // View ▸ "Open the other side of the link…" — ONE routine behind both the
    // menu entry and the mode chip's menu (the card's discoverability point).
    void openCompanionDialog();
    void closeCompanionFromUi();
    QTabWidget* m_toolTabs = nullptr; // Draw/…/Solids/Views tool tab strip
    int m_viewsTabIndex = -1;         // Views tab: enabled in 3D mode only
    RpcServer* m_rpc = nullptr;
    OcctViewWidget* m_occtView = nullptr;
    QStackedWidget* m_viewStack = nullptr;
    QString m_lastCommand;

    // E5 — the companion view and the link it shows. Session state: nothing
    // about the link travels in a document (M3's decision).
    std::unique_ptr<Document> m_companionDoc;
    SelectionSet m_companionSelection;
    CanvasWidget* m_companionCanvas = nullptr;
    QSplitter* m_split = nullptr;
    std::unique_ptr<LinkBridge> m_linkBridge;
    // The file each pane came from. An IMPORTED document has no filePath() (the
    // .PcbDoc / .SchDoc is never written back), so the caption would say
    // "untitled" about a named board; the path is remembered here instead.
    QString m_docSourcePath;
    QString m_companionPath;
    QString m_linkNet;      // the net both views are showing, if any
    bool m_linkSyncing = false; // recursion guard around the selection funnel

    void toggle3D(bool on);
    void setView3D(bool on);  // programmatic switch (keeps the button in sync)
    // Bring the 3D view up to date CHEAPLY: full scene rebuild only when the
    // document changed since the last sync (m_docDirty3d, set by the change
    // listener); a mere selection change just re-applies the highlight.
    // Rebuilding on every click recomputes every shape's selection structures
    // and froze the GUI on real STEP parts.
    void sync3DView();
    bool m_docDirty3d = false;
    int documentSolidCount() const;
    // SOLID-UX1 — a successful EXTRUDE is the 2D→3D transition. The sketch
    // profile is KEPT as a reusable reference, so documentIsSolidsOnly() is
    // false and no existing path switches the pane. Reveal it explicitly.
    void revealSolid3d();
    // Issue #6: the 3D sync triggered by an IPC exec runs on a zero-delay
    // single-shot timer so the RPC reply never waits on the (potentially
    // expensive) refreshFrom rebuild; m_ipc3dSyncPending coalesces a burst
    // of execs into ONE rebuild on the next event-loop pass. Issue #7:
    // insertstep shares the timer; m_ipc3dSyncRefreshAsm marks the sync as
    // a full refreshAfterAssemblyChange (may switch to the 3D view) instead
    // of a plain sync3DView.
    QTimer* m_ipc3dSyncTimer = nullptr;
    bool m_ipc3dSyncPending = false;
    bool m_ipc3dSyncRefreshAsm = false;
    // Run the pending deferred sync NOW (no-op when none). Called by the RPC
    // verbs that OBSERVE the scene (query/pick3d/viewdir/screenshot): a burst
    // of requests sharing one readyRead must never read a stale 3D scene.
    void flushIpc3dSync();
    bool documentIsSolidsOnly() const;
    QJsonObject handleRpc(const QString& method, const QJsonObject& params);
    void loadShortcuts();
    // Preferences: mouse mapping (prefs.json) + editable shortcut table
    // (shortcuts.json). openPreferences() re-applies both live.
    void openPreferences();
    void loadMousePrefs();
    MousePrefs m_mousePrefs;

    // t_1e902acf — File > Open recent. Every channel that REALLY opens a
    // document (File>Open, drag-drop, IPC/CLI open, a tab reopened) funnels
    // into recordRecentOpen(path): it increments count, stamps lastUsed and
    // persists recent.json. A path merely SELECTED in a picker that is then
    // cancelled never reaches it. The submenu is rebuilt on aboutToShow so a
    // headless open is reflected the moment the menu is raised.
    void recordRecentOpen(const QString& path);
    void recordActiveTabUse(); // "réouverture par un onglet": a user-made activation
    void rebuildRecentMenu();
    void clearRecentFiles();
    void openRecentEntry(const QString& path);
    RecentFiles m_recentFiles;
    QMenu* m_recentMenu = nullptr;
    // OUVRIR-FICHIER (t_a27ebb22) — remembered folder per file-dialog kind
    // (~/.config/VikiCAD/dialogdirs.json, $VIKICAD_DIALOG_DIRS override) and
    // the ONE file-picker funnel every dialog in this window calls.
    DialogDirStore m_dialogDirs;
    QStringList runFilePicker(FileDialogRequest& request);
    // `query ui.openDialog` / `query openDialog` — {startDir, lastDir, places,
    // recentDirs, ...} for File > Open (or `kind`).
    QJsonObject openDialogJson(FileDialogKind kind = FileDialogKind::Open) const;
    std::vector<QShortcut*> m_userShortcuts; // rebuilt when edited
};

} // namespace viki
