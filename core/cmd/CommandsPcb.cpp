#include "CommandProcessor.h"

#include <QFileInfo>

#include "doc/Entity.h"
#include "io/PcbDocIo.h"
#include "pcb/Connectivity.h"
#include "pcb/Drc.h"

// PCBINFO — raw counters of an Altium PCB (.PcbDoc), "diagnostic for a human".
//
//   PCBINFO                 the board already open (reads its pcb.* tags)
//   PCBINFO <file.PcbDoc>   that file, read from disk (.PcbDoc is never written)
//
// Every number printed here has an independent twin: KiCad 9.0.8's
// ALTIUM_DESIGNER importer reads the same file and reports the same board, and
// the numbers in docs/DEVLOG.md (2026-11-29) are the line-by-line comparison.
// The counters are therefore chosen to be comparable one for one: named nets,
// footprints, pads, pads without net, tracks, vias, polygon pours, and the
// copper objects that carry a net.
//
// Read-only: no transaction is opened, nothing is mutated, and .PcbDoc is only
// ever opened for reading.

namespace viki {
namespace {

class PcbinfoCommand : public Command {
public:
    const char* name() const override { return "PCBINFO"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PcbDoc path [blank = the open board]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();

        QString path;
        if (v.kind == InputValue::Kind::Text)
            path = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (!path.isEmpty()) {
            const PcbDocImportResult imp = importPcbDoc(path);
            if (!imp.ok) {
                ctx.info(QStringLiteral("PCBINFO: %1").arg(imp.error));
                return Step::cancelled();
            }
            report(ctx, imp.stats, imp.warnings, QFileInfo(path).fileName());
            return Step::done();
        }

        // No path: the open document must be a board (its entities carry the
        // pcb.* tags). Say so by name rather than printing an empty report.
        const pcb::Connectivity c = pcb::buildConnectivity(ctx.doc());
        if (c.entities == 0) {
            ctx.info(QStringLiteral("PCBINFO: no board is open (no pcb.* tags in the "
                                    "document) — open a .PcbDoc or give a path"));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCB connectivity of the open document"));
        for (const QString& line : pcb::connectivityToText(c, QStringLiteral("open document"))
                                       .split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }

private:
    static void report(CommandContext& ctx, const PcbDocStats& st, const QStringList& warnings,
                       const QString& label)
    {
        ctx.info(QStringLiteral("PcbDoc %1").arg(label));
        ctx.info(QStringLiteral("  nets (named)          %1").arg(st.nets));
        ctx.info(QStringLiteral("  components            %1").arg(st.components));
        ctx.info(QStringLiteral("  pads                  %1  (without net: %2)")
                     .arg(st.pads)
                     .arg(st.padsWithoutNet));
        ctx.info(QStringLiteral("  tracks                %1  (with net: %2)")
                     .arg(st.tracks)
                     .arg(st.tracksWithNet));
        ctx.info(QStringLiteral("  arcs                  %1  (with net: %2)")
                     .arg(st.arcs)
                     .arg(st.arcsWithNet));
        ctx.info(QStringLiteral("  vias                  %1  (with net: %2)")
                     .arg(st.vias)
                     .arg(st.viasWithNet));
        ctx.info(QStringLiteral("  fills                 %1  (with net: %2)")
                     .arg(st.fills)
                     .arg(st.fillsWithNet));
        ctx.info(QStringLiteral("  regions               %1  (with net: %2)")
                     .arg(st.regions)
                     .arg(st.regionsWithNet));
        ctx.info(QStringLiteral("  polygon pours         %1").arg(st.polygons));
        ctx.info(QStringLiteral("  copper objects (netted) %1").arg(st.copperObjects));
        ctx.info(QStringLiteral("  net-less copper/artwork  %1 (mechanical + overlay: drawn, "
                                "not copper)")
                     .arg(st.drawings));
        ctx.info(QStringLiteral("  designators drawn     %1").arg(st.texts));
        ctx.info(QStringLiteral("  entities              %1  (skipped records: %2)")
                     .arg(st.entities)
                     .arg(st.skipped));
        ctx.info(QStringLiteral("  classes               %1  (net classes: %2, built-in: %3, "
                                "auto-generated: %4)")
                     .arg(st.classes)
                     .arg(st.netClasses)
                     .arg(st.superClasses)
                     .arg(st.autoClasses));
        ctx.info(QStringLiteral("  design rules          %1  in %2 kind(s)")
                     .arg(st.rules)
                     .arg(st.ruleKinds.size()));
        if (!st.ruleKinds.isEmpty())
            ctx.info(QStringLiteral("    %1").arg(st.ruleKinds.join(QStringLiteral(" · "))));
        ctx.info(QStringLiteral("  copper extents        x %1..%2 mm  y %3..%4 mm  (%5 x %6 mm)")
                     .arg(st.minX, 0, 'f', 3)
                     .arg(st.maxX, 0, 'f', 3)
                     .arg(st.minY, 0, 'f', 3)
                     .arg(st.maxY, 0, 'f', 3)
                     .arg(st.maxX - st.minX, 0, 'f', 3)
                     .arg(st.maxY - st.minY, 0, 'f', 3));
        ctx.info(QStringLiteral("  layers                %1").arg(st.layers.join(QLatin1Char(' '))));
        for (const QString& w : warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));
    }
};

std::unique_ptr<Command> makePcbinfo()
{
    return std::make_unique<PcbinfoCommand>();
}

// ---------------------------------------------------------------- PCBRULES

// The design model, resolved. This is what makes the model PROVABLE from the
// command line: for a net (or a pad) it names the class the net belongs to and
// the rule that actually wins for that subject — with the priority that made it
// win and, when a rule was skipped, the scope function this model does not
// evaluate. Nothing in this report is an average.
class PcbrulesCommand : public Command {
public:
    const char* name() const override { return "PCBRULES"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("PCBRULES [FILE <board.PcbDoc> | NET <net> [LAYER <n>] | "
                           "PAD <designator>.<pad>] [blank = the model of the open board]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QStringList args = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString mode;
        if (!args.isEmpty() && (args.first().compare(QLatin1String("FILE"), Qt::CaseInsensitive) == 0))
            mode = QStringLiteral("FILE");
        else if (!args.isEmpty()
                 && (args.first().compare(QLatin1String("NET"), Qt::CaseInsensitive) == 0))
            mode = QStringLiteral("NET");
        else if (!args.isEmpty()
                 && (args.first().compare(QLatin1String("PAD"), Qt::CaseInsensitive) == 0))
            mode = QStringLiteral("PAD");
        if (!mode.isEmpty())
            args.removeFirst();

        if (mode == QLatin1String("FILE")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("PCBRULES FILE: give the .PcbDoc path"));
                return Step::cancelled();
            }
            const PcbDocImportResult imp = importPcbDoc(args.first());
            if (!imp.ok) {
                ctx.info(QStringLiteral("PCBRULES: %1").arg(imp.error));
                return Step::cancelled();
            }
            summary(ctx, imp.classSet, imp.ruleSet, QFileInfo(args.first()).fileName());
            return Step::done();
        }

