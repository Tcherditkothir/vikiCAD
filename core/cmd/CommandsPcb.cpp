#include "CommandProcessor.h"

#include <algorithm>
#include <vector>

#include <QFile>
#include <QFileInfo>

#include "doc/Entity.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Connectivity.h"
#include "pcb/Drc.h"
#include "pcb/Gloss.h"
#include "pcb/ObjectTypes.h"
#include "pcb/RuleSets.h"
#include "query/Query.h"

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
        ctx.info(QStringLiteral("  silk texts            %1  (mirrored in file: %2)")
                     .arg(st.texts)
                     .arg(st.textsMirrored));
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

// ------------------------------------------------------------------- design
//
// The document's design model, as a rule library. A .vkd older than M5a holds
// only the flat `rules` array; pcbDesignFromJson lifts it into one applied set
// named "board", so every command below sees a library and never a special
// case.
bool loadDesign(CommandContext& ctx, pcb::NetClassSet& classes, pcb::RuleLibrary& lib)
{
    const QJsonObject design = ctx.doc().pcbDesign();
    if (design.isEmpty())
        return false;
    pcb::pcbDesignFromJson(design, classes, lib);
    return true;
}

// The same, with the clearance matrix that sits beside the sets under the same
// `pcb_design` object.
bool loadDesign(CommandContext& ctx, pcb::NetClassSet& classes, pcb::RuleLibrary& lib,
                pcb::ClearanceMatrix& matrix)
{
    const QJsonObject design = ctx.doc().pcbDesign();
    if (design.isEmpty())
        return false;
    pcb::pcbDesignFromJson(design, classes, lib, matrix);
    return true;
}

void storeDesign(CommandContext& ctx, const pcb::NetClassSet& classes, const pcb::RuleLibrary& lib)
{
    // A write that is not ABOUT the matrix must not erase it: the matrix of the
    // document is carried through a rules-only rewrite untouched.
    const pcb::ClearanceMatrix keep = pcb::ClearanceMatrix::fromJson(
        ctx.doc().pcbDesign().value(QStringLiteral("clearanceMatrix")).toObject());
    ctx.doc().setPcbDesign(pcb::pcbDesignToJson(classes, lib, keep));
}

void storeDesign(CommandContext& ctx, const pcb::NetClassSet& classes,
                 const pcb::RuleLibrary& lib, const pcb::ClearanceMatrix& matrix)
{
    ctx.doc().setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
}

