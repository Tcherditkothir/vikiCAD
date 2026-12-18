#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <set>
#include <string>

#include "cmd/CommandProcessor.h"
#include "cmd/Keymap.h"

using namespace viki;

namespace {

// Writing the file the way Lex would: by hand, from the JSON the app seeds.
QString writeKeymap(const QTemporaryDir& dir, const char* body)
{
    const QString path = dir.path() + QStringLiteral("/keymap.json");
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(body);
    f.close();
    return path;
}

QString writeBindings(const QTemporaryDir& dir, const QJsonArray& bindings)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), 2);
    root.insert(QStringLiteral("bindings"), bindings);
    const QString path = dir.path() + QStringLiteral("/keymap.json");
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(root).toJson());
    f.close();
    return path;
}

QJsonObject entry(const char* action, const char* key)
{
    QJsonObject o;
    o.insert(QStringLiteral("action"), QString::fromLatin1(action));
    o.insert(QStringLiteral("key"), QString::fromLatin1(key));
    return o;
}

} // namespace

// ------------------------------------------------------------- the table itself

TEST_CASE("keymap: every shipped binding names its Altium page, and no two share a chord",
         "[keymap][e6]")
{
    const Keymap map = Keymap::builtin();
    REQUIRE(map.bindings().size() > 20);

    int bound = 0;
    int gaps = 0;
    std::set<std::string> chords;
    for (const KeyBinding& b : map.bindings()) {
        CHECK_FALSE(b.action.isEmpty());
        CHECK_FALSE(b.label.isEmpty());
        CHECK_FALSE(b.altiumChord.isEmpty());
        // The card is explicit: the reference list is read from the documentation,
        // not recalled. A row without a URL is a row nobody can check.
        CHECK(b.source.startsWith(QStringLiteral("https://www.altium.com/documentation/")));
        if (b.status == KeyStatus::Gap) {
            ++gaps;
            CHECK(b.chord.isEmpty());
            // An écart is documented, never silent: it has to say WHY.
            CHECK_FALSE(b.note.isEmpty());
            continue;
        }
        REQUIRE_FALSE(b.chord.isEmpty());
        ++bound;
        const bool fresh = chords.insert(b.chord.toStdString()).second;
        INFO("chord " << b.chord.toStdString() << " claimed twice");
        CHECK(fresh);
    }
    CHECK(bound >= 20);
    CHECK(gaps >= 8); // the écarts are part of the deliverable, not an omission
    CHECK(map.issues().empty());
}

TEST_CASE("keymap: chords are read from the spellings Altium and a human actually write",
         "[keymap][e6]")
{
    CHECK(keymapChord(QStringLiteral("Ctrl+z")) == QLatin1String("Ctrl+Z"));
    CHECK(keymapChord(QStringLiteral("shift + spacebar")) == QLatin1String("Shift+Space"));
    CHECK(keymapChord(QStringLiteral("Space")) == QLatin1String("Space"));
    CHECK(keymapChord(QStringLiteral("Esc")) == QLatin1String("Esc"));
    CHECK(keymapChord(QStringLiteral("Escape")) == QLatin1String("Esc"));
    CHECK(keymapChord(QStringLiteral("Backspace")) == QLatin1String("Backspace"));
    CHECK(keymapChord(QStringLiteral("Ctrl+Shift+W")) == QLatin1String("Ctrl+Shift+W"));
    CHECK(keymapChord(QStringLiteral("F7")) == QLatin1String("F7"));
    // The numeric keypad is a different key, and Qt cannot put it in a QKeySequence:
    // the canonical form keeps it explicit so the canvas can match it on the event.
    CHECK(keymapChord(QStringLiteral("Keypad +")) == QLatin1String("Numpad+"));
    CHECK(keymapChord(QStringLiteral("numpad -")) == QLatin1String("Numpad-"));
    CHECK(keymapChord(QStringLiteral("num*")) == QLatin1String("Numpad*"));
    CHECK(keymapChord(QStringLiteral("Ctrl++")) == QLatin1String("Ctrl++"));
    // Refused, not guessed: a modifier with no key is not a combination.
    CHECK(keymapChord(QStringLiteral("Ctrl+Shift")).isEmpty());
    CHECK(keymapChord(QStringLiteral("Hyper+W")).isEmpty());
    CHECK(keymapChord(QStringLiteral("")).isEmpty());
}

// ------------------------------------------------------------- loading a file

