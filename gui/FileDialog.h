#pragma once

// OUVRIR-FICHIER (t_a27ebb22) — the Qt widget half of the file dialogs.
//
// Every file picker in the window (File > Open, the imports, Gerber kit, Save
// As, exports, Insert STEP, companion, timeline pose/avatar) is built and run
// here so ONE policy applies:
//
//   * non-native QFileDialog (AA_DontUseNativeDialogs is deliberate: the KDE/KIO
//     native dialog crashed the process, coredump 3246119);
//   * start folder from core resolveDialogStartDir() — active document, most
//     recent existing recent.json entry, remembered folder for this dialog
//     kind, $HOME; NEVER the process cwd;
//   * sidebar PLACES with readable labels: mounted /mnt volumes
//     ("LSB — /mnt/ssd120"), home, active document folder, last visited
//     folders; standard style icons for each place;
//   * a visible "Aller au chemin… (Ctrl+L)" button + Ctrl+L chord that focuses
//     the path entry pre-filled with the current folder;
//   * the accepted folder is remembered for this dialog kind (+ MRU list).
//
// The tests build the SAME real QFileDialog through setupFileDialog() without
// exec() (show() + grab()) and read directory() / the sidebar back.

#include <QString>
#include <QStringList>

#include "io/DialogDirs.h"

class QFileDialog;
class QWidget;

namespace viki {

struct FileDialogRequest {
    enum class Mode { OpenFile, OpenFiles, SaveFile, Directory };

    FileDialogKind kind = FileDialogKind::Open;
    Mode mode = Mode::OpenFile;
    QString title;
    QString filters;         // Qt name filters: "VikiCAD (*.vkd);;All files (*)"
    QString selectedFilter;  // in/out: the filter the dialog starts on / picked
    QString initialFileName; // e.g. "board.vkd" for Save As / Export
};

// The shared setup. Returns the start folder that was applied (the value read
// back from dialog.directory() once the dialog is shown).
QString setupFileDialog(QFileDialog& dialog, const FileDialogRequest& request,
                        const RecentFiles& recent, const DialogDirStore& store,
                        const QString& docPath, const QString& home = QString());

// The ONE executor every call site uses: builds the real QFileDialog, runs
// setupFileDialog(), exec()s, and remembers the accepted folder for this kind
// (and in the MRU list). Empty list on cancel.
QStringList runFileDialog(QWidget* parent, FileDialogRequest& request,
                          const RecentFiles& recent, DialogDirStore& store,
                          const QString& docPath, const QString& home = QString());

// The sidebar rows' readable labels of a dialog built by setupFileDialog (in
// sidebar order). Empty when the dialog has no places sidebar.
QStringList fileDialogSidebarLabels(QFileDialog& dialog);

// Focus the path entry (QFileDialog's fileNameEdit) with the current folder
// pre-filled and selected: what the visible button and Ctrl+L do.
void focusFileDialogPathEntry(QFileDialog& dialog);

} // namespace viki
