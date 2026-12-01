#include "CommandProcessor.h"

#include <algorithm>
#include <vector>

#include <QFile>
#include <QFileInfo>
#include <QHash>

#include "doc/EntitiesEx.h"
#include "doc/Entity.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "Keymap.h"
#include "pcb/Connectivity.h"
#include "pcb/Drc.h"
#include "pcb/Gloss.h"
#include "pcb/LayerTable.h"
#include "pcb/ObjectTypes.h"
#include "pcb/Route.h"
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
        // M9 — the per-layer table: how many records carried one, how many said
        // something the drawing does not, and how many differ in SHAPE only (read,
        // counted, not applied).
        ctx.info(QStringLiteral("  pad per-layer tables  %1  (kept: %2, shape-only: %3, unreadable: "
                                "%4)")
                     .arg(st.padInnerTables)
                     .arg(st.padStacks)
                     .arg(st.padShapeDiffs)
                     .arg(st.padStacksUnreadable));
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
                // M10: the DRC panel lists THIS report, with the object ids it
                // carries, so a violation is a row you can click.
                ctx.setLastDrc(rep, QFileInfo(args.at(1)).fileName());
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
        ctx.setLastDrc(rep, QStringLiteral("the open board"));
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


// ------------------------------------------------------------------ PCBROUTE

// E3 — the ROUTING gesture. This command is the CLI/IPC face of pcb/Route.h: it
// decides WHERE the copper goes (the points), asks the board's own design model
// for HOW (width, corner mode, via size) and lays it through the ONE
// CommandProcessor, inside ONE transaction — a route of three segments costs a
// single UNDO, which is what a hand-drawn route has to cost.
//
//   PCBROUTE [NET <name>] [LAYER <n>] [ANGLE 45|90] [WIDTH <mm>] [FORCE]
//            [CONFLICT STOP|WALKAROUND|PUSHSHOVE|CROSS|IGNORE] [VIA <layer>] <x,y> [<x,y> ...]
//
// With points on the line, the whole route is laid at once (the headless form).
// With no points, the command becomes the interactive gesture: a start point, a
// point per click, Enter (or a double-click) to end, Escape to abandon — the
// same state machine LINE uses, so the canvas, the command bar and the CLI all
// drive it unchanged.
//
//   NET      the net to route. Omitted = ADOPTED from the pad, via or track the
//            route starts on: clicking a pad IS naming its net.
//   LAYER    the Altium copper layer number (1 = top, 32 = bottom). Default 1.
//   ANGLE    the elbow mode; omitted = the board's RoutingCorners rule.
//   WIDTH    an explicit override, judged against the rule's own range.
//   FORCE    write the segments the clearance probe refused; PCBDRC then names
//            the violation. Without it a refused segment writes nothing.
//   CONFLICT how the route meets copper of another net (Altium's Shift+R):
//            STOP (default, the historic refusal), WALKAROUND (go round it),
//            PUSHSHOVE (displace the obstacle track, ends anchored), CROSS (go
//            THROUGH it: a wider detour when one exists, a via pair and a run on
//            another copper layer when none does — PCB-RT1) or IGNORE (write it
//            and let PCBDRC name it). Mid-gesture, the keyword CONFLICT cycles
//            the mode without leaving the route.
//   VIA      after the last point, change to that layer and continue: a via is
//            put down at the point the route has reached, sized by the
//            RoutingVias rule. In the interactive gesture the same thing is typed
//            at a point prompt as "VIA <layer>", and "BACK" takes back the last
//            segment laid.
class PcbrRouteCommand : public Command {
public:
    const char* name() const override { return "PCBROUTE"; }
    // E6/PCB-M8g — the keys the keymap binds for KeyScope::Route belong to the
    // routing gesture; the canvas asks the command instead of its name.
    bool isRoutingGesture() const override { return true; }

