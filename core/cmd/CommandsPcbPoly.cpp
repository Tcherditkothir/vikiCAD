#include <algorithm>

#include "CommandProcessor.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"
#include "pcb/Inspect.h"
#include "pcb/LayerTable.h"
#include "pcb/Polygon.h"

// PCB-A4 — COPPER ZONES, driven by a command so every gesture is replayable.
//
//   PCBPOLY                                       the zones of the board, in one screen
//   PCBPOLY LIST
//   PCBPOLY <net> <layer> <x,y> <x,y> <x,y> …     create a zone from a closed contour
//   PCBPOLY NEW <net> <layer> <x,y> …             the same, said out loud
//   PCBPOLY SHOW <zone>
//   PCBPOLY CHECK <zone>                          what a RE-FILL of it would move (writes nothing)
//   PCBPOLY MOVE <zone> <i> <x,y>                 move vertex i
//   PCBPOLY INSERT <zone> <i> <x,y>               insert a vertex after index i (-1 = at the end)
//   PCBPOLY REMOVE <zone> <i>                     remove vertex i
//   PCBPOLY REBUILD [<net>]                       recompute the fill against the clearances
//
// <layer> is an Altium copper layer number (1 = top, 32 = bottom) or TOP / BOTTOM.
// The geometry, the refusals and the digests all live in pcb/Polygon.h: this file
// only turns words into calls and calls into lines a proof can quote.
//
// MOVE and INSERT also run as a GESTURE: given no point they arm, ask for one, and
// paint the contour being edited while the point is picked (previewAt) — the same
// "the edited zone stands out during the gesture" the canvas shows, without the
// mouse. The contour is written in the SAME transaction as its fill, so one UNDO
// takes the whole edit back.
namespace viki {
namespace {

QString layerWord(int layer)
{
    const QString field = pcb::pcbLayerField(layer);
    return field.isEmpty() ? QStringLiteral("layer %1").arg(layer)
                           : QStringLiteral("%1 (layer %2)").arg(field).arg(layer);
}

// "TOP" / "BOTTOM" / "1" / "32" → an Altium layer number, 0 when it is not one.
int parseLayer(const QString& token, bool* ok)
{
    const QString t = token.trimmed().toUpper();
    if (t == QLatin1String("TOP") || t == QLatin1String("F.CU")) {
        if (ok)
            *ok = true;
        return 1;
    }
    if (t == QLatin1String("BOTTOM") || t == QLatin1String("B.CU")) {
        if (ok)
            *ok = true;
        return 32;
    }
    bool good = false;
    const int n = t.toInt(&good);
    if (ok)
        *ok = good && n > 0;
    return good ? n : 0;
}

QString zoneDescription(const Document& doc, const QString& zone)
{
    const pcb::Ring contour = pcb::zoneContour(doc, zone);
    const int layer = pcb::zoneLayer(doc, zone);
    const QString net = pcb::zoneNet(doc, zone);
    const std::vector<EntityId> ids = pcb::zoneEntities(doc, zone);
    double fill = 0.0;
    int holes = 0;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("region_hole"))
            ++holes;
    }
    (void) fill;
    // A pour imported from the file is filed and outlined here, but its copper is
    // the file's: LIST has to say which of those two things a name is.
    const QString origin =
        pcb::zoneIsImported(doc, zone)
            ? QStringLiteral(" · imported pour: outline read from Polygons6, fill kept as the file "
                             "states it (not recomputed, not editable)")
            : (contour.empty() ? QStringLiteral(" · no contour in this document: fill kept as it "
                                                "stands")
                               : QString());
    return QStringLiteral("%1 · net %2 · %3 · %4 contour vertex/vertices · %5 filled "
                          "object(s)%6%7")
        .arg(zone)
        .arg(net.isEmpty() ? QStringLiteral("—") : net)
        .arg(layerWord(layer))
        .arg(contour.size())
        .arg(ids.size() - holes)
        .arg(holes > 0 ? QStringLiteral(" + %1 hole(s)").arg(holes) : QString())
        .arg(origin);
}

