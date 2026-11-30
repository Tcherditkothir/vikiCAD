#include "CommandProcessor.h"

#include <algorithm>
#include <vector>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "query/Mask.h"
#include "query/Query.h"

// QUERY — the filter language of M4 (Altium's PCB/SCH Filter, F12), driven from
// the one command processor so the GUI bar, the script runner, the IPC server
// and the headless CLI all run the same engine (core/query).
//
//   QUERY <expr>                 run and report (count + the ids as JSON)
//   QUERY SELECT <expr>          replace the selection with the matches
//   QUERY DESELECT <expr>        take the matches out of the selection
//   QUERY ZOOM <expr>            frame the matches
//   QUERY MASK <expr>            dim everything the expression MATCHES and lock it
//   QUERY FILTER <expr>          the FILTER of Altium's F12: everything that does
//                                NOT match is dimmed and locked, and the matches
//                                become the selection (one gesture, reversible
//                                with QUERY UNMASK)
//   QUERY UNMASK                 lift the mask
//   QUERY MASKSTATE              what is masked + the visibility digest
//   QUERY USING SELECTED <expr>  run <expr> INSIDE the current selection — the
//                                composition Altium has (a result feeds the
//                                next query)
//   QUERY OBJECTS <expr>         the full per-object JSON (not just the ids)
//   QUERY PREDICATES             the Query Helper's list, headless
//   QUERY HISTORY                this session's expressions, most recent last
//   QUERY FAV ADD <name>         name the last expression
//   QUERY FAV LIST               session favourites + the document's saved ones
//   QUERY FAV <name>             replay a favourite
//   QUERY SAVE                   write the favourites into the document (.vkd)
//
// A syntax error is reported with its POSITION and its TOKEN (see
// query::Diag::toString) and never runs anything: a filter you cannot debug is
// not a filter.
namespace viki {
namespace {

QString compactJson(const QJsonObject& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString idsJson(const std::vector<query::Match>& matches)
{
    QJsonArray ids;
    for (const query::Match& m : matches)
        ids.append(double(m.id));
    return QString::fromUtf8(QJsonDocument(ids).toJson(QJsonDocument::Compact));
}

class QueryCommand : public Command {
public:
    const char* name() const override { return "QUERY"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("Query [SELECT|DESELECT|ZOOM|MASK|UNMASK|MASKSTATE|USING SELECTED|"
                           "OBJECTS|PREDICATES|HISTORY|FAV …|SAVE] <expression>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::Finish)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text)
            return Step::cancelled();

        QString text = v.text.trimmed();
        if (text.isEmpty()) {
            ctx.info(QStringLiteral("QUERY: give an expression, e.g. IsPad And InNet('GND')"));
            return Step::cancelled();
        }

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString head = words.value(0).toUpper();
        static const QStringList kActions = {
            QStringLiteral("SELECT"),    QStringLiteral("DESELECT"),  QStringLiteral("ZOOM"),
            QStringLiteral("MASK"),      QStringLiteral("FILTER"),    QStringLiteral("UNMASK"),
            QStringLiteral("MASKSTATE"),
            QStringLiteral("USING"),     QStringLiteral("OBJECTS"),   QStringLiteral("PREDICATES"),
            QStringLiteral("HISTORY"),   QStringLiteral("FAV"),       QStringLiteral("SAVE"),
        };
        const bool isAction = kActions.contains(head);
        if (isAction)
            words.removeFirst();

        if (head == QLatin1String("PREDICATES"))
            return predicates(ctx);
        if (head == QLatin1String("HISTORY"))
            return history(ctx);
        if (head == QLatin1String("MASKSTATE"))
            return maskState(ctx);
        if (head == QLatin1String("UNMASK"))
            return unmask(ctx);
        if (head == QLatin1String("SAVE"))
            return save(ctx);
        if (head == QLatin1String("FAV"))
            return favourites(ctx, words);

        // USING SELECTED <expr> — the composition. Anything else after USING is
        // a mistake worth naming, not a silent fallback to "all".
        const std::vector<EntityId>* scope = nullptr;
        std::vector<EntityId> scopeIds;
        if (head == QLatin1String("USING")) {
            const QString what = words.value(0).toUpper();
            if (what != QLatin1String("SELECTED") && what != QLatin1String("SELECTION")) {
                ctx.info(QStringLiteral("QUERY USING: only 'SELECTED' is a scope (got '%1') — "
                                        "select what you want to filter inside first")
                             .arg(words.value(0)));
                return Step::cancelled();
            }
            words.removeFirst();
            scopeIds = ctx.selection().ids();
            if (scopeIds.empty()) {
                ctx.info(QStringLiteral("QUERY USING SELECTED: the selection is empty — run "
                                        "QUERY SELECT first, then filter inside it"));
                return Step::cancelled();
            }
            scope = &scopeIds;
        }

        const QString expression = words.join(QLatin1Char(' ')).trimmed();
        if (expression.isEmpty()) {
            ctx.info(QStringLiteral("QUERY: %1 needs an expression").arg(head));
            return Step::cancelled();
        }

        const query::Parsed parsed = query::parse(expression);
        if (!parsed.ok()) {
            // Never remembered, never run: a broken filter must not pollute the
            // history or the selection.
            ctx.info(parsed.error.toString());
            return Step::cancelled();
        }
        ctx.queryState().session.remember(expression);

        const query::Result r = query::run(ctx.doc(), parsed, query::Domain::Auto, scope);
        if (!r.ok) {
            ctx.info(r.error.toString());
            return Step::cancelled();
        }

        if (head == QLatin1String("SELECT"))
            return select(ctx, r);
        if (head == QLatin1String("DESELECT"))
            return deselect(ctx, r);
        if (head == QLatin1String("ZOOM"))
            return zoom(ctx, r);
        if (head == QLatin1String("MASK"))
            return applyMask(ctx, r);
        if (head == QLatin1String("FILTER"))
            return applyFilter(ctx, r);
        if (head == QLatin1String("OBJECTS")) {
            QJsonObject out = query::resultToJson(r);
            out.insert(QStringLiteral("scope"),
                       scope != nullptr ? QStringLiteral("selection") : QStringLiteral("document"));
            ctx.info(compactJson(out));
            ctx.info(query::resultToText(r).split(QLatin1Char('\n')).value(0));
            return Step::done();
        }

        // Plain listing: the count, then the ids as JSON — the machine-readable
        // half of every proof in the DEVLOG.
        ctx.info(query::resultToText(r));
        ctx.info(idsJson(r.matches));
        return Step::done();
    }

private:
    static Step select(CommandContext& ctx, const query::Result& r)
    {
        ctx.selection().clear();
        int locked = 0;
        for (const query::Match& m : r.matches) {
            if (!ctx.mask().editable(m.id)) {
                ++locked;
                continue;
            }
            ctx.selection().add(m.id);
        }
        ctx.info(QStringLiteral("%1 object(s) match, %2 selected")
                     .arg(r.matches.size())
                     .arg(ctx.selection().size()));
        if (locked > 0)
            ctx.info(QStringLiteral("%1 masked object(s) left out — a mask makes them "
                                    "non-editable (QUERY UNMASK lifts it)")
                         .arg(locked));
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));
        return Step::done();
    }

    static Step deselect(CommandContext& ctx, const query::Result& r)
    {
        int removed = 0;
        for (const query::Match& m : r.matches)
            if (ctx.selection().contains(m.id)) {
                ctx.selection().remove(m.id);
                ++removed;
            }
        ctx.info(QStringLiteral("%1 object(s) match, %2 removed from the selection (%3 left)")
                     .arg(r.matches.size())
                     .arg(removed)
                     .arg(ctx.selection().size()));
        return Step::done();
    }

    static Step zoom(CommandContext& ctx, const query::Result& r)
    {
        if (r.matches.empty()) {
            ctx.info(QStringLiteral("0 object(s) match — nothing to frame"));
            return Step::done();
        }
        BBox2d box;
        for (const query::Match& m : r.matches)
            box.expand(m.bounds);
        if (ctx.view())
            ctx.view()->zoomWindow(box);
        ctx.info(QStringLiteral("%1 object(s) match; framed x %2..%3 · y %4..%5")
                     .arg(r.matches.size())
                     .arg(box.min.x)
                     .arg(box.max.x)
                     .arg(box.min.y)
                     .arg(box.max.y));
        return Step::done();
    }

    static Step applyMask(CommandContext& ctx, const query::Result& r)
    {
        const QString before = query::visibilityDigest(ctx.doc(), ctx.mask());
        std::vector<EntityId> ids;
        ids.reserve(r.matches.size());
        for (const query::Match& m : r.matches)
            ids.push_back(m.id);
        ctx.mask().set(std::move(ids));
        const QString after = query::visibilityDigest(ctx.doc(), ctx.mask());
        ctx.info(QStringLiteral("mask: %1 object(s) dimmed to non-editable · visibility digest %2 "
                                "→ %3")
                     .arg(ctx.mask().size())
                     .arg(before.left(16), after.left(16)));
        return Step::done();
    }

    // Altium's F12 filter, in one gesture: the MATCHES become the selection and
    // everything else is dimmed AND locked (the complement of the result over
    // the whole entity table — the same universe the query addresses). Lifting
    // it with QUERY UNMASK brings the visibility digest back to where it was,
    // which is exactly the round trip the M4 mask promises.
    static Step applyFilter(CommandContext& ctx, const query::Result& r)
    {
        const QString before = query::visibilityDigest(ctx.doc(), ctx.mask());
        std::vector<EntityId> matched;
        matched.reserve(r.matches.size());
        for (const query::Match& m : r.matches)
            matched.push_back(m.id);
        std::sort(matched.begin(), matched.end());
        std::vector<EntityId> rest;
        rest.reserve(ctx.doc().entityCount());
        for (const EntityId id : ctx.doc().drawOrder())
            if (!std::binary_search(matched.begin(), matched.end(), id))
                rest.push_back(id);
        const size_t matchedCount = matched.size();
        ctx.mask().set(std::move(rest));
        // Select AFTER masking: the matches are the only editable objects, so
        // SELECT's own mask guard cannot drop any of them.
        ctx.selection().clear();
        for (const EntityId id : matched)
            ctx.selection().add(id);
        const QString after = query::visibilityDigest(ctx.doc(), ctx.mask());
        ctx.info(QStringLiteral("filter: %1 object(s) match and are selected · %2 dimmed to "
                                "non-editable · visibility digest %3 → %4")
                     .arg(matchedCount)
                     .arg(ctx.mask().size())
                     .arg(before.left(16), after.left(16)));
        if (matchedCount == 0)
            ctx.info(QStringLiteral("  0 object(s) match — the whole drawing is now dimmed and "
                                    "locked (QUERY UNMASK lifts it)"));
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));
        return Step::done();
    }