// "1 applied" / "1 applied, 1 staged" — the state of the library in words.
QString libraryState(const pcb::RuleLibrary& lib)
{
    const int staged = lib.size() - lib.appliedCount();
    QString s = QStringLiteral("%1 applied").arg(lib.appliedCount());
    if (staged > 0)
        s += QStringLiteral(", %1 staged").arg(staged);
    return s;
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
            summary(ctx, imp.classSet, imp.ruleLibrary, QFileInfo(args.first()).fileName());
            return Step::done();
        }

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        const QString source = loadModel(ctx, classes, lib);
        if (source.isEmpty())
            return Step::cancelled();

        if (mode.isEmpty()) {
            summary(ctx, classes, lib, source);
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
            resolve(ctx, classes, lib, QStringLiteral("net"), args.join(QLatin1Char(' ')), layer,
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
        resolve(ctx, classes, lib, QStringLiteral("pad"), net,
                padLayer == 74 ? 0 : padLayer, true, comp, pad);
        return Step::done();
    }

private:
    // Loads the model from the open document (persisted by the importer).
    static QString loadModel(CommandContext& ctx, pcb::NetClassSet& classes, pcb::RuleLibrary& lib)
    {
        if (!loadDesign(ctx, classes, lib)) {
            ctx.info(QStringLiteral("PCBRULES: the open document carries no design model — open a "
                                    ".PcbDoc (the importer attaches classes and rules), or use "
                                    "PCBRULES FILE <board.PcbDoc>"));
            return QString();
        }
        return QStringLiteral("open document");
    }

    static void summary(CommandContext& ctx, const pcb::NetClassSet& classes,
                        const pcb::RuleLibrary& lib, const QString& source)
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

        // The sets come first: which set a rule lives in is now part of the
        // answer, and a staged set is named as staged rather than looking
        // applied.
        ctx.info(QStringLiteral("  rule sets %1 (%2):").arg(lib.size()).arg(libraryState(lib)));
        for (const pcb::RuleSet& s : lib.sets) {
            ctx.info(QStringLiteral("    '%1' priority %2 %3 · %4 rule(s) in %5 kind(s)%6")
                         .arg(s.name)
                         .arg(s.priority)
                         .arg(s.applied ? QStringLiteral("applied") : QStringLiteral("STAGED"))
                         .arg(s.rules.size())
                         .arg(s.rules.kinds().size())
                         .arg(s.source.isEmpty() ? QString()
                                                 : QStringLiteral(" · %1").arg(s.source)));
        }
        const pcb::DesignRuleSet applied = lib.flatten();
        ctx.info(QStringLiteral("  rules in force %1 in %2 kind(s):")
                     .arg(applied.size())
                     .arg(applied.kinds().size()));
        ctx.info(QStringLiteral("    %1").arg(applied.kindCounts().join(QStringLiteral(" · "))));
    }

    static void describe(CommandContext& ctx, const pcb::RuleLibrary& lib, const QString& kind,
                         const pcb::ScopeSubject& a, const pcb::ScopeSubject& b)
    {
        const pcb::RuleResolution res = lib.resolve(kind, a, b);
        const QString setTag = res.ruleSet.isEmpty()
                                   ? QString()
                                   : QStringLiteral(" of set '%1' (priority %2)")
                                         .arg(res.ruleSet)
                                         .arg(res.setPriority);
        if (!res.found) {
            ctx.info(QStringLiteral("  %1: no rule applies").arg(kind));
        } else if (res.conflict) {
            ctx.info(QStringLiteral("  %1: AMBIGUOUS at priority %2 — tied: %3%4")
                         .arg(kind)
                         .arg(res.priority)
                         .arg(res.tied.isEmpty() ? QStringLiteral("(none named)")
                                                 : res.tied.join(QStringLiteral(", ")),
                              res.tiedSets.isEmpty()
                                  ? QString()
                                  : QStringLiteral(" — sets tied: %1")
                                        .arg(res.tiedSets.join(QStringLiteral(", ")))));
        } else {
            ctx.info(QStringLiteral("  %1: rule '%2' priority %3%4")
                         .arg(kind, res.ruleName)
                         .arg(res.priority)
                         .arg(setTag));
        }
        if (!res.overridden.isEmpty())
            ctx.info(QStringLiteral("      outranked by set priority: %1")
                         .arg(res.overridden.join(QStringLiteral(" · "))));
        const pcb::RuleSet* set = lib.byName(res.ruleSet);
        const pcb::DesignRule* r = set ? set->rules.byName(res.ruleName) : nullptr;
        if (r) {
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
                        const pcb::RuleLibrary& lib, const QString& what, const QString& net,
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

        describe(ctx, lib, QStringLiteral("Clearance"), a, pcb::ScopeSubject{});
        describe(ctx, lib, QStringLiteral("Width"), a, pcb::ScopeSubject{});
        if (isPad)
            describe(ctx, lib, QStringLiteral("PolygonConnect"), a, pcb::ScopeSubject{});
        // Named, so an empty answer is never mistaken for "no rule".
        const QStringList kinds = lib.flatten().kinds();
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

// ----------------------------------------------------------------- RULESET

// Rule sets as reusable objects. The gap R1 left open — Altium files its rules
// into named, exportable "Rule Sets" with a global priority between them, KiCad
// 9 does not — is closed here on top of the S6 model:
//
//   RULESET LIST                     every set: priority, applied/staged, size, hash
//   RULESET SHOW <name>              one set, rule by rule
//   RULESET EXPORT <name> [<file>]    JSON text: to the file, or to the log
//   RULESET IMPORT <file>            adds a STAGED set (or replaces its namesake
//                                    in place, keeping its applied state)
//   RULESET APPLY <name> [PRIORITY <n>]
//                                    brings the set into force, optionally at
//                                    a new global priority
//
// Nothing here measures anything: it edits the model PCBDRC and PCBRULES read,
// so an imported set changes the DRC only once APPLY has said so.
class RulesetCommand : public Command {
public:
    const char* name() const override { return "RULESET"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("RULESET [LIST | SHOW <name> | EXPORT <name> [<file>] | "
                                         "IMPORT <file> | APPLY <name> [PRIORITY <n>]]:"));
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
        if (args.isEmpty())
            return list(ctx);

        const QString verb = args.takeFirst().toUpper();
        if (verb == QLatin1String("LIST"))
            return list(ctx);
        if (verb == QLatin1String("SHOW")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("RULESET SHOW: give a set name"));
                return Step::cancelled();
            }
            return show(ctx, args.join(QLatin1Char(' ')));
        }
        if (verb == QLatin1String("EXPORT"))
            return exportSet(ctx, args);
        if (verb == QLatin1String("IMPORT")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("RULESET IMPORT: give the .json path"));
                return Step::cancelled();
            }
            return importSet(ctx, args.first());
        }
        if (verb == QLatin1String("APPLY"))
            return applySet(ctx, args);

        ctx.info(QStringLiteral("RULESET: unknown action '%1' — LIST, SHOW, EXPORT, IMPORT, APPLY")
                     .arg(verb));
        return Step::cancelled();
    }

