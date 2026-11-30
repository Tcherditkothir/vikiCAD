#include "CommandProcessor.h"

#include <QStringList>

#include <algorithm>
#include <cmath>

#include "io/QueryJson.h"
#include "pcb/ActiveRoute.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drc.h"

// PCB-B6 (M8) — the face of ACTIVEROUTE: route a BUNDLE of connections along a
// hand-drawn guide, one lane per connection, each lane on its own rule-resolved
// width, spaced by the rules' own clearance.
//
//   ACTIVEROUTE NET <name> NET <name> … GUIDE <x,y> <x,y> … [LAYER <n>]
//               [MODE STOP|WALKAROUND|PUSHSHOVE|CROSS|IGNORE] [GAP <mm>] [NOGLOSS]
//               [CHANGE <net|*> <layer> [VIA <mm>] AT <guide point>] …
//   ACTIVEROUTE            (blank line, or a click on the canvas)
//                          -> THE GESTURE: the nets come from the SELECTION, each
//                             click lays one guide vertex, the guide is painted
//                             while it is drawn, Enter lays the bundle, Escape
//                             abandons it without writing anything.
//
// PCB-M8g — THE TWO FACES, ONE COMMAND. The line above is the scriptable face and
// its grammar is unchanged. The gesture is the same command with the guide left
// to the mouse: before this card ACTIVEROUTE could only be TYPED (no keymap row,
// no menu entry, `InputKind::Text` and nothing else), so a gesture that Altium
// drives with a mouse was unreachable in the window.
//
// The nets of the gesture come from the SELECTION (`SELECT …` / `QUERY SELECT …`),
// which is where a board editor states "these are the connections I mean": the
// canvas has no pad to adopt in a bundle (there is no single start point — the
// guide is the whole gesture), so the selection is the only honest source. A
// typed `NET <name>` still wins, which keeps the line the scriptable path.
//
// PCB-M8v — `CHANGE` is the lane's STACK: at guide point `<point>` (counted from
// 1, the points as typed OR as clicked) that lane's copper moves from `LAYER` to
// `<layer>` and ONE through via joins the two, sized by the board's own
// RoutingVias rule. `*` names every lane of the bundle; a net name
// restricts it, and a later clause overrides an earlier one for the lanes they
// share.
//
// ISSUE #16 — `VIA <mm>` is the OPTIONAL instance size, and it exists because the
// rule alone cannot REPRODUCE a board: S5M0PCBA1 carries 113 barrels in three
// sizes (0.4064 x49, 0.5000 x36, 0.6000 x28) while its RoutingVias rule states
// one (0.7000), so all 113 differ from it. Naming nothing keeps the rule — the
// historic gesture, byte for byte — and naming a size puts one number in the
// command, which the ENGINE checks against the board's own limits (the rule's
// MINWIDTH/MAXWIDTH, and the HOLEWIDTH the barrel must surround) before anything
// is written: a refused size is named, and nothing is journaled.
//
// A NET names a net, not a connection: a net whose copper sits in N islands
// misses N-1 connections and takes N-1 lanes (PCB-M8c). One NET is therefore a
// legitimate request — `ACTIVEROUTE NET NetD10_3` routes its two links — and the
// bundle's floor is two LANES, not two nets.
//
// The guide is the "river": a polyline the user traced, and the route follows
// it. One command, ONE transaction: a single UNDO brings the whole bundle back
// (the card's own criterion). When the corridor cannot hold the bundle cleanly,
// the transaction is ROLLED BACK — the refusal names the net, the hop, the
// obstacle and the two distances, and the board is left exactly as it was.
//
// The guardrail is published around the mutation, as PCBGLOSS does it: PCBDRC
// before → after, and the document digest before → after.
namespace viki {
namespace {

// ActiveRouteOptions::nets is a std::vector<QString> (the headless face of the
// module); the report wants one comma-separated line.
QString joinNets(const std::vector<QString>& nets)
{
    return QStringList(nets.begin(), nets.end()).join(QStringLiteral(", "));
}

class ActiverouteCommand : public Command {
public:
    const char* name() const override { return "ACTIVEROUTE"; }
    // PCB-M8g — this command IS a routing gesture: the canvas feeds it the
    // KeyScope::Route keys (Backspace takes a vertex back, Shift+F1 lists the
    // keys) and builds its context menu from that scope, all through the
    // predicate on Command rather than a comparison on this name.
    bool isRoutingGesture() const override { return true; }