    Step start(CommandContext& ctx) override
    {
        m_haveModel = loadDesign(ctx, m_classes, m_lib, m_matrix);
        // PCB-C2: the journal depth this gesture starts from — Escape after a gloss
        // undoes exactly the steps this route pushed, and never one more.
        m_undoDepthAtStart = ctx.doc().undoDepth();
        return Step::cont(
            InputKind::Text,
            QStringLiteral("PCBROUTE [NET <name>] [LAYER <n>] [ANGLE 45|90] [WIDTH <mm>] "
                           "[FORCE] [CONFLICT STOP|WALKAROUND|PUSHSHOVE|CROSS|IGNORE] "
                           "[VIA <layer>] <x,y> [<x,y> ...]  [blank = pick points]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel) {
            abandonRoute(ctx);
            return Step::cancelled();
        }

        // PCB-C2 — anything that is NOT the gloss-scope key leaves the gloss state:
        // Altium's Tab belongs to the gloss only while the gloss is what you just did.
        // Typing anything else (a point, WIDTH, ANGLE, BACK…) puts Tab back on the
        // properties prompt, exactly as before this card.
        if (!(v.kind == InputValue::Kind::Keyword
              && (v.text.compare(QLatin1String("PROPS"), Qt::CaseInsensitive) == 0
                  || v.text.compare(QLatin1String("TAB"), Qt::CaseInsensitive) == 0)))
            m_glossLive = false;

        if (!m_parsed) {
            const QString text = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();
            if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
                return Step::cancelled();
            if (!parseOptions(ctx, text))
                return Step::cancelled();
            m_parsed = true;
            if (m_req.points.size() >= 2)
                return runInline(ctx);
            if (m_req.points.size() == 1) {
                m_prev = m_req.points.front().pos;
                m_hasPrev = true;
            }
            if (!requireModel(ctx))
                return Step::cancelled();
            ctx.info(interactiveHelp());
            return Step::cont(InputKind::Point,
                              m_hasPrev ? QStringLiteral("Next point or [VIA <layer>/BACK]:")
                                        : QStringLiteral("Start point on a pad, a track end or a "
                                                         "via:"));
        }

        // ------------------------------------------------------ the gesture
        if (v.kind == InputValue::Kind::Keyword) {
            const QString k = v.text.toUpper();
            if (k == QLatin1String("BACK") || k == QLatin1String("U") || k == QLatin1String("UNDO"))
                return back(ctx);
            if (k == QLatin1String("VIA") || k == QLatin1String("L") || k == QLatin1String("LAYER")) {
                m_pendingLayer = true;
                return Step::cont(InputKind::Text,
                                  QStringLiteral("Layer to change to (Altium number, 1 = top, "
                                                 "32 = bottom):"));
            }
            // E6 — Altium's layer stepping during routing ("+ / * (numeric keypad) …
            // dropping a via", "- … previous"). The list is the board's OWN enabled
            // copper, so stepping never lands on a layer this board does not have.
            if (k == QLatin1String("NEXTLAYER") || k == QLatin1String("LAYERNEXT"))
                return stepLayer(ctx, +1);
            if (k == QLatin1String("PREVLAYER") || k == QLatin1String("LAYERPREV"))
                return stepLayer(ctx, -1);
            // E6 — Altium's Shift+Spacebar: cycle the corner mode without leaving the
            // route. "ANGLE" alone cycles; "ANGLE 45" / "ANGLE 90" sets.
            if (k == QLatin1String("ANGLE")) {
                m_pendingAngle = true;
                return Step::cont(InputKind::Text, anglePrompt(ctx));
            }
            // Altium's Shift+R: the conflict resolution mode, cycled without
            // leaving the route. "CONFLICT" alone cycles; "CONFLICT <mode>" sets.
            if (k == QLatin1String("CONFLICT") || k == QLatin1String("CONFLICTS")
                || k == QLatin1String("SHIFTR")) {
                m_pendingConflict = true;
                return Step::cont(InputKind::Text, conflictPrompt());
            }
            // E6 — Altium's Shift+W: choose the track width mid-gesture.
            if (k == QLatin1String("WIDTH")) {
                m_pendingWidth = true;
                return Step::cont(InputKind::Text, widthPrompt(ctx));
            }
            // E6 — Altium's Tab: the properties of the object being placed, changed
            // on the fly, without leaving the gesture. PCB-C2 overloads it exactly where
            // Altium does: while the gloss is the last thing this gesture did, Tab is the
            // gloss-scope key (whole net, then its other layers). Type PROPERTIES to
            // reach the panel at that moment — the route keeps running either way.
            if (k == QLatin1String("PROPS") || k == QLatin1String("TAB")) {
                if (m_glossLive)
                    return widenGloss(ctx);
                return props(ctx);
            }
            if (k == QLatin1String("PROPERTIES")) {
                m_glossLive = false;
                return props(ctx);
            }
            // PCB-C2 — Altium's Ctrl+Shift+G: retrace the copper this gesture has laid,
            // IN PLACE, without leaving the route. "GLOSS" alone applies at the scope in
            // force; "GLOSS ROUTE|NET|LAYERS" (or NEXT) names it.
            if (k == QLatin1String("GLOSS") || k == QLatin1String("GLOSSING")) {
                m_pendingGloss = true;
                return Step::cont(InputKind::Text, glossPrompt());
            }
            // E6 — Altium's Shift+F1: what MAY I press at this stage?
            if (k == QLatin1String("HOTKEYS") || k == QLatin1String("HELP"))
                return hotkeys(ctx);
            if (k == QLatin1String("END") || k == QLatin1String("DONE"))
                return finish(ctx);
            ctx.info(QStringLiteral("\"%1\" is not an option here — VIA <layer>, NEXTLAYER, "
                                    "PREVLAYER, ANGLE, WIDTH, CONFLICT, GLOSS, PROPS, HOTKEYS, "
                                    "BACK, or Enter to end").arg(v.text));
            return Step::cont(InputKind::Point, prompt());
        }
        if (m_pendingGloss) {
            m_pendingGloss = false;
            return applyGlossOption(ctx, v);
        }
        if (m_pendingWidth) {
            m_pendingWidth = false;
            return applyWidth(ctx, v);
        }
        if (m_pendingConflict) {
            m_pendingConflict = false;
            return applyConflict(ctx, v);
        }
        if (m_pendingAngle) {
            m_pendingAngle = false;
            return applyAngle(ctx, v);
        }
        if (m_pendingProps) {
            m_pendingProps = false;
            return applyProps(ctx, v);
        }
        if (m_pendingLayer) {
            // The Text input that follows a VIA keyword: the target layer.
            m_pendingLayer = false;
            bool ok = false;
            const int layer = v.kind == InputValue::Kind::Text ? v.text.trimmed().toInt(&ok) : 0;
            if (!ok || !pcb::isCopperLayer(layer)) {
                ctx.info(QStringLiteral("PCBROUTE VIA: '%1' is not a copper layer number (1..32)")
                             .arg(v.kind == InputValue::Kind::Text ? v.text : QString()));
                return Step::cont(InputKind::Point, prompt());
            }
            return changeLayer(ctx, layer);
        }
        if (v.kind == InputValue::Kind::Finish)
            return finish(ctx);
        if (v.kind != InputValue::Kind::Point) {
            ctx.info(QStringLiteral("PCBROUTE: a point, VIA <layer>, BACK, or Enter to end"));
            return Step::cont(InputKind::Point, prompt());
        }

        if (!m_hasPrev) {
            m_prev = v.point;
            m_hasPrev = true;
            ctx.setLastPoint(v.point);
            const pcb::CopperPick pick = pcb::copperAt(ctx.doc(), v.point, 0.0);
            if (m_req.net.isEmpty() && pick.found && !pick.net.isEmpty()) {
                m_req.net = pick.net;
                ctx.info(QStringLiteral("PCBROUTE: net %1 adopted from %2").arg(pick.net, pick.label));
            }
            if (pick.found)
                ctx.info(QStringLiteral("PCBROUTE: starting on %1 (%2)")
                             .arg(pick.label, pick.net.isEmpty() ? QStringLiteral("no net")
                                                                 : pick.net));
            return Step::cont(InputKind::Point, prompt());
        }
        return layHop(ctx, v.point);
    }

    // The pending segment, drawn as a rubber band: the elbow the angle mode will
    // insert, in the route layer's own colour — or RED when the clearance probe
    // already knows this segment would be refused, which is the "signalé AVANT
    // validation" half of the gesture.
    void previewAt(CommandContext& ctx, const Vec2d& cursor, PrimitiveList& out) override
    {
        if (!m_hasPrev || !m_parsed)
            return;
        const std::vector<Vec2d> pts = pcb::elbow(m_prev, cursor, currentAngle(ctx));
        Vec2d from = m_prev;
        for (const Vec2d& to : pts) {
            StrokePrimitive s;
            s.points = {from, to};
            // The pending segment is drawn at the width it WILL have: the canvas
            // turns a world width into pixels, so the rubber band is the copper.
            s.width = currentWidth(ctx);
            s.rgb = 0xFFFFFF;
            if (m_haveModel && !m_req.net.isEmpty()) {
                const pcb::ClearanceProbe probe =
                    pcb::probeSegment(ctx.doc(), from, to, currentWidth(ctx), m_req.net,
                                      m_req.layer, m_classes, m_lib, m_matrix);
                // MAGENTA means "this segment will be REFUSED" — so it is only
                // painted in the one mode that refuses. Under WALKAROUND or
                // PUSHSHOVE the same copper WILL be laid (rerouted, or after a
                // shove), and a red preview would be a lie about what the click
                // is going to do.
                if (probe.measured && probe.margin < -1e-6
                    && m_req.conflict == pcb::ConflictMode::Stop)
                    s.rgb = 0xFF00FF; // MAGENTA: no layer of the CAM palette uses it,
                                      // so a capture can count these pixels and the
                                      // refusal is visible without a legend
            }
            out.strokes.push_back(std::move(s));
            from = to;
        }
    }

private:
    bool requireModel(CommandContext& ctx)
    {
        if (m_haveModel)
            return true;
        ctx.info(QStringLiteral("PCBROUTE: the open document carries no design model — open a "
                                ".PcbDoc first. The width, the corner mode and the via size all "
                                "come from it; nothing here is hard-coded."));
        return false;
    }

    QString prompt() const
    {
        return QStringLiteral("Next point on %1/%2%3%4 or [VIA <layer>/BACK]:")
            .arg(m_req.net.isEmpty() ? QStringLiteral("(no net)") : m_req.net)
            .arg(pcb::pcbLayerField(m_req.layer))
            .arg(m_req.conflict == pcb::ConflictMode::Stop
                     ? QString()
                     : QStringLiteral(" · conflict %1")
                           .arg(pcb::conflictModeName(m_req.conflict)))
            .arg(m_glossLive ? QStringLiteral(" · gloss %1 (Tab widens)")
                                   .arg(glossScopeName(m_glossScope))
                             : QString());
    }

    QString interactiveHelp() const
    {
        return QStringLiteral("PCBROUTE: click the start point, then one point per corner. Enter "
                              "or a double-click ends the route, Escape abandons it; VIA <layer> "
                              "changes layer (a via is put down), BACK takes back the last "
                              "segment, CONFLICT cycles how a conflict is resolved (Altium's "
                              "Shift+R), GLOSS retraces the copper laid so far without leaving "
                              "the route (Altium's Ctrl+Shift+G; Tab then widens the scope to the "
                              "whole net, then to its other layers). The route is ONE transaction "
                              "— one undo takes it all back — until a gloss, which is a step of "
                              "its own so that one undo brings back the copper as you drew it.");
    }

    int currentAngle(CommandContext& ctx)
    {
        if (m_req.angle == 45 || m_req.angle == 90)
            return m_req.angle;
        if (!m_styleResolved) {
            m_style = pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
            m_styleResolved = true;
        }
        return m_style.cornerAngle;
    }

    double currentWidth(CommandContext& ctx)
    {
        if (m_req.width > 0.0)
            return m_req.width; // User: an explicit width wins over every mode
        if (!m_styleResolved) {
            m_style = pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
            m_styleResolved = true;
        }
        // Altium's `3` cycles the SOURCE of the width (line 188 of the shortcut
        // table): User → Rule Minimum → Rule Preferred → Rule Maximum. vikiCAD has
        // the same three numbers on its Width rule, so the mode changes which one
        // the next segment is laid at — and the report names it.
        if (m_widthMode == WidthMode::Min && m_style.minWidth > 0.0)
            return m_style.minWidth;
        if (m_widthMode == WidthMode::Max && m_style.maxWidth > 0.0)
            return m_style.maxWidth;
        return m_style.width;
    }

    void reportStyle(CommandContext& ctx)
    {
        if (!m_styleResolved) {
            m_style = pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
            m_styleResolved = true;
        }
        ctx.info(QStringLiteral("PCBROUTE: net %1 on layer %2 (%3) · width %4 mm from %5%6")
                     .arg(m_req.net)
                     .arg(m_req.layer)
                     .arg(pcb::pcbLayerField(m_req.layer))
                     .arg(m_req.width > 0.0 ? m_req.width : m_style.width, 0, 'f', 4)
                     .arg(m_req.width > 0.0 ? QStringLiteral("the WIDTH override")
                                            : (m_style.widthParam.isEmpty()
                                                   ? QStringLiteral("the rules")
                                                   : m_style.widthParam),
                          m_style.widthRule.isEmpty()
                              ? QString()
                              : QStringLiteral(" (rule '%1')").arg(m_style.widthRule)));
        for (const QString& w : m_style.warnings)
            ctx.info(QStringLiteral("  note: %1").arg(w));
        for (const QString& w : m_style.via.warnings)
            ctx.info(QStringLiteral("  note: %1").arg(w));
        if (m_widthMode != WidthMode::Preferred || m_req.width > 0.0)
            ctx.info(QStringLiteral("PCBROUTE: width source = %1")
                         .arg(m_req.width > 0.0
                                  ? QStringLiteral("User (%1 mm)")
                                        .arg(m_req.width, 0, 'f', 4)
                                  : (m_widthMode == WidthMode::Min
                                         ? QStringLiteral("Rule Minimum")
                                         : QStringLiteral("Rule Maximum"))));
    }

    // ---- E6: the routing-gesture hotkeys, as command keywords ----------------
    //
    // The canvas owns the KEYS — it is the only thing that sees a key event — and
    // this command owns what a key MEANS. The split is what keeps the combinations
    // out of the widget: chord → action lives in cmd/Keymap.cpp (a file Lex can
    // edit), action → behaviour lives here, and neither is a switch on a key code.
    // Everything below is reachable from the command line too, which is how the
    // harness proves a gesture without trusting a screenshot.
    enum class WidthMode { User, Min, Preferred, Max };

    // The board's own enabled copper, in Altium layer order. A .PcbDoc that carries
    // only TOP and BOTTOM steps between those two; a four-layer board steps through
    // all four, because the list is read from the document, not from 1..32.
    static std::vector<int> copperLayers(Document& doc)
    {
        std::vector<int> out;
        for (int n = 1; n <= 32; ++n)
            if (doc.layerByName(pcb::pcbLayerInfo(n).name))
                out.push_back(n);
        if (out.empty()) {
            out.push_back(1);
            out.push_back(32);
        }
        return out;
    }

    Step stepLayer(CommandContext& ctx, int direction)
    {
        const std::vector<int> layers = copperLayers(ctx.doc());
        if (layers.size() < 2) {
            ctx.info(QStringLiteral("PCBROUTE: the board has one copper layer — there is "
                                    "nowhere to step"));
            return Step::cont(InputKind::Point, prompt());
        }
        int at = -1;
        for (size_t i = 0; i < layers.size(); ++i)
            if (layers[i] == m_req.layer)
                at = static_cast<int>(i);
        const int n = static_cast<int>(layers.size());
        const int target = at < 0 ? (direction > 0 ? 0 : n - 1)
                                  : ((at + direction + n) % n);
        QStringList names;
        for (const int l : layers)
            names << QStringLiteral("%1(%2)").arg(l).arg(pcb::pcbLayerField(l));
        ctx.info(QStringLiteral("PCBROUTE: enabled copper %1").arg(names.join(QLatin1Char(' '))));
        return changeLayer(ctx, layers[static_cast<size_t>(target)]);
    }

    QString anglePrompt(CommandContext& ctx)
    {
        const int now = currentAngle(ctx);
        return QStringLiteral("Corner mode [45/90/NEXT] — now %1 deg (Altium's Shift+Spacebar "
                              "cycles 45 to 90; this router builds straight elbows only):")
            .arg(now);
    }

    Step applyAngle(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        const QString t = v.kind == InputValue::Kind::Text ? v.text.trimmed().toUpper() : QString();
        if (t.isEmpty() || t == QLatin1String("NEXT") || t == QLatin1String("CYCLE")) {
            const int now = currentAngle(ctx);
            m_req.angle = now == 45 ? 90 : 45;
        } else if (t == QLatin1String("45") || t == QLatin1String("90")) {
            m_req.angle = t.toInt();
        } else {
            ctx.info(QStringLiteral("PCBROUTE ANGLE: '%1' is not 45, 90 or NEXT").arg(t));
            return Step::cont(InputKind::Point, prompt());
        }
        ctx.info(QStringLiteral("PCBROUTE: corner mode %1 deg — the NEXT segment is laid with "
                                "it; nothing already laid changes").arg(m_req.angle));
        return Step::cont(InputKind::Point, prompt());
    }

    // Altium's Shift+R: the conflict resolution mode. "NEXT" (or nothing) cycles
    // in the Altium order; a name sets it. The route is NOT interrupted — the
    // next segment is laid under the new mode, nothing already laid changes.
    QString conflictPrompt()
    {
        return QStringLiteral("Conflict mode [STOP/WALKAROUND/PUSHSHOVE/CROSS/IGNORE/NEXT] — now %1 "
                              "(Altium's Shift+R cycles; STOP refuses, the others negotiate):")
            .arg(pcb::conflictModeName(m_req.conflict));
    }

    Step applyConflict(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        const QString t = v.kind == InputValue::Kind::Text ? v.text.trimmed().toUpper() : QString();
        if (t.isEmpty() || t == QLatin1String("NEXT") || t == QLatin1String("CYCLE")) {
            m_req.conflict = pcb::nextConflictMode(m_req.conflict);
        } else {
            pcb::ConflictMode parsed = m_req.conflict;
            if (!pcb::parseConflictMode(t, parsed)) {
                ctx.info(QStringLiteral("PCBROUTE CONFLICT: '%1' is not STOP, WALKAROUND, "
                                        "PUSHSHOVE, CROSS, IGNORE or NEXT")
                             .arg(t));
                return Step::cont(InputKind::Point, prompt());
            }
            m_req.conflict = parsed;
        }
        ctx.info(QStringLiteral("PCBROUTE: conflict mode %1 — %2")
                     .arg(pcb::conflictModeName(m_req.conflict),
                          [&] {
                              switch (m_req.conflict) {
                              case pcb::ConflictMode::Stop:
                                  return QStringLiteral("a segment that breaks clearance is refused "
                                                        "and nothing is written");
                              case pcb::ConflictMode::Walkaround:
                                  return QStringLiteral("the route goes AROUND the obstacle; "
                                                        "nothing that exists is moved");
                              case pcb::ConflictMode::PushShove:
                                  return QStringLiteral("an existing straight track is pushed aside, "
                                                        "its ends anchored, or the segment is "
                                                        "refused by name");
                              case pcb::ConflictMode::Cross:
                                  return QStringLiteral("the hop goes THROUGH: a wider detour if "
                                                        "one is free, otherwise a via pair and a "
                                                        "run on another copper layer");
                              case pcb::ConflictMode::Ignore:
                                  return QStringLiteral("the segment is written in spite of the "
                                                        "probe and PCBDRC names the violation");
                              }
                              return QString();
                          }()));
        return Step::cont(InputKind::Point, prompt());
    }

    // ---- PCB-C2: the gloss, LIVE, inside the running route --------------------
    //
    // Altium's Ctrl+Shift+G retraces the copper just laid ("après le routage manuel
    // d'un bus, un geste remet les traces au propre"). It runs HERE — in the open
    // gesture, on the same CommandProcessor, through pcb/Gloss.h — so the guardrail
    // is exactly the one M7 proved: every candidate chord is measured against the
    // board's own rule chain, pads/vias/arcs are anchors, and the anchor set has to
    // be the same before and after.
    //
    // THE ROUTE IS NOT INTERRUPTED. Net, layer, width, corner mode, conflict mode and
    // the point the route has reached all stay exactly as they were: the next click
    // lays the next hop of the SAME route.
    //
    // WHAT DOES CHANGE IS THE JOURNAL, deliberately: the copper laid so far is
    // committed FIRST and the gloss then runs in a transaction of its own, so ONE
    // UNDO brings back precisely the copper the hand had drawn (the card's digest
    // criterion). The gesture therefore stops being "one undo" the moment a gloss
    // happens — the report says so, and Escape still abandons the WHOLE route
    // (abandonRoute) instead of leaving the pre-gloss copper behind.
    //
    // THE SCOPE, and Altium's Tab:
    //   ROUTE   the copper THIS gesture has laid (the default: the gesture is about
    //           what you just drew);
    //   NET     every track, arc and via of the net on the route's layer;
    //   LAYERS  the whole net on every layer.
    // Ctrl+Shift+G applies at the scope in force; Tab — while the gloss is the last
    // thing the gesture did — widens it and re-applies, in Altium's order and wrapping
    // round. The interactive-routing page documents Tab as the gloss-scope key.
    enum class GlossScope { Route, Net, Layers };

    static QString glossScopeName(GlossScope s)
    {
        switch (s) {
        case GlossScope::Route:
            return QStringLiteral("ROUTE");
        case GlossScope::Net:
            return QStringLiteral("NET");
        case GlossScope::Layers:
            return QStringLiteral("LAYERS");
        }
        return QStringLiteral("ROUTE");
    }

    QString glossPrompt()
    {
        return QStringLiteral("Gloss scope [ROUTE/NET/LAYERS/NEXT] — now %1 (ROUTE = the copper "
                              "this gesture has laid; NET = the whole net on this layer; "
                              "LAYERS = the whole net on every layer):")
            .arg(glossScopeName(m_glossScope));
    }

    Step applyGlossOption(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind == InputValue::Kind::Cancel) {
            abandonRoute(ctx);
            return Step::cancelled();
        }
        const QString t = v.kind == InputValue::Kind::Text ? v.text.trimmed().toUpper() : QString();
        if (t == QLatin1String("ROUTE") || t == QLatin1String("GESTURE"))
            m_glossScope = GlossScope::Route;
        else if (t == QLatin1String("NET"))
            m_glossScope = GlossScope::Net;
        else if (t == QLatin1String("LAYERS") || t == QLatin1String("ALL"))
            m_glossScope = GlossScope::Layers;
        else if (!(t.isEmpty() || t == QLatin1String("NEXT") || t == QLatin1String("CYCLE"))) {
            ctx.info(QStringLiteral("PCBROUTE GLOSS: '%1' is not ROUTE, NET, LAYERS or NEXT — "
                                    "nothing was glossed")
                         .arg(t));
            return Step::cont(InputKind::Point, prompt());
        }
        return runGloss(ctx);
    }