        pcb::NetClassSet classes;
        pcb::DesignRuleSet rules;
        const QString source = loadModel(ctx, classes, rules);
        if (source.isEmpty())
            return Step::cancelled();

        if (mode.isEmpty()) {
            summary(ctx, classes, rules, source);
            return Step::done();
        }

        int layer = 0;
        for (int i = 0; i + 1 < args.size(); ++i) {
            if (args.at(i).compare(QLatin1String("LAYER"), Qt::CaseInsensitive) == 0) {
                layer = args.at(i + 1).toInt();
                args.removeAt(i + 1);
                args.removeAt(i);
                break;
            }
        }

        if (mode == QLatin1String("NET")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("PCBRULES NET: give a net name"));
                return Step::cancelled();
            }
            resolve(ctx, classes, rules, QStringLiteral("net"), args.join(QLatin1Char(' ')), layer,
                    false, QString(), QString());
            return Step::done();
        }

        // PAD <designator>.<pad>
        const QString ref = args.join(QLatin1Char(' '));
        const int dot = int(ref.lastIndexOf(QLatin1Char('.')));
        if (dot <= 0) {
            ctx.info(QStringLiteral("PCBRULES PAD: give a pad as <designator>.<pad>, e.g. U1.14"));
            return Step::cancelled();
        }
        const QString comp = ref.left(dot);
        const QString pad = ref.mid(dot + 1);
        // The pad's net and layer come from the drawing, not from the question:
        // a pad that is not on the board is named as missing.
        QString net;
        int padLayer = 0;
        bool found = false;
        for (EntityId id : ctx.doc().drawOrder()) {
            const Entity* e = ctx.doc().entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
                continue;
            if (x.value(QStringLiteral("pcb.comp")).toString() != comp
                || x.value(QStringLiteral("pcb.pad")).toString() != pad)
                continue;
            net = x.value(QStringLiteral("pcb.net")).toString();
            padLayer = x.value(QStringLiteral("pcb.layer")).toInt();
            found = true;
            break;
        }
        if (!found) {
            ctx.info(QStringLiteral("PCBRULES: no pad %1.%2 in the open document").arg(comp, pad));
            return Step::cancelled();
        }
        resolve(ctx, classes, rules, QStringLiteral("pad"), net,
                padLayer == 74 ? 0 : padLayer, true, comp, pad);
        return Step::done();
    }

private:
    // Loads the model from the open document (persisted by the importer).
    static QString loadModel(CommandContext& ctx, pcb::NetClassSet& classes,
                             pcb::DesignRuleSet& rules)
    {
        const QJsonObject design = ctx.doc().pcbDesign();
        if (design.isEmpty()) {
            ctx.info(QStringLiteral("PCBRULES: the open document carries no design model — open a "
                                    ".PcbDoc (the importer attaches classes and rules), or use "
                                    "PCBRULES FILE <board.PcbDoc>"));
            return QString();
        }
        pcb::pcbDesignFromJson(design, classes, rules);
        return QStringLiteral("open document");
    }