    static Step unmask(CommandContext& ctx)
    {
        const QString before = query::visibilityDigest(ctx.doc(), ctx.mask());
        const size_t was = ctx.mask().size();
        ctx.mask().clear();
        const QString after = query::visibilityDigest(ctx.doc(), ctx.mask());
        ctx.info(QStringLiteral("mask lifted (%1 object(s)) · visibility digest %2 → %3")
                     .arg(was)
                     .arg(before.left(16), after.left(16)));
        return Step::done();
    }

    static Step maskState(CommandContext& ctx)
    {
        const QString digest = query::visibilityDigest(ctx.doc(), ctx.mask());
        ctx.info(QStringLiteral("mask: %1 object(s) · visibility digest %2")
                     .arg(ctx.mask().size())
                     .arg(digest));
        if (!ctx.mask().isEmpty())
            ctx.info(QStringLiteral("masked ids: %1")
                         .arg([&] {
                             std::vector<query::Match> ms;
                             ms.reserve(ctx.mask().ids().size());
                             for (const EntityId id : ctx.mask().ids()) {
                                 query::Match m;
                                 m.id = id;
                                 ms.push_back(m);
                             }
                             return idsJson(ms);
                         }()));
        return Step::done();
    }

    static Step predicates(CommandContext& ctx)
    {
        for (const query::PredicateInfo& p : query::predicateCatalogue()) {
            const QString signature =
                p.arity == 0 ? p.name : QStringLiteral("%1(%2)").arg(p.name, [&] {
                    QStringList args;
                    for (int i = 0; i < p.arity; ++i)
                        args << (p.name == QLatin1String("WithinRect") || p.name == QLatin1String("Like")
                                     ? QStringLiteral("…")
                                     : QStringLiteral("'…'"));
                    return args.join(QStringLiteral(", "));
                }());
            ctx.info(QStringLiteral("%1  [%2]  %3").arg(signature, p.domain, p.help));
        }
        return Step::done();
    }

