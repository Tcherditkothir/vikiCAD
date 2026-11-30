#pragma once

#include <QJsonObject>
#include <QWidget>

class QLabel;
class QTableWidget;

namespace viki {

class CommandContext;
class Document;

// M10 — THE DRC LIST YOU CAN CLICK.
//
// « L'erreur DRC qui saute à l'œil depuis la liste fait qu'on corrige au lieu de
// remettre à plus tard. » The text report of PCBDRC is a report; this is the
// list: one row per violation, the objects it is about, and a double-click that
// selects and centres the offending copper on the board (and highlights its net
// on the other side of the link when a sheet is open).
//
// The panel resolves nothing and measures nothing: it renders the report the
// command published on the CommandContext (which now carries the EntityIds), so
// what is listed here is exactly what the command line said.
class DrcPanel : public QWidget {
    Q_OBJECT
public:
    explicit DrcPanel(QWidget* parent = nullptr);

    void attach(Document* doc, CommandContext* ctx);
    void refresh();
    QJsonObject stateJson() const;

signals:
    // idB is 0 for a width violation (one object) and the second object of a
    // clearance pair otherwise.
    void violationActivated(qint64 idA, qint64 idB);

private:
    void onRowActivated(int row, int column);

    Document* m_doc = nullptr;
    CommandContext* m_ctx = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_summary = nullptr;
    int m_rows = 0;
};

} // namespace viki
