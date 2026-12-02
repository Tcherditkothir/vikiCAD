#include "CommandProcessor.h"

#include <memory>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "cmd/Pcb3dView.h"
#include "io/QueryJson.h"
#include "pcb/Board3d.h"

// LIB-8 — THE BOARD IN 3D, from the one command processor.
//
//   PCB3D [<fichier.step>] [THICK <mm>] [COPPER] [CLEAR] [JSON]
//
//     (no argument)   compose the board — the substrate extruded from the
//                     document's own outline, plus every placed component whose
//                     footprint states a 3D model — and show it in the 3D view.
//     COPPER          also extrude the copper (card LIB-11): tracks and arcs, pads
//                     at their real outline, vias, fills and pours, each layer as a
//                     film on the board's face, coloured by the CAM palette.
//     <fichier.step>  also write the composed assembly as STEP (the substrate
//                     and the bodies are one document, so the exporter is the
//                     one the project already has).
//     THICK <mm>      use this thickness instead of the board's own stack
//                     (the report NAMES both numbers when they differ).
//     CLEAR           drop the composed board from the view (back to the
//                     document as it is).
//     JSON            also print one machine-readable line (the GUI/IPC and the
//                     proof scripts read it).
//
// WHAT IT IS NOT: a mutation. Nothing is added to the board — the composed
// solids live in a throwaway document that the view owns — so the document
// digest is captured before and after and the command asserts it did not move.
// The board's own stack decides the thickness (S5M0PCBA1: 0.41148 mm from
// Board6), and a board that states none falls back to 1.600 mm BY NAME.
//
// The copper is deliberately NOT extruded (card scope): pads, tracks, vias and
// pours are a second level, opened as its own card when this one is measured and
// green. The DEVLOG says so rather than letting the omission be silent.
namespace viki {
namespace {

QString jsonLine(const QJsonObject& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QJsonArray boxJson(const pcb::FootprintModelBox& b)
{
    return QJsonArray{b.xMin, b.yMin, b.zMin, b.xMax, b.yMax, b.zMax};
}

class Pcb3dCommand : public Command {
public:
    const char* name() const override { return "PCB3D"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCB3D [<fichier.step>] [THICK <mm>] [COPPER] [CLEAR] "
                                         "[JSON]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList args;
        if (v.kind == InputValue::Kind::Text)
            args = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        pcb::Board3dOptions options;
        bool json = false;
        bool clear = false;
        for (int i = 0; i < args.size(); ++i) {
            const QString& a = args[i];
            if (a.compare(QLatin1String("JSON"), Qt::CaseInsensitive) == 0) {
                json = true;
            } else if (a.compare(QLatin1String("COPPER"), Qt::CaseInsensitive) == 0) {
                options.copper = true;
            } else if (a.compare(QLatin1String("CLEAR"), Qt::CaseInsensitive) == 0) {
                clear = true;
            } else if (a.compare(QLatin1String("THICK"), Qt::CaseInsensitive) == 0) {
                if (i + 1 >= args.size()) {
                    ctx.info(QStringLiteral("PCB3D: THICK takes a millimetre value"));
                    return Step::cancelled();
                }
                bool ok = false;
                const double t = args[++i].toDouble(&ok);
                if (!ok || t <= 0.0) {
                    ctx.info(QStringLiteral("PCB3D: THICK takes a positive millimetre value "
                                            "(got '%1')").arg(args[i]));
                    return Step::cancelled();
                }
                options.thicknessMm = t;
            } else if (options.stepPath.isEmpty() && !a.startsWith(QLatin1Char('-'))) {
                options.stepPath = a;
            } else {
                ctx.info(QStringLiteral("PCB3D: unexpected '%1' — PCB3D [<fichier.step>] "
                                        "[THICK <mm>] [COPPER] [CLEAR] [JSON]").arg(a));
                return Step::cancelled();
            }
        }

        // ------------------------------------------------------------- CLEAR
        if (clear) {
            if (options.stepPath.isEmpty() && options.thicknessMm <= 0.0) {
                if (Pcb3dView* view = ctx.pcb3d()) {
                    const bool had = view->hasPcb3d();
                    view->clearPcb3d();
                    ctx.info(had ? QStringLiteral("PCB3D: the composed board is cleared — the "
                                                  "document is back as it is")
                                 : QStringLiteral("PCB3D: nothing composed to clear"));
                } else {
                    ctx.info(QStringLiteral("PCB3D: no 3D view in this front end — nothing to "
                                            "clear (the composition never touched the document)"));
                }
                if (json) {
                    QJsonObject o{{QStringLiteral("command"), QStringLiteral("PCB3D")},
                                  {QStringLiteral("ok"), true},
                                  {QStringLiteral("cleared"), true}};
                    ctx.info(jsonLine(o));
                }
                return Step::done();
            }
            ctx.info(QStringLiteral("PCB3D: CLEAR takes no other argument"));
            return Step::cancelled();
        }

        // --------------------------------------------------------- the digest
        // A view must not move the document. Captured here, compared at the end,
        // and printed either way.
        const QString digestBefore = queryjson::documentDigest(ctx.doc());

        std::unique_ptr<Document> assembly;
        const pcb::Board3dReport r = pcb::buildBoard3d(ctx.doc(), options, &assembly);

        if (!r.ok) {
            ctx.info(QStringLiteral("PCB3D: REFUSED — %1").arg(r.error));
            if (json) {
                QJsonObject o{{QStringLiteral("command"), QStringLiteral("PCB3D")},
                              {QStringLiteral("ok"), false},
                              {QStringLiteral("error"), r.error}};
                ctx.info(jsonLine(o));
            }
            return Step::cancelled();
        }

        // ------------------------------------------------------------- lines
        ctx.info(QStringLiteral("PCB3D: board %1 x %2 mm — outline of %3 vertex/vertices "
                                "(%4 arc) on layer '%5', area %6 mm2 — %7")
                     .arg(r.outlineBox.width(), 0, 'f', 3)
                     .arg(r.outlineBox.depth(), 0, 'f', 3)
                     .arg(r.outlineVertices)
                     .arg(r.outlineArcs)
                     .arg(r.outlineLayer.isEmpty() ? QStringLiteral("(unstated)") : r.outlineLayer)
                     .arg(r.outlineAreaMm2, 0, 'f', 3)
                     .arg(r.outlineSource));
        ctx.info(QStringLiteral("  thickness %1 mm — %2")
                     .arg(r.thicknessMm, 0, 'f', 6)
                     .arg(r.thicknessSource));
        for (const QString& line : r.stackLines)
            ctx.info(QStringLiteral("    %1").arg(line));
        ctx.info(QStringLiteral("  substrate: volume %1 mm3 (area x thickness = %2 mm3) — "
                                "z [%3, %4] mm")
                     .arg(r.substrateVolumeMm3, 0, 'f', 4)
                     .arg(r.expectedVolumeMm3, 0, 'f', 4)
                     .arg(r.substrateBox.zMin, 0, 'f', 6)
                     .arg(r.substrateBox.zMax, 0, 'f', 6));
        ctx.info(QStringLiteral("  components: %1 — %2 placed, %3 without footprint, %4 without "
                                "3D model, %5 unreadable; %6 on the bottom side")
                     .arg(r.components)
                     .arg(r.placed)
                     .arg(r.missingFootprint)
                     .arg(r.withoutModel)
                     .arg(r.unreadable)
                     .arg(r.bottomSide));
        if (!r.missingFootprintDesignators.isEmpty())
            ctx.info(QStringLiteral("    no footprint in the library for: %1")
                         .arg(r.missingFootprintDesignators.join(QStringLiteral(", "))));
        if (!r.withoutModelDesignators.isEmpty())
            ctx.info(QStringLiteral("    footprint without a 3D model for: %1")
                         .arg(r.withoutModelDesignators.join(QStringLiteral(", "))));
        if (!r.unreadableDesignators.isEmpty())
            ctx.info(QStringLiteral("    unreadable: %1")
                         .arg(r.unreadableDesignators.join(QStringLiteral(", "))));
        if (r.bottomSide > 0)
            ctx.info(QStringLiteral("    bottom side (turned over about X, as their pads say): %1")
                         .arg(r.bottomDesignators.join(QStringLiteral(", "))));
        if (r.assemblyBox.valid)
            ctx.info(QStringLiteral("  assembly bbox: x [%1, %2] y [%3, %4] z [%5, %6] = "
                                    "%7 x %8 x %9 mm")
                         .arg(r.assemblyBox.xMin, 0, 'f', 4)
                         .arg(r.assemblyBox.xMax, 0, 'f', 4)
                         .arg(r.assemblyBox.yMin, 0, 'f', 4)
                         .arg(r.assemblyBox.yMax, 0, 'f', 4)
                         .arg(r.assemblyBox.zMin, 0, 'f', 4)
                         .arg(r.assemblyBox.zMax, 0, 'f', 4)
                         .arg(r.assemblyBox.width(), 0, 'f', 4)
                         .arg(r.assemblyBox.depth(), 0, 'f', 4)
                         .arg(r.assemblyBox.height(), 0, 'f', 4));
        if (r.exported)
            ctx.info(QStringLiteral("  STEP written: %1 (%2 byte(s))")
                         .arg(r.stepPath)
                         .arg(r.stepBytes));

        // -------------------------------------------------------------- copper
        // Level 2 (card LIB-11): what was extruded, per layer and per family, with
        // the two volumes that matter — the film's gross (overlaps counted) and the
        // union measured on the fused profiles.
        if (r.copperRequested) {
            const pcb::Copper3dReport& c = r.copper;
            ctx.info(QStringLiteral("  copper: %1 object(s) — %2 extruded into %3 solid(s), %4 "
                                    "refused, %5 on a non-copper layer, %6 cut-out(s) applied")
                         .arg(c.objects)
                         .arg(c.extruded)
                         .arg(c.solids)
                         .arg(c.refused)
                         .arg(c.notOnCopper)
                         .arg(c.cutOuts - c.orphanHoles));
            for (const pcb::CopperLayerReport& l : c.layerRows) {
                ctx.info(QStringLiteral("    layer %1 (%2) — %3 track(s), %4 arc(s), %5 pad(s) "
                                        "(%6 through), %7 via(s), %8 fill(s), %9 region(s)")
                             .arg(l.frame.token)
                             .arg(l.frame.layer)
                             .arg(l.tracks)
                             .arg(l.arcs)
                             .arg(l.pads)
                             .arg(l.throughPads)
                             .arg(l.vias)
                             .arg(l.fills)
                             .arg(l.regions));
                if (l.drilled > 0)
                    ctx.info(QStringLiteral("      %1 object(s) drilled — the film lost %2 mm2")
                                 .arg(l.drilled)
                                 .arg(l.drillAreaMm2, 0, 'f', 4));
                ctx.info(QStringLiteral("      %1, copper %2 mm thick")
                             .arg(l.frame.placement)
                             .arg(l.frame.thicknessMm, 0, 'f', 6));
                QString line = QStringLiteral("      film: gross %1 mm3, union %2 mm3 (area %3 "
                                              "mm2), overlap %4 mm3")
                                   .arg(l.grossVolumeMm3, 0, 'f', 4)
                                   .arg(l.unionVolumeMm3, 0, 'f', 4)
                                   .arg(l.unionAreaMm2, 0, 'f', 3)
                                   .arg(l.grossVolumeMm3 - l.unionVolumeMm3, 0, 'f', 4);
                if (!l.unionError.isEmpty())
                    line += QStringLiteral(" — UNION NOT MEASURED: %1").arg(l.unionError);
                ctx.info(line);
                if (l.cutOuts > 0)
                    ctx.info(QStringLiteral("      %1 cut-out(s) subtracted from the pour island "
                                            "that contains them").arg(l.cutOuts));
                if (l.withoutNet > 0)
                    ctx.info(QStringLiteral("      %1 object(s) carry no net and are extruded as "
                                            "copper all the same (a drawing on a copper layer IS "
                                            "copper)").arg(l.withoutNet));
            }
            ctx.info(QStringLiteral("    copper totals: %1 mm3 of films (union), %2 mm3 of solids "
                                    "measured (the through pads and vias add their barrel through "
                                    "the %3 mm substrate)%4")
                         .arg(c.unionVolumeMm3, 0, 'f', 4)
                         .arg(c.solidVolumeMm3, 0, 'f', 4)
                         .arg(r.thicknessMm, 0, 'f', 6)
                         .arg(c.holesKnown > 0
                                  ? QStringLiteral(" — %1 stated drill(s) cut (%2 mm3)")
                                        .arg(c.holesKnown)
                                        .arg(c.drillVolumeMm3, 0, 'f', 4)
                                  : QString()));
            if (c.box.valid)
                ctx.info(QStringLiteral("    copper box: x [%1, %2] y [%3, %4] z [%5, %6] = %7 x %8 "
                                        "x %9 mm")
                             .arg(c.box.xMin, 0, 'f', 4)
                             .arg(c.box.xMax, 0, 'f', 4)
                             .arg(c.box.yMin, 0, 'f', 4)
                             .arg(c.box.yMax, 0, 'f', 4)
                             .arg(c.box.zMin, 0, 'f', 4)
                             .arg(c.box.zMax, 0, 'f', 4)
                             .arg(c.box.width(), 0, 'f', 4)
                             .arg(c.box.depth(), 0, 'f', 4)
                             .arg(c.box.height(), 0, 'f', 4));
            for (const QString& d : c.notOnCopperDetail)
                ctx.info(QStringLiteral("    not copper: %1").arg(d));
            for (const QString& d : c.refusedDetail)
                ctx.info(QStringLiteral("    refused: %1").arg(d));
        }
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("  note: %1").arg(w));

        // ---------------------------------------------------------------- view
        QString viewLine;
        if (Pcb3dView* view = ctx.pcb3d()) {
            const int solids = 1 + r.bodySolids + (r.copperRequested ? r.copper.solids : 0);
            const QString caption =
                QStringLiteral("PCB3D — %1 x %2 mm, %3 mm thick, %4 part(s) placed%5")
                    .arg(r.outlineBox.width(), 0, 'f', 3)
                    .arg(r.outlineBox.depth(), 0, 'f', 3)
                    .arg(r.thicknessMm, 0, 'f', 3)
                    .arg(r.placed)
                    .arg(r.copperRequested
                             ? QStringLiteral(", %1 copper solid(s) on %2 layer(s)")
                                   .arg(r.copper.solids)
                                   .arg(r.copper.layers)
                             : QString());
            const bool shown = view->showPcb3d(std::move(assembly), caption);
            viewLine = shown
                           ? QStringLiteral("  shown in the 3D view — %1 solid(s), ONE composed "
                                            "model the document does not own")
                                 .arg(solids)
                           : QStringLiteral("  the 3D view refused the model (no scene in this "
                                            "session) — the composition and the numbers stand");
            ctx.info(viewLine);
        } else {
            viewLine = QStringLiteral("  no 3D view in this front end (headless): the composition "
                                      "is measured and exported, not displayed");
            ctx.info(viewLine);
        }

        // ------------------------------------------------------- digest, again
        const QString digestAfter = queryjson::documentDigest(ctx.doc());
        if (digestAfter != digestBefore) {
            ctx.info(QStringLiteral("PCB3D: THE DOCUMENT MOVED (%1 -> %2) — that is a bug: the "
                                    "command composes a view, it must not write")
                         .arg(digestBefore, digestAfter));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("  document digest %1 — unchanged (a view, not a mutation)")
                     .arg(digestAfter));

        // ---------------------------------------------------------------- json
        if (json) {
            QJsonObject o{{QStringLiteral("command"), QStringLiteral("PCB3D")},
                          {QStringLiteral("ok"), true},
                          {QStringLiteral("units"), QStringLiteral("mm")},
                          {QStringLiteral("thickness"), r.thicknessMm},
                          {QStringLiteral("thicknessSource"), r.thicknessSource},
                          {QStringLiteral("stackThickness"), r.stackThicknessMm},
                          {QStringLiteral("outlineVertices"), r.outlineVertices},
                          {QStringLiteral("outlineArcs"), r.outlineArcs},
                          {QStringLiteral("outlineArea"), r.outlineAreaMm2},
                          {QStringLiteral("outlineBox"), boxJson(r.outlineBox)},
                          {QStringLiteral("substrateVolume"), r.substrateVolumeMm3},
                          {QStringLiteral("expectedVolume"), r.expectedVolumeMm3},
                          {QStringLiteral("substrateBox"), boxJson(r.substrateBox)},
                          {QStringLiteral("assemblyBox"), boxJson(r.assemblyBox)},
                          {QStringLiteral("components"), r.components},
                          {QStringLiteral("placed"), r.placed},
                          {QStringLiteral("withoutModel"), r.withoutModel},
                          {QStringLiteral("missingFootprint"), r.missingFootprint},
                          {QStringLiteral("unreadable"), r.unreadable},
                          {QStringLiteral("bottomSide"), r.bottomSide},
                          {QStringLiteral("bodySolids"), r.bodySolids},
                          {QStringLiteral("overlapping"), r.overlapping},
                          {QStringLiteral("floating"), r.floating},
                          {QStringLiteral("withoutModelDesignators"),
                           QJsonArray::fromStringList(r.withoutModelDesignators)},
                          {QStringLiteral("missingFootprintDesignators"),
                           QJsonArray::fromStringList(r.missingFootprintDesignators)},
                          {QStringLiteral("bottomDesignators"),
                           QJsonArray::fromStringList(r.bottomDesignators)},
                          {QStringLiteral("overlappingDesignators"),
                           QJsonArray::fromStringList(r.overlappingDesignators)},
                          {QStringLiteral("digest"), digestAfter},
                          {QStringLiteral("digestUnchanged"), true},
                          {QStringLiteral("exported"), r.exported},
                          {QStringLiteral("stepPath"), r.stepPath},
                          {QStringLiteral("stepBytes"), double(r.stepBytes)}};
            if (!r.exportError.isEmpty())
                o.insert(QStringLiteral("exportError"), r.exportError);
            if (r.copperRequested) {
                const pcb::Copper3dReport& c = r.copper;
                QJsonObject copper{
                    {QStringLiteral("objects"), c.objects},
                    {QStringLiteral("extruded"), c.extruded},
                    {QStringLiteral("solids"), c.solids},
                    {QStringLiteral("refused"), c.refused},
                    {QStringLiteral("notOnCopper"), c.notOnCopper},
                    {QStringLiteral("cutOuts"), c.cutOuts},
                    {QStringLiteral("orphanHoles"), c.orphanHoles},
                    {QStringLiteral("holesKnown"), c.holesKnown},
                    {QStringLiteral("drillVolume"), c.drillVolumeMm3},
                    {QStringLiteral("consumedByDrill"), c.consumedByDrill},
                    {QStringLiteral("consumedDetail"),
                     QJsonArray::fromStringList(c.consumedDetail)},
                    {QStringLiteral("layers"), c.layers},
                    {QStringLiteral("thicknessSource"), c.stack.thicknessSource},
                    {QStringLiteral("topThickness"), c.stack.topThicknessMm},
                    {QStringLiteral("bottomThickness"), c.stack.bottomThicknessMm},
                    {QStringLiteral("grossVolume"), c.grossVolumeMm3},
                    {QStringLiteral("unionVolume"), c.unionVolumeMm3},
                    {QStringLiteral("overlapVolume"), c.overlapVolumeMm3},
                    {QStringLiteral("solidVolume"), c.solidVolumeMm3},
                    {QStringLiteral("box"), boxJson(c.box)},
                    {QStringLiteral("notOnCopperDetail"),
                     QJsonArray::fromStringList(c.notOnCopperDetail)},
                    {QStringLiteral("refusedDetail"), QJsonArray::fromStringList(c.refusedDetail)},
                    {QStringLiteral("warnings"), QJsonArray::fromStringList(c.warnings)},
                };
                QJsonArray layerRows;
                for (const pcb::CopperLayerReport& l : c.layerRows) {
                    QJsonArray families;
                    for (const pcb::CopperFamilyRow& f : l.families)
                        families.append(QJsonObject{
                            {QStringLiteral("role"), f.role},
                            {QStringLiteral("objects"), f.objects},
                            {QStringLiteral("solids"), f.solids},
                            {QStringLiteral("grossVolume"), f.grossVolumeMm3},
                            {QStringLiteral("box"), boxJson(f.box)},
                        });
                    layerRows.append(QJsonObject{
                        {QStringLiteral("layer"), l.frame.layer},
                        {QStringLiteral("token"), l.frame.token},
                        {QStringLiteral("posed"), l.frame.posed},
                        {QStringLiteral("zMin"), l.frame.zMin},
                        {QStringLiteral("zMax"), l.frame.zMax},
                        {QStringLiteral("thickness"), l.frame.thicknessMm},
                        {QStringLiteral("placement"), l.frame.placement},
                        {QStringLiteral("objects"), l.objects},
                        {QStringLiteral("extruded"), l.extruded},
                        {QStringLiteral("refused"), l.refused},
                        {QStringLiteral("tracks"), l.tracks},
                        {QStringLiteral("arcs"), l.arcs},
                        {QStringLiteral("pads"), l.pads},
                        {QStringLiteral("throughPads"), l.throughPads},
                        {QStringLiteral("vias"), l.vias},
                        {QStringLiteral("fills"), l.fills},
                        {QStringLiteral("regions"), l.regions},
                        {QStringLiteral("cutOuts"), l.cutOuts},
                        {QStringLiteral("drilled"), l.drilled},
                        {QStringLiteral("drillArea"), l.drillAreaMm2},
                        {QStringLiteral("withoutNet"), l.withoutNet},
                        {QStringLiteral("grossVolume"), l.grossVolumeMm3},
                        {QStringLiteral("unionArea"), l.unionAreaMm2},
                        {QStringLiteral("unionVolume"), l.unionVolumeMm3},
                        {QStringLiteral("unionError"), l.unionError},
                        {QStringLiteral("box"), boxJson(l.box)},
                        {QStringLiteral("families"), families},
                    });
                }
                copper.insert(QStringLiteral("layerRows"), layerRows);
                o.insert(QStringLiteral("copper"), copper);
            }
            QJsonArray rows;
            for (const pcb::Board3dComponentRow& row : r.rows) {
                rows.append(QJsonObject{
                    {QStringLiteral("designator"), row.designator},
                    {QStringLiteral("pattern"), row.pattern},
                    {QStringLiteral("layer"), row.altiumLayer},
                    {QStringLiteral("state"), row.state},
                    {QStringLiteral("detail"), row.detail},
                    {QStringLiteral("solids"), row.solids},
                    {QStringLiteral("box"), boxJson(row.box)},
                    {QStringLiteral("sinkMm"), row.sinkMm},
                    {QStringLiteral("gapMm"), row.gapMm},
                });
            }
            o.insert(QStringLiteral("rows"), rows);
            ctx.info(jsonLine(o));
        }
        return Step::done();
    }
};

} // namespace

void registerPcb3dCommand(CommandProcessor& p)
{
    p.registerCommand([]() -> std::unique_ptr<Command> {
        return std::make_unique<Pcb3dCommand>();
    });
}

} // namespace viki