    static Step history(CommandContext& ctx)
    {
        const query::Session& s = ctx.queryState().session;
        if (s.history.isEmpty()) {
            ctx.info(QStringLiteral("history: empty — every expression you run is recorded here"));
            return Step::done();
        }
        int i = 0;
        for (const QString& e : s.history)
            ctx.info(QStringLiteral("  %1  %2").arg(++i).arg(e));
        return Step::done();
    }

    // The document's saved queries, as a name -> expression object.
    static QJsonObject savedOf(CommandContext& ctx)
    {
        return ctx.doc().savedQueries().value(QStringLiteral("queries")).toObject();
    }

    static Step favourites(CommandContext& ctx, const QStringList& words)
    {
        query::Session& s = ctx.queryState().session;
        const QString sub = words.value(0).toUpper();
        if (sub == QLatin1String("ADD")) {
            const QString name = words.value(1).trimmed();
            if (name.isEmpty()) {
                ctx.info(QStringLiteral("QUERY FAV ADD <name>: name the last expression"));
                return Step::cancelled();
            }
            if (s.lastExpression.isEmpty()) {
                ctx.info(QStringLiteral("QUERY FAV ADD: no expression has been run yet"));
                return Step::cancelled();
            }
            s.favourites[name] = s.lastExpression;
            ctx.info(QStringLiteral("favourite '%1' = %2").arg(name, s.lastExpression));
            return Step::done();
        }
        if (sub == QLatin1String("LIST") || words.isEmpty()) {
            const QJsonObject saved = savedOf(ctx);
            if (s.favourites.empty() && saved.isEmpty()) {
                ctx.info(QStringLiteral("no favourites — QUERY FAV ADD <name> names the last "
                                        "expression, QUERY SAVE writes them into the document"));
                return Step::done();
            }
            for (const auto& [name, expr] : s.favourites)
                ctx.info(QStringLiteral("  %1 = %2  (session)").arg(name, expr));
            for (auto it = saved.begin(); it != saved.end(); ++it)
                ctx.info(QStringLiteral("  %1 = %2  (document)").arg(it.key(), it.value().toString()));
            return Step::done();
        }
        // FAV <name> — replay. Session first, then what the document carries.
        const QString name = words.join(QLatin1Char(' ')).trimmed();
        QString expression = s.favourites.count(name) ? s.favourites.at(name) : QString();
        if (expression.isEmpty())
            expression = savedOf(ctx).value(name).toString();
        if (expression.isEmpty()) {
            ctx.info(QStringLiteral("no favourite named '%1' — QUERY FAV LIST shows the names")
                         .arg(name));
            return Step::cancelled();
        }
        const query::Parsed parsed = query::parse(expression);
        if (!parsed.ok()) {
            ctx.info(QStringLiteral("favourite '%1' is broken: %2")
                         .arg(name, parsed.error.toString()));
            return Step::cancelled();
        }
        s.remember(expression);
        const query::Result r = query::run(ctx.doc(), parsed, query::Domain::Auto, nullptr);
        ctx.info(query::resultToText(r));
        ctx.info(idsJson(r.matches));
        return Step::done();
    }