private:
    static QString shortHash(const QString& hex) { return hex.left(16); }

    // The model of the open document, or a message naming why there is none.
    // `allowEmpty` is for IMPORT: a document with no board can still be given a
    // rule set (that is how a rule library is authored from scratch).
    static bool model(CommandContext& ctx, pcb::NetClassSet& classes, pcb::RuleLibrary& lib,
                      bool allowEmpty)
    {
        if (loadDesign(ctx, classes, lib))
            return true;
        if (allowEmpty) {
            classes = pcb::NetClassSet{};
            lib = pcb::RuleLibrary{};
            return true;
        }
        ctx.info(QStringLiteral("RULESET: the open document carries no design model — open a board "
                                "(PCBRULES FILE <board.PcbDoc> then --save-as), or import a set "
                                "into this one with RULESET IMPORT <file>"));
        return false;
    }

    static Step list(CommandContext& ctx)
    {
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        if (!model(ctx, classes, lib, false))
            return Step::cancelled();
        if (lib.empty()) {
            ctx.info(QStringLiteral("RULESET LIST: the design model carries no rule set"));
            return Step::done();
        }
        ctx.info(QStringLiteral("Rule sets of the open document (%1 set(s), %2)")
                     .arg(lib.size())
                     .arg(libraryState(lib)));
        for (const pcb::RuleSet& s : lib.sets) {
            ctx.info(QStringLiteral("  '%1'  priority %2  %3  %4 rule(s) in %5 kind(s)  "
                                    "rules-sha256 %6…  %7")
                         .arg(s.name)
                         .arg(s.priority)
                         .arg(s.applied ? QStringLiteral("applied") : QStringLiteral("STAGED "))
                         .arg(s.rules.size())
                         .arg(s.rules.kinds().size())
                         .arg(shortHash(lib.rulesHash(s.name)),
                              s.source.isEmpty() ? QStringLiteral("(no source)") : s.source));
        }
        // The order resolution actually consults, which is the set priority
        // order and not the insertion order.
        std::vector<const pcb::RuleSet*> order;
        for (const pcb::RuleSet& s : lib.sets)
            if (s.applied)
                order.push_back(&s);
        std::stable_sort(order.begin(), order.end(),
                         [](const pcb::RuleSet* x, const pcb::RuleSet* y) {
                             return x->priority < y->priority;
                         });
        QStringList names;
        for (const pcb::RuleSet* s : order)
            names.append(QStringLiteral("%1 (priority %2)").arg(s->name).arg(s->priority));
        ctx.info(QStringLiteral("  resolution consults, in order: %1")
                     .arg(names.join(QStringLiteral(" → "))));
        ctx.info(QStringLiteral("  rules in force: %1").arg(lib.ruleCount(true)));
        return Step::done();
    }

    static Step show(CommandContext& ctx, const QString& name)
    {
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        if (!model(ctx, classes, lib, false))
            return Step::cancelled();
        const pcb::RuleSet* s = lib.byName(name);
        if (!s) {
            ctx.info(QStringLiteral("RULESET SHOW: no rule set named '%1' — present: %2")
                         .arg(name, lib.names().isEmpty() ? QStringLiteral("(none)")
                                                          : lib.names().join(QStringLiteral(", "))));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("Rule set '%1'").arg(s->name));
        ctx.info(QStringLiteral("  priority %1 (1 = highest), %2, %3 rule(s) in %4 kind(s)")
                     .arg(s->priority)
                     .arg(s->applied ? QStringLiteral("applied") : QStringLiteral("STAGED"))
                     .arg(s->rules.size())
                     .arg(s->rules.kinds().size()));
        if (!s->source.isEmpty())
            ctx.info(QStringLiteral("  source %1").arg(s->source));
        ctx.info(QStringLiteral("  rules sha256 %1").arg(lib.rulesHash(s->name)));
        ctx.info(QStringLiteral("  %1").arg(s->rules.kindCounts().join(QStringLiteral(" · "))));
        for (const pcb::DesignRule& r : s->rules.rules) {
            QStringList params;
            for (const pcb::RuleParam& p : r.params)
                params.append(QStringLiteral("%1=%2").arg(p.name, p.raw));
            ctx.info(QStringLiteral("    %1 '%2' priority %3%4  scope %5 / %6  nets %7  %8")
                         .arg(r.kind, r.name)
                         .arg(r.priority)
                         .arg(r.enabled ? QString() : QStringLiteral(" DISABLED"))
                         .arg(r.scope1.isEmpty() ? QStringLiteral("—") : r.scope1,
                              r.scope2.isEmpty() ? QStringLiteral("—") : r.scope2,
                              r.netScope.isEmpty() ? QStringLiteral("—") : r.netScope)
                         .arg(params.join(QStringLiteral(" "))));
        }
        return Step::done();
    }

    static Step exportSet(CommandContext& ctx, const QStringList& args)
    {
        if (args.isEmpty()) {
            ctx.info(QStringLiteral("RULESET EXPORT: give a set name, then optionally a file"));
            return Step::cancelled();
        }
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        if (!model(ctx, classes, lib, false))
            return Step::cancelled();
        const pcb::RuleSet* s = lib.byName(args.first());
        if (!s) {
            ctx.info(QStringLiteral("RULESET EXPORT: no rule set named '%1' — present: %2")
                         .arg(args.first(), lib.names().isEmpty()
                                                ? QStringLiteral("(none)")
                                                : lib.names().join(QStringLiteral(", "))));
            return Step::cancelled();
        }
        const QString hash = lib.rulesHash(s->name);
        const QByteArray text = pcb::ruleSetExportText(*s);
        if (args.size() < 2) {
            // No file: the text itself, so a headless run can pipe it.
            ctx.info(QStringLiteral("Rule set '%1' as JSON (%2 byte(s), %3 rule(s), rules sha256 %4)")
                         .arg(s->name)
                         .arg(text.size())
                         .arg(s->rules.size())
                         .arg(hash));
            for (const QString& line : QString::fromUtf8(text).split(QLatin1Char('\n')))
                if (!line.isEmpty())
                    ctx.info(line);
            return Step::done();
        }
        const QString path = args.at(1);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            ctx.info(QStringLiteral("RULESET EXPORT: cannot write %1: %2").arg(path, f.errorString()));
            return Step::cancelled();
        }
        const qint64 written = f.write(text);
        f.close();
        if (written != text.size()) {
            ctx.info(QStringLiteral("RULESET EXPORT: %1 of %2 byte(s) written to %3")
                         .arg(written)
                         .arg(text.size())
                         .arg(path));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("RULESET EXPORT: '%1' → %2 (%3 byte(s), %4 rule(s), rules sha256 %5)")
                     .arg(s->name, path)
                     .arg(text.size())
                     .arg(s->rules.size())
                     .arg(hash));
        return Step::done();
    }

    static Step importSet(CommandContext& ctx, const QString& path)
    {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            ctx.info(QStringLiteral("RULESET IMPORT: cannot read %1: %2").arg(path, f.errorString()));
            return Step::cancelled();
        }
        const QByteArray text = f.readAll();
        pcb::RuleSet incoming;
        QString error;
        if (!pcb::ruleSetImportText(text, incoming, &error)) {
            ctx.info(QStringLiteral("RULESET IMPORT: %1: %2").arg(path, error));
            return Step::cancelled();
        }

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        const bool hadModel = model(ctx, classes, lib, true);
        (void)hadModel;

        if (pcb::RuleSet* existing = lib.byName(incoming.name)) {
            // Replacing a set keeps the slot and the applied state: importing an
            // update must not quietly take the board's rules out of force.
            const bool wasApplied = existing->applied;
            const int priority = existing->priority;
            const int wasRules = existing->rules.size();
            incoming.applied = wasApplied;
            incoming.priority = priority;
            *existing = incoming;
            {
                // An import is an EDIT of the model, so it is undoable as one step
                // (E4): one UNDO takes the set back to what the document had.
                TransactionScope tx(ctx.doc(), QStringLiteral("RULESET IMPORT"));
                storeDesign(ctx, classes, lib);
                tx.commit();
            }
            ctx.info(QStringLiteral("RULESET IMPORT: %1 replaced set '%2' in place — %3 rule(s) "
                                    "(was %4), priority %5, %6")
                         .arg(path, incoming.name)
                         .arg(incoming.rules.size())
                         .arg(wasRules)
                         .arg(priority)
                         .arg(wasApplied ? QStringLiteral("still applied") : QStringLiteral("still STAGED")));
        } else {
            incoming.applied = false; // staged: importing changes nothing yet
            QString addError;
            if (!lib.add(incoming, &addError)) {
                ctx.info(QStringLiteral("RULESET IMPORT: %1").arg(addError));
                return Step::cancelled();
            }
            {
                TransactionScope tx(ctx.doc(), QStringLiteral("RULESET IMPORT"));
                storeDesign(ctx, classes, lib);
                tx.commit();
            }
            ctx.info(QStringLiteral("RULESET IMPORT: %1 → set '%2', %3 rule(s), priority %4, STAGED")
                         .arg(path, incoming.name)
                         .arg(incoming.rules.size())
                         .arg(incoming.priority));
            ctx.info(QStringLiteral("  the set is NOT in force yet: RULESET APPLY %1 brings it in")
                         .arg(incoming.name));
        }
        ctx.info(QStringLiteral("  rules sha256 %1").arg(lib.rulesHash(incoming.name)));
        return Step::done();
    }

    static Step applySet(CommandContext& ctx, const QStringList& args)
    {
        if (args.isEmpty()) {
            ctx.info(QStringLiteral("RULESET APPLY: give a set name [PRIORITY <n>]"));
            return Step::cancelled();
        }
        QString name = args.first();
        int newPriority = 0;
        for (int i = 1; i < args.size(); ++i) {
            if (args.at(i).compare(QLatin1String("PRIORITY"), Qt::CaseInsensitive) == 0) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("RULESET APPLY: PRIORITY needs a number"));
                    return Step::cancelled();
                }
                bool ok = false;
                newPriority = args.at(i + 1).toInt(&ok);
                if (!ok || newPriority < 1) {
                    ctx.info(QStringLiteral("RULESET APPLY: priority '%1' is not a number >= 1 "
                                            "(1 = highest)").arg(args.at(i + 1)));
                    return Step::cancelled();
                }
                break;
            }
        }

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        if (!model(ctx, classes, lib, false))
            return Step::cancelled();
        pcb::RuleSet* s = lib.byName(name);
        if (!s) {
            ctx.info(QStringLiteral("RULESET APPLY: no rule set named '%1' — present: %2")
                         .arg(name, lib.names().isEmpty() ? QStringLiteral("(none)")
                                                          : lib.names().join(QStringLiteral(", "))));
            return Step::cancelled();
        }
        const bool wasApplied = s->applied;
        const QString setSource = s->source;
        const int setRules = s->rules.size();
        {
            // A priority change is an edit of the model: one transaction, one undo.
            TransactionScope tx(ctx.doc(), QStringLiteral("RULESET APPLY"));
            s->applied = true;
            if (newPriority > 0)
                s->priority = newPriority;
            storeDesign(ctx, classes, lib);
            tx.commit();
        }

        ctx.info(QStringLiteral("RULESET APPLY: '%1' is in force — priority %2, %3 rule(s)%4")
                     .arg(s->name)
                     .arg(s->priority)
                     .arg(setRules)
                     .arg(wasApplied ? QStringLiteral(" (it already was)")
                                     : QStringLiteral(" (was staged)")));
        if (!setSource.isEmpty())
            ctx.info(QStringLiteral("  source %1").arg(setSource));

        // Two applied sets at the same priority is a tie the resolution will
        // report; say it now, at the moment the state was created.
        QStringList samePriority;
        for (const pcb::RuleSet& other : lib.sets)
            if (!(&other == s) && other.applied && other.priority == s->priority)
                samePriority.append(other.name);
        if (!samePriority.isEmpty())
            ctx.info(QStringLiteral("  note: same priority as %1 — a rule of equal specificity in "
                                    "both will be reported as a tie, not decided")
                         .arg(samePriority.join(QStringLiteral(", "))));
        return Step::done();
    }
};