    Step start(CommandContext& ctx) override
    {
        m_options = pcb::ActiveRouteOptions{};
        m_options.layer = 1;
        m_parsed = false;
        m_pending.clear();
        m_guideFromMouse = 0;
        return Step::cont(InputKind::Text, openingPrompt());
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel) {
            abandon(ctx);
            return Step::cancelled();
        }
        if (!m_parsed)
            return parseOpening(ctx, v);
        return onGestureInput(ctx, v);
    }

    // The guide, painted WHILE it is drawn. This runs inside the canvas'
    // paintEvent (the active command's preview), never in a neighbouring widget:
    // a capture with decorations carries it, and a `clean` capture — the
    // geometry the harness validates — carries nothing, which is what the proof
    // needs on both sides.
    void previewAt(CommandContext& ctx, const Vec2d& cursor, PrimitiveList& out) override
    {
        (void)ctx;
        if (!m_parsed || m_options.guide.empty())
            return;
        // 1. The river as traced so far: a dashed hairline, the universal "this is
        //    not copper yet".
        StrokePrimitive river;
        river.points = m_options.guide;
        river.rgb = 0xFFFFFF;
        out.strokes.push_back(std::move(river));
        // 2. The pending segment, snapped to the effective cursor.
        StrokePrimitive rub;
        rub.points = {m_options.guide.back(), cursor};
        rub.rgb = 0xFFFFFF;
        out.strokes.push_back(std::move(rub));
        // 3. Every vertex the clicks have landed, as a small square: the guide is a
        //    list of points, and a user has to see WHERE they landed. Drawn at a
        //    world width so it survives the zoom.
        const double half = 0.25; // mm
        for (const Vec2d& p : m_options.guide) {
            StrokePrimitive box;
            box.points = {Vec2d{p.x - half, p.y - half}, Vec2d{p.x + half, p.y - half},
                          Vec2d{p.x + half, p.y + half}, Vec2d{p.x - half, p.y + half}};
            box.closed = true;
            box.width = 0.06;
            box.rgb = 0xFFFFFF;
            out.strokes.push_back(std::move(box));
        }
    }

    // Escape reaches this through CommandProcessor::cancelActive(), NOT through
    // onInput: nothing has been written while the guide is being drawn (the
    // transaction is opened at validation, on the whole bundle), so there is
    // nothing to unwind — but the guide itself has to be dropped, or its preview
    // would outlive the command that no longer exists.
    void onCancel(CommandContext& ctx) override { abandon(ctx); }

private:
    QString openingPrompt() const
    {
        return QStringLiteral("ACTIVEROUTE NET <name> NET <name> … GUIDE <x,y> <x,y> … "
                              "[LAYER <n>] [CHANGE <net|*> <layer> [VIA <mm>] AT <point>] "
                              "[MODE STOP|WALKAROUND|PUSHSHOVE|IGNORE] [GAP <mm>] [NOGLOSS] "
                              "— blank / click = draw the guide with the mouse:");
    }

    QString pointPrompt() const
    {
        return QStringLiteral("Guide point %1 — Enter lays the bundle on %2 point(s), "
                              "Backspace takes one back, OPTIONS changes layer / mode / gap, "
                              "Esc abandons it:")
            .arg(m_options.guide.size() + 1)
            .arg(m_options.guide.size());
    }

    void abandon(CommandContext& ctx)
    {
        if (m_parsed && !m_options.guide.empty())
            ctx.info(QStringLiteral("ACTIVEROUTE: the guide (%1 point(s)) was abandoned — "
                                    "nothing was written")
                         .arg(m_options.guide.size()));
        m_options.guide.clear();
    }