    static void summary(CommandContext& ctx, const pcb::NetClassSet& classes,
                        const pcb::DesignRuleSet& rules, const QString& source)
    {
        ctx.info(QStringLiteral("Design model of %1").arg(source));
        ctx.info(QStringLiteral("  classes %1:").arg(classes.size()));
        for (const pcb::ClassKind kind :
             {pcb::ClassKind::Net, pcb::ClassKind::Component, pcb::ClassKind::Pad,
              pcb::ClassKind::Layer, pcb::ClassKind::FromTo, pcb::ClassKind::DifferentialPair,
              pcb::ClassKind::Polygon, pcb::ClassKind::Unknown}) {
            const QStringList names = classes.names(kind);
            if (names.isEmpty())
                continue;
            QStringList detail;
            for (const QString& n : names) {
                const pcb::NetClass* c = classes.byName(n);
                QString tag;
                if (c && c->superClass)
                    tag = QStringLiteral("built-in");
                else if (c && c->autoGenerated)
                    tag = QStringLiteral("auto");
                detail.append(tag.isEmpty() ? n : QStringLiteral("%1 [%2]").arg(n, tag));
            }
            ctx.info(QStringLiteral("    %1 (%2): %3")
                         .arg(pcb::classKindName(kind))
                         .arg(names.size())
                         .arg(detail.join(QStringLiteral(", "))));
        }
        ctx.info(QStringLiteral("  rules %1 in %2 kind(s):")
                     .arg(rules.size())
                     .arg(rules.kinds().size()));
        ctx.info(QStringLiteral("    %1").arg(rules.kindCounts().join(QStringLiteral(" · "))));
    }

    static void describe(CommandContext& ctx, const pcb::DesignRuleSet& rules, const QString& kind,
                         const pcb::ScopeSubject& a, const pcb::ScopeSubject& b)
    {
        const pcb::RuleResolution res = rules.resolve(kind, a, b);
        if (!res.found) {
            ctx.info(QStringLiteral("  %1: no rule applies").arg(kind));
        } else if (res.conflict) {
            ctx.info(QStringLiteral("  %1: AMBIGUOUS at priority %2 — tied: %3")
                         .arg(kind)
                         .arg(res.priority)
                         .arg(res.tied.join(QStringLiteral(", "))));
        } else {
            ctx.info(QStringLiteral("  %1: rule '%2' priority %3")
                         .arg(kind, res.ruleName)
                         .arg(res.priority));
        }
        if (const pcb::DesignRule* r = rules.byName(res.ruleName)) {
            QStringList params;
            for (const pcb::RuleParam& p : r->params) {
                if (params.size() >= 6) {
                    params.append(QStringLiteral("... %1 more").arg(int(r->params.size()) - 6));
                    break;
                }
                params.append(QStringLiteral("%1=%2").arg(p.name, p.raw));
            }
            ctx.info(QStringLiteral("      scope %1 / %2, nets %3, %4 param(s): %5")
                         .arg(r->scope1.isEmpty() ? QStringLiteral("—") : r->scope1,
                              r->scope2.isEmpty() ? QStringLiteral("—") : r->scope2,
                              r->netScope.isEmpty() ? QStringLiteral("—") : r->netScope)
                         .arg(r->params.size())
                         .arg(params.join(QStringLiteral(" "))));
        }
        if (!res.excluded.isEmpty())
            ctx.info(QStringLiteral("      not evaluated: %1")
                         .arg(res.excluded.join(QStringLiteral(" · "))));
        if (res.disabled > 0)
            ctx.info(QStringLiteral("      disabled: %1").arg(res.disabled));
    }

