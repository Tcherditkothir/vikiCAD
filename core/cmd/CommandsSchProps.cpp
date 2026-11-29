#include "CommandProcessor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "sch/Annotate.h"
#include "sch/Props.h"

// S3.3 — annotation and the electrical properties of a selection.
//
//   ANNOTATE [PREFIX=R] [DRY]   stable annotation; duplicates resolved, existing
//                               designators never moved (see sch/Annotate.h)
//   SCHPROPS [JSON]             what the properties dock shows for the selection:
//                               type, value, footprint, net, net class, rule
//   SETPROP <field> <value>     one field on every selected component, in ONE
//                               transaction (a single ctrl+z takes it back)
//
// All three live in the single CommandProcessor, so the CLI `--exec`, the IPC
// `connect exec` and the GUI command line do the same thing — and the panel
// calls the same sch:: functions, so the dock cannot disagree with the CLI.

namespace viki {
namespace {

QStringList tokensOf(const InputValue& v)
{
    if (v.kind == InputValue::Kind::Text)
        return v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return {};
}

QString stripDashes(QString s)
{
    while (s.startsWith(QLatin1String("--")))
        s.remove(0, 2);
    return s;
}

class AnnotateCommand : public Command {
public:
    const char* name() const override { return "ANNOTATE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Options (ENTER = annotate the sheet):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        sch::AnnotateOptions opt;
        for (const QString& token : tokensOf(v)) {
            const QString t = stripDashes(token);
            if (t.compare(QLatin1String("DRY"), Qt::CaseInsensitive) == 0) {
                opt.dryRun = true;
                continue;
            }
            if (t.startsWith(QLatin1String("PREFIX="), Qt::CaseInsensitive)) {
                opt.prefix = t.mid(7).trimmed().toUpper();
                continue;
            }
            ctx.info(QStringLiteral("ANNOTATE: unknown option '%1' (PREFIX=<letters>, DRY)")
                         .arg(token));
            return Step::cancelled();
        }

        const sch::AnnotateResult r = sch::annotate(ctx.doc(), opt);
        for (const QString& note : r.notes)
            ctx.info(note);
        if (!r.ok)
            return Step::cancelled();
        return Step::done();
    }
};

class SchPropsCommand : public Command {
public:
    const char* name() const override { return "SCHPROPS"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text, QStringLiteral("Mode (ENTER = text, JSON):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        bool json = false;
        for (const QString& token : tokensOf(v))
            if (stripDashes(token).compare(QLatin1String("JSON"), Qt::CaseInsensitive) == 0)
                json = true;

        std::vector<EntityId> ids(ctx.selection().ids().begin(), ctx.selection().ids().end());
        // No selection: the whole sheet, so `SCHPROPS` is also the report of what
        // the sheet holds (and the CLI can ask it without a SELECT).
        const bool whole = ids.empty();
        if (whole)
            ids.assign(ctx.doc().drawOrder().begin(), ctx.doc().drawOrder().end());

        const sch::SchPropSet set = sch::readSchProps(ctx.doc(), ids);

        if (json) {
            QJsonObject root;
            root.insert(QStringLiteral("scope"), whole ? QStringLiteral("sheet")
                                                       : QStringLiteral("selection"));
            root.insert(QStringLiteral("components"), int(set.items.size()));
            root.insert(QStringLiteral("skipped"), set.skipped);
            root.insert(QStringLiteral("design_model"), set.hasDesign);
            QJsonArray comps;
            for (const sch::ComponentProps& c : set.items) {
                QJsonObject o;
                o.insert(QStringLiteral("id"), qlonglong(c.id));
                o.insert(QStringLiteral("symbol"), c.symbol);
                o.insert(QStringLiteral("designator"), c.designator);
                o.insert(QStringLiteral("value"), c.value);
                o.insert(QStringLiteral("footprint"), c.footprint);
                o.insert(QStringLiteral("pins"), c.pins);
                o.insert(QStringLiteral("net"), c.net);
                o.insert(QStringLiteral("net_class"), c.netClass);
                o.insert(QStringLiteral("rule_kind"), c.ruleKind);
                o.insert(QStringLiteral("rule"), c.ruleName);
                if (!c.ruleNote.isEmpty())
                    o.insert(QStringLiteral("rule_note"), c.ruleNote);
                comps.append(o);
            }
            root.insert(QStringLiteral("items"), comps);
            ctx.info(QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
            return Step::done();
        }

        ctx.info(QStringLiteral("SCHPROPS: %1 component(s)%2, design model %3")
                     .arg(set.items.size())
                     .arg(whole ? QStringLiteral(" on the sheet") : QStringLiteral(" selected"))
                     .arg(set.hasDesign ? QStringLiteral("present (S6)")
                                        : QStringLiteral("absent")));
        for (const sch::ComponentProps& c : set.items) {
            QString line = QStringLiteral("  %1 %2 = \"%3\"")
                               .arg(c.designator.isEmpty() ? QStringLiteral("<none>")
                                                           : c.designator,
                                    c.symbol, c.value);
            if (!c.footprint.isEmpty())
                line += QStringLiteral(" fp=\"%1\"").arg(c.footprint);
            line += QStringLiteral(" pins=%1").arg(c.pins);
            if (!c.net.isEmpty())
                line += QStringLiteral(" net=%1").arg(c.net);
            if (!c.netClass.isEmpty())
                line += QStringLiteral(" class=%1").arg(c.netClass);
            if (!c.ruleName.isEmpty())
                line += QStringLiteral(" rule=%1(%2)").arg(c.ruleKind, c.ruleName);
            ctx.info(line);
            if (!c.ruleNote.isEmpty())
                ctx.info(QStringLiteral("     ! %1").arg(c.ruleNote));
        }
        if (set.skipped > 0)
            ctx.info(QStringLiteral("  (%1 selected object(s) are not components)")
                         .arg(set.skipped));
        return Step::done();
    }
};

class SetPropCommand : public Command {
public:
    const char* name() const override { return "SETPROP"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Field and value (value|designator|footprint <text>):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        const QStringList toks = tokensOf(v);
        if (toks.size() < 2) {
            ctx.info(QStringLiteral("SETPROP: give a field and a value "
                                    "(value|designator|footprint <text>)"));
            return Step::cancelled();
        }
        sch::SchField field;
        if (!sch::schFieldFromName(toks.front(), &field)) {
            ctx.info(QStringLiteral("SETPROP: unknown field '%1' "
                                    "(value|designator|footprint)").arg(toks.front()));
            return Step::cancelled();
        }
        QStringList rest = toks.mid(1);
        const QString value = rest.join(QLatin1Char(' '));

        std::vector<EntityId> ids(ctx.selection().ids().begin(), ctx.selection().ids().end());
        if (ids.empty()) {
            ctx.info(QStringLiteral("SETPROP: nothing is selected — SELECT the components "
                                    "first (a group edit is one transaction)"));
            return Step::cancelled();
        }

        const sch::SchPropEdit r = sch::setSchProp(ctx.doc(), ids, field, value);
        for (const QString& note : r.notes)
            ctx.info(note);
        if (!r.ok) {
            if (!r.error.isEmpty())
                ctx.info(QStringLiteral("SETPROP: %1").arg(r.error));
            return Step::cancelled();
        }
        return Step::done();
    }
};

std::unique_ptr<Command> makeAnnotate()
{
    return std::make_unique<AnnotateCommand>();
}
std::unique_ptr<Command> makeSchProps()
{
    return std::make_unique<SchPropsCommand>();
}
std::unique_ptr<Command> makeSetProp()
{
    return std::make_unique<SetPropCommand>();
}

} // namespace

void registerSchPropsCommands(CommandProcessor& p)
{
    p.registerCommand(&makeAnnotate);
    p.registerCommand(&makeSchProps);
    p.registerCommand(&makeSetProp);
}

} // namespace viki