    // ------------------------------------------------------------- the opening
    Step parseOpening(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        const QString text = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();
        if (!parseOptions(ctx, text, /*midGesture=*/false))
            return Step::cancelled();
        m_parsed = true;

        if (m_options.nets.empty() && !netsFromSelection(ctx))
            return Step::cancelled();

        if (m_options.guide.size() >= 2)
            return layBundle(ctx); // the scriptable face: the guide is on the line

        if (!m_options.guide.empty())
            ctx.setLastPoint(m_options.guide.back());
        ctx.info(QStringLiteral("ACTIVEROUTE: %1 net(s) — %2\n  the guide is drawn with the "
                                "mouse: GUIDE needs at least two points and a click lays each "
                                "of them; Enter lays the bundle, Esc abandons it")
                     .arg(m_options.nets.size())
                     .arg(joinNets(m_options.nets)));
        return Step::cont(InputKind::Point, pointPrompt());
    }

    // The nets of the gesture: every net the current SELECTION carries, in the
    // order the selection holds them and without duplicates. A selection that
    // names no copper (a text, an outline) contributes nothing, and no selection
    // at all is a REFUSAL that says how to give one — never an empty bundle that
    // would then fail somewhere less legible.
    bool netsFromSelection(CommandContext& ctx)
    {
        QStringList nets;
        for (const EntityId id : ctx.selection().ids()) {
            const QString net = pcb::netOfEntity(ctx.doc(), id);
            if (net.isEmpty() || nets.contains(net))
                continue;
            nets.push_back(net);
        }
        if (nets.isEmpty()) {
            ctx.info(QStringLiteral("ACTIVEROUTE: name at least one net (NET <a> NET <b> …) or "
                                    "SELECT its copper first — a bundle is what this gesture "
                                    "routes, and the selection is where the window says which "
                                    "connections those are"));
            return false;
        }
        m_options.nets.assign(nets.begin(), nets.end());
        ctx.info(QStringLiteral("ACTIVEROUTE: %1 net(s) from the selection — %2")
                     .arg(nets.size())
                     .arg(nets.join(QStringLiteral(", "))));
        return true;
    }

    // -------------------------------------------------------------- the gesture
    Step onGestureInput(CommandContext& ctx, const InputValue& v)
    {
        if (!m_pending.isEmpty())
            return applyPending(ctx, v);
        if (v.kind == InputValue::Kind::Keyword)
            return onKeyword(ctx, v.text);
        if (v.kind == InputValue::Kind::Finish)
            return validate(ctx);
        if (v.kind != InputValue::Kind::Point) {
            ctx.info(QStringLiteral("ACTIVEROUTE: a guide point, OPTIONS, BACK, HOTKEYS, or "
                                    "Enter to lay the bundle"));
            return Step::cont(InputKind::Point, pointPrompt());
        }
        m_options.guide.push_back(v.point);
        ++m_guideFromMouse;
        ctx.setLastPoint(v.point);
        ctx.info(QStringLiteral("ACTIVEROUTE: guide point %1 at (%2, %3) — %4 point(s) "
                                "collected")
                     .arg(m_options.guide.size())
                     .arg(v.point.x, 0, 'f', 4)
                     .arg(v.point.y, 0, 'f', 4)
                     .arg(m_options.guide.size()));
        return Step::cont(InputKind::Point, pointPrompt());
    }

