#include "CommandProcessor.h"

#include <QStringList>

#include "sch/Hierarchy.h"
#include "sch/TitleBlock.h"

// S3.4 — the multi-sheet commands and the title block.
//
//   SHEET <file> <x,y> <w,h> [name]   a sheet symbol: "this box stands for that
//                                    sheet file"
//   SHEETENTRY <name> <x,y>          a named entry snapped onto the border of the
//                                    sheet symbol holding that point — the
//                                    parent's half of a hierarchical link
//   SHEETINFO [key=value ...]        read or fill the title block; a value may
//                                    contain spaces, every key starts a field
//
//   keys: title, rev (revision), date, author, org (company), note (comment),
//         sheet (3 or 3/7), page (420x297, millimetres)
//
// The three of them write ordinary documents (socle A): a sheet symbol is a box
// carrying `sch.sheetfile`, an entry is a glyph with its connection point, and
// the title block is drawn from Document::sheetInfo(). Nothing here is a second
// model of the drawing — NETLIST reads back exactly what these verbs write.

namespace viki {
namespace {

QStringList splitTokens(const InputValue& v)
{
    if (v.kind == InputValue::Kind::Text)
        return v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return {};
}

void report(CommandContext& ctx, const char* verb, const sch::SheetObjectResult& r)
{
    if (!r.ok) {
        ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(verb), r.error));
        return;
    }
    for (const QString& note : r.notes)
        ctx.info(note);
}

// SHEET file x,y w,h [name]
class SheetCommand : public Command {
public:
    const char* name() const override { return "SHEET"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Sheet file and two opposite corners "
                                         "(FILE x1,y1 x2,y2 [name]):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QString file;
        QStringList names;
        Vec2d corner = ctx.lastPoint();
        double w = 0.0, h = 0.0;
        bool haveCorner = false;
        for (const QString& token : splitTokens(v)) {
            if (const auto p = parsePointToken(token, ctx.lastPoint(), ctx.unitFactor())) {
                if (!haveCorner) {
                    corner = *p;
                    ctx.setLastPoint(*p);
                    haveCorner = true;
                } else {
                    w = std::abs(p->x - corner.x);
                    h = std::abs(p->y - corner.y);
                }
                continue;
            }
            // A lone number after the size is not part of this grammar: sizes
            // come in pairs (w,h). Everything else is the file or the name.
            if (file.isEmpty() && !token.contains(QLatin1Char(',')))
                file = token;
            else
                names << token;
        }
        if (file.isEmpty() || !haveCorner || w <= 0.0 || h <= 0.0) {
            ctx.info(QStringLiteral("SHEET: give a file, a corner (x,y) and a size (w,h)"));
            return Step::cancelled();
        }
        const sch::SheetObjectResult r = sch::addSheetSymbol(ctx.doc(), file,
                                                            names.join(QLatin1Char(' ')), corner,
                                                            w, h);
        report(ctx, "SHEET", r);
        return r.ok ? Step::done() : Step::cancelled();
    }
};

// SHEETENTRY name x,y
class SheetEntryCommand : public Command {
public:
    const char* name() const override { return "SHEETENTRY"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Entry name and point on the symbol border "
                                         "(NAME x,y):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QStringList names;
        Vec2d at = ctx.lastPoint();
        bool have = false;
        for (const QString& token : splitTokens(v)) {
            if (!have) {
                if (const auto p = parsePointToken(token, ctx.lastPoint(), ctx.unitFactor())) {
                    at = *p;
                    have = true;
                    ctx.setLastPoint(*p);
                    continue;
                }
            }
            names << token;
        }
        if (!have) {
            ctx.info(QStringLiteral("SHEETENTRY: no point (x,y) in the arguments"));
            return Step::cancelled();
        }
        const sch::SheetObjectResult r =
            sch::addSheetEntry(ctx.doc(), names.join(QLatin1Char(' ')), at);
        report(ctx, "SHEETENTRY", r);
        return r.ok ? Step::done() : Step::cancelled();
    }
};