    // The one piece of query state that belongs to the DOCUMENT: a named set of
    // filters travels with the .vkd (direct meta edit, not journaled — the same
    // v1 choice as layers and the design model).
    static Step save(CommandContext& ctx)
    {
        query::Session& s = ctx.queryState().session;
        if (s.favourites.empty()) {
            ctx.info(QStringLiteral("QUERY SAVE: no session favourite to write — QUERY FAV ADD "
                                    "<name> first"));
            return Step::cancelled();
        }
        QJsonObject queries = savedOf(ctx);
        for (const auto& [name, expr] : s.favourites)
            queries.insert(name, expr);
        QJsonObject root;
        root.insert(QStringLiteral("queries"), queries);
        root.insert(QStringLiteral("version"), 1);
        ctx.doc().setSavedQueries(root);
        ctx.info(QStringLiteral("%1 quer%2 saved in the document (%3 total) — use --save to "
                                "write the .vkd")
                     .arg(s.favourites.size())
                     .arg(s.favourites.size() == 1 ? QStringLiteral("y") : QStringLiteral("ies"))
                     .arg(queries.size()));
        return Step::done();
    }
};

} // namespace

void registerQueryCommands(CommandProcessor& p)
{
    p.registerCommand([] { return std::unique_ptr<Command>(new QueryCommand()); },
                      {QStringLiteral("FILTER")});
}

} // namespace viki