    Step widenGloss(CommandContext& ctx)
    {
        m_glossScope = m_glossScope == GlossScope::Route
                           ? GlossScope::Net
                           : (m_glossScope == GlossScope::Net ? GlossScope::Layers
                                                              : GlossScope::Route);
        return runGloss(ctx);
    }

    // What the gloss of this gesture covers, read from the DOCUMENT (draw order) and
    // never from a count the gesture keeps: a scope that names ids which no longer
    // exist would gloss nothing and say nothing.
    std::vector<EntityId> glossScopeIds(CommandContext& ctx)
    {
        std::vector<EntityId> ids;
        if (m_glossScope == GlossScope::Route) {
            for (const EntityId id : m_laid)
                if (ctx.doc().entity(id))
                    ids.push_back(id);
            return ids;
        }
        for (const EntityId id : ctx.doc().drawOrder()) {
            const Entity* e = ctx.doc().entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            const QString role = x.value(QStringLiteral("pcb.role")).toString();
            if (role != QLatin1String("track") && role != QLatin1String("arc")
                && role != QLatin1String("via"))
                continue;
            if (x.value(QStringLiteral("pcb.net")).toString() != m_req.net)
                continue;
            // A via is an ANCHOR under either wide scope — the gloss never moves one —
            // so it is in scope on purpose and the report counts it as such. The layer
            // test is what tells NET (this layer) from LAYERS (every layer), and it is
            // about the copper the gloss could actually retrace.
            if (m_glossScope == GlossScope::Net && role != QLatin1String("via")
                && x.value(QStringLiteral("pcb.layer")).toInt(0) != m_req.layer)
                continue;
            ids.push_back(id);
        }
        return ids;
    }

