#include "Keymap.h"

#include <algorithm>
#include <map>
#include <memory>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStandardPaths>

namespace viki {

namespace {

const char* kUrlKeys =
    "https://www.altium.com/documentation/altium-designer/shortcut-keys/pcb-editors";
const char* kUrlRouting =
    "https://www.altium.com/documentation/altium-designer/pcb/routing/interactive";
// M2 (PCB-B3) — the SCHEMATIC editor's shortcut table, read 2026-11-30. It is the
// page that prints the six alignment chords (Shift+Ctrl+L/R/T/B/H/V) and it is a
// DIFFERENT page from the PCB one: a chord quoted from the wrong editor would be
// a combination Altium never showed.
const char* kUrlSch =
    "https://www.altium.com/documentation/altium-designer/shortcut-keys/schematic-editors";
// t_f8cdf536 — the GENERAL shortcut page ("Shortcuts"), read 2026-12-02: it is
// the page that documents DOCUMENT-TAB navigation and it is a DIFFERENT page
// from the PCB editor one:
//   Ctrl+Tab         Cycle forward to the next open tabbed document, making it
//                    the active document in the design space.
//   Shift+Ctrl+Tab   Cycle backward to the previous open tabbed document.
//   Ctrl+F4          Close the active document.
// The card also suggested Ctrl+PageUp/PageDown; the PCB page assigns Ctrl+PgUp
// to "400% magnification" and Ctrl+PgDn to "display all design objects", so
// those are DOCUMENTED VIEW KEYS and binding them to tab navigation would steal
// them. The documentation wins over the suggestion, and the gap is named here
// instead of being invented.
const char* kUrlApp =
    "https://www.altium.com/documentation/altium-designer/shortcut-keys";

QString up(const QString& s) { return s.trimmed().toUpper(); }

// One key name → its canonical spelling, or "" when it cannot be read. Accepted
// spellings are Altium's ("Spacebar", "Esc", "keypad +") and Qt's ("Space", "Escape").
QString canonicalKeyName(const QString& raw)
{
    const QString k = raw.trimmed().toLower();
    if (k.isEmpty())
        return {};
    static const struct {
        const char* from;
        const char* to;
    } names[] = {
        {"space", "Space"},     {"spacebar", "Space"}, {"esc", "Esc"},
        {"escape", "Esc"},      {"del", "Delete"},     {"delete", "Delete"},
        {"ins", "Insert"},      {"insert", "Insert"},  {"enter", "Return"},
        {"return", "Return"},   {"back", "Backspace"}, {"backspace", "Backspace"},
        {"tab", "Tab"},         {"home", "Home"},      {"end", "End"},
        {"pageup", "PageUp"},   {"pgup", "PageUp"},    {"pagedown", "PageDown"},
        {"pgdn", "PageDown"},   {"up", "Up"},          {"down", "Down"},
        {"left", "Left"},       {"right", "Right"},    {"menu", "Menu"},
    };
    for (const auto& n : names)
        if (k == QLatin1String(n.from))
            return QString::fromLatin1(n.to);
    if (k.size() >= 2 && k[0] == QLatin1Char('f') &&
        k.mid(1).toInt() >= 1 && k.mid(1).toInt() <= 24)
        return QStringLiteral("F%1").arg(k.mid(1).toInt());
    if (k.size() == 1) {
        const QChar c = k[0];
        if (c.isLetter())
            return QString(c.toUpper());
        if (c.isDigit() || QStringLiteral("+-*/,.;[]=<>?`~!@#$%^&()_|\\'\"")
                                   .contains(c))
            return QString(c);
        return {};
    }
    return {};
}

} // namespace

QString keymapChord(const QString& text)
{
    QString t = text.trimmed();
    if (t.isEmpty())
        return {};
    // Split on '+'. A trailing '+' is the KEY itself ("Numpad+", "Ctrl++"), so an
    // empty last field only means "the key is +" when there are modifiers before it.
    QStringList fields;
    QString cur;
    for (const QChar c : t) {
        if (c == QLatin1Char('+')) {
            fields << cur;
            cur.clear();
        } else {
            cur.append(c);
        }
    }
    fields << cur;
    QString key = fields.takeLast().trimmed();
    if (key.isEmpty() && !fields.isEmpty())
        key = QStringLiteral("+");

    bool ctrl = false, alt = false, shift = false, meta = false, keypad = false;
    for (const QString& f : fields) {
        const QString m = f.trimmed().toLower();
        if (m.isEmpty())
            continue;
        if (m == QLatin1String("ctrl") || m == QLatin1String("control") ||
            m == QLatin1String("cmd"))
            ctrl = true;
        else if (m == QLatin1String("alt") || m == QLatin1String("option"))
            alt = true;
        else if (m == QLatin1String("shift"))
            shift = true;
        else if (m == QLatin1String("meta") || m == QLatin1String("win") ||
                 m == QLatin1String("super"))
            meta = true;
        else if (m == QLatin1String("num") || m == QLatin1String("numpad") ||
                 m == QLatin1String("keypad") || m == QLatin1String("kp"))
            keypad = true;
        else
            return {}; // an unknown modifier is not a chord we can honour silently
    }
    // "Numpad+" spelled without a separator: the keypad word can arrive INSIDE the
    // key field ("num+", "numpadplus", "num*").
    if (!keypad) {
        const QString k = key.toLower();
        QString rest;
        if (k.startsWith(QLatin1String("numpad")))
            rest = key.mid(6);
        else if (k.startsWith(QLatin1String("keypad")))
            rest = key.mid(6);
        else if (k.startsWith(QLatin1String("num")) && key.size() > 3)
            rest = key.mid(3);
        if (!rest.isEmpty()) {
            keypad = true;
            // "-" and "+" ARE the key when they stand alone: only strip a separator
            // when something follows it ("numpad-plus", "numpad--"). Stripping the
            // lone one made "Numpad-" an unreadable chord that vanished silently.
            while (rest.size() > 1
                   && (rest.startsWith(QLatin1Char('+')) || rest.startsWith(QLatin1Char('-'))))
                rest = rest.mid(1);
            if (rest.compare(QLatin1String("plus"), Qt::CaseInsensitive) == 0)
                rest = QStringLiteral("+");
            else if (rest.compare(QLatin1String("minus"), Qt::CaseInsensitive) == 0)
                rest = QStringLiteral("-");
            else if (rest.compare(QLatin1String("asterisk"), Qt::CaseInsensitive) == 0)
                rest = QStringLiteral("*");
            key = rest;
        }
    }
    const QString name = canonicalKeyName(key);
    if (name.isEmpty())
        return {};
    // Keypad digits and punctuation are a different key from the main block, and
    // Qt cannot put them in a QKeySequence; the canonical form carries them as
    // "Numpad<key>" and the canvas matches them on the raw key event.
    QString out;
    if (ctrl)
        out += QStringLiteral("Ctrl+");
    if (alt)
        out += QStringLiteral("Alt+");
    if (shift)
        out += QStringLiteral("Shift+");
    if (meta)
        out += QStringLiteral("Meta+");
    if (keypad)
        out += QStringLiteral("Numpad");
    out += name;
    return out;
}

// ------------------------------------------------------------------ the table

namespace {

KeyBinding row(const char* action, const char* label, const char* chord, const char* command,
               KeyScope scope, const char* group, const char* altium, const char* source,
               const char* note = nullptr)
{
    KeyBinding b;
    b.action = QString::fromLatin1(action);
    b.label = QString::fromLatin1(label);
    b.chord = keymapChord(QString::fromLatin1(chord));
    b.command = QString::fromLatin1(command);
    b.scope = scope;
    b.status = KeyStatus::Implemented;
    b.group = QString::fromLatin1(group);
    b.altiumChord = QString::fromLatin1(altium);
    b.source = QString::fromLatin1(source);
    if (note)
        b.note = QString::fromLatin1(note);
    b.installedBy = QStringLiteral("keymap");
    return b;
}

KeyBinding gap(const char* action, const char* label, const char* altium, const char* source,
               const char* note)
{
    KeyBinding b = row(action, label, "", "", KeyScope::Route, "Route", altium, source, note);
    b.status = KeyStatus::Gap;
    b.chord.clear();
    return b;
}

// A combination MainWindow already installs on a menu QAction. Listed here so the
// table is complete (KEYS is a reference, not a fragment) and so a user rebinding
// onto one of these is refused BY NAME instead of producing the historic dead
// Ctrl+Z (two QActions on one chord make Qt fire neither).
KeyBinding owned(const char* action, const char* label, const char* chord, const char* command,
                 const char* group)
{
    KeyBinding b = row(action, label, chord, command, KeyScope::Global, group, chord, kUrlKeys);
    b.installedBy = QStringLiteral("mainwindow");
    b.note = QStringLiteral("installed by the %1 menu (MainWindow), not re-bound here")
                 .arg(QString::fromLatin1(group));
    return b;
}

// A combination the WINDOW installs (the 2D/3D pane switch belongs to the
// window: no document command can move a pane). It still LIVES HERE, because
// this table is the one place a combination is written — the window reads the
// chord back instead of hard-coding its own. `altium` is what the Altium page
// prints, which is not always the chord (see the view.3d note).
KeyBinding windowKey(const char* action, const char* label, const char* chord,
                     const char* group, const char* altium, const char* note = nullptr)
{
    KeyBinding b = row(action, label, chord, "", KeyScope::Global, group, altium, kUrlKeys, note);
    b.installedBy = QStringLiteral("mainwindow");
    return b;
}

// An écart OUTSIDE the routing gesture: same contract as gap(), but it belongs
// to its own menu bucket (a view-mode gap has no business in the Route menu).
KeyBinding groupGap(const char* action, const char* label, const char* altium,
                    const char* group, const char* note)
{
    KeyBinding b = row(action, label, "", "", KeyScope::Global, group, altium, kUrlKeys, note);
    b.status = KeyStatus::Gap;
    b.chord.clear();
    return b;
}

// t_f8cdf536 — a GLOBAL row the WINDOW installs itself: the TABLE owns the chord
// (it is seeded in keymap.json, can be rebound, and KEYS prints it) while the
// window owns the effect. Document-tab navigation is not a command line — it
// moves the window's tabs — so it cannot be an `owned()` command row, and it is
// not `windowKey()` either (those are menu-owned and cannot be rebound).
KeyBinding windowAction(const char* action, const char* label, const char* chord,
                        const char* altium, const char* source, const char* note = nullptr)
{
    KeyBinding b = row(action, label, chord, "", KeyScope::Global, "Window", altium, source, note);
    b.installedBy = QStringLiteral("window");
    return b;
}

} // namespace

Keymap Keymap::builtin()
{
    Keymap k;
    // EVERY row is kept, even one whose chord could not be read: a row that
    // disappears because its combination was unparsable is a shortcut that is missing
    // without anyone saying so. A built-in with an empty chord on an implemented row
    // is reported below, and the unit tests refuse it outright.
    auto add = [&k](KeyBinding b) { k.m_bindings.push_back(std::move(b)); };

    // ------------------------------------------------ standard editor keys (MainWindow)
    add(owned("editor.new", "New", "Ctrl+N", "NEW", "File"));
    add(owned("editor.open", "Open", "Ctrl+O", "OPEN", "File"));
    add(owned("editor.save", "Save", "Ctrl+S", "SAVE", "File"));
    add(owned("editor.undo", "Undo", "Ctrl+Z", "UNDO", "Edit"));
    add(owned("editor.redo", "Redo", "Ctrl+Y", "REDO", "Edit"));
    add(owned("editor.cut", "Cut", "Ctrl+X", "CUTCLIP", "Edit"));
    add(owned("editor.copy", "Copy", "Ctrl+C", "COPYCLIP", "Edit"));
    add(owned("editor.paste", "Paste", "Ctrl+V", "PASTECLIP", "Edit"));
    add(owned("editor.delete", "Delete selection", "Delete", "ERASE", "Edit"));

    // ------------------------------------------------ view mode: 2D / 3D (mode chip)
    // Lex, 2026-12-02: "je ne vois pas comment savoir dans quel mode je suis, ni
    // comment naviguer d'un à l'autre". The four combinations below are read from
    // the PCB Editor shortcut table, section "Viewing the Board" (fetched
    // 2026-12-02): `2` = 2D layout mode, `3` = 3D layout mode, `Ctrl+Alt+2` /
    // `Ctrl+Alt+3` = the same modes, keeping the location and orientation.
    //
    // WHAT IS NOT BOUND, AND WHY (rule 3: a gap is a row, not a silence).
    // Altium's bare `3` cannot live here: inside the routing gesture `3` is the
    // width-source cycle (pcb.route.width.mode, measured and implemented), and
    // this table has ONE chord namespace — two rows on one chord lose it for
    // both (the Ctrl+Z lesson). The 3D mode therefore keeps the DOCUMENTED
    // Ctrl+Alt+3 (plus the mode chip and View ▸ 3D), and the bare key is a named
    // gap instead of a silent absence.
    add(windowKey("view.2d", "Switch to the 2D layout view", "2", "View", "2",
                  "Altium's bare key. Installed on the window, so it fires from the canvas, "
                  "the 3D pane and the docks — but a text field (command bar, filter, "
                  "properties) keeps the digit, so typing is never stolen"));
    add(windowKey("view.2d.keep", "Switch to 2D, keeping the view", "Ctrl+Alt+2", "View",
                  "Ctrl+Alt+2",
                  "Altium switches to 2D and keeps the board's location and orientation; "
                  "vikiCAD's 2D canvas keeps its own camera, so the switch is already the "
                  "one Altium documents"));
    add(windowKey("view.3d", "Switch to the 3D layout view", "Ctrl+Alt+3", "View",
                  "Ctrl+Alt+3",
                  "Altium also prints the bare '3'; it is a declared gap here because during "
                  "the routing gesture '3' is the width-source cycle (pcb.route.width.mode) — "
                  "see view.3d.plain"));
    add(groupGap("view.3d.plain", "Switch to the 3D layout view (bare 3)", "3", "View",
                 "Altium's bare '3' is taken TWICE over: inside PCBROUTE it cycles the "
                 "width source (pcb.route.width.mode, implemented), and the keymap has one "
                 "chord namespace where two actions on one combination fire NEITHER. The 3D "
                 "mode stays reachable by Ctrl+Alt+3, the mode chip and View ▸ 3D"));

    // --------------------------------------- document tabs (t_f8cdf536, option A)
    // Lex: « je ne peux pas ouvrir deux fichiers en même temps ». The window now
    // opens each document in a TAB; these three rows are the documented
    // navigation, quoted from the Altium "Shortcuts" page (see kUrlApp):
    // Ctrl+Tab forward, Shift+Ctrl+Tab backward, Ctrl+F4 close. The window
    // installs them (runWindowAction), the table owns the chords.
    add(windowAction("doc.tab.next", "Cycle forward to the next open document",
                     "Ctrl+Tab", "Ctrl+Tab", kUrlApp,
                     "Altium: 'Cycle forward to the next open tabbed document, making it the "
                     "active document in the design space'"));
    add(windowAction("doc.tab.prev", "Cycle backward to the previous open document",
                     "Shift+Ctrl+Tab", "Shift+Ctrl+Tab", kUrlApp,
                     "Altium: 'Cycle backward to the previous open tabbed document, making it "
                     "the active document in the design space'"));
    add(windowAction("doc.tab.close", "Close the active document", "Ctrl+F4", "Ctrl+F4",
                     kUrlApp,
                     "Altium: 'Close the active document'. The unsaved-changes guard is the "
                     "same one File > Open uses; Ctrl+PgUp/Ctrl+PgDn are NOT tab keys in "
                     "Altium (400% magnification / display all objects on the PCB page)"));

    // --------------------------------------- Passerelle dock (t_7076f11d)
    // Lex: « je ne vois rien de différent en ouvrant vikicad ». The agent dock
    // was the 9th tab of the 505 px right strip, elided to « Pa… », with no
    // shortcut, no button and no command. Ctrl+Shift+P is vikiCAD's OWN chord
    // (Altium has no agent dock — the altium column says so instead of
    // inventing a combination) and it is free of every other row (the collision
    // test scans it). Menu-owned like view.3d: the View menu installs the chord
    // on the dock's own toggle action (MainWindow reads it from this row).
    {
        KeyBinding b = windowKey("view.passerelle", "Show the Passerelle agent dock",
                                 "Ctrl+Shift+P", "View", "— (none printed)",
                                 "vikiCAD-only: the agent dock has no Altium equivalent. "
                                 "Chosen free of every other chord in this table; the View "
                                 "menu toggle, the status-bar « Passerelle » button and the "
                                 "PASSERELLE command reach the same dock.");
        b.source = QString::fromLatin1(kUrlApp); // no Altium page prints this action
        add(b);
    }


    // ------------------------------------------------ PCB: global
    add(row("pcb.route.start", "Start interactive routing", "Ctrl+W", "PCBROUTE",
            KeyScope::Global, "Route", "Ctrl+W", kUrlKeys));
    // PCB-M8g — ActiveRoute: the bundle gesture. A GLOBAL row with a COMMAND, so
    // the Route menu lists it (MainWindow builds that menu from this table) and
    // the gesture is discoverable without knowing the word "ACTIVEROUTE". The
    // command it runs is the bare command: the nets come from the SELECTION and
    // the guide is drawn with the mouse.
    //
    // THE CHORD IS OURS, AND SAYS SO. The two Altium pages this table cites print
    // no combination for ActiveRoute, so altiumChord records that instead of
    // inventing one. Ctrl+Shift+A is free of every other row and of the
    // bare-letter aliases the command bar owns (`L` is LINE, which is exactly the
    // collision this table refuses) — and the unit test that forbids two rows on
    // one chord runs over it.
    add(row("pcb.route.activate", "ActiveRoute: route the selected nets along a guide",
            "Ctrl+Shift+A", "ACTIVEROUTE", KeyScope::Global, "Route", "— (none printed)",
            kUrlRouting,
            "ActiveRoute has no combination on the Altium pages this table cites; Ctrl+Shift+A "
            "is vikiCAD's own, chosen free of every other row and of the bare-letter aliases. "
            "SELECT (or QUERY SELECT) the copper of the nets, then click the guide, Enter to lay "
            "the bundle, Esc to abandon it"));
    add(row("pcb.measure.distance", "Measure distance between two points", "Ctrl+M", "DIST",
            KeyScope::Global, "Inspect", "Ctrl+M", kUrlKeys));
    // Shift+E is Altium's "cycle the object-snap modes". It is a GESTURE binding, not
    // a window shortcut: the routing gesture must see the key itself (a Qt shortcut
    // would swallow it before the canvas ever gets it), and the canvas then flips the
    // view's snap state without disturbing the route. The menu entry is the route-free
    // path — it runs the same toggle as a command.
    add(row("pcb.snap.cycle", "Object snapping on / off", "Shift+E", "SNAP TOGGLE",
            KeyScope::Route, "Inspect", "Shift+E", kUrlRouting));

    // ------------------------------------------------ PCB: inside the routing gesture
    add(row("pcb.route.back", "Take back the last segment", "Backspace", "BACK",
            KeyScope::Route, "Route", "Backspace", kUrlKeys));
    // Altium prints "+ or * (on numeric keypad) … dropping a via" — one action, two
    // keys. The table carries the second as an alias row of its own so a user can
    // rebind either; both feed the same gesture action.
    add(row("pcb.route.layer.next", "Next signal layer, dropping a via", "Numpad+", "",
            KeyScope::Route, "Route", "+ or * (numeric keypad)", kUrlKeys));
    add(row("pcb.route.layer.next.alias", "Next signal layer, dropping a via (numpad *)",
            "Numpad*", "", KeyScope::Route, "Route", "+ or * (numeric keypad)", kUrlKeys,
            "alias of pcb.route.layer.next: Altium documents one action, two keys"));
    add(row("pcb.route.layer.prev", "Previous signal layer, dropping a via", "Numpad-", "",
            KeyScope::Route, "Route", "- (numeric keypad)", kUrlKeys));
    add(row("pcb.route.layer.choose", "Choose the routing layer (pop-up list)", "Ctrl+L", "",
            KeyScope::Route, "Route", "Ctrl+L", kUrlKeys));
    add(row("pcb.route.corner", "Cycle the corner mode (45 / 90)", "Shift+Space", "",
            KeyScope::Route, "Route", "Shift+Spacebar", kUrlKeys,
            "Altium cycles five styles (45, 45-arc, 90, 90-arc, any angle); vikiCAD's "
            "router builds straight elbows only, so the cycle stops at 45/90"));
    add(row("pcb.route.width", "Choose the track width (mm)", "Shift+W", "",
            KeyScope::Route, "Route", "Shift+W", kUrlKeys));
    add(row("pcb.route.width.mode", "Cycle the width source (User / Min / Preferred / Max)",
            "3", "", KeyScope::Route, "Route", "3", kUrlKeys));
    add(row("pcb.route.props", "Routing properties without leaving the gesture", "Tab", "",
            KeyScope::Route, "Route", "Tab", kUrlKeys));
    add(row("pcb.route.hotkeys", "List the shortcuts valid at this stage", "Shift+F1", "",
            KeyScope::Route, "Route", "Shift+F1", kUrlKeys));
    // Altium's "conflict resolution" cycle. Until PCB-C1 this row was a declared
    // GAP ("no push-and-shove and no walkaround"); it is now implemented, so it is
    // a normal row and the canvas turns the key into the CONFLICT keyword.
    add(row("pcb.route.conflict", "Cycle the conflict resolution mode", "Shift+R", "",
            KeyScope::Route, "Route", "Shift+R", kUrlKeys,
            "Altium offers Ignore / Shove / Push-Shove / Walkaround / Interactive; vikiCAD's "
            "router implements STOP (refuse), WALKAROUND, PUSHSHOVE and IGNORE, and the "
            "cycle visits exactly those four"));

    // ------------------------------------------------ documented, deliberately not bound
    add(gap("pcb.route.via.stay", "Add a via without changing layer", "2", kUrlKeys,
            "a via in vikiCAD IS a layer change (pcb::placeVia joins two layers); a "
            "via that joins a layer to itself has no meaning in the document model"));
    add(gap("pcb.route.via.size", "Cycle the via size source", "4", kUrlKeys,
            "the RoutingVias rule resolves ONE diameter+hole; its Min/Max limits are "
            "not exposed by pcb::ViaStyle, so there is no source to cycle"));
    add(gap("pcb.route.via.type", "Cycle the via type", "6", kUrlKeys,
            "vikiCAD places through vias only (pcb/Route.h says so); blind/buried "
            "types are not in the layer stack model"));
    add(gap("pcb.route.corner.direction", "Toggle the corner direction", "Space", kUrlKeys,
            "on this canvas Space means 'accept / finish the step' (the AutoCAD "
            "contract S3.3 and E3 test); taking it away would break typing and "
            "finishing. Click the next point on the side you want instead"));
    add(gap("pcb.route.lookahead", "Toggle look-ahead mode", "1", kUrlKeys,
            "the router commits one point per click and draws its preview in a "
            "different colour; there is no second segment under the cursor to look at"));
    add(gap("pcb.route.loop", "Toggle automatic loop removal", "Shift+D", kUrlKeys,
            "no loop-removal pass exists"));
    // Altium's gloss. Until PCB-C2 this row was a declared GAP ("glossing exists as
    // the PCBGLOSS command on committed copper, not as a live router setting"). It is
    // now implemented: the canvas turns the key into the GLOSS keyword and the running
    // route retraces the copper it has laid, WITHOUT leaving the gesture. The gloss
    // starts on the copper of THIS gesture; Altium's gloss-scope Tab (documented on the
    // interactive-routing page) then widens it to the whole net, then to its other
    // layers. Outside a route the key is inert (a Route-scope row), and PCBGLOSS on the
    // selection is unchanged.
    add(row("pcb.route.gloss", "Gloss the route being drawn (Tab widens the scope)",
            "Ctrl+Shift+G", "", KeyScope::Route, "Route", "Ctrl+Shift+G", kUrlKeys,
            "Altium's Ctrl+Shift+G cycles the glossing EFFORT; vikiCAD's gloss has one "
            "effort (it refuses any chord it has not probed), so the key APPLIES it. The "
            "scope (Tab, per the interactive-routing page) starts at the copper this route "
            "has laid and widens to the whole net, then to its other layers"));
    add(gap("pcb.view.config", "View Configuration (layers) panel", "L", kUrlKeys,
            "a bare letter is claimed by the command bar: 'L' is the LINE alias, so "
            "this one would silently steal 'L' from typing. The same panel is the "
            "Layers dock (View menu)"));
    add(gap("pcb.flip.side", "Flip the object being placed to the other side", "L", kUrlKeys,
            "same bare-letter conflict, and there is no 'placing' mode outside a "
            "command"));
    // ------------------------------------------------ schematic: arrange (M2 / PCB-B3)
    // ALIGN and DISTRIBUTE. The six chords are Altium's own, quoted from the
    // schematic shortcut table: Shift+Ctrl+L/R/T/B align the selection by that
    // edge, Shift+Ctrl+H/V make the spacing equal (Altium's word: the CLEARANCE
    // between objects, which is why the bound command asks for EDGES — CENTERS
    // stays available by typing it).
    add(row("arrange.align.left", "Align the selection by its left edges", "Ctrl+Shift+L",
            "ALIGN LEFT", KeyScope::Global, "Arrange", "Shift+Ctrl+L", kUrlSch));
    add(row("arrange.align.right", "Align the selection by its right edges", "Ctrl+Shift+R",
            "ALIGN RIGHT", KeyScope::Global, "Arrange", "Shift+Ctrl+R", kUrlSch));
    add(row("arrange.align.top", "Align the selection by its top edges", "Ctrl+Shift+T",
            "ALIGN TOP", KeyScope::Global, "Arrange", "Shift+Ctrl+T", kUrlSch));
    add(row("arrange.align.bottom", "Align the selection by its bottom edges", "Ctrl+Shift+B",
            "ALIGN BOTTOM", KeyScope::Global, "Arrange", "Shift+Ctrl+B", kUrlSch));
    add(row("arrange.distribute.h", "Make the horizontal spacing of the selection equal",
            "Ctrl+Shift+H", "DISTRIBUTE H EDGES", KeyScope::Global, "Arrange", "Shift+Ctrl+H",
            kUrlSch));
    add(row("arrange.distribute.v", "Make the vertical spacing of the selection equal",
            "Ctrl+Shift+V", "DISTRIBUTE V EDGES", KeyScope::Global, "Arrange", "Shift+Ctrl+V",
            kUrlSch));
    // CENTER-H / CENTER-V have NO Altium chord (the schematic page prints six
    // alignment combinations and none of them centres). They are commands, not
    // keys: inventing a chord and calling it Altium's would be a lie in the table.
    add(gap("sch.rotate.placing", "Rotate the object being placed", "Space", kUrlKeys,
            "Space repeats the last command / accepts the step on this canvas; "
            "rotation is the ROTATE command. S3.3's in-place editing and Ctrl+Z are "
            "unchanged"));
    return k;
}

// ------------------------------------------------------------------ loading

namespace {
// The rows THIS TABLE owns: their chord is seeded in keymap.json, may be rebound
// from it, and is refused on a collision. Menu-owned rows (installedBy
// "mainwindow") are listed in KEYS for reference but cannot be stolen or moved.
// "window" rows (t_f8cdf536) are installed by MainWindow as QShortcuts but the
// table still owns the chord — that is the whole point of keeping them here.
bool tableOwned(const KeyBinding& b)
{
    return b.installedBy == QLatin1String("keymap")
        || b.installedBy == QLatin1String("window");
}
} // namespace

void Keymap::recordIssue(KeymapIssue issue) { m_issues.push_back(std::move(issue)); }

const KeyBinding* Keymap::find(const QString& action) const
{
    for (const KeyBinding& b : m_bindings)
        if (b.action == action)
            return &b;
    return nullptr;
}

const KeyBinding* Keymap::byChord(const QString& canonicalChord) const
{
    if (canonicalChord.isEmpty())
        return nullptr;
    for (const KeyBinding& b : m_bindings)
        if (b.chord == canonicalChord)
            return &b;
    return nullptr;
}

void Keymap::rebind(const QString& action, const QString& chord)
{
    for (KeyBinding& b : m_bindings)
        if (b.action == action) {
            b.chord = chord;
            return;
        }
}

void Keymap::unbind(const QString& action) { rebind(action, QString()); }

int Keymap::boundCount() const
{
    int n = 0;
    for (const KeyBinding& b : m_bindings)
        if (!b.chord.isEmpty())
            ++n;
    return n;
}

QStringList Keymap::errors() const
{
    QStringList out;
    for (const KeymapIssue& i : m_issues)
        out << i.text;
    return out;
}

QStringList Keymap::bindingsForGroup(const QString& group) const
{
    QStringList out;
    for (const KeyBinding& b : m_bindings)
        if (b.group == group && b.status == KeyStatus::Implemented && !b.chord.isEmpty())
            out << b.action;
    return out;
}

bool Keymap::loadFile(const QString& path)
{
    m_issues.clear();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        KeymapIssue i;
        i.kind = QStringLiteral("not-editable");
        i.text = QStringLiteral("keymap: cannot read %1 — the built-in table stands").arg(path);
        recordIssue(std::move(i));
        return false;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (doc.isNull()) {
        KeymapIssue i;
        i.kind = QStringLiteral("not-editable");
        i.text = QStringLiteral("keymap: %1 is not JSON (%2, offset %3) — the built-in "
                                "table stands")
                     .arg(path, err.errorString())
                     .arg(err.offset);
        recordIssue(std::move(i));
        return false;
    }
    QJsonArray entries;
    if (doc.isArray()) {
        entries = doc.array();
    } else {
        const QJsonObject o = doc.object();
        entries = o.value(QStringLiteral("bindings")).toArray();
        for (const QJsonValue& v : o.value(QStringLiteral("unbind")).toArray()) {
            const QString action = v.toString().trimmed();
            if (action.isEmpty() || !find(action)) {
                KeymapIssue i;
                i.kind = QStringLiteral("unknown-action");
                i.actionA = action;
                i.text = QStringLiteral("keymap: 'unbind' names '%1', which is not an action "
                                        "in the table — nothing was unbound")
                             .arg(action);
                recordIssue(std::move(i));
                continue;
            }
            unbind(action);
        }
    }

    int applied = 0;
    for (const QJsonValue& v : entries) {
        const QJsonObject e = v.toObject();
        const QString action = e.value(QStringLiteral("action")).toString().trimmed();
        if (action.isEmpty()) {
            KeymapIssue i;
            i.kind = QStringLiteral("unknown-action");
            i.text = QStringLiteral("keymap: a binding entry has no \"action\" field — skipped");
            recordIssue(std::move(i));
            continue;
        }
        const KeyBinding* target = find(action);
        if (!target) {
            KeymapIssue i;
            i.kind = QStringLiteral("unknown-action");
            i.actionA = action;
            i.text = QStringLiteral("keymap: '%1' is not an action in the table — the keymap "
                                    "is not extended from the file, so this entry is ignored "
                                    "(run KEYS to list the actions)")
                         .arg(action);
            recordIssue(std::move(i));
            continue;
        }
        if (!tableOwned(*target)) {
            const QString asked = e.value(QStringLiteral("key")).toString();
            if (keymapChord(asked) == target->chord)
                continue; // restating the menu-owned chord is not a request to change it
            KeymapIssue i;
            i.kind = QStringLiteral("not-editable");
            i.actionA = action;
            i.text = QStringLiteral("keymap: '%1' is installed by the menu (%2) and cannot be "
                                    "rebound from the file — entry ignored")
                         .arg(action, target->note);
            recordIssue(std::move(i));
            continue;
        }
        if (!e.contains(QStringLiteral("key"))) {
            KeymapIssue i;
            i.kind = QStringLiteral("bad-key");
            i.actionA = action;
            i.text = QStringLiteral("keymap: '%1' has no \"key\" field — entry ignored").arg(action);
            recordIssue(std::move(i));
            continue;
        }
        const QString raw = e.value(QStringLiteral("key")).toString();
        // A FILE SEEDED BEFORE A ROW WAS IMPLEMENTED records it as
        // {"status":"gap","key":""}. That entry is the table's own past, not a
        // request to unbind: PCB-C1 turned Shift+R from a declared gap into a
        // working action, and without this rule every keymap.json written before
        // it would keep the key dead — which is exactly the failure that card
        // removes. An explicit "unbind", or an entry with no status field, still
        // wins (the documented ways to say "I do not want this one").
        if (raw.trimmed().isEmpty()
            && e.value(QStringLiteral("status")).toString() == QLatin1String("gap")
            && target->status == KeyStatus::Implemented && !target->chord.isEmpty()) {
            ++applied; // nothing to do: the shipped chord stands
            continue;
        }
        if (raw.trimmed().isEmpty()) {
            unbind(action); // the documented way to say "I do not want this one"
            ++applied;
            continue;
        }
        const QString chord = keymapChord(raw);
        if (chord.isEmpty()) {
            KeymapIssue i;
            i.kind = QStringLiteral("bad-key");
            i.actionA = action;
            i.text = QStringLiteral("keymap: '%1' — \"%2\" is not a combination this "
                                    "keymap can read — entry ignored")
                         .arg(action, raw);
            recordIssue(std::move(i));
            continue;
        }
        rebind(action, chord);
        ++applied;
    }

    // ---------------- collisions: two actions on one chord, refused BY NAME.
    // The historic failure this prevents: two QActions (or a QAction and a QShortcut)
    // on one chord make Qt declare the shortcut ambiguous and fire NEITHER, and the
    // user sees a key that does nothing at all. So a collision is never resolved by
    // "last one wins" — every action this table owns loses the chord, and the error
    // names both actions so the file can be fixed.
    std::map<QString, std::vector<size_t>> byChordIndex;
    for (size_t i = 0; i < m_bindings.size(); ++i)
        if (!m_bindings[i].chord.isEmpty())
            byChordIndex[m_bindings[i].chord].push_back(i);
    for (auto& [chord, idx] : byChordIndex) {
        if (idx.size() < 2)
            continue;
        QStringList names;
        QStringList refused;
        for (const size_t i : idx) {
            const KeyBinding& b = m_bindings[i];
            names << QStringLiteral("'%1' (%2)").arg(b.label, b.action);
            if (tableOwned(b))
                refused << b.action;
        }
        for (const size_t i : idx)
            if (tableOwned(m_bindings[i]))
                m_bindings[i].chord.clear();
        KeymapIssue issue;
        issue.kind = QStringLiteral("collision");
        issue.chord = chord;
        issue.actionA = idx.empty() ? QString() : m_bindings[idx[0]].action;
        if (idx.size() > 1)
            issue.actionB = m_bindings[idx[1]].action;
        issue.text = QStringLiteral("keymap: '%1' is claimed by %2 — refused: %3. Two actions "
                                    "on one combination fire NEITHER, so nothing is bound "
                                    "until the file gives one of them another key.")
                         .arg(chord, names.join(QStringLiteral(" and ")),
                              refused.isEmpty() ? QStringLiteral("(none — both are menu-owned)")
                                                : refused.join(QStringLiteral(", ")));
        recordIssue(std::move(issue));
    }
    (void)applied;
    return m_issues.empty();
}

QString Keymap::report() const
{
    QStringList lines;
    lines << QStringLiteral("keymap: %1 action(s) · %2 bound · %3 gap(s) · %4 issue(s) · %5")
                 .arg(m_bindings.size())
                 .arg(boundCount())
                 .arg(gapCount())
                 .arg(m_issues.size())
                 .arg(activePath().isEmpty() ? QStringLiteral("built-in table only")
                                             : activePath());
    // Column widths, so the table is readable in a terminal and stable for a test.
    size_t wa = 16, wc = 11;
    for (const KeyBinding& b : m_bindings) {
        wa = std::max(wa, static_cast<size_t>(b.action.size()));
        wc = std::max(wc, static_cast<size_t>(b.chord.size()));
    }
    for (const KeyBinding& b : m_bindings) {
        const QString chord = b.chord.isEmpty() ? QStringLiteral("(unbound)") : b.chord;
        lines << QStringLiteral("  %1  %2  %3  [Altium %4]%5")
                     .arg(chord, -static_cast<int>(wc))
                     .arg(b.action, -static_cast<int>(wa))
                     .arg(b.label)
                     .arg(b.altiumChord,
                          (b.status == KeyStatus::Gap
                               ? QStringLiteral("  GAP — %1").arg(b.note)
                               : (b.chord.isEmpty()
                                      ? QStringLiteral("  UNREADABLE — the combination '%1' "
                                                       "could not be read: this shortcut is NOT "
                                                       "bound")
                                            .arg(b.altiumChord)
                                      : (b.note.isEmpty()
                                             ? QString()
                                             : QStringLiteral("  note — %1").arg(b.note)))));
    }
    if (!m_issues.empty()) {
        lines << QStringLiteral("issues:");
        for (const KeymapIssue& i : m_issues)
            lines << QStringLiteral("  ! %1").arg(i.text);
    }
    return lines.join(QLatin1Char('\n'));
}

QString Keymap::toJson() const
{
    QJsonArray arr;
    for (const KeyBinding& b : m_bindings) {
        // Only the rows this table installs: a menu-owned standard key cannot be
        // rebound from the file (Qt would then have two actions on one chord and
        // fire neither), so seeding it into the editable file would only invite an
        // error. It still appears in `KEYS`, which is the complete reference.
        if (!tableOwned(b))
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("action"), b.action);
        o.insert(QStringLiteral("key"), b.chord);
        o.insert(QStringLiteral("label"), b.label);
        o.insert(QStringLiteral("scope"),
                 b.scope == KeyScope::Route ? QStringLiteral("route") : QStringLiteral("global"));
        o.insert(QStringLiteral("altium"), b.altiumChord);
        o.insert(QStringLiteral("source"), b.source);
        if (b.status == KeyStatus::Gap)
            o.insert(QStringLiteral("status"), QStringLiteral("gap"));
        if (!b.note.isEmpty())
            o.insert(QStringLiteral("note"), b.note);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 2);
    root.insert(QStringLiteral("comment"),
                QStringLiteral("vikiCAD keymap — edit \"key\" and restart (or Edit > "
                               "Preferences). Run KEYS in the command bar to see what is "
                               "bound and what collides. Altium column = the combination "
                               "Altium 18 prints for that action."));
    root.insert(QStringLiteral("bindings"), arr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

// ------------------------------------------------------------------ the process table

namespace {
QString& activePathRef()
{
    static QString path;
    return path;
}
bool& activePathSetRef()
{
    static bool set = false;
    return set;
}
std::unique_ptr<Keymap>& cacheRef()
{
    static std::unique_ptr<Keymap> map;
    return map;
}
Keymap& activeRef()
{
    std::unique_ptr<Keymap>& map = cacheRef();
    if (!map) {
        map = std::make_unique<Keymap>(Keymap::builtin());
        const QString path = Keymap::activePath();
        if (!path.isEmpty()) {
            QFile probe(path);
            if (!probe.exists()) {
                // Seed the file so Lex has something to edit. A seed that cannot be
                // written is not an error: the built-in table is a full keymap.
                QDir().mkpath(QFileInfo(path).absolutePath());
                if (probe.open(QIODevice::WriteOnly))
                    probe.write(map->toJson().toUtf8());
                probe.close();
            }
            map->loadFile(path);
        }
    }
    return *map;
}
} // namespace

QString Keymap::activePath()
{
    if (!activePathSetRef()) {
        const QByteArray env = qgetenv("VIKICAD_KEYMAP");
        if (!env.isEmpty()) {
            activePathRef() = QString::fromUtf8(env);
            activePathSetRef() = true;
        } else {
            // NOT AppConfigLocation: that resolves to ~/.config/vikicad-cli for the CLI
            // and ~/.config/VikiCAD for the GUI (the app name differs), and a keymap the
            // two do not share is a keymap that lies about what the GUI will do.
            const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
            activePathRef() = dir + QStringLiteral("/VikiCAD/keymap.json");
            activePathSetRef() = true;
        }
    }
    return activePathRef();
}

void Keymap::setActivePath(const QString& path)
{
    activePathRef() = path;
    activePathSetRef() = true;
    cacheRef().reset(); // the table is rebuilt from the new path on next use
}

const Keymap& Keymap::active() { return activeRef(); }

} // namespace viki
