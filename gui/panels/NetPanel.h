#pragma once

#include <QJsonObject>
#include <QString>
#include <QWidget>

#include "doc/Document.h"

class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

namespace viki {

class CommandContext;

// M10 — THE NETS TREE.
//
// The practitioner's first remaining gap: « "Où passe NET13" = des dizaines de
// fois par jour ». The answer is a tree that is always right without asking:
//
//   Nets (32)
//     GND                  63 obj · 47 pad
//       pad  C101.1
//       track  PCB_Cu_Top  id 874
//     NetD10_1              4 obj · 2 pad
//       ...
//   Components (48)
//     D10                  4 pad · 4 net
//       NetD10_1
//
// It renders pcb::NetIndex — the SAME object PCBINDEX answers from — and it asks
// the index to sync before drawing, so the tree is the document, not a snapshot
// taken when the panel was built. The panel itself resolves NOTHING: a
// double-click emits what was activated and MainWindow turns it into the
// cross-probe (selection + centring on both sides of the link).
class NetPanel : public QWidget {
    Q_OBJECT
public:
    explicit NetPanel(QWidget* parent = nullptr);

    void attach(Document* doc, CommandContext* ctx);

    // Re-reads the index (cheap when nothing changed: the delta path) and
    // rebuilds the visible rows only when something actually moved.
    void refresh();

    // Highlights (without emitting) the row of `net` — the canvas is the other
    // direction of the cross-probe.
    void followSelection(const QString& net);

    QJsonObject stateJson() const;

    // The search entry, driven by a headless harness exactly as a human types in
    // it: same QLineEdit, same filter rule (the `anim` verb's precedent).
    void setFilter(const QString& text);
    // Opens the Nets half (its nets, with their objects) — a harness needs the
    // tree OPEN in the capture, and a human wants one click to get there.
    void expandNets(bool open);

signals:
    void netActivated(const QString& net);
    void componentActivated(const QString& designator);
    void objectActivated(qint64 id);

private:
    void rebuildTree();
    void applyFilter();
    void onItemActivated(QTreeWidgetItem* item, int column);

    Document* m_doc = nullptr;
    CommandContext* m_ctx = nullptr;
    QLineEdit* m_search = nullptr;
    QTreeWidget* m_tree = nullptr;
    QLabel* m_status = nullptr;

    QString m_selectedNet;
    QString m_lastFilter;
    uint64_t m_lastRevision = 0;
    bool m_built = false;
    bool m_following = false;
    int m_visibleRows = 0;
};

} // namespace viki