TEST_CASE("keymap: two actions on one combination are refused BY NAME, and neither stays bound",
         "[keymap][e6]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QJsonArray bindings;
    bindings.append(entry("pcb.route.back", "Ctrl+L"));
    bindings.append(entry("pcb.route.corner", "Ctrl+L"));
    const QString path = writeBindings(dir, bindings);

    Keymap map = Keymap::builtin();
    CHECK_FALSE(map.loadFile(path)); // a file that loses a key is not a success

    // THREE actions end up on Ctrl+L: the two the file asked for and the one that
    // already owned it. The error has to name them, and none of them may keep it:
    // "last one wins" is how a key silently stops working.
    REQUIRE(map.issues().size() == 1);
    const KeymapIssue& issue = map.issues().front();
    CHECK(issue.kind == QLatin1String("collision"));
    CHECK(issue.chord == QLatin1String("Ctrl+L"));
    CHECK(issue.text.contains(QStringLiteral("Ctrl+L")));
    CHECK(issue.text.contains(QStringLiteral("pcb.route.back")));
    CHECK(issue.text.contains(QStringLiteral("pcb.route.corner")));
    CHECK(issue.text.contains(QStringLiteral("pcb.route.layer.choose")));
    CHECK(issue.text.contains(QStringLiteral("fire NEITHER")));

    CHECK(map.byChord(QStringLiteral("Ctrl+L")) == nullptr);
    CHECK(map.find(QStringLiteral("pcb.route.back"))->chord.isEmpty());
    CHECK(map.find(QStringLiteral("pcb.route.corner"))->chord.isEmpty());
    CHECK(map.find(QStringLiteral("pcb.route.layer.choose"))->chord.isEmpty());
    // ... and the rest of the table is untouched: one bad pair does not disarm the app.
    CHECK(map.find(QStringLiteral("pcb.route.width"))->chord == QLatin1String("Shift+W"));
}

TEST_CASE("keymap: a file rebinds, unbinds, and refuses what it does not know",
         "[keymap][e6]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    SECTION("a rebind applies and is visible to byChord")
    {
        QJsonArray bindings;
        bindings.append(entry("pcb.route.width", "Ctrl+Alt+W"));
        bindings.append(entry("pcb.route.props", "")); // "" = I do not want this one
        Keymap map = Keymap::builtin();
        CHECK(map.loadFile(writeBindings(dir, bindings)));
        CHECK(map.find(QStringLiteral("pcb.route.width"))->chord
              == QLatin1String("Ctrl+Alt+W"));
        CHECK(map.byChord(QStringLiteral("Shift+W")) == nullptr);
        CHECK(map.find(QStringLiteral("pcb.route.props"))->chord.isEmpty());
        CHECK(map.issues().empty());
    }

    SECTION("an action the table does not carry is named, not invented")
    {
        QJsonArray bindings;
        bindings.append(entry("pcb.autoroute", "Ctrl+Alt+R"));
        Keymap map = Keymap::builtin();
        CHECK_FALSE(map.loadFile(writeBindings(dir, bindings)));
        REQUIRE(map.issues().size() == 1);
        CHECK(map.issues().front().kind == QLatin1String("unknown-action"));
        CHECK(map.issues().front().text.contains(QStringLiteral("pcb.autoroute")));
    }

    SECTION("an unreadable combination is named with the text that was written")
    {
        QJsonArray bindings;
        bindings.append(entry("pcb.route.width", "Ctrl+Banana"));
        Keymap map = Keymap::builtin();
        CHECK_FALSE(map.loadFile(writeBindings(dir, bindings)));
        REQUIRE(map.issues().size() == 1);
        CHECK(map.issues().front().kind == QLatin1String("bad-key"));
        CHECK(map.issues().front().text.contains(QStringLiteral("Ctrl+Banana")));
        CHECK(map.find(QStringLiteral("pcb.route.width"))->chord == QLatin1String("Shift+W"));
    }

    SECTION("a standard key owned by the menu cannot be stolen")
    {
        QJsonArray bindings;
        bindings.append(entry("editor.undo", "Ctrl+Shift+U"));
        Keymap map = Keymap::builtin();
        CHECK_FALSE(map.loadFile(writeBindings(dir, bindings)));
        REQUIRE(map.issues().size() == 1);
        CHECK(map.issues().front().kind == QLatin1String("not-editable"));
        CHECK(map.issues().front().text.contains(QStringLiteral("editor.undo")));
        CHECK(map.find(QStringLiteral("editor.undo"))->chord == QLatin1String("Ctrl+Z"));
    }

    SECTION("the file the app seeds is a clean file")
    {
        // The seeded keymap is what Lex opens to edit: if loading it produced an
        // error, the first thing he would see is a complaint about our own file.
        const QString path = dir.path() + QStringLiteral("/seeded.json");
        QFile out(path);
        REQUIRE(out.open(QIODevice::WriteOnly));
        out.write(Keymap::builtin().toJson().toUtf8());
        out.close();
        Keymap map = Keymap::builtin();
        CHECK(map.loadFile(path));
        CHECK(map.issues().empty());
        CHECK(map.boundCount() == Keymap::builtin().boundCount());
    }

    SECTION("a file that cannot be parsed leaves the built-in table standing")
    {
        const QString path = writeKeymap(dir, "{ not json ");
        Keymap map = Keymap::builtin();
        CHECK_FALSE(map.loadFile(path));
        CHECK(map.issues().front().kind == QLatin1String("not-editable"));
        CHECK(map.boundCount() == Keymap::builtin().boundCount());
    }
}

