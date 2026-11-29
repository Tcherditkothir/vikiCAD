#include "sch/Annotate.h"

#include <algorithm>
#include <set>

#include <QRegularExpression>

#include "doc/Block.h"
#include "sch/SymbolLib.h"

namespace viki {
namespace sch {
namespace {

bool blockHasTypedPins(const BlockDef& def)
{
    for (const auto& e : def.entities) {
        if (e && e->extra().value(QStringLiteral("sch.role")).toString()
                     == QLatin1String("pin"))
            return true;
    }
    return false;
}

QString designatorOf(const InsertEntity& ins)
{
    return ins.attributes.value(QStringLiteral("DESIGNATOR")).toString().trimmed();
}

void setDesignator(InsertEntity& ins, const QString& d)
{
    ins.attributes[QStringLiteral("DESIGNATOR")] = d;
}

} // namespace

DesignatorParts splitDesignator(const QString& designator)
{
    DesignatorParts out;
    const QString d = designator.trimmed();
    static const QRegularExpression re(QStringLiteral("^([A-Za-z_]+)(\\d+)$"));
    const auto m = re.match(d);
    if (m.hasMatch()) {
        out.prefix = m.captured(1).toUpper();
        out.number = m.captured(2).toInt();
        out.numbered = out.number > 0;
        if (!out.numbered)
            out.prefix = m.captured(1).toUpper();
        return out;
    }
    // Not a numbered designator: keep the leading letters as the prefix so a
    // user-typed "C?" still annotates as a capacitor.
    QString letters;
    for (const QChar c : d) {
        if (c.isLetter() || c == QLatin1Char('_'))
            letters += c;
        else
            break;
    }
    out.prefix = letters.toUpper();
    return out;
}

bool isComponentInsert(const Document& doc, const Entity& e)
{
    const auto* ins = dynamic_cast<const InsertEntity*>(&e);
    if (!ins)
        return false;
    const BlockDef* def = doc.blockByName(ins->blockName);
    return def && blockHasTypedPins(*def);
}

std::map<QString, std::vector<EntityId>> designatorsByRef(const Document& doc)
{
    std::map<QString, std::vector<EntityId>> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || !isComponentInsert(doc, *e))
            continue;
        out[designatorOf(*static_cast<const InsertEntity*>(e))].push_back(id);
    }
    return out;
}

