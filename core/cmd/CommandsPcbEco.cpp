#include "CommandProcessor.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QStringList>

#include "io/FileOpen.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"
#include "pcb/Eco.h"
#include "pcb/RuleEdit.h"

// ------------------------------------------------------------------ ECODIFF / ECO
//
// M11 — the schematic→board update, in the shape the practitioner asked for
// (verdict of 2026-11-29): ONE ENTRY PER CHANGE, EACH WITH ITS OWN STATUS, and a
// PARTIAL APPLICATION that never trades one change for another.
//
//   ECODIFF [<sch.vkd|.SchDoc>] [JSON] [LIB <file.PcbLib|.IntLib>]
//           [AT <x>,<y> [ROT <deg>]]
//        the diff of the OPEN BOARD against that schematic file, computed and
//        kept in the session; one line per entry with its id, its status and
//        what it will do (or why it cannot). JSON is the machine twin.
//        `ECODIFF` alone recomputes against the file the session already used —
//        and against the library and the placement it already carries.
//
//        LIB is what makes `comp.add` applicable: the pads of a part come from a
//        footprint library (.PcbLib or .IntLib), which no board document carries.
//        AT is where such a part goes: a schematic states no board coordinate, so
//        an entry whose session states none stays refused rather than landing at
//        a convenient origin. Both are SESSION state, like the diff itself.
//
//   ECO                       the session's statuses, reprinted (what was applied,
//                             what was refused and why, what is still pending)
//   ECO JSON                  the same, machine-readable
//   ECO APPLY <id> …          apply those entries — ONE TRANSACTION EACH, so one
//   ECO APPLY ALL             UNDO takes back one entry
//   ECO SKIP <id> … | ALL     drop those entries from the session
//
// The refusal story is the card's third deliverable, and it is the reason the
// entries carry their reason BEFORE any apply: a refused entry never cancels
// the others, it stays in PENDING with its reason written down, and `ECO` shows
// the two side by side.
//
// Nothing here recomputes a diff on its own: the entries come from
// pcb/Eco.h, which is also what the unit tests drive, so the command line and
// the tests cannot see two different ECOS.