    Step onKeyword(CommandContext& ctx, const QString& keyword)
    {
        const QString k = keyword.toUpper();
        // Altium's Backspace, on the guide: the last vertex goes, the copper is
        // untouched (nothing has been laid yet).
        if (k == QLatin1String("BACK") || k == QLatin1String("U")
            || k == QLatin1String("UNDO")) {
            if (m_options.guide.empty()) {
                ctx.info(QStringLiteral("ACTIVEROUTE BACK: the guide has no vertex to take "
                                        "back"));
            } else {
                m_options.guide.pop_back();
                ctx.info(QStringLiteral("ACTIVEROUTE BACK: the last guide vertex is taken "
                                        "back — %1 point(s) left")
                             .arg(m_options.guide.size()));
            }
            return Step::cont(InputKind::Point, pointPrompt());
        }
        // The options are given HERE — at the gesture, before it is validated —
        // which is the half of the card that says a bundle's layer/mode/gap are
        // not baked by the first click.
        if (k == QLatin1String("OPTIONS") || k == QLatin1String("SET")
            || k == QLatin1String("LAYER") || k == QLatin1String("MODE")
            || k == QLatin1String("GAP") || k == QLatin1String("CHANGE")) {
            m_pending = k == QLatin1String("SET") ? QStringLiteral("OPTIONS") : k;
            return Step::cont(InputKind::Text, optionPrompt());
        }
        if (k == QLatin1String("NOGLOSS")) {
            m_options.gloss = false;
            ctx.info(QStringLiteral("ACTIVEROUTE: the gloss is off for this bundle"));
            return Step::cont(InputKind::Point, pointPrompt());
        }
        if (k == QLatin1String("HOTKEYS") || k == QLatin1String("HELP")) {
            ctx.info(QStringLiteral("ACTIVEROUTE (guide stage): <x,y> or a click adds a "
                                    "vertex · Backspace takes one back · OPTIONS [LAYER <n>] "
                                    "[MODE <mode>] [GAP <mm>] [CHANGE <net|*> <layer> [VIA <mm>] "
                                    "AT <point>] [NOGLOSS] · Enter lays the bundle · Esc "
                                    "abandons it"));
            return Step::cont(InputKind::Point, pointPrompt());
        }
        // Everything else the Route scope binds belongs to PCBROUTE's own options
        // prompt (width, corner, gloss, props…). Saying so and staying here is the
        // honest answer: swallowing the key would look like it did something.
        ctx.info(QStringLiteral("ACTIVEROUTE: '%1' is not an option while the guide is being "
                                "drawn — a point, BACK, OPTIONS, HOTKEYS, or Enter to lay the "
                                "bundle")
                     .arg(keyword));
        return Step::cont(InputKind::Point, pointPrompt());
    }

    QString optionPrompt() const
    {
        if (m_pending == QLatin1String("LAYER"))
            return QStringLiteral("Copper layer for the bundle (1..32, 1 = top):");
        if (m_pending == QLatin1String("MODE"))
            return QStringLiteral("Conflict mode (STOP, WALKAROUND, PUSHSHOVE, CROSS, IGNORE):");
        if (m_pending == QLatin1String("GAP"))
            return QStringLiteral("Extra gap between lanes, mm:");
        if (m_pending == QLatin1String("CHANGE"))
            return QStringLiteral("CHANGE <net|*> <layer> [VIA <mm>] AT <guide point> (the point "
                                  "counted from 1; VIA is optional, the board's rule is the "
                                  "default):");
        return QStringLiteral("Options for this bundle — [LAYER <n>] [MODE <mode>] [GAP <mm>] "
                              "[NOGLOSS] [CHANGE <net|*> <layer> [VIA <mm>] AT <point>]:");
    }

    Step applyPending(CommandContext& ctx, const InputValue& v)
    {
        const QString what = m_pending;
        m_pending.clear();
        const QString text = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();
        if (v.kind == InputValue::Kind::Cancel) {
            abandon(ctx);
            return Step::cancelled();
        }
        if (v.kind != InputValue::Kind::Text) {
            ctx.info(QStringLiteral("ACTIVEROUTE %1: give a value").arg(what));
            return Step::cont(InputKind::Point, pointPrompt());
        }
        // A refused option keeps the guide: the parser has already said what was
        // wrong, and losing a hand-drawn river over a typo is not a refusal, it is
        // a punishment. Nothing has been written either way.
        QString clause;
        if (what == QLatin1String("LAYER"))
            clause = QStringLiteral("LAYER ") + text;
        else if (what == QLatin1String("MODE"))
            clause = QStringLiteral("MODE ") + text;
        else if (what == QLatin1String("GAP"))
            clause = QStringLiteral("GAP ") + text;
        else
            clause = text; // OPTIONS / CHANGE: the whole clause, same grammar
        if (!parseOptions(ctx, clause, /*midGesture=*/true)) {
            if (!m_options.guide.empty())
                return Step::cont(InputKind::Point, pointPrompt());
            return Step::cancelled();
        }
        return back(ctx);
    }