    Step runGloss(CommandContext& ctx)
    {
        if (m_laid.empty()) {
            ctx.info(QStringLiteral("PCBROUTE GLOSS: nothing has been laid yet — the gloss "
                                    "retraces copper, so lay a segment first (the route is still "
                                    "running)"));
            return Step::cont(InputKind::Point, prompt());
        }
        if (m_req.net.isEmpty()) {
            ctx.info(QStringLiteral("PCBROUTE GLOSS: this route carries no net, and only a net "
                                    "is a route — nothing to gloss (the route is still running)"));
            return Step::cont(InputKind::Point, prompt());
        }
        const std::vector<EntityId> ids = glossScopeIds(ctx);
        if (ids.empty()) {
            ctx.info(QStringLiteral("PCBROUTE GLOSS: the %1 scope holds nothing on net %2 — "
                                    "nothing to gloss (the route is still running)")
                         .arg(glossScopeName(m_glossScope), m_req.net));
            return Step::cont(InputKind::Point, prompt());
        }

        // What THIS gesture laid, captured before the gloss: after it, a deleted id is
        // gone from the document and its role cannot be read any more.
        QHash<EntityId, bool> viaByLaid;
        for (const EntityId id : m_laid) {
            const Entity* e = ctx.doc().entity(id);
            viaByLaid.insert(id, e && e->extra().value(QStringLiteral("pcb.role")).toString()
                                      == QLatin1String("via"));
        }

        // THE JOURNAL: the copper laid so far becomes its own step, then the gloss gets
        // one. One UNDO therefore brings back the route as it was drawn.
        if (ctx.doc().inTransaction())
            ctx.doc().commitTransaction();

        const pcb::DrcReport drcBefore = pcb::runDrc(ctx.doc(), m_classes, m_lib, m_matrix);
        pcb::GlossOptions options; // straighten corners, 1 mm corridor, 8 passes
        pcb::GlossReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBGLOSS"));
            rep = pcb::glossBoard(ctx.doc(), ids, m_classes, m_lib, m_matrix, options);
            if (rep.merges + rep.straightenings > 0)
                tx.commit();
            else
                tx.rollback(); // nothing changed: no empty step in the journal
        }

        // A segment the gloss fused away is no longer the gesture's: dropping it from
        // m_laid is what keeps BACK from naming a ghost.
        for (const EntityId gone : rep.deleted) {
            const auto it = std::find(m_laid.begin(), m_laid.end(), gone);
            if (it == m_laid.end())
                continue;
            if (viaByLaid.value(gone, false))
                m_vias = std::max(0, m_vias - 1);
            else
                m_segments = std::max(0, m_segments - 1);
            m_laid.erase(it);
        }