class PcbpolyCommand : public Command {
public:
    const char* name() const override { return "PCBPOLY"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBPOLY <net> <layer> <x,y>… | LIST | SHOW <zone> | "
                                         "CHECK <zone> | MOVE|INSERT|REMOVE <zone> <i> [<x,y>] | "
                                         "REBUILD [<net>]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::Point)
            return applyPoint(ctx, v.point);
        if (v.kind != InputValue::Kind::Text)
            return Step::cancelled();

        const QString text = v.text.trimmed();
        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words.isEmpty()) {
            listZones(ctx);
            return Step::done();
        }
        const QString verb = words.at(0).toUpper();

        if (verb == QLatin1String("LIST")) {
            listZones(ctx);
            return Step::done();
        }
        if (verb == QLatin1String("REBUILD")) {
            const QString net = words.size() > 1 ? words.at(1) : QString();
            return rebuild(ctx, net);
        }
        if (verb == QLatin1String("SHOW")) {
            if (words.size() != 2) {
                ctx.info(QStringLiteral("PCBPOLY SHOW: one zone name (LIST shows them)"));
                return Step::cancelled();
            }
            if (pcb::zoneEntities(ctx.doc(), words.at(1)).empty()) {
                ctx.info(QStringLiteral("PCBPOLY SHOW: no zone named '%1'").arg(words.at(1)));
                return Step::cancelled();
            }
            ctx.info(zoneDescription(ctx.doc(), words.at(1)));
            const pcb::Ring contour = pcb::zoneContour(ctx.doc(), words.at(1));
            for (size_t i = 0; i < contour.size(); ++i)
                ctx.info(QStringLiteral("  vertex %1  x %2  y %3")
                             .arg(i)
                             .arg(contour[i].x, 0, 'f', 4)
                             .arg(contour[i].y, 0, 'f', 4));
            return Step::done();
        }
        if (verb == QLatin1String("CHECK")) {
            if (words.size() != 2) {
                ctx.info(QStringLiteral("PCBPOLY CHECK: one zone name (LIST shows them)"));
                return Step::cancelled();
            }
            return check(ctx, words.at(1));
        }
        if (verb == QLatin1String("MOVE") || verb == QLatin1String("INSERT")
            || verb == QLatin1String("REMOVE")) {
            return editVerb(ctx, verb, words);
        }
        if (verb == QLatin1String("NEW"))
            words.removeAt(0);

        // Creation: <net> <layer> <point>…
        return create(ctx, words);
    }

    // The gesture half of MOVE / INSERT: the contour is painted at the cursor.
    void previewAt(CommandContext& ctx, const Vec2d& cursor, PrimitiveList& out) override
    {
        if (m_verb.isEmpty() || m_contour.size() < 3)
            return;
        pcb::Ring ghost = m_contour;
        if (m_verb == QLatin1String("MOVE") && m_index >= 0 && m_index < int(ghost.size()))
            ghost[size_t(m_index)] = cursor;
        else if (m_verb == QLatin1String("INSERT"))
            ghost.insert(ghost.begin() + std::ptrdiff_t(m_index < 0 ? ghost.size()
                                                                   : size_t(m_index) + 1),
                         cursor);
        else
            return;
        StrokePrimitive s;
        for (const Vec2d& p : ghost)
            s.points.push_back(p);
        s.closed = true;
        s.rgb = 0x00E5FF; // the edited contour, distinct from the fill's own colour
        out.strokes.push_back(std::move(s));
        (void)ctx;
    }

