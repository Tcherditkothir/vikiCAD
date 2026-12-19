#pragma once

// OUVRIR-FICHIER (t_a27ebb22) — file-dialog start folder, remembered folders
// and sidebar PLACES.
//
// Every file dialog in the window used to pass `{}` as its folder, so Qt opened
// it on the process cwd ("la base" for Lex) and none of the mounted data disks
// under /mnt appeared in the sidebar.
//
// This header owns the PURE decision (no widget, no modal):
//
//   resolveDialogStartDir(): (a) folder of the active document when it has a
//     path; (b) folder of the most recent EXISTING entry of recent.json (a
//     vanished entry is skipped, a directory entry is its own folder);
//     (c) the last folder ACCEPTED for this dialog kind; (d) $HOME. Never the
//     process cwd.
//
//   buildDialogPlaces(): the sidebar rows, in a stable order — the mounted
//     volumes under /mnt (readable `<FS label> — <path>` label), the home
//     folder, the active document's folder and the last visited folders.
//
//   DialogDirStore: `~/.config/VikiCAD/dialogdirs.json` (same config family as
//     keymap.json / recent.json; $VIKICAD_DIALOG_DIRS overrides the path for
//     harnesses). One remembered folder per dialog kind plus a bounded MRU list
//     of visited folders.
//
// The Qt widget half (gui/FileDialog.{h,cpp}) builds the real QFileDialog, puts
// these places in its sidebar with readable labels and remembers the accepted
// folder. The IPC face is `query ui.openDialog` / `query openDialog`.

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "io/RecentFiles.h"

namespace viki {

// The dialog TYPES the card names (one remembered folder each). The key is the
// stable lower_snake string written to dialogdirs.json.
enum class FileDialogKind {
    Open,          // File > Open
    ImportDxf,     // File > Import DXF/DWG
    ImportEagle,   // File > Import EAGLE
    GerberKit,     // File > Open Gerber kit (directory)
    SaveAs,        // File > Save As
    Export,        // File > Export / Gerber kit dir / layer file
    InsertStep,    // Insert STEP/STL as component(s)
    Companion,     // View > Open the other side of the link
    TimelinePose,  // Timeline: load a pose3d
    TimelineAvatar,// Timeline: load an avatar
    TimelineExport // Timeline: export the pose3d
};

QString fileDialogKindKey(FileDialogKind kind);
bool fileDialogKindFromKey(const QString& key, FileDialogKind& out);

// One sidebar row. `role` = "volume" | "home" | "document" | "recent".
struct DialogPlace {
    QString label; // "LSB — /mnt/ssd120"
    QString path;  // absolute folder
    QString role;
};

// Mounted data volumes: every ready volume whose mount point is /mnt or under
// /mnt (QStorageInfo::mountedVolumes()). Label = the filesystem label when it
// has one, else the mount point's leaf name; display label =
// "<label> — <path>". Sorted by mount path for a deterministic sidebar.
QVector<DialogPlace> mountedDataVolumes();

// Build the sidebar rows in this order: `volumes`, home, active document folder
// (when known), last visited folders (MRU). Missing/non-directory paths are
// dropped and a path appears at most once (first role wins).
QVector<DialogPlace> buildDialogPlaces(const QVector<DialogPlace>& volumes,
                                       const QString& home,
                                       const QString& docDir,
                                       const QStringList& recentDirs);

// Remembered folders + MRU visited folders.
class DialogDirStore {
public:
    static constexpr int kMaxRecentDirs = 8;

    DialogDirStore() = default;
    explicit DialogDirStore(const QString& path);

    // $VIKICAD_DIALOG_DIRS, else <GenericConfigLocation>/VikiCAD/dialogdirs.json
    // (GenericConfigLocation: GUI and CLI share the same file, like
    // recent.json / keymap.json).
    static QString defaultPath();

    bool load(QString* error = nullptr);
    bool save(QString* error = nullptr) const;

    // Remembered folder for one dialog kind, "" when none.
    QString lastDir(FileDialogKind kind) const;
    QString lastDir(const QString& kindKey) const;

    // An accepted folder: ported into the per-kind map and the MRU list.
    void remember(FileDialogKind kind, const QString& dir);
    // Same, keyed by a raw string (parsing dialogdirs.json).
    void remember(const QString& kindKey, const QString& dir);

    // Most-recent-first visited folders, bounded to kMaxRecentDirs.
    QStringList recentDirs() const { return m_recent; }

    const QHash<QString, QString>& lastDirs() const { return m_lastByKind; }
    QJsonObject toJson() const;

private:
    QString m_path;
    QHash<QString, QString> m_lastByKind;
    QStringList m_recent;
};

// The resolver, in the mandated order:
//   (a) docPath's folder when docPath is non-empty (a directory path is its
//       own folder);
//   (b) folder of the most recent EXISTING RecentFiles entry;
//   (c) the folder remembered for THIS dialog kind, when it still exists;
//   (d) home (`home` argument when given, else QDir::homePath()).
// Never the process cwd.
QString resolveDialogStartDir(FileDialogKind kind,
                              const QString& docPath,
                              const RecentFiles& recent,
                              const DialogDirStore& store,
                              const QString& home = QString());

// The state `query ui.openDialog` / `query openDialog` publishes:
// { kind, startDir, lastDir, docDir, recentDir, recentDirs:[...],
//   places:[{label,path,role}], lastDirs:{kind:dir} }
QJsonObject dialogStateJson(FileDialogKind kind,
                            const QString& docPath,
                            const RecentFiles& recent,
                            const DialogDirStore& store,
                            const QString& home = QString());

} // namespace viki
