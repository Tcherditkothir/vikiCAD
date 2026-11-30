#pragma once

#include <vector>

#include <QString>
#include <QStringList>

namespace viki {

// E6 — the KEYMAP: one declarative table of (action, chord, command), loaded at
// start-up, editable by hand, and the only place a key combination is written.
//
// The rule this file exists for: NO WIDGET HARD-CODES A COMBINATION. A menu entry
// asks the keymap for its chord, the canvas asks the keymap which routing action a
// key is, and `KEYS` prints what is bound. Rebind `pcb.route.width` to Ctrl+Alt+W
// in `~/.config/VikiCAD/keymap.json` and the menu, the canvas and the report all
// agree — without a recompile.
//
// WHERE THE COMBINATIONS COME FROM. They are Altium 18 muscle memory, and each row
// carries the Altium documentation page it was read from (`source`) plus the exact
// combination Altium prints (`altiumChord`). Nothing here is recalled from memory;
// the two pages are
//   * https://www.altium.com/documentation/altium-designer/shortcut-keys/pcb-editors
//     (the PCB Editor shortcut table: layer switching, routing, placing)
//   * https://www.altium.com/documentation/altium-designer/pcb/routing/interactive
//     (interactive routing: snapping, width/via modes, corner styles)
//
// WHAT CANNOT BE REPRODUCED IS A ROW, NOT A SILENCE (the card's "écarts assumés"):
// a binding Altium documents but vikiCAD cannot honour is listed with
// `status == Status::Gap` and a `note` that says why. It is never quietly dropped
// and never quietly rebound to something else — a shortcut that moves without
// saying so is worse than a shortcut that is missing, because the hand expects it.

// "Ctrl+Shift+W", "Shift+Space", "Numpad+", "F7", "Delete" — the canonical form.
// `keymapChord()` accepts the spellings a human (and Altium) actually writes
// ("Shift + Spacebar", "Esc", "Keypad +", "ctrl+z") and returns the canonical one,
// or an empty string when it cannot be read. Canonical chords are also what the GUI
// turns into a QKeySequence, so they must stay Qt-portable text — except the
// keypad forms, which Qt cannot express in a shortcut and which the routing gesture
// matches on the raw key event.
QString keymapChord(const QString& text);

enum class KeyScope {
    Global, // works anywhere in the window, installed as a QAction shortcut
    Route,  // only while PCBROUTE is running: the canvas feeds the active command
};

enum class KeyStatus {
    Implemented,
    Gap, // documented by Altium, deliberately not bound here (see `note`)
};

struct KeyBinding {
    QString action;     // stable id: "pcb.route.corner"
    QString label;      // the sentence a menu shows
    QString chord;      // canonical; empty = not bound
    QString command;    // the command line a GLOBAL binding runs; empty for Route
    KeyScope scope = KeyScope::Global;
    KeyStatus status = KeyStatus::Implemented;
    QString group;      // menu bucket: "Route", "Inspect", "Edit"
    QString altiumChord;  // exactly what the Altium page prints
    QString source;       // the Altium documentation URL it was read from
    QString note;         // why it is a gap, or where it differs from Altium
    QString installedBy;  // "keymap" (this table installs it) or "mainwindow"
};

// One thing wrong with the file that was loaded. Always NAMES the culprit: the
// card is explicit that a collision must be a refusal that says which two actions
// wanted the same key, not a silently-losing duplicate.
struct KeymapIssue {
    QString kind; // "collision" | "unknown-action" | "bad-key" | "not-editable"
    QString text; // the whole sentence, ready to print
    QString chord;
    QString actionA;
    QString actionB;
};

class Keymap {
public:
    // The shipped table. Every row cites the Altium page it came from.
    static Keymap builtin();

    // The table this process uses: `builtin()` overlaid with the user file
    // ($VIKICAD_KEYMAP, else <AppConfig>/keymap.json), seeded on first run so Lex
    // can edit it. Never throws; a broken file leaves the built-in table in place
    // and records the reason.
    static const Keymap& active();
    // Test seam: point `active()` at another file ("" = no file, built-ins only).
    static void setActivePath(const QString& path);
    static QString activePath();

    // Overlays a user file on the built-in table. `issues` accumulates; a collision
    // unbinds BOTH actions and names them.
    bool loadFile(const QString& path);

    const std::vector<KeyBinding>& bindings() const { return m_bindings; }
    const std::vector<KeymapIssue>& issues() const { return m_issues; }
    QStringList errors() const; // the issues' sentences, one per line

    const KeyBinding* find(const QString& action) const;
    // The binding a canonical chord is attached to, or nullptr. Route-scope
    // bindings are included: the canvas asks this question with the gesture running.
    const KeyBinding* byChord(const QString& canonicalChord) const;
    QStringList bindingsForGroup(const QString& group) const;

    // `KEYS` output: the table (only implemented rows carry a chord) followed by
    // the issues, then the gaps. Stable, line-oriented, assertable.
    QString report() const;
    // The table as an editable JSON document (the file format this class reads).
    QString toJson() const;

    int boundCount() const;
    int gapCount() const { return static_cast<int>(m_bindings.size()) - boundCount(); }

private:
    void recordIssue(KeymapIssue issue);
    void rebind(const QString& action, const QString& chord);
    void unbind(const QString& action);

    std::vector<KeyBinding> m_bindings;
    std::vector<KeymapIssue> m_issues;
};

} // namespace viki