private:
    // PCB — ISSUE #17: what would a RE-FILL of this zone move? Nothing is
    // written. The answer is what decides whether a pour may be recomputed at
    // all: on an imported pour the copper is the file's, and the CAM reference
    // agrees with it, so a re-fill has to reproduce it — measured, not hoped.
    Step check(CommandContext& ctx, const QString& zone)
    {
        if (pcb::zoneEntities(ctx.doc(), zone).empty()) {
            ctx.info(QStringLiteral("PCBPOLY CHECK: no zone named '%1'").arg(zone));
            return Step::cancelled();
        }
        bool hasModel = false;
        const pcb::ZoneRules rules = pcb::zoneRulesFrom(ctx.doc(), &hasModel);
        const pcb::FillAgreement ag = pcb::compareFillToFile(ctx.doc(), rules, zone);
        ctx.info(zoneDescription(ctx.doc(), zone));
        if (!ag.ok) {
            ctx.info(QStringLiteral("PCBPOLY CHECK %1: %2 — nothing to compare").arg(zone, ag.error));
            return Step::cancelled();
        }
        if (!hasModel)
            ctx.info(QStringLiteral("  this document carries no design model: the fill applies 0 mm "
                                    "of clearance (said, not assumed)"));
        ctx.info(QStringLiteral("  the document holds %1 mm² in %2 island(s), %3 cut-out(s)%4")
                     .arg(ag.fileArea, 0, 'f', 2)
                     .arg(ag.fileIslands)
                     .arg(ag.fileHoles)
                     .arg(ag.fileThermalHoles > 0
                              ? QStringLiteral(" (%1 around a pad of its own net)").arg(ag.fileThermalHoles)
                              : QString()));
        ctx.info(QStringLiteral("  a fill computed here: %1 mm² in %2 island(s), %3 cut-out(s)%4")
                     .arg(ag.computedArea, 0, 'f', 2)
                     .arg(ag.computedIslands)
                     .arg(ag.computedHoles)
                     .arg(ag.computedThermalHoles > 0
                              ? QStringLiteral(" (%1 around a pad of its own net)").arg(ag.computedThermalHoles)
                              : QString()));
        ctx.info(QStringLiteral("  %1 mm² (%2 %) of the file's copper would move")
                     .arg(ag.xorArea, 0, 'f', 2)
                     .arg(100.0 * ag.xorFraction, 0, 'f', 1));
        for (const QString& n : ag.notes)
            ctx.info(QStringLiteral("  %1").arg(n));
        ctx.info(QStringLiteral("  nothing was written: CHECK only measures"));
        return Step::done();
    }

    void listZones(CommandContext& ctx)
    {
        const QStringList zones = pcb::zoneNames(ctx.doc());
        const int imported = pcb::importedPourCount(ctx.doc());
        if (zones.isEmpty() && imported == 0) {
            ctx.info(QStringLiteral("PCBPOLY: no zone in this document (PCBPOLY <net> <layer> "
                                    "<x,y>… creates one)"));
            return;
        }
        int withContour = 0;
        int importedNamed = 0;
        for (const QString& z : zones) {
            ctx.info(zoneDescription(ctx.doc(), z));
            if (!pcb::zoneContour(ctx.doc(), z).empty())
                ++withContour;
            if (pcb::zoneIsImported(ctx.doc(), z))
                ++importedNamed;
        }
        if (imported > 0)
            ctx.info(QStringLiteral("  %1 imported pour(s) (Regions6) carry no outline in this "
                                    "document: fill kept as the file states it, REBUILD does not "
                                    "touch them")
                         .arg(imported));
        ctx.info(QStringLiteral("PCBPOLY: %1 zone(s) carry a contour (%2 imported from the "
                                "file, %3 this editor owns), %4 imported pour(s) without one")
                     .arg(withContour)
                     .arg(importedNamed)
                     .arg(zones.size() - importedNamed)
                     .arg(imported));
    }

    Step create(CommandContext& ctx, QStringList words)
    {
        if (words.size() < 5) {
            ctx.info(QStringLiteral("PCBPOLY: a zone needs a net, a copper layer and 3 points at "
                                    "least — PCBPOLY <net> <layer> <x,y> <x,y> <x,y> …"));
            return Step::cancelled();
        }
        const QString net = words.takeFirst();
        bool okLayer = false;
        const int layer = parseLayer(words.takeFirst(), &okLayer);
        if (!okLayer) {
            ctx.info(QStringLiteral("PCBPOLY: '%1' is not a layer — give an Altium copper layer "
                                    "number (1..32) or TOP / BOTTOM")
                         .arg(words.isEmpty() ? QString() : words.first()));
            return Step::cancelled();
        }
        pcb::Ring contour;
        for (const QString& w : words) {
            const auto p = parsePointToken(w, ctx.lastPoint(), ctx.unitFactor());
            if (!p) {
                ctx.info(QStringLiteral("PCBPOLY: '%1' is not a point <x,y>").arg(w));
                return Step::cancelled();
            }
            contour.push_back(*p);
        }

        bool hasModel = false;
        const pcb::ZoneRules rules = pcb::zoneRulesFrom(ctx.doc(), &hasModel);
        pcb::ZoneReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBPOLY"));
            rep = pcb::createZone(ctx.doc(), rules, net, layer, contour);
            if (rep.ok && rep.changed)
                tx.commit();
            else
                tx.rollback();
        }
        if (!hasModel)
            ctx.info(QStringLiteral("  this document carries no design model: the fill applies 0 mm "
                                    "of clearance (said, not assumed)"));
        report(ctx, rep, QStringLiteral("created"));
        return rep.ok ? Step::done() : Step::cancelled();
    }

    Step editVerb(CommandContext& ctx, const QString& verb, QStringList words)
    {
        if (words.size() < 3) {
            ctx.info(QStringLiteral("PCBPOLY %1: <zone> <index> [<x,y>]").arg(verb));
            return Step::cancelled();
        }
        const QString zone = words.at(1);
        bool okIndex = false;
        const int index = words.at(2).toInt(&okIndex);
        if (!okIndex) {
            ctx.info(QStringLiteral("PCBPOLY %1: '%2' is not a vertex index").arg(verb, words.at(2)));
            return Step::cancelled();
        }
        const pcb::Ring contour = pcb::zoneContour(ctx.doc(), zone);
        if (contour.empty()) {
            ctx.info(QStringLiteral("PCBPOLY %1: zone %2 has no contour to edit%3")
                         .arg(verb, zone)
                         .arg(pcb::zoneEntities(ctx.doc(), zone).empty()
                                  ? QStringLiteral(" (no such zone)")
                                  : QStringLiteral(" (its .PcbDoc record stated no ring of "
                                                   "straight lines this document can carry, so its "
                                                   "fill is kept as the file states it)")));
            return Step::cancelled();
        }
        if (verb == QLatin1String("REMOVE")) {
            if (words.size() > 3) {
                ctx.info(QStringLiteral("PCBPOLY REMOVE: removing a vertex takes no point"));
                return Step::cancelled();
            }
            return applyEdit(ctx, verb, zone, index, Vec2d(), false);
        }
        if (words.size() == 4) {
            const auto p = parsePointToken(words.at(3), ctx.lastPoint(), ctx.unitFactor());
            if (!p) {
                ctx.info(QStringLiteral("PCBPOLY %1: '%2' is not a point <x,y>")
                             .arg(verb, words.at(3)));
                return Step::cancelled();
            }
            return applyEdit(ctx, verb, zone, index, *p, true);
        }
        // No point yet: arm the gesture and ask for one (previewAt paints it).
        m_verb = verb;
        m_zone = zone;
        m_index = index;
        m_contour = contour;
        return Step::cont(InputKind::Point,
                          QStringLiteral("%1: where does vertex %2 of %3 go?")
                              .arg(verb, verb == QLatin1String("INSERT") ? QStringLiteral("the new one")
                                                                         : QString::number(index),
                                   zone));
    }

    Step applyPoint(CommandContext& ctx, const Vec2d& at)
    {
        if (m_verb.isEmpty())
            return Step::cancelled();
        const QString verb = m_verb;
        m_verb.clear();
        return applyEdit(ctx, verb, m_zone, m_index, at, true);
    }

    Step applyEdit(CommandContext& ctx, const QString& verb, const QString& zone, int index,
                   const Vec2d& at, bool hasPoint)
    {
        bool hasModel = false;
        const pcb::ZoneRules rules = pcb::zoneRulesFrom(ctx.doc(), &hasModel);
        pcb::ZoneReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBPOLY %1").arg(verb));
            if (verb == QLatin1String("MOVE"))
                rep = pcb::moveVertex(ctx.doc(), rules, zone, index, at);
            else if (verb == QLatin1String("INSERT"))
                rep = pcb::insertVertex(ctx.doc(), rules, zone, index, at);
            else
                rep = pcb::removeVertex(ctx.doc(), rules, zone, index);
            if (rep.ok)
                tx.commit();
            else
                tx.rollback();
        }
        (void)hasPoint;
        report(ctx, rep, verb.toLower());
        return rep.ok ? Step::done() : Step::cancelled();
    }

    Step rebuild(CommandContext& ctx, const QString& net)
    {
        bool hasModel = false;
        const pcb::ZoneRules rules = pcb::zoneRulesFrom(ctx.doc(), &hasModel);
        if (!net.isEmpty() && !pcb::netNames(ctx.doc()).contains(net)) {
            ctx.info(QStringLiteral("PCBPOLY REBUILD: no net named '%1'").arg(net));
            return Step::cancelled();
        }
        // The digests are taken here, before the transaction, because the report
        // has to say what the REBUILD moved — and "nothing" is an answer.
        QHash<QString, QString> before;
        const QStringList nets = net.isEmpty() ? pcb::netNames(ctx.doc()) : QStringList{net};
        for (const QString& n : nets)
            before.insert(n, pcb::netGeometryDigest(ctx.doc(), n));

        pcb::RebuildReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBPOLY REBUILD"));
            rep = pcb::rebuildZones(ctx.doc(), rules, net);
            if (rep.rebuilt > 0)
                tx.commit();
            else
                tx.rollback(); // nothing moved: no transaction worth an undo step
        }
        if (!hasModel)
            ctx.info(QStringLiteral("  this document carries no design model: the fill applies 0 mm "
                                    "of clearance (said, not assumed)"));
        ctx.info(QStringLiteral("PCBPOLY REBUILD%1: %2 zone(s) — %3 rewritten, %4 already exact, "
                                "%5 refused, %6 named imported pour zone(s) kept, %7 unnamed "
                                "imported pour(s) kept · %8 island(s), %9 orphan(s) · %10 mm² of "
                                "fill")
                     .arg(net.isEmpty() ? QString() : QStringLiteral(" %1").arg(net))
                     .arg(rep.zones)
                     .arg(rep.rebuilt)
                     .arg(rep.unchanged)
                     .arg(rep.refusals)
                     .arg(rep.importedNamed)
                     .arg(rep.importedKept)
                     .arg(rep.islands)
                     .arg(rep.orphans)
                     .arg(rep.area, 0, 'f', 4));
        for (const QString& m : rep.messages)
            ctx.info(QStringLiteral("  %1").arg(m));
        for (auto it = before.begin(); it != before.end(); ++it) {
            const QString after = pcb::netGeometryDigest(ctx.doc(), it.key());
            ctx.info(QStringLiteral("  net %1 digest %2 → %3%4")
                         .arg(it.key())
                         .arg(it.value().mid(7, 16))
                         .arg(after.mid(7, 16))
                         .arg(after == it.value() ? QStringLiteral(" (unchanged)")
                                                  : QStringLiteral(" (moved)")));
        }
        return Step::done();
    }

    void report(CommandContext& ctx, const pcb::ZoneReport& rep, const QString& verb)
    {
        if (!rep.ok) {
            ctx.info(QStringLiteral("PCBPOLY %1: %2").arg(verb, rep.error));
            if (!rep.digestBefore.isEmpty())
                ctx.info(QStringLiteral("  net %1 digest %2 (unchanged — nothing was written)")
                             .arg(rep.net.isEmpty() ? QStringLiteral("—") : rep.net)
                             .arg(rep.digestBefore.mid(7, 16)));
            for (const QString& m : rep.messages)
                ctx.info(QStringLiteral("  %1").arg(m));
            return;
        }
        ctx.info(QStringLiteral("PCBPOLY %1: zone %2 on net %3 (%4) — %5 contour vertex/vertices "
                                "%6 mm², fill %7 mm² · %8 island(s), %9 hole(s), %10 orphan(s)%11")
                     .arg(verb, rep.zone)
                     .arg(rep.net)
                     .arg(layerWord(rep.layer))
                     .arg(rep.contourVertices)
                     .arg(rep.contourArea, 0, 'f', 4)
                     .arg(rep.fillArea, 0, 'f', 4)
                     .arg(rep.islands)
                     .arg(rep.holes)
                     .arg(rep.orphans)
                     .arg(rep.changed ? QStringLiteral(" — written, one undo")
                                      : QStringLiteral(" — already exact, nothing written")));
        ctx.info(QStringLiteral("  net %1 digest %2 → %3")
                     .arg(rep.net)
                     .arg(rep.digestBefore.mid(7, 16))
                     .arg(rep.digestAfter.mid(7, 16)));
        for (const QString& m : rep.messages)
            ctx.info(QStringLiteral("  %1").arg(m));
    }

    // Gesture state (MOVE / INSERT waiting for their point).
    QString m_verb;
    QString m_zone;
    int m_index = 0;
    pcb::Ring m_contour;
};

std::unique_ptr<Command> makePcbpoly() { return std::make_unique<PcbpolyCommand>(); }

} // namespace

void registerPcbPolyCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbpoly);
}

} // namespace viki