        const pcb::DrcReport drcAfter = pcb::runDrc(ctx.doc(), m_classes, m_lib, m_matrix);
        QString source;
        switch (m_glossScope) {
        case GlossScope::Route:
            source = QStringLiteral("the copper this route has laid on net %1 (%2 object(s))")
                         .arg(m_req.net)
                         .arg(ids.size());
            break;
        case GlossScope::Net:
            source = QStringLiteral("the whole net %1 on layer %2 (%3 object(s))")
                         .arg(m_req.net)
                         .arg(m_req.layer)
                         .arg(ids.size());
            break;
        case GlossScope::Layers:
            source = QStringLiteral("the whole net %1 on every layer (%2 object(s))")
                         .arg(m_req.net)
                         .arg(ids.size());
            break;
        }
        for (const QString& line : pcb::glossToText(rep, source).split(QLatin1Char('\n')))
            ctx.info(line);
        ctx.info(QStringLiteral("  DRC         %1 violation(s) before → %2 after")
                     .arg(drcBefore.totalViolations())
                     .arg(drcAfter.totalViolations()));
        if (drcBefore.totalViolations() == 0 && drcAfter.totalViolations() == 0)
            ctx.info(QStringLiteral("  the gloss introduced no DRC violation (0 before, 0 after)"));
        else if (drcAfter.totalViolations() > drcBefore.totalViolations())
            ctx.info(QStringLiteral("  WARNING: the gloss ADDED %1 violation(s) — this is a bug, "
                                    "run PCBDRC to name them")
                         .arg(drcAfter.totalViolations() - drcBefore.totalViolations()));