// ------------------------------------------------------------ PCBCLEARANCE

// The clearance matrix of the document: one distance per PAIR of object types
// (pad/pad, pad/track, pad/via, track/track, track/via, via/via…), each entry
// optionally restricted to an exact layer or to a KIND of layer. Authored here;
// PCBDRC consults it as the LAST link of the chain, so a pair the board's own
// Clearance rule already answers is never re-answered.
class PcbclearanceCommand : public Command {
public:
    const char* name() const override { return "PCBCLEARANCE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("PCBCLEARANCE [SHOW | SET pad/track <mm> [LAYER <n>|KIND "
                           "surface|inner|bottom] | DEFAULT <mm> | CLEAR pad/track "
                           "[LAYER <n>|KIND <k>] | CLEAR ALL] [blank = show]:"));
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
        QString verb = args.isEmpty() ? QStringLiteral("SHOW") : args.takeFirst().toUpper();

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        // A board that carries no design model can still be given a matrix: an
        // empty model is written back with it.
        loadDesign(ctx, classes, lib, matrix);

        if (verb == QLatin1String("SHOW"))
            return show(ctx, matrix);

        if (verb == QLatin1String("SET")) {
            pcb::ClearanceEntry e;
            if (!parseEntry(ctx, args, e))
                return Step::cancelled();
            if (!(e.mm > 0.0)) {
                ctx.info(QStringLiteral("PCBCLEARANCE SET: the distance must be > 0 mm"));
                return Step::cancelled();
            }
            {
                TransactionScope tx(ctx.doc(), QStringLiteral("PCBCLEARANCE SET"));
                matrix.set(e.a, e.b, e.mm, e.layer, e.layerKind);
                storeDesign(ctx, classes, lib, matrix);
                tx.commit();
            }
            ctx.info(QStringLiteral("PCBCLEARANCE SET: %1  %2 mm  on %3")
                         .arg(e.pair())
                         .arg(e.mm, 0, 'f', 4)
                         .arg(where(e.layer, e.layerKind)));
            ctx.info(QStringLiteral("  in force for pairs no Clearance rule answers; "
                                    "%1 entr(ies) in the matrix")
                         .arg(matrix.size()));
            return Step::done();
        }

        if (verb == QLatin1String("DEFAULT")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("PCBCLEARANCE DEFAULT: give a distance in mm"));
                return Step::cancelled();
            }
            bool ok = false;
            const double mm = args.first().toDouble(&ok);
            if (!ok || mm <= 0.0) {
                ctx.info(QStringLiteral("PCBCLEARANCE DEFAULT: '%1' is not a distance > 0 mm")
                             .arg(args.first()));
                return Step::cancelled();
            }
            {
                TransactionScope tx(ctx.doc(), QStringLiteral("PCBCLEARANCE DEFAULT"));
                matrix.hasDefault = true;
                matrix.defaultMm = mm;
                storeDesign(ctx, classes, lib, matrix);
                tx.commit();
            }
            ctx.info(QStringLiteral("PCBCLEARANCE DEFAULT: %1 mm for every pair the matrix does "
                                    "not name").arg(mm, 0, 'f', 4));
            return Step::done();
        }

        if (verb == QLatin1String("CLEAR")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("PCBCLEARANCE CLEAR: give pad/track (optionally LAYER "
                                        "or KIND), or ALL"));
                return Step::cancelled();
            }
            if (args.first().compare(QLatin1String("ALL"), Qt::CaseInsensitive) == 0) {
                const int was = matrix.size();
                const bool hadDefault = matrix.hasDefault;
                {
                    TransactionScope tx(ctx.doc(), QStringLiteral("PCBCLEARANCE CLEAR ALL"));
                    matrix.clear();
                    storeDesign(ctx, classes, lib, matrix);
                    tx.commit();
                }
                ctx.info(QStringLiteral("PCBCLEARANCE CLEAR ALL: %1 entr(ies)%2 removed")
                             .arg(was)
                             .arg(hadDefault ? QStringLiteral(" and the default") : QString()));
                return Step::done();
            }
            pcb::ClearanceEntry e;
            if (!parsePair(ctx, args, e))
                return Step::cancelled();
            const int gone = matrix.remove(e.a, e.b, e.layer > 0 ? e.layer : -1, e.layerKind);
            if (gone == 0) {
                ctx.info(QStringLiteral("PCBCLEARANCE CLEAR: no entry for %1 %2")
                             .arg(e.pair(), where(e.layer, e.layerKind)));
                return Step::cancelled();
            }
            {
                TransactionScope tx(ctx.doc(), QStringLiteral("PCBCLEARANCE CLEAR"));
                storeDesign(ctx, classes, lib, matrix);
                tx.commit();
            }
            ctx.info(QStringLiteral("PCBCLEARANCE CLEAR: %1 entr(ies) of %2 on %3 removed")
                         .arg(gone)
                         .arg(e.pair(), where(e.layer, e.layerKind)));
            return Step::done();
        }

        ctx.info(QStringLiteral("PCBCLEARANCE: '%1' is not a verb — SHOW, SET, DEFAULT, CLEAR")
                     .arg(verb));
        return Step::cancelled();
    }

