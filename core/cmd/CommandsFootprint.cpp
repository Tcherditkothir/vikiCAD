#include "CommandProcessor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "pcb/FootprintLib.h"
#include "pcb/LayerTable.h"

// LIB-1 — FOOTPRINT (pour a library footprint onto a board) and FOOTLIB (list /
// inspect the footprint library). The exact mirror of SYMBOL / SYMBLIB
// (cmd/CommandsSymbol.cpp), which is the point: the board half of the library
// answers to the same grammar as the schematic half.
//
//   FOOTPRINT R_0603 100,50           name, insertion point
//   FOOTPRINT R_0603 100,50 90        ... rotation in degrees
//   FOOTPRINT R_0603 100,50 90 X R7   ... mirror (X|Y|BOTH|NONE), designator
//
// Every stage after the point is optional; a bare `FOOTPRINT R_0603 100,50`
// takes rotation 0, no mirror and the library's own prefix for the designator.
//
//   FOOTLIB                  list the library (roots, footprints, trio links)
//   FOOTLIB R_0603           one footprint: its pads, in its own frame
//   FOOTLIB JSON [R_0603]    the same as JSON (machine twin of the two above)
//
// Both commands live in the single CommandProcessor, so the CLI `--exec`, the
// IPC `connect exec` and the GUI command line run the same code.