        const bool changed = rep.merges + rep.straightenings > 0;
        m_glossLive = true;
        m_glossApplied = true;
        ctx.info(QStringLiteral("PCBROUTE: %1 on the %2 scope — the route is STILL RUNNING at "
                                "(%3, %4), its net, layer and width unchanged")
                     .arg(changed ? QStringLiteral("gloss done")
                                  : QStringLiteral("the gloss changed nothing (see above)"),
                          glossScopeName(m_glossScope))
                     .arg(m_prev.x, 0, 'f', 3)
                     .arg(m_prev.y, 0, 'f', 3));
        ctx.info(QStringLiteral("  %1")
                     .arg(m_glossScope == GlossScope::Route
                              ? QStringLiteral("Tab widens the gloss to the whole net, then to "
                                               "its other layers; PROPERTIES opens the panel")
                              : (m_glossScope == GlossScope::Net
                                     ? QStringLiteral("Tab widens the gloss to the net's other "
                                                      "layers; PROPERTIES opens the panel")
                                     : QStringLiteral("Tab comes back to the copper of this "
                                                      "gesture; PROPERTIES opens the panel"))));
        return Step::cont(InputKind::Point, prompt());
    }

    void onCancel(CommandContext& ctx) override { abandonRoute(ctx); }

    // PCB-C2 — Escape after a gloss. The gloss commits the route's copper as a step of
    // its own, so rolling back the open transaction no longer drops the route. Every
    // step THIS gesture pushed is undone, and the report counts them, so "Escape
    // abandons the route" stays true whether a gloss happened or not. Idempotent: a
    // cancel can arrive twice (an InputValue::Cancel and then the processor's own).
    void abandonRoute(CommandContext& ctx)
    {
        if (ctx.doc().inTransaction())
            ctx.doc().rollbackTransaction();
        if (!m_glossApplied)
            return;
        int undone = 0;
        while (ctx.doc().undoDepth() > m_undoDepthAtStart && undone < 64) {
            if (ctx.doc().undo().isEmpty())
                break;
            ++undone;
        }
        // Nothing of this gesture is left to unwind, whatever channel asks again.
        m_glossApplied = false;
        m_glossLive = false;
        m_laid.clear();
        m_segments = 0;
        m_vias = 0;
        if (undone > 0)
            ctx.info(QStringLiteral("PCBROUTE: the route was abandoned — %1 journal step(s) "
                                    "undone (the gloss had split it), so the board is back as it "
                                    "was before the first segment")
                         .arg(undone));
    }

    QString widthPrompt(CommandContext& ctx)
    {
        if (!m_styleResolved) {
            m_style = pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
            m_styleResolved = true;
        }
        return QStringLiteral("Track width in mm, or MIN/PREF/MAX/NEXT "
                              "(rule '%1' range %2-%3 mm, preferred %4; now %5 mm):")
            .arg(m_style.widthRule.isEmpty() ? QStringLiteral("(none)") : m_style.widthRule)
            .arg(m_style.minWidth, 0, 'f', 4)
            .arg(m_style.maxWidth, 0, 'f', 4)
            .arg(m_style.width, 0, 'f', 4)
            .arg(currentWidth(ctx), 0, 'f', 4);
    }

    Step applyWidth(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        const QString t = v.kind == InputValue::Kind::Text ? v.text.trimmed().toUpper() : QString();
        if (t.isEmpty()) {
            ctx.info(QStringLiteral("PCBROUTE: width kept at %1 mm").arg(currentWidth(ctx), 0, 'f', 4));
            return Step::cont(InputKind::Point, prompt());
        }
        if (t == QLatin1String("MIN")) {
            m_widthMode = WidthMode::Min;
            m_req.width = 0.0;
        } else if (t == QLatin1String("PREF") || t == QLatin1String("PREFERRED")) {
            m_widthMode = WidthMode::Preferred;
            m_req.width = 0.0;
        } else if (t == QLatin1String("MAX")) {
            m_widthMode = WidthMode::Max;
            m_req.width = 0.0;
        } else if (t == QLatin1String("NEXT") || t == QLatin1String("CYCLE")) {
            // Altium's `3`: User -> Rule Minimum -> Rule Preferred -> Rule Maximum.
            // A "User" width is left by pressing NEXT from it, so the cycle never
            // strands the gesture on a width the rules do not own.
            m_req.width = 0.0;
            m_widthMode = m_widthMode == WidthMode::Min
                              ? WidthMode::Preferred
                              : (m_widthMode == WidthMode::Preferred ? WidthMode::Max
                                                                     : WidthMode::Min);
        } else {
            bool ok = false;
            const double mm = t.toDouble(&ok);
            if (!ok || mm <= 0.0) {
                ctx.info(QStringLiteral("PCBROUTE WIDTH: '%1' is not a width in mm, nor "
                                        "MIN/PREF/MAX/NEXT").arg(t));
                return Step::cont(InputKind::Point, prompt());
            }
            m_req.width = mm;
            m_widthMode = WidthMode::User;
        }
        if (!m_styleResolved) {
            m_style = pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
            m_styleResolved = true;
        }
        const double mm = currentWidth(ctx);
        const QString source =
            m_req.width > 0.0
                ? QStringLiteral("User")
                : (m_widthMode == WidthMode::Min
                       ? QStringLiteral("Rule Minimum")
                       : (m_widthMode == WidthMode::Max ? QStringLiteral("Rule Maximum")
                                                        : QStringLiteral("Rule Preferred")));
        ctx.info(QStringLiteral("PCBROUTE: track width %1 mm from %2 — the next segment is laid "
                                "with it")
                     .arg(mm, 0, 'f', 4)
                     .arg(source));
        if (m_style.minWidth > 0.0 && m_style.maxWidth > 0.0 &&
            (mm < m_style.minWidth - 1e-9 || mm > m_style.maxWidth + 1e-9))
            ctx.info(QStringLiteral("  note: %1 mm is outside the rule's %2-%3 mm range — the "
                                    "clearance probe and PCBDRC will name it, nothing is "
                                    "rewritten here")
                         .arg(mm, 0, 'f', 4)
                         .arg(m_style.minWidth, 0, 'f', 4)
                         .arg(m_style.maxWidth, 0, 'f', 4));
        return Step::cont(InputKind::Point, prompt());
    }

    // Altium's Tab: the Properties panel for the object being placed. Here it is the
    // same block PCBROUTE already reports, plus the four things a router changes
    // mid-gesture — and the gesture does NOT end while you read or change them.
    Step props(CommandContext& ctx)
    {
        reportStyle(ctx);
        ctx.info(QStringLiteral("PCBROUTE: %1 segment(s) and %2 via(s) laid so far at (%3, %4)")
                     .arg(m_segments)
                     .arg(m_vias)
                     .arg(m_prev.x, 0, 'f', 3)
                     .arg(m_prev.y, 0, 'f', 3));
        m_pendingProps = true;
        return Step::cont(InputKind::Text,
                          QStringLiteral("WIDTH <mm>|MIN|PREF|MAX|NEXT · ANGLE 45|90|NEXT · "
                                         "LAYER <n> · NET <name> · <blank> = keep the route "
                                         "going:"));
    }

    Step applyProps(CommandContext& ctx, const InputValue& v)
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        const QString t = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();
        if (t.isEmpty()) {
            ctx.info(QStringLiteral("PCBROUTE: properties kept — the route is still running"));
            return Step::cont(InputKind::Point, prompt());
        }
        const QStringList words = t.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString head = words.value(0).toUpper();
        const QString arg = words.size() > 1 ? words.at(1) : QString();
        if (head == QLatin1String("WIDTH"))
            return applyWidth(ctx, InputValue::makeText(arg));
        if (head == QLatin1String("ANGLE"))
            return applyAngle(ctx, InputValue::makeText(arg));
        if (head == QLatin1String("CONFLICT"))
            return applyConflict(ctx, InputValue::makeText(arg));
        if (head == QLatin1String("LAYER")) {
            bool ok = false;
            const int layer = arg.toInt(&ok);
            if (!ok || !pcb::isCopperLayer(layer)) {
                ctx.info(QStringLiteral("PCBROUTE PROPS LAYER: '%1' is not a copper layer number "
                                        "(1..32)").arg(arg));
                return Step::cont(InputKind::Point, prompt());
            }
            return changeLayer(ctx, layer);
        }
        if (head == QLatin1String("NET")) {
            if (arg.isEmpty()) {
                ctx.info(QStringLiteral("PCBROUTE PROPS NET: name the net"));
                return Step::cont(InputKind::Point, prompt());
            }
            m_req.net = arg;
            m_styleResolved = false;
            ctx.info(QStringLiteral("PCBROUTE: net is now %1").arg(m_req.net));
            return Step::cont(InputKind::Point, prompt());
        }
        ctx.info(QStringLiteral("PCBROUTE PROPS: '%1' is not WIDTH, ANGLE, CONFLICT, LAYER or NET")
                     .arg(t));
        return Step::cont(InputKind::Point, prompt());
    }

    // Altium's Shift+F1: the shortcuts valid at this stage of the running command.
    // The list comes from the keymap FILE, so a rebind shows up here without a
    // recompile — a shortcut that appears nowhere is a shortcut Lex cannot find.
    Step hotkeys(CommandContext& ctx)
    {
        const Keymap& map = Keymap::active();
        QStringList lines;
        for (const KeyBinding& b : map.bindings())
            if (b.scope == KeyScope::Route && !b.chord.isEmpty())
                lines << QStringLiteral("%1 = %2").arg(b.chord, b.label);
        ctx.info(QStringLiteral("PCBROUTE: what you can press now (keymap %1) — %2")
                     .arg(Keymap::activePath().isEmpty() ? QStringLiteral("(built-in)")
                                                        : Keymap::activePath(),
                          lines.join(QStringLiteral(" | "))));
        for (const QString& w : map.errors())
            ctx.info(QStringLiteral("  ! %1").arg(w));
        return Step::cont(InputKind::Point, prompt());
    }

    bool parseOptions(CommandContext& ctx, const QString& text)
    {
        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (int i = 0; i < words.size(); ++i) {
            const QString w = words.at(i);
            const QString upper = w.toUpper();
            const auto need = [&](const char* what) -> bool {
                if (i + 1 < words.size())
                    return true;
                ctx.info(QStringLiteral("PCBROUTE %1: missing value").arg(QLatin1String(what)));
                return false;
            };
            if (upper == QLatin1String("NET")) {
                if (!need("NET"))
                    return false;
                m_req.net = words.at(++i);
                continue;
            }
            if (upper == QLatin1String("LAYER")) {
                if (!need("LAYER"))
                    return false;
                bool ok = false;
                const int layer = words.at(++i).toInt(&ok);
                if (!ok || !pcb::isCopperLayer(layer)) {
                    ctx.info(QStringLiteral("PCBROUTE LAYER: '%1' is not a copper layer number "
                                            "(1..32, 1 = top, 32 = bottom)")
                                 .arg(words.at(i)));
                    return false;
                }
                m_req.layer = layer;
                continue;
            }
            if (upper == QLatin1String("ANGLE")) {
                if (!need("ANGLE"))
                    return false;
                bool ok = false;
                const int a = words.at(++i).toInt(&ok);
                if (!ok || (a != 45 && a != 90)) {
                    ctx.info(QStringLiteral("PCBROUTE ANGLE: '%1' is not 45 or 90")
                                 .arg(words.at(i)));
                    return false;
                }
                m_req.angle = a;
                continue;
            }
            if (upper == QLatin1String("WIDTH")) {
                if (!need("WIDTH"))
                    return false;
                bool ok = false;
                const double mm = words.at(++i).toDouble(&ok);
                if (!ok || mm <= 0.0) {
                    ctx.info(QStringLiteral("PCBROUTE WIDTH: '%1' is not a width in mm")
                                 .arg(words.at(i)));
                    return false;
                }
                m_req.width = mm;
                continue;
            }
            if (upper == QLatin1String("FORCE")) {
                m_req.force = true;
                continue;
            }
            // PCB-C1 — how the route meets copper it does not own. STOP is the
            // default, so a board script written before this option existed is
            // read exactly as it was.
            if (upper == QLatin1String("CONFLICT")) {
                if (!need("CONFLICT"))
                    return false;
                pcb::ConflictMode mode = m_req.conflict;
                if (!pcb::parseConflictMode(words.at(++i), mode)) {
                    ctx.info(QStringLiteral("PCBROUTE CONFLICT: '%1' is not STOP, WALKAROUND, "
                                            "PUSHSHOVE, CROSS or IGNORE")
                                 .arg(words.at(i)));
                    return false;
                }
                m_req.conflict = mode;
                continue;
            }
            if (upper == QLatin1String("VIA")) {
                if (!need("VIA"))
                    return false;
                bool ok = false;
                const int layer = words.at(++i).toInt(&ok);
                if (!ok || !pcb::isCopperLayer(layer)) {
                    ctx.info(QStringLiteral("PCBROUTE VIA: '%1' is not a copper layer number")
                                 .arg(words.at(i)));
                    return false;
                }
                // A layer change is a POINT on the route: the next coordinates
                // land on the new layer.
                m_pendingViaLayer = layer;
                continue;
            }
            const auto pt = parsePointToken(w, ctx.lastPoint(), ctx.unitFactor());
            if (!pt) {
                ctx.info(QStringLiteral("PCBROUTE: '%1' is neither an option nor a point (x,y)")
                             .arg(w));
                return false;
            }
            pcb::RoutePoint rp;
            rp.pos = *pt;
            if (m_pendingViaLayer > 0) {
                rp.layer = m_pendingViaLayer;
                m_pendingViaLayer = 0;
            }
            m_req.points.push_back(rp);
        }
        if (!m_req.net.isEmpty() || !m_req.points.empty())
            return true;
        return true;
    }

    Step runInline(CommandContext& ctx)
    {
        if (!requireModel(ctx))
            return Step::cancelled();
        pcb::RouteReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBROUTE"));
            rep = pcb::traceRoute(ctx.doc(), m_req, m_classes, m_lib, m_matrix);
            if (rep.segments > 0)
                tx.commit();
            else
                tx.rollback();
        }
        for (const QString& line :
             pcb::routeToText(rep, QStringLiteral("the open board")).split(QLatin1Char('\n')))
            ctx.info(line);
        if (!rep.ok) {
            ctx.info(QStringLiteral("PCBROUTE: nothing was written%1")
                         .arg(rep.error.isEmpty() ? QString() : QStringLiteral(" — %1").arg(rep.error)));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCBROUTE: run PCBDRC to check the board with the rules in force"));
        return Step::done();
    }

    Step layHop(CommandContext& ctx, const Vec2d& to)
    {
        if (m_req.net.isEmpty()) {
            const pcb::CopperPick pick = pcb::copperAt(ctx.doc(), m_prev, 0.0);
            if (!pick.found || pick.net.isEmpty()) {
                ctx.info(QStringLiteral("PCBROUTE: no net — the start point is on nothing that "
                                        "carries one. Start on a pad, a via or a track, or name "
                                        "the net in the command line."));
                return Step::cont(InputKind::Point, prompt());
            }
            m_req.net = pick.net;
            m_styleResolved = false;
            ctx.info(QStringLiteral("PCBROUTE: net %1 adopted from %2").arg(pick.net, pick.label));
        }
        reportStyle(ctx);

        if (!ctx.doc().inTransaction())
            ctx.doc().beginTransaction(QStringLiteral("PCBROUTE"));

        pcb::RouteRequest one = m_req;
        // E6: the width SOURCE (Altium's `3`) lives in this command, not in the
        // request. Resolve it into the request HERE, at the moment a segment is
        // measured and written, so the probe and the written track agree with what
        // the status line just said.
        if (one.width <= 0.0)
            one.width = currentWidth(ctx);
        one.points.clear();
        one.points.push_back(pcb::RoutePoint{m_prev, 0});
        one.points.push_back(pcb::RoutePoint{to, 0});
        const pcb::RouteReport hop =
            pcb::traceRoute(ctx.doc(), one, m_classes, m_lib, m_matrix);

        m_lastHopFrom = m_prev;
        for (const QString& m : hop.messages) {
            // The style notes repeat on every hop; keep the ones that matter —
            // and the ones the CONFLICT mode earned: a shove and a detour are
            // things the user must SEE happen, not infer.
            if (m.contains(QLatin1String("refused")) || m.contains(QLatin1String("FORCED"))
                || m.contains(QLatin1String("pushed")) || m.contains(QLatin1String("walked")))
                ctx.info(QStringLiteral("  %1").arg(m));
        }
        if (hop.segments == 0) {
            ctx.info(QStringLiteral("PCBROUTE: segment (%1, %2) → (%3, %4) not laid%5")
                         .arg(m_prev.x, 0, 'f', 3)
                         .arg(m_prev.y, 0, 'f', 3)
                         .arg(to.x, 0, 'f', 3)
                         .arg(to.y, 0, 'f', 3)
                         .arg(hop.error.isEmpty() ? QString() : QStringLiteral(" — %1").arg(hop.error)));
            return Step::cont(InputKind::Point, prompt());
        }
        m_segments += hop.segments;
        m_vias += hop.vias;
        for (EntityId id : hop.created)
            m_laid.push_back(id);
        m_refused += hop.refused;
        m_prev = to;
        m_hasPrev = true;
        ctx.setLastPoint(to);
        ctx.info(QStringLiteral("PCBROUTE: %1 segment(s) laid, %2 mm of copper, width %3 mm · "
                                "Enter ends the route, VIA <layer> changes layer, BACK undoes the "
                                "last segment")
                     .arg(hop.segments)
                     .arg(hop.length, 0, 'f', 3)
                     .arg(hop.width, 0, 'f', 4));
        return Step::cont(InputKind::Point, prompt());
    }

    Step changeLayer(CommandContext& ctx, int layer)
    {
        if (layer == m_req.layer) {
            ctx.info(QStringLiteral("PCBROUTE: already on layer %1").arg(layer));
            return Step::cont(InputKind::Point, prompt());
        }
        if (!m_hasPrev) {
            m_req.layer = layer;
            m_styleResolved = false;
            ctx.info(QStringLiteral("PCBROUTE: starting layer %1 (%2) — no via is needed until "
                                    "copper exists")
                         .arg(layer)
                         .arg(pcb::pcbLayerField(layer)));
            return Step::cont(InputKind::Point, prompt());
        }
        if (!ctx.doc().inTransaction())
            ctx.doc().beginTransaction(QStringLiteral("PCBROUTE"));
        const pcb::RouteStyle style =
            pcb::resolveRouteStyle(ctx.doc(), m_classes, m_lib, m_req.net, m_req.layer);
        const pcb::ViaPlacement vp =
            pcb::placeVia(ctx.doc(), m_prev, m_req.net, m_req.layer, layer, style.via, m_classes,
                          m_lib, m_matrix, m_req.force);
        if (!vp.accepted) {
            ctx.info(QStringLiteral("PCBROUTE VIA: refused at (%1, %2) — %3")
                         .arg(m_prev.x, 0, 'f', 3)
                         .arg(m_prev.y, 0, 'f', 3)
                         .arg(vp.detail));
            return Step::cont(InputKind::Point, prompt());
        }
        m_vias += 1;
        m_laid.push_back(vp.id);
        m_req.layer = layer;
        m_styleResolved = false;
        ctx.info(QStringLiteral("PCBROUTE: %1").arg(vp.detail));
        return Step::cont(InputKind::Point, prompt());
    }

    Step back(CommandContext& ctx)
    {
        if (m_laid.empty()) {
            ctx.info(QStringLiteral("PCBROUTE BACK: nothing has been laid yet"));
            return Step::cont(InputKind::Point, prompt());
        }
        const EntityId id = m_laid.back();
        const Entity* e = ctx.doc().entity(id);
        QString what = QStringLiteral("object");
        if (e) {
            what = e->extra().value(QStringLiteral("pcb.role")).toString();
            if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
                if (p->vertices().size() == 2) {
                    m_prev = p->vertices().front().pos;
                    m_hasPrev = true;
                    ctx.setLastPoint(m_prev);
                }
            }
        }
        ctx.doc().removeEntity(id);
        m_laid.pop_back();
        if (what == QLatin1String("via"))
            m_vias = std::max(0, m_vias - 1);
        else
            m_segments = std::max(0, m_segments - 1);
        ctx.info(QStringLiteral("PCBROUTE BACK: the last %1 was taken back — the route is back at "
                                "(%2, %3)")
                     .arg(what)
                     .arg(m_prev.x, 0, 'f', 3)
                     .arg(m_prev.y, 0, 'f', 3));
        return Step::cont(InputKind::Point, prompt());
    }

    Step finish(CommandContext& ctx)
    {
        if (m_segments == 0) {
            ctx.info(QStringLiteral("PCBROUTE: no segment was laid — nothing to keep"));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCBROUTE: route of %1 segment(s) and %2 via(s) laid on net %3 — "
                                "ONE undo takes the whole route back. Run PCBDRC to check it "
                                "against the rules in force.")
                     .arg(m_segments)
                     .arg(m_vias)
                     .arg(m_req.net));
        if (m_refused > 0)
            ctx.info(QStringLiteral("  %1 segment(s) were refused by the clearance probe and were "
                                    "never written")
                         .arg(m_refused));
        return Step::done();
    }

    bool m_haveModel = false;
    bool m_parsed = false;
    bool m_styleResolved = false;
    bool m_hasPrev = false;
    bool m_pendingLayer = false;
    // E6 — the three mid-gesture prompts the hotkeys open (WIDTH / ANGLE / PROPS).
    bool m_pendingWidth = false;
    bool m_pendingAngle = false;
    bool m_pendingProps = false;
    bool m_pendingConflict = false;
    // PCB-C2 — the live gloss: the pending "GLOSS" prompt, whether Altium's Tab is the
    // gloss-scope key right now (the gloss is the last thing the gesture did), whether
    // this route has a gloss in its journal at all (what Escape has to unwind), and the
    // scope in force.
    bool m_pendingGloss = false;
    bool m_glossLive = false;
    bool m_glossApplied = false;
    GlossScope m_glossScope = GlossScope::Route;
    int m_undoDepthAtStart = 0;
    WidthMode m_widthMode = WidthMode::Preferred;
    int m_pendingViaLayer = 0;
    Vec2d m_prev;
    Vec2d m_lastHopFrom;
    pcb::NetClassSet m_classes;
    pcb::RuleLibrary m_lib;
    pcb::ClearanceMatrix m_matrix;
    pcb::RouteStyle m_style;
    pcb::RouteRequest m_req;
    int m_segments = 0;
    int m_vias = 0;
    int m_refused = 0;
    std::vector<EntityId> m_laid;
};