private:
    static QString where(int layerIn, const QString& kind)
    {
        if (layerIn > 0)
            return QStringLiteral("layer %1").arg(layerIn);
        if (!kind.isEmpty())
            return QStringLiteral("%1 layers").arg(kind);
        return QStringLiteral("any layer");
    }

    static Step show(CommandContext& ctx, const pcb::ClearanceMatrix& matrix)
    {
        if (matrix.empty()) {
            ctx.info(QStringLiteral("Clearance matrix: none — the DRC answers every pair from the "
                                    "Clearance rule alone"));
            ctx.info(QStringLiteral("  PCBCLEARANCE SET pad/track 0.2 [KIND surface] adds one"));
            return Step::done();
        }
        ctx.info(QStringLiteral("Clearance matrix of the open document (%1 entr(ies)%2)")
                     .arg(matrix.size())
                     .arg(matrix.hasDefault ? QStringLiteral(", default %1 mm")
                                                  .arg(matrix.defaultMm, 0, 'f', 4)
                                            : QStringLiteral(", no default")));
        for (const QString& line : matrix.describe())
            ctx.info(QStringLiteral("  %1").arg(line));
        ctx.info(QStringLiteral("  consulted by PCBDRC only for pairs no Clearance rule "
                                "answers (specificity → set priority → matrix)"));
        return Step::done();
    }

    // "pad/track" (or "PAD/PAD"), then the distance when `withMm`, then the
    // optional LAYER <n> / KIND <surface|inner|bottom> restriction.
    static bool parsePair(CommandContext& ctx, const QStringList& args, pcb::ClearanceEntry& out)
    {
        if (args.isEmpty()) {
            ctx.info(QStringLiteral("PCBCLEARANCE: give a pair, e.g. pad/track"));
            return false;
        }
        const QStringList two = args.first().split(QLatin1Char('/'));
        if (two.size() != 2 || !pcb::clearanceObjectFromName(two.at(0), out.a)
            || !pcb::clearanceObjectFromName(two.at(1), out.b)) {
            ctx.info(QStringLiteral("PCBCLEARANCE: '%1' is not a pair — the object types are pad, "
                                    "track (arc), via, fill, written pad/track")
                         .arg(args.first()));
            return false;
        }
        return true;
    }

    static bool parseRestriction(CommandContext& ctx, const QStringList& args, int from,
                                  pcb::ClearanceEntry& out)
    {
        for (int i = from; i < args.size(); ++i) {
            const QString key = args.at(i).toUpper();
            if (key == QLatin1String("LAYER")) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("PCBCLEARANCE: LAYER needs a copper layer number"));
                    return false;
                }
                bool ok = false;
                const int n = args.at(i + 1).toInt(&ok);
                if (!ok || n < 1 || n > 32) {
                    ctx.info(QStringLiteral("PCBCLEARANCE: '%1' is not a copper layer (1..32)")
                                 .arg(args.at(i + 1)));
                    return false;
                }
                out.layer = n;
                out.layerKind.clear();
                ++i;
            } else if (key == QLatin1String("KIND")) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("PCBCLEARANCE: KIND needs surface, inner or bottom"));
                    return false;
                }
                const QString k = args.at(i + 1).toLower();
                if (k != QLatin1String("surface") && k != QLatin1String("inner")
                    && k != QLatin1String("bottom")) {
                    ctx.info(QStringLiteral("PCBCLEARANCE: '%1' is not a layer kind — surface, "
                                            "inner, bottom").arg(args.at(i + 1)));
                    return false;
                }
                out.layer = 0;
                out.layerKind = k;
                ++i;
            } else {
                ctx.info(QStringLiteral("PCBCLEARANCE: '%1' is not a restriction — LAYER <n> or "
                                        "KIND <surface|inner|bottom>").arg(args.at(i)));
                return false;
            }
        }
        return true;
    }

    static bool parseEntry(CommandContext& ctx, const QStringList& args, pcb::ClearanceEntry& out)
    {
        if (!parsePair(ctx, args, out))
            return false;
        if (args.size() < 2) {
            ctx.info(QStringLiteral("PCBCLEARANCE SET: give a distance in mm"));
            return false;
        }
        bool ok = false;
        out.mm = args.at(1).toDouble(&ok);
        if (!ok) {
            ctx.info(QStringLiteral("PCBCLEARANCE SET: '%1' is not a distance in mm")
                         .arg(args.at(1)));
            return false;
        }
        return parseRestriction(ctx, args, 2, out);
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
                const pcb::DrcReport rep =
                    pcb::runDrc(*imp.document, imp.classSet, imp.ruleLibrary);
                for (const QString& line :
                     pcb::drcToText(rep, QFileInfo(args.at(1)).fileName()).split(QLatin1Char('\n')))
                    ctx.info(line);
                return Step::done();
            }
        }

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (design.isEmpty()) {
            ctx.info(QStringLiteral("PCBDRC: the open document carries no design model — open a "
                                    ".PcbDoc, or use PCBDRC FILE <board.PcbDoc>"));
            return Step::cancelled();
        }
        pcb::pcbDesignFromJson(design, classes, lib, matrix);
        const pcb::DrcReport rep = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        for (const QString& line : pcb::drcToText(rep, QStringLiteral("the open board")).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};