namespace viki {
namespace {

QStringList splitWords(const QString& text)
{
    return text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

void printStatus(CommandContext& ctx, const pcb::EcoDiff& diff)
{
    for (const QString& line : pcb::ecoDiffToText(diff).split(QLatin1Char('\n')))
        ctx.info(line);
}

bool requireSession(CommandContext& ctx, pcb::EcoSession** out)
{
    pcb::EcoSession& s = ctx.eco();
    if (!s.valid) {
        ctx.info(QStringLiteral("ECO: no diff in this session — run `ECODIFF <sch.vkd|.SchDoc>` "
                                "first (it is the list of changes the board is missing)"));
        return false;
    }
    *out = &s;
    return true;
}

class EcodiffCommand : public Command {
public:
    const char* name() const override { return "ECODIFF"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("ECODIFF [<sch.vkd|.SchDoc>] [JSON] "
                                         "[LIB <file.PcbLib|.IntLib>] [AT <x>,<y> [ROT <deg>]] "
                                         "<blank = recompute against the session's schematic>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList args;
        if (v.kind == InputValue::Kind::Text)
            args = splitWords(v.text.trimmed());
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QString path;
        bool json = false;
        QString libPath;
        bool havePlacement = false;
        pcb::EcoPlacement placement;
        for (int i = 0; i < args.size(); ++i) {
            const QString& a = args.at(i);
            const QString up = a.toUpper();
            if (up == QLatin1String("JSON")) {
                json = true;
            } else if (up == QLatin1String("LIB")) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("ECODIFF: LIB needs a path — the .PcbLib or .IntLib the "
                                            "added parts' footprints come from"));
                    return Step::cancelled();
                }
                libPath = args.at(++i);
            } else if (up == QLatin1String("AT")) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("ECODIFF: AT needs a point — `AT x,y [ROT deg]`"));
                    return Step::cancelled();
                }
                const QStringList xy =
                    args.at(++i).split(QLatin1Char(','), Qt::SkipEmptyParts);
                bool okX = false, okY = false;
                if (xy.size() == 2) {
                    placement.position.x = xy.at(0).toDouble(&okX);
                    placement.position.y = xy.at(1).toDouble(&okY);
                }
                if (!okX || !okY) {
                    ctx.info(QStringLiteral("ECODIFF: AT '<1>' is not a point — expected x,y in "
                                            "millimetres").arg(xy.join(QLatin1Char(','))));
                    return Step::cancelled();
                }
                placement.stated = havePlacement = true;
            } else if (up == QLatin1String("ROT")) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("ECODIFF: ROT needs an angle in degrees"));
                    return Step::cancelled();
                }
                bool okRot = false;
                placement.rotationDeg = args.at(++i).toDouble(&okRot);
                if (!okRot) {
                    ctx.info(QStringLiteral("ECODIFF: ROT '<1>' is not a number").arg(args.at(i)));
                    return Step::cancelled();
                }
                placement.stated = havePlacement = true;
            } else {
                path = a;
            }
        }

        const pcb::DocSide side = pcb::sideOf(ctx.doc());
        if (side != pcb::DocSide::Board) {
            ctx.info(QStringLiteral("ECODIFF: the open document is a %1, not a board — open the "
                                    ".PcbDoc (the diff is computed FROM the board's own tags)")
                         .arg(QLatin1String(pcb::sideName(side))));
            return Step::cancelled();
        }

        pcb::EcoSession& session = ctx.eco();
        // The library and the placement are SESSION state: naming them once is
        // enough, and a bare `ECODIFF` re-runs the diff against them.
        if (!libPath.isEmpty()) {
            session.geometry = pcb::loadEcoGeometry(libPath);
            if (!session.geometry.loaded)
                ctx.info(QStringLiteral("ECODIFF: the footprint library '%1' could not be read — %2")
                             .arg(libPath, session.geometry.error));
            else
                ctx.info(QStringLiteral("ECODIFF: library '%1' — %2 footprint(s): %3")
                             .arg(libPath)
                             .arg(int(session.geometry.names().size()))
                             .arg(session.geometry.names().join(QLatin1Char(' '))));
        }
        if (havePlacement) {
            session.placement = placement;
            ctx.info(QStringLiteral("ECODIFF: added parts go to %1").arg(session.placement.text()));
        }

        if (path.isEmpty())
            path = session.sheetPath;
        if (path.isEmpty()) {
            ctx.info(QStringLiteral("ECODIFF: name the schematic file (.vkd or .SchDoc) — the board "
                                    "side is the open document"));
            return Step::cancelled();
        }

        OpenFileResult opened = openFileAny(path);
        if (!opened.ok || !opened.document) {
            ctx.info(QStringLiteral("ECODIFF: %1").arg(opened.error));
            return Step::cancelled();
        }
        // The board side must carry the `pcb.*` tags the diff reads, and the
        // sheet side must carry a schematic's — a diff of a board against a
        // board would compare two drawings and call it an update.
        const pcb::DocSide otherSide = pcb::sideOf(*opened.document);
        if (otherSide == pcb::DocSide::Board) {
            ctx.info(QStringLiteral("ECODIFF: %1 is a BOARD, not a schematic").arg(path));
            return Step::cancelled();
        }

        session.diff = pcb::buildEcoDiff(*opened.document, QFileInfo(path).fileName(), ctx.doc(),
                                         QStringLiteral("open board"),
                                         session.geometry.loaded ? &session.geometry : nullptr,
                                         session.placement);
        session.sheetPath = path;
        session.valid = true;

        if (json) {
            ctx.info(QString::fromUtf8(
                QJsonDocument(pcb::ecoDiffToJson(session.diff)).toJson(QJsonDocument::Compact)));
        } else {
            printStatus(ctx, session.diff);
        }
        return Step::done();
    }
};

