#pragma once

#include <QWidget>

#include "doc/Document.h"

class QCheckBox;
class QTableWidget;

namespace viki {

class CanvasWidget;

// Layer manager: current layer, name, color, visible, locked, alpha
// (compositing opacity %), paint rank (lower paints first; ▲/▼ move the
// selected layer in the stack) and the CAM Gerber role (context menu
// "Set Gerber role" — reassigning recolors to the role palette). Layer
// table operations are direct (not journaled) by design for v1.
//
// PCB (E1): the rows are ordered as the STACK — rank descending, outermost
// layer first — so the list reads like the board cross-section, and rows
// multi-select (Ctrl/Shift) so "On"/"Lock" apply to a whole group at once.
// The five object-family checkboxes under the table drive PCBVIS
// (pcb/ObjectTypes.h): a render filter on the canvas, not a document edit.
class LayerPanel : public QWidget {
    Q_OBJECT
public:
    explicit LayerPanel(QWidget* parent = nullptr);

    void attach(Document* doc);
    void refresh();
    // The PCBVIS checkboxes must follow the view when the command line (or
    // an agent over IPC) changed them: re-read the canvas state, no table
    // rebuild, no selection loss.
    void refreshObjectTypes();
    // The panel is the GUI face of the canvas view filter; MainWindow wires
    // it once, right after both exist.
    void setCanvas(CanvasWidget* canvas);

signals:
    void layersChanged();

private:
    void addLayerClicked();
    void removeLayerClicked();
    void moveLayerClicked(int delta); // +1 = painted later (on top)
    void cellChanged(int row, int column);
    void cellClicked(int row, int column);
    void showContextMenu(const QPoint& pos);
    LayerId layerIdAtRow(int row) const;

    Document* m_doc = nullptr;
    CanvasWidget* m_canvas = nullptr;
    QTableWidget* m_table = nullptr;
    QCheckBox* m_typeChecks[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    bool m_refreshing = false;
};

} // namespace viki