std::unique_ptr<Command> makePcbrules() { return std::make_unique<PcbrulesCommand>(); }
// ----------------------------------------------------------------- PCBGLOSS

// M7 — gloss / retracing of a route SELECTION (R1, item M7 of
// docs/manques-altium-vs-kicad9-2026-11-29.md). The command is the CLI/IPC face
// of pcb/Gloss.h: it decides WHAT is in scope (the selection, or a query), wraps
// the whole gloss in ONE transaction so a single UNDO restores the document, and
// publishes the before/after pair the card demands — segments, corners, length
// and the DRC verdict — around the mutation.
//
//   PCBGLOSS [MERGE] [DEV <mm>] [WHERE <query>] [blank = the current selection]
//
// MERGE restricts the gloss to collinear joints (length-preserving tidy-up);
// without it, bending nodes are replaced by their chord (a retrace that
// shortens). DEV caps how far a chord may stray from the corner it replaces
// (default 1 mm; 0 = no cap). Masked objects are non-editable (M4) and are
// refused by name.
class PcbglossCommand : public Command {
public:
    const char* name() const override { return "PCBGLOSS"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBGLOSS [MERGE] [DEV <mm>] [WHERE <query>] [blank = the "
                                         "current selection]:"));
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

        pcb::GlossOptions options;
        options.straightenCorners = true;

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString expression;
        for (int i = 0; i < words.size(); ++i) {
            const QString w = words.at(i);
            const QString upper = w.toUpper();
            if (upper == QLatin1String("MERGE")) {
                options.straightenCorners = false;
                continue;
            }
            if (upper == QLatin1String("WHERE")) {
                expression = words.mid(i + 1).join(QLatin1Char(' ')).trimmed();
                break;
            }
            if (upper == QLatin1String("DEV")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("PCBGLOSS DEV: give a distance in mm (0 = no cap)"));
                    return Step::cancelled();
                }
                bool ok = false;
                const double mm = words.at(i + 1).toDouble(&ok);
                if (!ok || mm < 0.0) {
                    ctx.info(QStringLiteral("PCBGLOSS DEV: '%1' is not a distance >= 0 mm")
                                 .arg(words.at(i + 1)));
                    return Step::cancelled();
                }
                options.maxDeviation = mm;
                ++i;
                continue;
            }
            ctx.info(QStringLiteral("PCBGLOSS: '%1' is not an option — MERGE, WHERE <query>, or "
                                    "nothing for the current selection")
                         .arg(w));
            return Step::cancelled();
        }

        // ------------------------------------------------------------- scope
        std::vector<EntityId> ids;
        QString source;
        if (!expression.isEmpty()) {
            const query::Parsed parsed = query::parse(expression);
            if (!parsed.ok()) {
                ctx.info(QStringLiteral("PCBGLOSS: %1").arg(parsed.error.toString()));
                return Step::cancelled();
            }
            const query::Result r = query::run(ctx.doc(), parsed, query::Domain::Auto);
            if (!r.ok) {
                ctx.info(QStringLiteral("PCBGLOSS: %1").arg(r.error.toString()));
                return Step::cancelled();
            }
            ids.reserve(r.matches.size());
            for (const query::Match& m : r.matches)
                ids.push_back(m.id);
            source = QStringLiteral("the query '%1' (%2 object(s))").arg(expression).arg(ids.size());
        } else {
            ids = ctx.selection().ids();
            source = QStringLiteral("the selection (%1 object(s))").arg(ids.size());
        }

        int masked = 0;
        if (!ids.empty()) {
            std::vector<EntityId> editable;
            editable.reserve(ids.size());
            for (const EntityId id : ids) {
                if (ctx.mask().editable(id))
                    editable.push_back(id);
                else
                    ++masked;
            }
            ids.swap(editable);
        }
        if (ids.empty()) {
            ctx.info(QStringLiteral("PCBGLOSS: nothing to gloss in %1%2 — build a selection with "
                                    "QUERY SELECT <expression>, or name one with WHERE")
                         .arg(source)
                         .arg(masked > 0 ? QStringLiteral(" (%1 object(s) masked and therefore "
                                                          "non-editable)")
                                              .arg(masked)
                                        : QString()));
            return Step::cancelled();
        }

        // ------------------------------------------------------- design model
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (!design.isEmpty())
            pcb::pcbDesignFromJson(design, classes, lib, matrix);

        const pcb::DrcReport drcBefore = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestBefore = queryjson::documentDigest(ctx.doc());

        // --------------------------------------------------------- the gloss
        pcb::GlossReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBGLOSS"));
            rep = pcb::glossBoard(ctx.doc(), ids, classes, lib, matrix, options);
            if (rep.merges + rep.straightenings > 0)
                tx.commit();
            else
                tx.rollback(); // nothing changed: no empty step in the journal
        }
        for (const EntityId gone : rep.deleted)
            ctx.selection().remove(gone);

        const pcb::DrcReport drcAfter = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestAfter = queryjson::documentDigest(ctx.doc());

        // ------------------------------------------------------------ report
        if (masked > 0)
            ctx.info(QStringLiteral("PCBGLOSS: %1 masked object(s) are non-editable and were left "
                                    "out of the scope")
                         .arg(masked));
        for (const QString& line : pcb::glossToText(rep, source).split(QLatin1Char('\n')))
            ctx.info(line);

        // The guardrail, published as the card asks: 0 before AND 0 after.
        ctx.info(QStringLiteral("  DRC         %1 violation(s) before → %2 after "
                                "(width %3/%4, clearance %5/%6; closest %7 mm)")
                     .arg(drcBefore.totalViolations())
                     .arg(drcAfter.totalViolations())
                     .arg(drcBefore.widthViolations)
                     .arg(drcAfter.widthViolations)
                     .arg(drcBefore.clearanceViolations)
                     .arg(drcAfter.clearanceViolations)
                     .arg(drcAfter.minClearance, 0, 'f', 4));
        if (drcBefore.totalViolations() == 0 && drcAfter.totalViolations() == 0)
            ctx.info(QStringLiteral("  the gloss introduced no DRC violation (0 before, 0 after)"));
        else if (drcAfter.totalViolations() > drcBefore.totalViolations())
            ctx.info(QStringLiteral("  WARNING: the gloss ADDED %1 violation(s) — this is a bug, "
                                    "run PCBDRC to name them")
                         .arg(drcAfter.totalViolations() - drcBefore.totalViolations()));

        const bool changed = rep.merges + rep.straightenings > 0;
        ctx.info(QStringLiteral("  document    %1 → %2  (%3)")
                     .arg(digestBefore.left(16),
                          changed ? digestAfter.left(16) : digestBefore.left(16),
                          changed ? QStringLiteral("one transaction 'PCBGLOSS': a single UNDO "
                                                   "restores the document")
                                  : QStringLiteral("unchanged — nothing was journaled")));
        return Step::done();
    }
};