class EcoCommand : public Command {
public:
    const char* name() const override { return "ECO"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("ECO [APPLY <id>…|ALL | SKIP <id>…|ALL | STATUS|JSON] "
                                         "<blank = STATUS>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList args;
        if (v.kind == InputValue::Kind::Text)
            args = splitWords(v.text.trimmed());
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        pcb::EcoSession* session = nullptr;
        if (!requireSession(ctx, &session))
            return Step::cancelled();
        pcb::EcoDiff& diff = session->diff;

        QString verb = args.isEmpty() ? QStringLiteral("STATUS") : args.takeFirst().toUpper();
        if (verb == QLatin1String("STATUS")) {
            printStatus(ctx, diff);
            return Step::done();
        }
        if (verb == QLatin1String("JSON")) {
            ctx.info(QString::fromUtf8(
                QJsonDocument(pcb::ecoDiffToJson(diff)).toJson(QJsonDocument::Compact)));
            return Step::done();
        }
        if (verb != QLatin1String("APPLY") && verb != QLatin1String("SKIP")) {
            ctx.info(QStringLiteral("ECO: '%1' is not a verb — APPLY, SKIP, STATUS, JSON").arg(verb));
            return Step::cancelled();
        }
        if (args.isEmpty()) {
            ctx.info(QStringLiteral("ECO %1: name the entries (`%1 ALL` for every one of them), or "
                                    "`ECO` to see their ids")
                         .arg(verb));
            return Step::cancelled();
        }

        // ALL = every entry that is still PENDING. Applied / refused / skipped
        // ones are left exactly as they are: re-applying an applied entry is a
        // mistake, not a request.
        std::vector<pcb::EcoEntry*> targets;
        bool all = false;
        for (const QString& a : args)
            if (a.compare(QLatin1String("ALL"), Qt::CaseInsensitive) == 0)
                all = true;
        if (all) {
            for (pcb::EcoEntry& e : diff.entries)
                if (e.state == pcb::EcoState::Pending)
                    targets.push_back(&e);
        } else {
            for (const QString& id : args) {
                pcb::EcoEntry* e = diff.byId(id);
                if (!e) {
                    ctx.info(QStringLiteral("ECO %1: no entry '%2' — `ECO` lists the ids").arg(verb, id));
                    continue;
                }
                targets.push_back(e);
            }
        }
        if (targets.empty()) {
            ctx.info(QStringLiteral("ECO %1: nothing to do — every entry is already applied, "
                                    "refused or skipped (re-run ECODIFF to recompute)")
                         .arg(verb));
            return Step::done();
        }

        if (verb == QLatin1String("SKIP")) {
            for (pcb::EcoEntry* e : targets) {
                if (e->state == pcb::EcoState::Applied) {
                    ctx.info(QStringLiteral("  skip %1: already APPLIED — its transaction is in the "
                                            "journal (UNDO takes it back)")
                                 .arg(e->id));
                    continue;
                }
                e->state = pcb::EcoState::Skipped;
                ctx.info(QStringLiteral("  skipped %1").arg(e->id));
            }
            ctx.info(QStringLiteral("ECO SKIP: %1 entry(ies) skipped · %2 pending · design sha256 %3")
                         .arg(int(targets.size()))
                         .arg(diff.countOf(pcb::EcoState::Pending))
                         .arg(pcb::designHash(ctx.doc().pcbDesign()).left(16)));
            return Step::done();
        }

        // APPLY. Each entry is its own transaction (TransactionScope inside
        // pcb/Eco.cpp), so one refusal or one UNDO never touches another.
        const QString designBefore = pcb::designHash(ctx.doc().pcbDesign());
        const QString digestBefore = queryjson::documentDigest(ctx.doc());
        int applied = 0;
        int refused = 0;
        for (pcb::EcoEntry* e : targets) {
            QString error;
            if (pcb::applyEcoEntry(ctx.doc(), *e, &error,
                                   session->geometry.loaded ? &session->geometry : nullptr)) {
                ++applied;
                ctx.info(QStringLiteral("  applied %1 — %2").arg(e->id, e->outcome));
            } else {
                ++refused;
                ctx.info(QStringLiteral("  refused %1 — %2").arg(e->id, error));
            }
        }
        ctx.info(QStringLiteral("ECO APPLY: %1 applied · %2 refused · %3 still pending · %4 applied "
                                "before")
                     .arg(applied)
                     .arg(refused)
                     .arg(diff.countOf(pcb::EcoState::Pending))
                     .arg(diff.countOf(pcb::EcoState::Applied) - applied));
        const QString designAfter = pcb::designHash(ctx.doc().pcbDesign());
        const QString digestAfter = queryjson::documentDigest(ctx.doc());
        ctx.info(QStringLiteral("  entities sha256 %1 → %2 · design sha256 %3 → %4")
                     .arg(digestBefore.left(16), digestAfter.left(16), designBefore.left(16),
                          designAfter.left(16)));
        ctx.info(QStringLiteral("  each applied entry is ONE transaction: UNDO takes back the last "
                                "one only"));
        return Step::done();
    }
};

std::unique_ptr<Command> makeEcodiff() { return std::make_unique<EcodiffCommand>(); }
std::unique_ptr<Command> makeEco() { return std::make_unique<EcoCommand>(); }

} // namespace

void registerPcbEcoCommands(CommandProcessor& p)
{
    p.registerCommand(&makeEcodiff);
    p.registerCommand(&makeEco);
}

} // namespace viki
