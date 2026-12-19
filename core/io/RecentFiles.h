#pragma once

// t_1e902acf — "recently used" / "frequently used" files.
//
// A tiny, human-readable store in the SAME config directory as keymap.json /
// prefs.json / shortcuts.json: ~/.config/VikiCAD/recent.json. One entry per
// DOCUMENT really opened, keyed by its absolute path:
//
//   { "path": "...", "count": <opens>, "lastUsed": <ISO-8601 UTC> }
//
// The list is bounded (kMaxEntries). It is ordered by lastUsed DESCENDING
// (most recent first). `touch(path)` increments count, stamps lastUsed and moves
// the entry to the front; a brand-new path is appended at the front and the
// least-recently-used entry beyond the cap is evicted.
//
// A path that has disappeared from disk is NEVER silently removed: Lex sees
// what vanished. `exists(path)` is computed at read time (QFileInfo), so the
// greyed "(introuvable)" marker in the menu and the `exists` flag in the IPC
// JSON always describe the CURRENT disk, not the state at load time.
//
// The store is deliberately independent of QStandardPaths' AppConfigLocation:
// the CLI process has a DIFFERENT application name than the GUI (vikicad-cli vs
// VikiCAD), so AppConfigLocation would give the two front ends two different
// files — the exact bug Keymap::activePath documents. GenericConfigLocation +
// "/VikiCAD/recent.json" is shared, like keymap.json. $VIKICAD_RECENT overrides
// the whole path (used by the Catch2 tests with a temporary directory).

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <vector>

namespace viki {

struct RecentEntry {
    QString path;              // absolute, normalized
    int count = 0;             // number of real opens
    qint64 lastUsedMs = 0;    // msecs since epoch (UTC); 0 = never stamped
};

class RecentFiles {
public:
    static constexpr int kMaxEntries = 15;

    RecentFiles() = default;
    explicit RecentFiles(const QString& path); // explicit file (tests / override)

    // The one file every front end shares. $VIKICAD_RECENT, else
    // <GenericConfigLocation>/VikiCAD/recent.json.
    static QString defaultPath();

    // Read the file. Missing/corrupt file = empty store (NEVER a fabricated
    // entry). Returns false when the file exists but cannot be parsed, and
    // names the reason in `error` when provided.
    bool load(QString* error = nullptr);
    // Atomic-ish write (write to a sibling temp, then rename). Creates the
    // parent directory. Returns false + reason on failure.
    bool save(QString* error = nullptr) const;

    // The whole point: a document was REALLY opened. Increments count, stamps
    // lastUsed (monotonic, see note in the .cpp), moves/creates the entry at the
    // front, evicts beyond kMaxEntries. Empty paths are ignored.
    void touch(const QString& path);

    // Forget everything (the menu's "Clear list").
    void clear();

    // OUVRIR-FICHIER (t_a27ebb22) — drop the entries whose path contains
    // `substring`, keeping every other entry (order + counters). Used by
    // `vikicad-cli recent forget SUBSTRING` to clean test-polluted paths out
    // of a user's list through the store's own code, never by hand. Returns
    // the number of entries removed.
    int forgetMatching(const QString& substring);

    // Ordered most-recent-first (the store's own order).
    const std::vector<RecentEntry>& entries() const { return m_entries; }

    // Frequently used: a COPY sorted by count DESC, then lastUsed DESC as a
    // stable tie-break. `limit` <= 0 means "all".
    std::vector<RecentEntry> frequent(int limit = 0) const;

    // Current disk state of a path (a file OR a directory / Gerber kit).
    static bool pathExists(const QString& path);

    // Raw JSON: the "entries" array with path/count/lastUsed (ISO-8601) and
    // the computed `exists` flag. This is what `query recent` publishes.
    QJsonObject toJson() const;

private:
    QString m_path;
    std::vector<RecentEntry> m_entries;
};

} // namespace viki