// PCBVIS — show/hide PCB object FAMILIES in the 2D canvas.
//
//   PCBVIS                     report the five families and their state
//   PCBVIS <kind> [ON|OFF]     show/hide one family (no state = toggle)
//   PCBVIS ALL ON|OFF          all five at once
//
// <kind> is tracks (track + arc), vias, pads, texts (text/designator/comment)
// or regions (fill/region/region_hole) — the groups of pcb/ObjectTypes.h.
//
// This is a RENDER filter and nothing else: no entity is deleted, no
// transaction is opened, the document digest does not move, and an object
// hidden here is also out of reach of picking/selection (a hidden object you
// can still click is a trap). The state belongs to the view, so it is not
// persisted in the .vkd and does not survive a window restart — same contract
// as the M4 mask and BOARDVIEW presets.
class PcbvisCommand : public Command {
public:
    const char* name() const override { return "PCBVIS"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.view())
            return fail(ctx, QStringLiteral(
                                   "PCBVIS drives the 2D canvas: no view is attached here "
                                   "(headless CLI). Use the GUI or `connect exec`."));
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Object type [Tracks/Vias/Pads/Texts/Regions/All] "
                                         "(Enter = report):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_st) {
        case St::Kind: {
            if (v.kind == InputValue::Kind::Finish) {
                report(ctx);
                return Step::done();
            }
            if (v.kind != InputValue::Kind::Keyword) {
                ctx.info(QStringLiteral("expected a type: Tracks, Vias, Pads, Texts, "
                                        "Regions or All"));
                return Step::cancelled();
            }
            if (v.text == QLatin1String("ALL") || v.text == QLatin1String("A")) {
                m_all = true;
                m_st = St::State;
                return Step::cont(InputKind::Keyword,
                                  QStringLiteral("Show or hide all five [On/Off]:"));
            }
            m_kind = pcb::kindFromToken(v.text);
            if (m_kind == pcb::ObjKind::None) {
                ctx.info(QStringLiteral("unknown object type '%1' (try Tracks, Vias, "
                                        "Pads, Texts, Regions or All)")
                             .arg(v.text.toLower()));
                return Step::cancelled();
            }
            m_st = St::State;
            return Step::cont(InputKind::Keyword, QStringLiteral("Show or hide [On/Off]:"));
        }
        case St::State: {
            const QString t = pcb::kindToken(m_kind);
            bool on = false;
            if (v.kind == InputValue::Kind::Keyword &&
                (v.text == QLatin1String("ON") || v.text == QLatin1String("O") ||
                 v.text == QLatin1String("SHOW"))) {
                on = true;
            } else if (v.kind == InputValue::Kind::Keyword &&
                       (v.text == QLatin1String("OFF") || v.text == QLatin1String("F") ||
                        v.text == QLatin1String("HIDE"))) {
                on = false;
            } else if (v.kind == InputValue::Kind::Finish && !m_all) {
                on = !ctx.view()->objectKindVisible(t);
            } else {
                ctx.info(QStringLiteral("%1 needs ON or OFF")
                             .arg(m_all ? QStringLiteral("All") : t));
                return Step::cancelled();
            }
            if (m_all) {
                for (const pcb::ObjKind k : {pcb::ObjKind::Tracks, pcb::ObjKind::Vias,
                                             pcb::ObjKind::Pads, pcb::ObjKind::Texts,
                                             pcb::ObjKind::Regions})
                    ctx.view()->setObjectKindVisible(
                        QString::fromLatin1(pcb::kindToken(k)), on);
                ctx.info(QStringLiteral("PCB object types: all %1").arg(
                    on ? QStringLiteral("shown") : QStringLiteral("hidden")));
            } else if (!ctx.view()->setObjectKindVisible(t, on)) {
                ctx.info(QStringLiteral("the view does not expose object type '%1'")
                             .arg(t));
                return Step::cancelled();
            } else {
                ctx.info(QStringLiteral("PCB object type '%1': %2 (render filter only -- "
                                        "the document is unchanged)")
                             .arg(t,
                                  on ? QStringLiteral("shown") : QStringLiteral("hidden")));
            }
            return Step::done();
        }
        }
        return Step::cancelled();
    }