// SHEETINFO [key=value ...]
class SheetInfoCommand : public Command {
public:
    const char* name() const override { return "SHEETINFO"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Title block fields (title= rev= date= author= org= "
                                         "note= sheet=n/N page=WxH), empty to read:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        // key=value, a value may contain spaces: every "key=" token starts a new
        // field, the following tokens extend it until the next one.
        std::vector<std::pair<QString, QString>> fields;
        for (const QString& token : splitTokens(v)) {
            const int eq = int(token.indexOf(QLatin1Char('=')));
            const int last = fields.empty() ? -1 : int(fields.size()) - 1;
            if (eq > 0) {
                fields.emplace_back(token.left(eq).toLower(), token.mid(eq + 1));
            } else if (last >= 0) {
                fields[size_t(last)].second += QLatin1Char(' ') + token;
            } else {
                ctx.info(QStringLiteral("SHEETINFO: '%1' is not a key=value field").arg(token));
                return Step::cancelled();
            }
        }

        if (fields.empty()) {
            return readBack(ctx);
        }

        SheetInfo info = ctx.doc().sheetInfo();
        for (const auto& [keyRaw, value] : fields) {
            const QString key = keyRaw.trimmed();
            if (key == QLatin1String("title"))
                info.title = value;
            else if (key == QLatin1String("rev") || key == QLatin1String("revision"))
                info.revision = value;
            else if (key == QLatin1String("date"))
                info.date = value;
            else if (key == QLatin1String("author"))
                info.author = value;
            else if (key == QLatin1String("org") || key == QLatin1String("company"))
                info.company = value;
            else if (key == QLatin1String("note") || key == QLatin1String("comment"))
                info.comment = value;
            else if (key == QLatin1String("sheet")) {
                const QStringList parts = value.split(QLatin1Char('/'));
                info.number = parts.value(0).trimmed().toInt();
                if (parts.size() > 1)
                    info.total = parts.value(1).trimmed().toInt();
            } else if (key == QLatin1String("page")) {
                QString text = value.trimmed().toLower();
                text.replace(QLatin1Char('*'), QLatin1Char('x'));
                const QStringList wh = text.split(QLatin1Char('x'));
                info.pageW = wh.value(0).trimmed().toDouble();
                info.pageH = wh.value(1).trimmed().toDouble();
                if (info.pageW <= 0.0 || info.pageH <= 0.0) {
                    ctx.info(QStringLiteral("SHEETINFO: page must be <width>x<height> in mm "
                                            "(got '%1')")
                                 .arg(value));
                    return Step::cancelled();
                }
            } else {
                ctx.info(QStringLiteral("SHEETINFO: unknown field '%1' (title, rev, date, "
                                        "author, org, note, sheet, page)")
                             .arg(keyRaw));
                return Step::cancelled();
            }
        }

        const bool ownedTx = !ctx.doc().inTransaction();
        if (ownedTx)
            ctx.doc().beginTransaction(QStringLiteral("SHEETINFO"));
        ctx.doc().setSheetInfo(info);
        const sch::TitleBlockResult tb = sch::rebuildSheetFrame(ctx.doc());
        if (!tb.ok) {
            if (ownedTx)
                ctx.doc().rollbackTransaction();
            ctx.info(QStringLiteral("SHEETINFO: %1").arg(tb.error));
            return Step::cancelled();
        }
        if (ownedTx)
            ctx.doc().commitTransaction();

        for (const QString& line : sch::sheetFrameFields(ctx.doc()))
            ctx.info(QStringLiteral("title block %1").arg(line));
        ctx.info(QStringLiteral("title block drawn: page %1 x %2 mm, %3 strokes, %4 fields")
                     .arg(tb.pageW, 0, 'f', 1)
                     .arg(tb.pageH, 0, 'f', 1)
                     .arg(tb.strokes)
                     .arg(tb.texts));
        return Step::done();
    }

private:
    // No argument: the fields as the DOCUMENT holds them, and as the DRAWING
    // shows them — the two must agree, so a divergence is visible here.
    static Step readBack(CommandContext& ctx)
    {
        const SheetInfo& info = ctx.doc().sheetInfo();
        if (info.isEmpty())
            ctx.info(QStringLiteral("title block: none (give title=, rev=, ...)"));
        else {
            ctx.info(QStringLiteral("title block in the document: title=\"%1\" rev=\"%2\" "
                                    "date=\"%3\" author=\"%4\" org=\"%5\" note=\"%6\" "
                                    "sheet=%7 page=%8x%9")
                         .arg(info.title, info.revision, info.date, info.author, info.company,
                              info.comment, info.sheetOfTotal())
                         .arg(info.pageW, 0, 'f', 1)
                         .arg(info.pageH, 0, 'f', 1));
        }
        const QStringList drawn = sch::sheetFrameFields(ctx.doc());
        if (drawn.isEmpty())
            ctx.info(QStringLiteral("title block on the sheet: none drawn"));
        else
            for (const QString& line : drawn)
                ctx.info(QStringLiteral("title block %1").arg(line));
        return Step::done();
    }
};

} // namespace

std::unique_ptr<Command> makeSheetCmd()
{
    return std::make_unique<SheetCommand>();
}

std::unique_ptr<Command> makeSheetEntryCmd()
{
    return std::make_unique<SheetEntryCommand>();
}

std::unique_ptr<Command> makeSheetInfoCmd()
{
    return std::make_unique<SheetInfoCommand>();
}

void registerHierarchyCommands(CommandProcessor& p)
{
    p.registerCommand(&makeSheetCmd);
    p.registerCommand(&makeSheetEntryCmd);
    p.registerCommand(&makeSheetInfoCmd);
}

} // namespace viki