    static void resolve(CommandContext& ctx, const pcb::NetClassSet& classes,
                        const pcb::DesignRuleSet& rules, const QString& what, const QString& net,
                        int layer, bool isPad, const QString& comp, const QString& pad)
    {
        if (isPad)
            ctx.info(QStringLiteral("Pad %1.%2 — net '%3'").arg(comp, pad, net));
        else
            ctx.info(QStringLiteral("Net '%1'").arg(net));

        const pcb::NetClassResolution cr = classes.resolveNet(net);
        if (cr.ambiguous) {
            ctx.info(QStringLiteral("  class: AMBIGUOUS — claimed by %1")
                         .arg(cr.candidates.join(QStringLiteral(", "))));
        } else if (cr.className.isEmpty()) {
            ctx.info(QStringLiteral("  class: none (no net class lists this net)"));
        } else if (cr.viaSuperClass) {
            ctx.info(QStringLiteral("  class: '%1' (built-in catch-all, no user class claims it)")
                         .arg(cr.className));
        } else {
            ctx.info(QStringLiteral("  class: '%1' (user net class)").arg(cr.className));
        }

        pcb::ScopeSubject a;
        a.net = net;
        a.netClass = cr.className;
        a.component = comp;
        a.isPad = isPad;
        a.layer = layer;
        if (isPad)
            a.isComponent = false;

        describe(ctx, rules, QStringLiteral("Clearance"), a, pcb::ScopeSubject{});
        describe(ctx, rules, QStringLiteral("Width"), a, pcb::ScopeSubject{});
        if (isPad)
            describe(ctx, rules, QStringLiteral("PolygonConnect"), a, pcb::ScopeSubject{});
        // Named, so an empty answer is never mistaken for "no rule".
        const QStringList kinds = rules.kinds();
        QStringList notAsked;
        for (const QString& k : kinds)
            if (k != QLatin1String("Clearance") && k != QLatin1String("Width")
                && !(isPad && k == QLatin1String("PolygonConnect")))
                notAsked.append(k);
        (void)what;
        if (!notAsked.isEmpty())
            ctx.info(QStringLiteral("  other rule kinds present, not resolved here: %1")
                         .arg(notAsked.join(QStringLiteral(" "))));
    }
};

// ------------------------------------------------------------------ PCBDRC

// Minimal DRC: the chain net → class → rule → measurement, on two checks.
class PcbdrcCommand : public Command {
public:
    const char* name() const override { return "PCBDRC"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBDRC [FILE <board.PcbDoc>] [blank = the open board]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (!text.isEmpty()) {
            QStringList args = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (args.first().compare(QLatin1String("FILE"), Qt::CaseInsensitive) == 0 && args.size() > 1) {
                const PcbDocImportResult imp = importPcbDoc(args.at(1));
                if (!imp.ok) {
                    ctx.info(QStringLiteral("PCBDRC: %1").arg(imp.error));
                    return Step::cancelled();
                }
                const pcb::DrcReport rep = pcb::runDrc(*imp.document, imp.classSet, imp.ruleSet);
                for (const QString& line :
                     pcb::drcToText(rep, QFileInfo(args.at(1)).fileName()).split(QLatin1Char('\n')))
                    ctx.info(line);
                return Step::done();
            }
        }

        pcb::NetClassSet classes;
        pcb::DesignRuleSet rules;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (design.isEmpty()) {
            ctx.info(QStringLiteral("PCBDRC: the open document carries no design model — open a "
                                    ".PcbDoc, or use PCBDRC FILE <board.PcbDoc>"));
            return Step::cancelled();
        }
        pcb::pcbDesignFromJson(design, classes, rules);
        const pcb::DrcReport rep = pcb::runDrc(ctx.doc(), classes, rules);
        for (const QString& line : pcb::drcToText(rep, QStringLiteral("the open board")).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};

std::unique_ptr<Command> makePcbrules() { return std::make_unique<PcbrulesCommand>(); }
std::unique_ptr<Command> makePcbdrc() { return std::make_unique<PcbdrcCommand>(); }

} // namespace

void registerPcbCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbinfo);
    p.registerCommand(&makePcbrules);
    p.registerCommand(&makePcbdrc);
}

} // namespace viki