// ------------------------------------------------------------- PCBTRACKDEL

// E3 — deleting copper, at the SEGMENT or at the NET.
//
//   PCBTRACKDEL [NET <name>] [<id> ...]      blank = the current selection
//
// NET widens the scope from the ids handed in to every track, arc and via of
// that net: "take this route away" is one gesture, and it is one transaction, so
// it is one undo. Pads are never deleted — the footprint is not the route.
class PcbtrackdelCommand : public Command {
public:
    const char* name() const override { return "PCBTRACKDEL"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBTRACKDEL [NET <name>] [<id> ...]  [blank = the "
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

        QString net;
        std::vector<EntityId> ids = ctx.selection().ids();
        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!words.isEmpty()) {
            ids.clear();
            for (int i = 0; i < words.size(); ++i) {
                const QString w = words.at(i);
                if (w.compare(QLatin1String("NET"), Qt::CaseInsensitive) == 0) {
                    if (i + 1 >= words.size()) {
                        ctx.info(QStringLiteral("PCBTRACKDEL NET: give a net name"));
                        return Step::cancelled();
                    }
                    net = words.at(++i);
                    continue;
                }
                bool ok = false;
                const qlonglong id = w.toLongLong(&ok);
                if (!ok) {
                    ctx.info(QStringLiteral("PCBTRACKDEL: '%1' is neither NET <name> nor an id")
                                 .arg(w));
                    return Step::cancelled();
                }
                ids.push_back(EntityId(id));
            }
        }

        if (ids.empty() && net.isEmpty()) {
            ctx.info(QStringLiteral("PCBTRACKDEL: nothing named — give ids, NET <name>, or build a "
                                    "selection first (QUERY SELECT ...)"));
            return Step::cancelled();
        }
        if (!net.isEmpty() && ids.empty()) {
            // NET alone: the whole route of that net.
        }
        pcb::DeleteReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBTRACKDEL"));
            rep = pcb::deleteCopper(ctx.doc(), ids, net, !net.isEmpty());
            if (rep.removed > 0)
                tx.commit();
            else
                tx.rollback();
        }
        for (const QString& w : rep.warnings)
            ctx.info(QStringLiteral("  %1").arg(w));
        if (rep.removed == 0) {
            ctx.info(QStringLiteral("PCBTRACKDEL: nothing was deleted"));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCBTRACKDEL: %1 copper object(s) deleted%2 — one undo puts them "
                                "back")
                     .arg(rep.removed)
                     .arg(rep.vias > 0 ? QStringLiteral(" (%1 via(s))").arg(rep.vias)
                                       : QString()));
        ctx.selection().clear();
        return Step::done();
    }
};