private:
    enum class St { Kind, State };
    St m_st = St::Kind;
    pcb::ObjKind m_kind = pcb::ObjKind::None;
    bool m_all = false;

    Step fail(CommandContext& ctx, const QString& message)
    {
        ctx.info(message);
        return Step::cancelled();
    }

    void report(CommandContext& ctx)
    {
        QStringList parts;
        for (const pcb::ObjKind k : {pcb::ObjKind::Tracks, pcb::ObjKind::Vias,
                                     pcb::ObjKind::Pads, pcb::ObjKind::Texts,
                                     pcb::ObjKind::Regions}) {
            const QString t = QString::fromLatin1(pcb::kindToken(k));
            parts << QStringLiteral("%1 %2").arg(
                t, ctx.view()->objectKindVisible(t) ? QStringLiteral("on")
                                                    : QStringLiteral("off"));
        }
        ctx.info(QStringLiteral("PCB object types: %1").arg(parts.join(
            QStringLiteral(" . "))));
    }
};

std::unique_ptr<Command> makePcbdrc() { return std::make_unique<PcbdrcCommand>(); }
std::unique_ptr<Command> makePcbgloss() { return std::make_unique<PcbglossCommand>(); }
std::unique_ptr<Command> makeRuleset() { return std::make_unique<RulesetCommand>(); }
std::unique_ptr<Command> makePcbclearance() { return std::make_unique<PcbclearanceCommand>(); }
std::unique_ptr<Command> makePcbvis() { return std::make_unique<PcbvisCommand>(); }

} // namespace

void registerPcbCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbinfo);
    p.registerCommand(&makePcbrules);
    p.registerCommand(&makePcbdrc);
    p.registerCommand(&makePcbgloss);
    p.registerCommand(&makeRuleset);
    p.registerCommand(&makePcbclearance);
    p.registerCommand(&makePcbvis);
    registerPcbRulesCommands(p);
}

} // namespace viki
