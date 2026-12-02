#include "Command.h"
#include "CommandProcessor.h"
#include "Keymap.h"

namespace viki {

// E6 — KEYS: what the keyboard actually does, and what it refused.
//
//   KEYS              the whole table (chord → action → label, with the Altium
//                     combination it follows) and every issue found at load time
//   KEYS <action>     one row in detail: chord, command, Altium source, note
//   KEYS RELOAD       re-read the keymap file (Lex edits it while the GUI is open)
//
// A keymap whose collisions are only visible in a log nobody reads is a keymap that
// silently loses a key. This command is the read-out: the load errors are part of
// the answer, not a footnote.
class KeysCommand : public Command {
public:
    const char* name() const override { return "KEYS"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("KEYS [<action>|RELOAD]  [blank = the whole table]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString what;
        if (v.kind == InputValue::Kind::Text)
            what = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish) {
            ctx.info(QStringLiteral("KEYS: a blank line, an action name, or RELOAD"));
            return Step::cancelled();
        }

        if (what.compare(QLatin1String("RELOAD"), Qt::CaseInsensitive) == 0) {
            const QString path = Keymap::activePath();
            Keymap::setActivePath(path);
            ctx.info(QStringLiteral("KEYS: re-read %1 — %2")
                         .arg(path.isEmpty() ? QStringLiteral("(built-in table)")
                                             : path,
                              Keymap::active().issues().empty()
                                  ? QStringLiteral("no issue")
                                  : QStringLiteral("%1 issue(s), see KEYS")
                                        .arg(Keymap::active().issues().size())));
            for (const QString& line :
                 Keymap::active().errors())
                ctx.info(QStringLiteral("  ! %1").arg(line));
            return Step::done();
        }

        const Keymap& map = Keymap::active();
        if (what.isEmpty()) {
            for (const QString& line : map.report().split(QLatin1Char('\n')))
                ctx.info(line);
            return Step::done();
        }

        const KeyBinding* b = map.find(what);
        if (!b) {
            ctx.info(QStringLiteral("KEYS: no action named '%1' — run KEYS with no argument "
                                    "to see the table").arg(what));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("%1 — %2").arg(b->action, b->label));
        ctx.info(QStringLiteral("  chord     : %1")
                     .arg(b->chord.isEmpty() ? QStringLiteral("(unbound)")
                                             : b->chord));
        ctx.info(QStringLiteral("  scope     : %1")
                     .arg(b->scope == KeyScope::Route ? QStringLiteral("routing gesture only")
                                                      : QStringLiteral("whole window")));
        // The card that turns a declared gap into a working action has to be readable
        // here: a row that is still a gap says so, one that is implemented says so too,
        // instead of leaving the reader to infer it from a note.
        ctx.info(QStringLiteral("  status    : %1")
                     .arg(b->status == KeyStatus::Gap
                              ? QStringLiteral("gap — Altium has it, vikiCAD does not (see note)")
                              : QStringLiteral("implemented")));
        // An empty command means two different things, and the reader must not
        // have to guess which: a ROUTE-scope row is fed to the running gesture, a
        // WINDOW-installed row (the 2D/3D pane switch) has no command line at all
        // — the window does the work.
        const QString command =
            !b->command.isEmpty()
                ? b->command
                : (b->installedBy == QLatin1String("mainwindow")
                       ? QStringLiteral("(installed by the window — no command line)")
                       : QStringLiteral("(fed to the gesture)"));
        ctx.info(QStringLiteral("  command   : %1").arg(command));
        ctx.info(QStringLiteral("  altium    : %1").arg(b->altiumChord));
        ctx.info(QStringLiteral("  source    : %1").arg(b->source));
        ctx.info(QStringLiteral("  installed : %1").arg(b->installedBy));
        if (!b->note.isEmpty())
            ctx.info(QStringLiteral("  %1: %2")
                         .arg(b->status == KeyStatus::Gap ? QStringLiteral("gap")
                                                          : QStringLiteral("note"),
                              b->note));
        return Step::done();
    }
};

std::unique_ptr<Command> makeKeys() { return std::make_unique<KeysCommand>(); }

void registerKeymapCommands(CommandProcessor& p) { p.registerCommand(&makeKeys); }

} // namespace viki
