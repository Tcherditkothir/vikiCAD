#pragma once

#include <QJsonObject>
#include <QString>
#include <QTreeWidget>
#include <QWidget>

#include "doc/Document.h"
#include "io/LibraryIndex.h"

class QLabel;
class QLineEdit;
class QMimeData;
class QPushButton;
class QTreeWidgetItem;

namespace viki {

// LIB-14 — the library tree is a DRAG SOURCE. QTreeWidget already runs the
// press/move/release gesture; this subclass only decides WHAT a grabbed row
// carries under the one MIME type the canvas reads. A root or 3D-model row
// carries no payload, so it is not accepted as a drop anywhere.
class LibraryTreeWidget : public QTreeWidget {
    Q_OBJECT
public:
    using QTreeWidget::QTreeWidget;
    static constexpr int kRoleKind = Qt::UserRole;
    static constexpr int kRoleName = Qt::UserRole + 1;

    // LIB-14 — what the last drag actually carried ("symbol\nR"), recorded by
    // mimeData() so `query ui.library` can name the payload headlessly.
    mutable QString lastPayload;

    // The exact payload a QDrag of `items` would carry. Public so the GUI test
    // can post a drag with the PRODUCER's bytes instead of inventing a MIME
    // payload that might drift from what a real hand releases.
    QMimeData* dragMimeData(const QList<QTreeWidgetItem*>& items) const;

protected:
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override;
};

// LIB-13 — THE LIBRARY BROWSER.
//
// A dockable tree of the native library: symbols, footprints and the 3D models
// their footprints reference. Selecting a row shows the TRIO — the symbol, the
// footprint and the model that belong together — with the metadata each leg
// carries (pins, pads, height, footprint check), and a "Place" button that
// submits the same command a user would type at the command line.
//
// THE PANEL MUTATES NOTHING ITSELF. It emits `placeRequested(kind, name)` and
// MainWindow submits `SYMBOL <name> <x>,<y>` or `FOOTPRINT <name> <x>,<y>` to
// the ONE CommandProcessor. No second mutation path, no second transaction:
// one command, one undo, the same messages the CLI sees.
//
// The panel follows the active document: `attach()` rebinds it to the current
// tab's document and says plainly which command "Place" will run and in which
// document (sheet or board). A symbol is placeable on a sheet, a footprint on
// a board; the other case is refused with a named reason, not silently.
class LibraryPanel : public QWidget {
    Q_OBJECT
public:
    explicit LibraryPanel(QWidget* parent = nullptr);
    ~LibraryPanel() override;

    void attach(Document* doc);

    // Rescan the two libraries and rebuild the tree. Called on attach and on an
    // explicit refresh (the library is a file-backed store, not a document's
    // live index, so there is no revision to poll).
    void refresh();

    // The search entry and the selected row, driven by the headless harness
    // exactly as a human would: same QLineEdit, same slot as a click.
    void setFilter(const QString& text);
    bool select(const QString& kindName, const QString& name);
    void expandAll(bool open);

    // The IPC verb calls these, which are the SAME handlers the Place and
    // FOOTCHECK buttons are connected to (one implementation of the gesture).
    void placeSelected() { onPlace(); }
    void footcheckSelected() { onFootcheck(); }

    // LIB-14 — the DRAG half. The tree's mimeData() override records the
    // payload it put on the QDrag; the headless proof reads it back here.
    QString lastDragPayload() const { return m_tree ? m_tree->lastPayload : QString(); }
    void clearLastDragPayload() { if (m_tree) m_tree->lastPayload.clear(); }

    QJsonObject stateJson() const;

signals:
    void placeRequested(const QString& kind, const QString& name);
    void feedback(const QString& message);

private slots:
    void onFilterChanged(const QString& text);
    void onItemSelectionChanged();
    void onPlace();
    void onFootcheck();

private:
    void rebuildTree();
    void updateSelection(const QString& kindName, const QString& name);
    void updateTrioPanel();
    const io::LibraryRow* selectedRow() const;
    bool placeableHere(const io::LibraryRow& row, QString* reason) const;

    Document* m_doc = nullptr;
    QLineEdit* m_search = nullptr;
    LibraryTreeWidget* m_tree = nullptr;
    QLabel* m_trio = nullptr;
    QLabel* m_target = nullptr;
    QPushButton* m_place = nullptr;
    QPushButton* m_check = nullptr;
    io::LibraryIndexModel m_model;
    QString m_selectedKind;
    QString m_selectedName;
    bool m_rebuilding = false;
};

} // namespace viki