// ------------------------------------------------------------- the KEYS read-out

TEST_CASE("KEYS prints the table, names the action, and carries the load errors",
         "[keymap][e6][cmd]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QJsonArray bindings;
    bindings.append(entry("pcb.route.back", "Ctrl+L"));
    bindings.append(entry("pcb.route.corner", "Ctrl+L"));
    const QString path = writeBindings(dir, bindings);
    Keymap::setActivePath(path);

    Document doc;
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);
    auto said = [&ctx](const QString& needle) {
        for (const QString& m : ctx.messages())
            if (m.contains(needle))
                return true;
        return false;
    };

    const auto r = processor.submit(QStringLiteral("KEYS"), /*strict=*/true);
    CHECK(r.ok);
    CHECK(said(QStringLiteral("keymap:")));
    CHECK(said(QStringLiteral("action(s)")));
    // A shortcut Lex cannot find is a shortcut he does not have: the table names
    // every binding, and the collision is in the answer, not in a log file.
    CHECK(said(QStringLiteral("pcb.route.width")));
    CHECK(said(QStringLiteral("Shift+W")));
    CHECK(said(QStringLiteral("is claimed by")));
    CHECK(said(QStringLiteral("pcb.route.corner")));

    ctx.clearMessages();
    const auto one = processor.submit(QStringLiteral("KEYS pcb.route.corner"), /*strict=*/true);
    CHECK(one.ok);
    CHECK(said(QStringLiteral("Cycle the corner mode")));
    CHECK(said(QStringLiteral("https://www.altium.com/documentation/")));
    CHECK(said(QStringLiteral("Shift+Spacebar")));

    // And an action that does not exist is refused by name instead of printing nothing.
    ctx.clearMessages();
    CHECK_FALSE(processor.submit(QStringLiteral("KEYS pcb.nope"), /*strict=*/true).pending);
    CHECK(said(QStringLiteral("no action named")));

    Keymap::setActivePath(QString());
}

// ------------------------------------------------- Passerelle dock (t_7076f11d)

namespace {
// A ViewHook whose only wired operation is the dock request: headless commands
// prove the PASSERELLE command asks the view for the dock and nothing else.
struct DockHook : ViewHook {
    QString requested;
    void zoomExtents() override {}
    bool showDock(const QString& id) override
    {
        requested = id;
        return true;
    }
};
} // namespace

TEST_CASE("PASSERELLE asks the view for the agent dock and names a headless refusal",
         "[keymap][e6][cmd]")
{
    Keymap::setActivePath(QString());
    const Keymap map = Keymap::builtin();
    const KeyBinding* row = map.find(QStringLiteral("view.passerelle"));
    REQUIRE(row != nullptr);
    CHECK(row->chord == QLatin1String("Ctrl+Shift+P"));
    CHECK(row->status == KeyStatus::Implemented);
    CHECK(row->group == QLatin1String("View"));
    CHECK(row->installedBy == QLatin1String("mainwindow"));

    // With a view: the hook receives "passerelle" and the command says so; no
    // document change, so the digest before and after is the same empty one.
    {
        Document doc;
        SelectionSet selection;
        DockHook hook;
        CommandContext ctx(doc, selection, &hook);
        CommandProcessor processor(ctx);
        registerBuiltinCommands(processor);
        ctx.clearMessages();
        const auto r = processor.submit(QStringLiteral("PASSERELLE"), /*strict=*/true);
        CHECK(r.ok);
        CHECK(hook.requested == QLatin1String("passerelle"));
        bool said = false;
        for (const QString& m : ctx.messages())
            if (m.contains(QStringLiteral("Passerelle dock raised")))
                said = true;
        CHECK(said);
        CHECK(doc.entityCount() == 0);
    }
    // Headless (no ViewHook): the refusal is NAMED — never a silent no-op.
    {
        Document doc;
        SelectionSet selection;
        CommandContext ctx(doc, selection, nullptr);
        CommandProcessor processor(ctx);
        registerBuiltinCommands(processor);
        ctx.clearMessages();
        processor.submit(QStringLiteral("PASSERELLE"), /*strict=*/true);
        bool named = false;
        for (const QString& m : ctx.messages())
            if (m.contains(QStringLiteral("no window is attached")))
                named = true;
        CHECK(named);
    }
}