namespace viki {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

class FootprintCommand : public Command {
public:
    const char* name() const override { return "FOOTPRINT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Footprint name (FOOTLIB lists them):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0:
            if (v.kind != InputValue::Kind::Keyword || v.text.isEmpty())
                return Step::cancelled();
            m_placement.name = v.text.trimmed(); // case-insensitive lookup, spelling kept
            m_stage = 1;
            return Step::cont(InputKind::Point, QStringLiteral("Insertion point:"));
        case 1:
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_placement.position = v.point;
            ctx.setLastPoint(v.point);
            m_stage = 2;
            return Step::cont(InputKind::Number, QStringLiteral("Rotation (degrees) <0>:"));
        case 2:
            if (v.kind == InputValue::Kind::Number)
                m_placement.rotationDeg = v.number;
            else if (v.kind != InputValue::Kind::Finish)
                return Step::cancelled();
            m_stage = 3;
            return Step::cont(InputKind::Keyword,
                              QStringLiteral("Mirror (X|Y|BOTH) <NONE>:"));
        case 3:
            if (v.kind == InputValue::Kind::Keyword) {
                const QString m = v.text.toUpper();
                if (m == QLatin1String("NONE"))
                    m_placement.mirror.clear();
                else if (m == QLatin1String("X") || m == QLatin1String("Y")
                         || m == QLatin1String("BOTH") || m == QLatin1String("XY"))
                    m_placement.mirror = m;
                else {
                    ctx.info(QStringLiteral("FOOTPRINT: mirror must be X, Y, BOTH or NONE "
                                            "(got '%1')").arg(v.text));
                    return Step::cancelled();
                }
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            m_stage = 4;
            // Designator as ONE text stage (like SYMBOL): a bare
            // `FOOTPRINT R_0603 20,20` therefore still terminates inside the
            // processor's implicit Finishes.
            return Step::cont(InputKind::Text,
                              QStringLiteral("Designator <NONE = auto> (blank = the library's "
                                             "prefix):"));
        case 4: {
            if (v.kind == InputValue::Kind::Text) {
                const QStringList parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (!parts.isEmpty()
                    && parts.front().compare(QLatin1String("NONE"), Qt::CaseInsensitive) != 0)
                    m_placement.designator = parts.front();
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            return build(ctx);
        }
        default:
            return Step::cancelled();
        }
    }

private:
    Step build(CommandContext& ctx)
    {
        const pcb::FootprintInsertResult r = pcb::insertFootprint(ctx.doc(), m_placement);
        if (!r.ok) {
            ctx.info(QStringLiteral("FOOTPRINT: %1").arg(r.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("FOOTPRINT %1 at %2 rot=%3 mirror=%4 designator=%5 pads=%6 "
                                "entities=%7")
                     .arg(r.blockName, coord(m_placement.position))
                     .arg(m_placement.rotationDeg, 0, 'f', 1)
                     .arg(m_placement.mirror.isEmpty() ? QStringLiteral("none")
                                                       : m_placement.mirror,
                          r.designator)
                     .arg(r.pads.size())
                     .arg(r.entities));
        for (const pcb::FootprintPad& p : r.pads)
            ctx.info(QStringLiteral("  pad %1 at %2 size=%3x%4 shape=%5 layer=%6")
                         .arg(p.designator, coord(p.centre))
                         .arg(p.size.w, 0, 'f', 3)
                         .arg(p.size.h, 0, 'f', 3)
                         .arg(pcb::padShapeToken(p.shape), pcb::pcbLayerField(p.layer)));
        for (const QString& n : r.notes)
            ctx.info(QStringLiteral("  note: %1").arg(n));
        return Step::done();
    }

    int m_stage = 0;
    pcb::FootprintPlacement m_placement;
};

class FootLibCommand : public Command {
public:
    const char* name() const override { return "FOOTLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Footprint name, or JSON [name] (empty = list):"));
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

        bool json = false;
        QString name;
        for (const QString& a : args) {
            if (a.compare(QLatin1String("JSON"), Qt::CaseSensitive) == 0)
                json = true;
            else
                name = a;
        }

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        if (json) {
            QJsonObject root;
            root.insert(QStringLiteral("units"), QStringLiteral("mm"));
            QJsonArray roots;
            for (const QString& r : lib.roots)
                roots.append(r);
            root.insert(QStringLiteral("roots"), roots);
            QJsonArray warnings;
            for (const QString& w : lib.warnings)
                warnings.append(w);
            root.insert(QStringLiteral("warnings"), warnings);

            const auto padsJson = [](const std::vector<pcb::FootprintPad>& pads) {
                QJsonArray arr;
                for (const pcb::FootprintPad& p : pads) {
                    QJsonObject o;
                    o.insert(QStringLiteral("designator"), p.designator);
                    o.insert(QStringLiteral("centre"), QJsonArray{p.centre.x, p.centre.y});
                    o.insert(QStringLiteral("size"), QJsonArray{p.size.w, p.size.h});
                    o.insert(QStringLiteral("shape"), pcb::padShapeToken(p.shape));
                    o.insert(QStringLiteral("layer"), p.layer);
                    o.insert(QStringLiteral("layerName"), pcb::pcbLayerField(p.layer));
                    o.insert(QStringLiteral("rotation"), p.rotationDeg);
                    arr.append(o);
                }
                return arr;
            };
            const auto metaJson = [](const pcb::FootprintEntry& e) {
                QJsonObject o;
                o.insert(QStringLiteral("name"), e.name);
                o.insert(QStringLiteral("file"), e.file);
                o.insert(QStringLiteral("description"), e.description);
                o.insert(QStringLiteral("prefix"), e.prefix);
                o.insert(QStringLiteral("height_mm"), e.heightMm);
                o.insert(QStringLiteral("courtyard"),
                         QJsonObject{{QStringLiteral("w"), e.courtyardW},
                                     {QStringLiteral("h"), e.courtyardH}});
                o.insert(QStringLiteral("reference_layer"), e.referenceLayer);
                // The trio link, stated on every entry: that is what this
                // library adds to the repository.
                o.insert(QStringLiteral("symbol"), e.symbol);
                o.insert(QStringLiteral("model3d"), e.model3d);
                QJsonArray tags;
                for (const QString& t : e.tags)
                    tags.append(t);
                o.insert(QStringLiteral("tags"), tags);
                return o;
            };

            if (!name.isEmpty()) {
                const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
                if (!e) {
                    ctx.info(QStringLiteral("FOOTLIB: no footprint '%1' (%2 footprints in the "
                                            "library)").arg(name).arg(lib.entries.size()));
                    return Step::cancelled();
                }
                const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
                if (!def.ok) {
                    ctx.info(QStringLiteral("FOOTLIB: %1").arg(def.error));
                    return Step::cancelled();
                }
                QJsonObject o = metaJson(*e);
                o.insert(QStringLiteral("base"), QJsonArray{def.basePoint.x, def.basePoint.y});
                o.insert(QStringLiteral("entities"), def.entities);
                o.insert(QStringLiteral("pads"), padsJson(def.pads));
                root.insert(QStringLiteral("footprint"), o);
            } else {
                QJsonArray arr;
                for (const pcb::FootprintEntry& e : lib.entries) {
                    const pcb::FootprintDefinition def = pcb::loadFootprint(e);
                    QJsonObject o = metaJson(e);
                    o.insert(QStringLiteral("entities"), def.entities);
                    o.insert(QStringLiteral("pads"), padsJson(def.pads));
                    arr.append(o);
                }
                root.insert(QStringLiteral("footprints"), arr);
                // The component table: symbol ↔ footprint ↔ 3D model, by name.
                QJsonArray trio;
                for (const pcb::FootprintEntry& e : lib.entries) {
                    if (e.symbol.isEmpty() && e.model3d.isEmpty())
                        continue;
                    trio.append(QJsonObject{
                        {QStringLiteral("component"), e.name},
                        {QStringLiteral("symbol"), e.symbol},
                        {QStringLiteral("footprint"), e.name},
                        {QStringLiteral("model3d"), e.model3d},
                    });
                }
                root.insert(QStringLiteral("trio"), trio);
            }
            ctx.info(QString::fromUtf8(QJsonDocument(root).toJson()));
            return Step::done();
        }

        if (!name.isEmpty()) {
            const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
            if (!e) {
                ctx.info(QStringLiteral("FOOTLIB: no footprint '%1' (%2 footprints in the "
                                        "library)").arg(name).arg(lib.entries.size()));
                return Step::cancelled();
            }
            const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
            if (!def.ok) {
                ctx.info(QStringLiteral("FOOTLIB: %1").arg(def.error));
                return Step::cancelled();
            }
            for (const QString& line : pcb::footprintInfoText(def).split(QLatin1Char('\n')))
                ctx.info(line);
            return Step::done();
        }

        for (const QString& line : pcb::footprintListText(lib).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};

template <typename T>
std::unique_ptr<Command> makeFp()
{
    return std::make_unique<T>();
}

} // namespace

void registerFootprintCommands(CommandProcessor& p)
{
    p.registerCommand(&makeFp<FootprintCommand>);
    p.registerCommand(&makeFp<FootLibCommand>);
}

} // namespace viki
