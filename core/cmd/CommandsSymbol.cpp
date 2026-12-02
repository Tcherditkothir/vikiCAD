#include "CommandProcessor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "pcb/FootprintLib.h"
#include "sch/SymbolLib.h"

// S3.1 — SYMBOL (insert a library symbol) and SYMBLIB (list / inspect the
// symbol library).
//
//   SYMBOL R 10,20 90 X R1 10k
//     name, insertion point, rotation (deg), mirror (X|Y|BOTH|NONE),
//     designator (NONE = auto: prefix + next free number), value.
//     Every stage after the point is optional; a bare `SYMBOL R 10,20` takes the
//     library defaults (rotation 0, no mirror, R1, the symbol's own value).
//
//   SYMBLIB                  list the library (roots, symbols, warnings)
//   SYMBLIB R                one symbol: its pins, with role and computed tip
//   SYMBLIB JSON [R]         the same as JSON (machine twin of the two above)
//
// Both commands live in the single CommandProcessor, so the CLI `--exec`, the
// IPC `connect exec` and the GUI command line run the same code — the channel
// parity the repository treats as a contract.

namespace viki {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

class SymbolCommand : public Command {
public:
    const char* name() const override { return "SYMBOL"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword, QStringLiteral("Symbol name (SYMBLIB lists them):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0:
            if (v.kind != InputValue::Kind::Keyword || v.text.isEmpty())
                return Step::cancelled();
            m_placement.name = v.text.trimmed(); // case-insensitive lookup, user spelling kept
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
                    ctx.info(QStringLiteral("SYMBOL: mirror must be X, Y, BOTH or NONE "
                                            "(got '%1')").arg(v.text));
                    return Step::cancelled();
                }
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            m_stage = 4;
            // Designator and value share ONE text stage: `R1 10k`, `R1` (library
            // value), `NONE 100n` (auto designator). One stage, not two, so that
            // a bare `SYMBOL R 20,20` still terminates inside the processor's
            // three implicit Finishes — the trap that would otherwise make the
            // shortest form an "incomplete input" error in strict mode.
            return Step::cont(InputKind::Text,
                              QStringLiteral("Designator and value <NONE = auto / library "
                                             "default>:"));
        case 4: {
            if (v.kind == InputValue::Kind::Text) {
                const QStringList parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (!parts.isEmpty()) {
                    if (parts.front().compare(QLatin1String("NONE"), Qt::CaseInsensitive) != 0)
                        m_placement.designator = parts.front();
                    QStringList value = parts.mid(1);
                    if (!value.isEmpty())
                        m_placement.value = value.join(QLatin1Char(' '));
                }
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
        const sch::SymbolInsertResult r = sch::insertSymbol(ctx.doc(), m_placement);
        if (!r.ok) {
            ctx.info(QStringLiteral("SYMBOL: %1").arg(r.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("SYMBOL %1 at %2 rot=%3 mirror=%4 designator=%5 value=\"%6\" "
                                "pins=%7 id=%8")
                     .arg(r.blockName, coord(m_placement.position))
                     .arg(m_placement.rotationDeg, 0, 'f', 1)
                     .arg(m_placement.mirror.isEmpty() ? QStringLiteral("none")
                                                       : m_placement.mirror,
                          r.designator, r.value)
                     .arg(r.pins.size())
                     .arg(r.insertId));
        for (const sch::SymbolPin& p : r.pins)
            ctx.info(QStringLiteral("  pin %1 name=\"%2\" role=%3 tip=%4")
                         .arg(p.number, p.name, sch::pinRoleName(p.role), coord(p.tip())));
        return Step::done();
    }

    int m_stage = 0;
    sch::SymbolPlacement m_placement;
};

class SymbLibCommand : public Command {
public:
    const char* name() const override { return "SYMBLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Symbol name, or JSON [name] (empty = list):"));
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

        const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
        if (json) {
            // THE TRIO, PUBLISHED. A symbol names its footprint by the same
            // canonical name the footprint library answers to, so the machine
            // twin of SYMBLIB states both the link and whether the other half
            // is actually installed — a link that resolves is worth more than
            // a name that merely exists.
            const pcb::FootprintLibrary fpLib = pcb::scanFootprintLibrary();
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

            const auto pinsJson = [](const std::vector<sch::SymbolPin>& pins) {
                QJsonArray arr;
                for (const sch::SymbolPin& p : pins) {
                    QJsonObject o;
                    o.insert(QStringLiteral("number"), p.number);
                    o.insert(QStringLiteral("name"), p.name);
                    o.insert(QStringLiteral("role"), sch::pinRoleName(p.role));
                    o.insert(QStringLiteral("location"), QJsonArray{p.location.x, p.location.y});
                    o.insert(QStringLiteral("direction"), p.direction);
                    o.insert(QStringLiteral("length"), p.length);
                    o.insert(QStringLiteral("tip"), QJsonArray{p.tip().x, p.tip().y});
                    arr.append(o);
                }
                return arr;
            };

            if (!name.isEmpty()) {
                const sch::SymbolEntry* e = sch::findSymbol(lib, name);
                if (!e) {
                    ctx.info(QStringLiteral("SYMBLIB: no symbol '%1' (%2 symbols in the "
                                            "library)").arg(name).arg(lib.entries.size()));
                    return Step::cancelled();
                }
                const sch::SymbolDefinition def = sch::loadSymbol(*e);
                if (!def.ok) {
                    ctx.info(QStringLiteral("SYMBLIB: %1").arg(def.error));
                    return Step::cancelled();
                }
                QJsonObject o;
                o.insert(QStringLiteral("name"), e->name);
                o.insert(QStringLiteral("file"), e->file);
                o.insert(QStringLiteral("description"), e->description);
                o.insert(QStringLiteral("prefix"), e->prefix);
                o.insert(QStringLiteral("value"), e->value);
                o.insert(QStringLiteral("base"), QJsonArray{def.basePoint.x, def.basePoint.y});
                o.insert(QStringLiteral("pins"), pinsJson(def.pins));
                o.insert(QStringLiteral("footprint"), e->footprint);
                o.insert(QStringLiteral("footprintInLibrary"),
                         !e->footprint.isEmpty()
                             && pcb::findFootprint(fpLib, e->footprint) != nullptr);
                root.insert(QStringLiteral("symbol"), o);
            } else {
                QJsonArray arr;
                for (const sch::SymbolEntry& e : lib.entries) {
                    QJsonObject o;
                    o.insert(QStringLiteral("name"), e.name);
                    o.insert(QStringLiteral("file"), e.file);
                    o.insert(QStringLiteral("description"), e.description);
                    o.insert(QStringLiteral("prefix"), e.prefix);
                    o.insert(QStringLiteral("value"), e.value);
                    const sch::SymbolDefinition def = sch::loadSymbol(e);
                    o.insert(QStringLiteral("pins"), pinsJson(def.pins));
                    o.insert(QStringLiteral("footprint"), e.footprint);
                    o.insert(QStringLiteral("footprintInLibrary"),
                             !e.footprint.isEmpty()
                                 && pcb::findFootprint(fpLib, e.footprint) != nullptr);
                    arr.append(o);
                }
                root.insert(QStringLiteral("symbols"), arr);
            }
            ctx.info(QString::fromUtf8(QJsonDocument(root).toJson()));
            return Step::done();
        }

        if (!name.isEmpty()) {
            const sch::SymbolEntry* e = sch::findSymbol(lib, name);
            if (!e) {
                ctx.info(QStringLiteral("SYMBLIB: no symbol '%1' (%2 symbols in the "
                                        "library)").arg(name).arg(lib.entries.size()));
                return Step::cancelled();
            }
            const sch::SymbolDefinition def = sch::loadSymbol(*e);
            if (!def.ok) {
                ctx.info(QStringLiteral("SYMBLIB: %1").arg(def.error));
                return Step::cancelled();
            }
            for (const QString& line : sch::symbolInfoText(def).split(QLatin1Char('\n')))
                ctx.info(line);
            return Step::done();
        }

        for (const QString& line : sch::symbolListText(lib).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};

template <typename T>
std::unique_ptr<Command> makeSym()
{
    return std::make_unique<T>();
}

} // namespace

void registerSymbolCommands(CommandProcessor& p)
{
    p.registerCommand(&makeSym<SymbolCommand>);
    p.registerCommand(&makeSym<SymbLibCommand>);
}

} // namespace viki