AnnotateResult annotate(Document& doc, const AnnotateOptions& opt)
{
    AnnotateResult res;
    res.dryRun = opt.dryRun;

    // ---- 1. the components, in DRAW ORDER (the deterministic order)
    struct Slot {
        EntityId id = kInvalidEntityId;
        QString prefix;
        QString before;
        QString after;
        bool numbered = false;  // has a number we keep
        bool hadNumber = false; // spelled a number before the pass
        bool duplicate = false;
        QString block;
    };
    std::vector<Slot> all;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || !isComponentInsert(doc, *e))
            continue;
        const auto* ins = static_cast<const InsertEntity*>(e);
        Slot s;
        s.id = id;
        s.block = ins->blockName;
        s.before = designatorOf(*ins);
        const DesignatorParts p = splitDesignator(s.before);
        s.prefix = p.prefix;
        s.numbered = p.numbered;
        s.hadNumber = p.numbered;
        all.push_back(std::move(s));
    }

    // The library index supplies a prefix for symbols whose designator carries
    // none ("?"), and it is only read when such a component exists. The prefix
    // is resolved BEFORE any filtering: an unnumbered component has no prefix of
    // its own, so `ANNOTATE PREFIX=C` must still see it as a capacitor.
    bool needLibrary = false;
    for (const Slot& s : all)
        if (s.prefix.isEmpty())
            needLibrary = true;
    SymbolLibrary lib;
    if (needLibrary)
        lib = scanSymbolLibrary();
    for (Slot& s : all) {
        if (!s.prefix.isEmpty())
            continue;
        const SymbolEntry* entry = findSymbol(lib, s.block);
        s.prefix = entry && !entry->prefix.isEmpty() ? entry->prefix.toUpper()
                                                    : QStringLiteral("U");
    }

    std::vector<Slot> records;
    records.reserve(all.size());
    for (const Slot& s : all) {
        if (!opt.prefix.isEmpty() && s.prefix != opt.prefix.toUpper())
            continue;
        records.push_back(s);
    }
    std::vector<EntityId> ids;
    ids.reserve(records.size());
    for (const Slot& s : records)
        ids.push_back(s.id);
    res.components = int(ids.size());
    if (ids.empty()) {
        res.notes << QStringLiteral("ANNOTATE: no component on the sheet%1")
                         .arg(opt.prefix.isEmpty()
                                  ? QString()
                                  : QStringLiteral(" with prefix %1").arg(opt.prefix));
        return res;
    }

    // ---- 2a. who spells what (before the pass)
    std::map<QString, std::vector<EntityId>> byRef;
    for (const Slot& s : records)
        byRef[s.before].push_back(s.id);
    for (const auto& [ref, list] : byRef) {
        if (list.size() > 1 && !ref.isEmpty()) {
            AnnotateConflict c;
            c.designator = ref;
            c.ids = list;
            res.duplicates.push_back(c);
        }
    }

    // ---- 2b. the numbers already taken, per prefix. An existing number is kept
    //          ONLY when it is unambiguous: the first speller of a duplicated
    //          designator keeps it, the others are re-issued.

    std::map<QString, std::set<int>> taken;
    for (const Slot& s : records) {
        if (s.numbered && !s.prefix.isEmpty())
            taken[s.prefix].insert(splitDesignator(s.before).number);
    }
    // Resolve duplicates inside each prefix: the FIRST occurrence in draw order
    // keeps the number, later ones give theirs back (and are re-issued below).
    {
        std::set<QString> seen; // prefix + "/" + number kept
        for (Slot& s : records) {
            if (!s.numbered)
                continue;
            const DesignatorParts p = splitDesignator(s.before);
            const QString key = s.prefix + QLatin1Char('/') + QString::number(p.number);
            if (seen.count(key)) {
                s.duplicate = true;
                s.numbered = false;
                res.duplicatesResolved += 1;
            } else {
                seen.insert(key);
            }
        }
    }

    // ---- 4. assign the free numbers, in draw order
    for (Slot& s : records) {
        if (s.numbered) {
            s.after = s.before;
            continue;
        }
        std::set<int>& used = taken[s.prefix];
        int n = 1;
        while (used.count(n))
            ++n;
        used.insert(n);
        s.after = s.prefix + QString::number(n);
        if (!s.hadNumber)
            ++res.assigned;
        res.renamed += (s.after != s.before) ? 1 : 0;
    }

    // ---- 5. journal the changes (one transaction, and only if needed)
    for (const Slot& s : records) {
        AnnotateItem item;
        item.id = s.id;
        item.block = s.block;
        item.prefix = s.prefix;
        item.before = s.before;
        item.after = s.after;
        item.changed = s.after != s.before;
        if (item.changed)
            item.reason = s.duplicate ? QStringLiteral("duplicate")
                                      : (!s.hadNumber ? QStringLiteral("new")
                                                      : QStringLiteral("renumbered"));
        else
            ++res.unchanged;
        res.items.push_back(std::move(item));
    }

    if (res.renamed > 0 && !opt.dryRun) {
        TransactionScope scope(doc, QStringLiteral("ANNOTATE"));
        for (const Slot& s : records) {
            if (s.after == s.before)
                continue;
            if (InsertEntity* ins = dynamic_cast<InsertEntity*>(doc.beginModify(s.id))) {
                setDesignator(*ins, s.after);
                doc.endModify(s.id);
            }
        }
        scope.commit();
    }

    // ---- 6. the human lines
    res.notes << QStringLiteral("ANNOTATE%1: %2 component(s), %3 renamed, %4 unchanged, "
                                "%5 duplicate designator(s)")
                     .arg(opt.dryRun ? QStringLiteral(" (dry run)") : QString())
                     .arg(res.components)
                     .arg(res.renamed)
                     .arg(res.unchanged)
                     .arg(res.duplicates.size());
    for (const AnnotateConflict& c : res.duplicates) {
        QStringList where;
        for (const EntityId id : c.ids)
            where << QStringLiteral("#%1").arg(qlonglong(id));
        res.notes << QStringLiteral("  duplicate %1 on %2 components (%3) — the first "
                                    "speller keeps it")
                         .arg(c.designator, QString::number(c.ids.size()),
                              where.join(QLatin1Char(' ')));
    }
    for (const AnnotateItem& item : res.items) {
        if (!item.changed)
            continue;
        res.notes << QStringLiteral("  %1 %2 -> %3 (%4)")
                         .arg(item.block.isEmpty() ? QStringLiteral("?") : item.block,
                              item.before.isEmpty() ? QStringLiteral("\"\"") : item.before,
                              item.after, item.reason);
    }
    return res;
}

} // namespace sch
} // namespace viki