    Step back(CommandContext& ctx)
    {
        ctx.info(QStringLiteral("ACTIVEROUTE: %1 net(s) on layer %2, mode %3, gap %4 mm — "
                                "%5 guide point(s) so far")
                     .arg(m_options.nets.size())
                     .arg(m_options.layer)
                     .arg(pcb::conflictModeName(m_options.mode))
                     .arg(m_options.extraGap, 0, 'f', 4)
                     .arg(m_options.guide.size()));
        return Step::cont(InputKind::Point, pointPrompt());
    }

    Step validate(CommandContext& ctx)
    {
        if (m_options.guide.size() < 2) {
            ctx.info(QStringLiteral("ACTIVEROUTE: the guide needs at least two points — a river "
                                    "with one point has no corridor to follow (%1 collected)")
                         .arg(m_options.guide.size()));
            return Step::cont(InputKind::Point, pointPrompt());
        }
        return layBundle(ctx);
    }

    // -------------------------------------------------------------- the grammar
    // `midGesture` refuses the two clauses that belong to the CLICKS: the nets
    // (given at the opening line or by the selection) and the guide itself.
    bool parseOptions(CommandContext& ctx, const QString& text, bool midGesture)
    {
        const QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (int i = 0; i < words.size(); ++i) {
            const QString key = words.at(i).toUpper();
            if (key == QLatin1String("NET")) {
                if (midGesture) {
                    ctx.info(QStringLiteral("ACTIVEROUTE NET: the nets of the gesture come from "
                                            "the SELECTION (or from the opening line) — they do "
                                            "not change while the guide is drawn"));
                    return false;
                }
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE NET: name the net"));
                    return false;
                }
                m_options.nets.push_back(words.at(++i));
                continue;
            }
            if (key == QLatin1String("GUIDE")) {
                if (midGesture) {
                    ctx.info(QStringLiteral("ACTIVEROUTE GUIDE: the guide is what the clicks "
                                            "lay — points cannot be typed mid-gesture"));
                    return false;
                }
                // The guide runs until the next keyword; a keyword is a bare word,
                // a point carries a comma.
                while (i + 1 < words.size()) {
                    const QString& w = words.at(i + 1);
                    if (!w.contains(QLatin1Char(',')))
                        break;
                    const QStringList xy = w.split(QLatin1Char(','));
                    bool okX = false, okY = false;
                    const double x = xy.value(0).toDouble(&okX);
                    const double y = xy.value(1).toDouble(&okY);
                    if (xy.size() != 2 || !okX || !okY) {
                        ctx.info(QStringLiteral("ACTIVEROUTE GUIDE: '%1' is not a point x,y (mm)")
                                     .arg(w));
                        return false;
                    }
                    m_options.guide.push_back(Vec2d{x, y});
                    ++i;
                }
                continue;
            }
            if (key == QLatin1String("LAYER")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE LAYER: give a copper layer number (1..32)"));
                    return false;
                }
                bool ok = false;
                const int layer = words.at(++i).toInt(&ok);
                if (!ok || layer < 1 || layer > 32) {
                    ctx.info(QStringLiteral("ACTIVEROUTE LAYER: '%1' is not a copper layer number "
                                            "(1..32)")
                                 .arg(words.at(i)));
                    return false;
                }
                m_options.layer = layer;
                continue;
            }
            if (key == QLatin1String("CHANGE")) {
                // PCB-M8v — CHANGE <net|*> <layer> AT <guide point>, the point
                // counted from 1 as typed (or as clicked — the count is the same).
                // ISSUE #16 — an OPTIONAL `VIA <mm>` between the layer and AT names
                // this lane's barrel size; without it the board's RoutingVias rule
                // decides, which is what every script written before #16 asks for.
                if (i + 4 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: give CHANGE <net|*> <layer> "
                                            "[VIA <mm>] AT <guide point> — the point counted "
                                            "from 1"));
                    return false;
                }
                pcb::LaneStack st;
                const QString who = words.at(++i);
                st.net = who == QLatin1String("*") ? QString() : who;
                bool okLayer = false;
                st.to = words.at(++i).toInt(&okLayer);
                if (!okLayer || st.to < 1 || st.to > 32) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: '%1' is not a copper layer number "
                                            "(1..32)")
                                 .arg(words.at(i)));
                    return false;
                }
                // The instance size is OPTIONAL: `VIA` is read only when it is the
                // next word, so `CHANGE NetX 32 AT 2` keeps parsing exactly as it did.
                if (i + 1 < words.size()
                    && words.at(i + 1).compare(QLatin1String("VIA"), Qt::CaseInsensitive) == 0) {
                    ++i; // the keyword
                    if (i + 1 >= words.size()) {
                        ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: VIA needs a diameter in mm, "
                                                "e.g. VIA 0.4064"));
                        return false;
                    }
                    bool okVia = false;
                    const double mm = words.at(++i).toDouble(&okVia);
                    if (!okVia || !(mm > 0.0)) {
                        ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: '%1' is not a via diameter "
                                                "(a positive number of mm)")
                                     .arg(words.at(i)));
                        return false;
                    }
                    st.viaDiameter = mm;
                }
                if (i + 2 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: expected AT <guide point> after "
                                            "the layer — the point counted from 1"));
                    return false;
                }
                if (words.at(++i).toUpper() != QLatin1String("AT")) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: expected AT before the guide "
                                            "point, got '%1'")
                                 .arg(words.at(i)));
                    return false;
                }
                bool okPoint = false;
                const int point = words.at(++i).toInt(&okPoint);
                if (!okPoint || point < 1) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: '%1' is not a guide point "
                                            "(counted from 1)")
                                 .arg(words.at(i)));
                    return false;
                }
                st.changeAt = point - 1;
                m_options.stacks.push_back(st);
                continue;
            }
            if (key == QLatin1String("MODE")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE MODE: STOP, WALKAROUND, PUSHSHOVE or "
                                            "IGNORE"));
                    return false;
                }
                if (!pcb::parseConflictMode(words.at(++i), m_options.mode)) {
                    ctx.info(QStringLiteral("ACTIVEROUTE MODE: '%1' is not STOP, WALKAROUND, "
                                            "PUSHSHOVE or IGNORE")
                                 .arg(words.at(i)));
                    return false;
                }
                continue;
            }
            if (key == QLatin1String("GAP")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE GAP: give a distance in mm"));
                    return false;
                }
                bool ok = false;
                const double mm = words.at(++i).toDouble(&ok);
                if (!ok || mm < 0.0) {
                    ctx.info(QStringLiteral("ACTIVEROUTE GAP: '%1' is not a distance >= 0 mm")
                                 .arg(words.at(i)));
                    return false;
                }
                m_options.extraGap = mm;
                continue;
            }
            if (key == QLatin1String("NOGLOSS")) {
                m_options.gloss = false;
                continue;
            }
            ctx.info(QStringLiteral("ACTIVEROUTE: '%1' is not an argument — NET <name>, GUIDE "
                                    "<x,y> …, LAYER <n>, CHANGE <net|*> <layer> AT <point>, "
                                    "MODE <mode>, GAP <mm>, NOGLOSS")
                         .arg(words.at(i)));
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------- the bundle
    Step layBundle(CommandContext& ctx)
    {
        if (m_options.nets.empty()) {
            ctx.info(QStringLiteral("ACTIVEROUTE: name at least one net (NET <a> NET <b> …) — a "
                                    "bundle is what this gesture routes"));
            return Step::cancelled();
        }
        if (m_options.guide.size() < 2) {
            ctx.info(QStringLiteral("ACTIVEROUTE: GUIDE <x,y> <x,y> … needs at least two points — "
                                    "the river is what the lanes follow"));
            return Step::cancelled();
        }
        if (m_guideFromMouse > 0)
            ctx.info(QStringLiteral("ACTIVEROUTE: %1 guide point(s) collected from the mouse — "
                                    "laying the bundle")
                         .arg(m_options.guide.size()));

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (design.isEmpty()) {
            ctx.info(QStringLiteral("ACTIVEROUTE: the open document carries no design model — "
                                    "widths and clearances come from the board's own rules, so "
                                    "open a .PcbDoc"));
            return Step::cancelled();
        }
        pcb::pcbDesignFromJson(design, classes, lib, matrix);

        const pcb::DrcReport drcBefore = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestBefore = queryjson::documentDigest(ctx.doc());
        const int undoBefore = ctx.doc().undoDepth();

        pcb::ActiveRouteReport rep;
        bool changed = false;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("ACTIVEROUTE"));
            rep = pcb::activeRoute(ctx.doc(), m_options, classes, lib, matrix);
            // Only a bundle that came out WHOLE is journaled. A write pass that
            // failed half-way leaves segments in the document (the report says
            // so); committing them would make the caller's own promise — "one
            // undo, no half-bundle" — false.
            changed = rep.ok && rep.written && !rep.created.empty();
            if (changed)
                tx.commit();
            else
                tx.rollback(); // nothing written, or a refused bundle: no journal step
        }

        const pcb::DrcReport drcAfter = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestAfter = queryjson::documentDigest(ctx.doc());

        for (const QString& line : pcb::activeRouteToText(rep, QStringLiteral("the open board"))
                                       .split(QLatin1Char('\n')))
            ctx.info(line);

        ctx.info(QStringLiteral("  DRC         %1 violation(s) before → %2 after "
                                "(width %3/%4, clearance %5/%6; closest %7 mm)")
                     .arg(drcBefore.totalViolations())
                     .arg(drcAfter.totalViolations())
                     .arg(drcBefore.widthViolations)
                     .arg(drcAfter.widthViolations)
                     .arg(drcBefore.clearanceViolations)
                     .arg(drcAfter.clearanceViolations)
                     .arg(drcAfter.minClearance, 0, 'f', 4));
        if (changed) {
            if (drcAfter.totalViolations() > drcBefore.totalViolations())
                ctx.info(QStringLiteral("  WARNING: the bundle ADDED %1 violation(s) — this is a "
                                        "bug, run PCBDRC to name them")
                             .arg(drcAfter.totalViolations() - drcBefore.totalViolations()));
            else
                ctx.info(QStringLiteral("  the bundle introduced no DRC violation (%1 before, %2 "
                                        "after)")
                             .arg(drcBefore.totalViolations())
                             .arg(drcAfter.totalViolations()));
        }
        ctx.info(QStringLiteral("  document    %1 → %2  (%3)")
                     .arg(digestBefore.left(16),
                          changed ? digestAfter.left(16) : digestBefore.left(16),
                          changed ? QStringLiteral("one transaction 'ACTIVEROUTE': a single UNDO "
                                                   "restores the whole bundle")
                                  : QStringLiteral("unchanged — nothing was journaled")));
        ctx.info(QStringLiteral("  journal     %1 → %2 step(s)").arg(undoBefore).arg(ctx.doc().undoDepth()));

        if (!rep.ok)
            return Step::cancelled();
        return Step::done();
    }

    pcb::ActiveRouteOptions m_options;
    bool m_parsed = false;
    int m_guideFromMouse = 0; // how many vertices the CLICKS laid
    QString m_pending;        // which option the next Text value answers ("" = point stage)
};

} // namespace

void registerPcbActiveRouteCommands(CommandProcessor& p)
{
    p.registerCommand([] { return std::unique_ptr<Command>(new ActiverouteCommand()); });
}

} // namespace viki