// ------------------------------------------------------------ PCBTRACKMOVE

// E3 — moving a track's END, and dragging everything that ends there.
//
//   PCBTRACKMOVE <fromX,fromY> <toX,toY>
//
// The first point picks the track (the nearest endpoint of the track under it);
// the second is where that endpoint goes. Every track of the SAME net and layer
// that ends at the same node moves with it, so a route bends instead of tearing.
// Pure geometry: the caller runs PCBDRC after, which is what a move has to be
// answerable to.
class PcbtrackmoveCommand : public Command {
public:
    const char* name() const override { return "PCBTRACKMOVE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Point,
                          QStringLiteral("Pick the track END to move (click it):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::Point) {
            if (!m_hasFrom) {
                m_from = v.point;
                m_hasFrom = true;
                ctx.setLastPoint(v.point);
                return Step::cont(InputKind::Point, QStringLiteral("Move that end to:"));
            }
            return apply(ctx, v.point);
        }
        if (v.kind == InputValue::Kind::Finish)
            return Step::cancelled();
        return Step::cont(InputKind::Point, QStringLiteral("Move that end to:"));
    }

    void previewAt(CommandContext& ctx, const Vec2d& cursor, PrimitiveList& out) override
    {
        if (!m_hasFrom)
            return;
        StrokePrimitive s;
        s.points = {m_from, cursor};
        out.strokes.push_back(std::move(s));
        (void)ctx;
    }

private:
    Step apply(CommandContext& ctx, const Vec2d& to)
    {
        const double tol = std::max(ctx.pickTolerance(), 1e-3);
        // The track under the first point: its role and net decide the drag set.
        const pcb::CopperPick pick = pcb::copperAt(ctx.doc(), m_from, tol);
        EntityId track = pick.found && pick.role == QLatin1String("track") ? pick.id
                                                                           : kInvalidEntityId;
        if (track == kInvalidEntityId) {
            ctx.info(QStringLiteral("PCBTRACKMOVE: no track under (%1, %2)")
                         .arg(m_from.x, 0, 'f', 3)
                         .arg(m_from.y, 0, 'f', 3));
            return Step::cancelled();
        }
        const Entity* e = ctx.doc().entity(track);
        const QString net = e->extra().value(QStringLiteral("pcb.net")).toString();
        const int layer = e->extra().value(QStringLiteral("pcb.layer")).toInt(0);

        pcb::MoveReport rep;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBTRACKMOVE"));
            rep = pcb::moveTrackEnd(ctx.doc(), track, m_from, to, tol, net, layer);
            if (rep.ok)
                tx.commit();
            else
                tx.rollback();
        }
        if (!rep.ok) {
            ctx.info(QStringLiteral("PCBTRACKMOVE: %1").arg(rep.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCBTRACKMOVE: end of the track moved (%1, %2) → (%3, %4); %5 "
                                "segment(s) of net %6 followed it — run PCBDRC")
                     .arg(rep.from.x, 0, 'f', 3)
                     .arg(rep.from.y, 0, 'f', 3)
                     .arg(to.x, 0, 'f', 3)
                     .arg(to.y, 0, 'f', 3)
                     .arg(rep.dragged)
                     .arg(net));
        return Step::done();
    }

    bool m_hasFrom = false;
    Vec2d m_from;
};

std::unique_ptr<Command> makePcbrRoute() { return std::make_unique<PcbrRouteCommand>(); }
std::unique_ptr<Command> makePcbtrackdel() { return std::make_unique<PcbtrackdelCommand>(); }
std::unique_ptr<Command> makePcbtrackmove() { return std::make_unique<PcbtrackmoveCommand>(); }

void registerPcbCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbinfo);
    p.registerCommand(&makePcbrules);
    p.registerCommand(&makePcbdrc);
    p.registerCommand(&makePcbgloss);
    p.registerCommand(&makeRuleset);
    p.registerCommand(&makePcbclearance);
    p.registerCommand(&makePcbvis);
    p.registerCommand(&makePcbrRoute);
    p.registerCommand(&makePcbtrackdel);
    p.registerCommand(&makePcbtrackmove);
    registerPcbRulesCommands(p);
    registerPcbDocWriteCommands(p);
    registerPcbDragCommands(p);
    registerPcbPolyCommands(p);
    registerPcbEcoCommands(p);
    registerPcbPadStackCommands(p);
    // LIB-1 — FOOTPRINT / FOOTLIB: the board library's insertion and read-out.
    registerFootprintCommands(p);
}

} // namespace viki
