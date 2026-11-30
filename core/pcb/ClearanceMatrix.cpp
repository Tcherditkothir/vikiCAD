#include "ClearanceMatrix.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <utility>

namespace viki {
namespace pcb {
namespace {

int order(ClearanceObject o) { return int(o); }

const char* const kNames[] = {"pad", "track", "via", "fill"};

QString canonicalPair(ClearanceObject a, ClearanceObject b)
{
    if (order(a) > order(b))
        std::swap(a, b);
    return QStringLiteral("%1/%2").arg(QString::fromLatin1(kNames[order(a)]),
                                       QString::fromLatin1(kNames[order(b)]));
}

} // namespace

QString clearanceObjectName(ClearanceObject o) { return QString::fromLatin1(kNames[order(o)]); }

bool clearanceObjectFromName(const QString& name, ClearanceObject& out)
{
    const QString n = name.trimmed().toLower();
    for (int i = 0; i < 4; ++i) {
        if (n == QLatin1String(kNames[i])) {
            out = ClearanceObject(i);
            return true;
        }
    }
    // An arc is copper of the track kind, exactly as the DRC's own scope subject
    // already treats it.
    if (n == QLatin1String("arc")) {
        out = ClearanceObject::Track;
        return true;
    }
    return false;
}

QString clearanceLayerKindName(int layer)
{
    if (layer == 32)
        return QStringLiteral("bottom"); // also a surface: BOTTOM is the far side
    if (layer == 1)
        return QStringLiteral("surface");
    if (layer >= 2 && layer <= 31)
        return QStringLiteral("inner");
    return QString();
}

bool clearanceLayerMatches(int layer, const QString& kind)
{
    const QString k = kind.trimmed().toLower();
    if (k.isEmpty())
        return true; // unrestricted
    if (layer < 1 || layer > 32)
        return false;
    if (k == QLatin1String("surface"))
        return layer == 1 || layer == 32; // BOTH outer layers, one entry
    if (k == QLatin1String("bottom"))
        return layer == 32;
    if (k == QLatin1String("inner"))
        return layer >= 2 && layer <= 31;
    return false;
}

QString ClearanceEntry::pair() const { return canonicalPair(a, b); }

bool ClearanceEntry::sameKey(const ClearanceEntry& o) const
{
    return a == o.a && b == o.b && layer == o.layer
           && layerKind.compare(o.layerKind, Qt::CaseInsensitive) == 0;
}

bool ClearanceEntry::matches(ClearanceObject x, ClearanceObject y, int onLayer) const
{
    if (!((a == x && b == y) || (a == y && b == x)))
        return false;
    if (layer > 0)
        return layer == onLayer;
    return clearanceLayerMatches(onLayer, layerKind);
}

void ClearanceMatrix::set(ClearanceObject a, ClearanceObject b, double mm, int layerIn,
                          const QString& layerKindIn)
{
    ClearanceEntry e;
    e.a = a;
    e.b = b;
    e.mm = mm;
    e.layer = layerIn;
    e.layerKind = layerIn > 0 ? QString() : layerKindIn.trimmed().toLower();
    for (ClearanceEntry& existing : entries) {
        if (existing.sameKey(e)) { // replace in place: file order is preserved
            existing.mm = mm;
            return;
        }
    }
    entries.push_back(std::move(e));
}

int ClearanceMatrix::remove(ClearanceObject a, ClearanceObject b, int layerIn,
                            const QString& layerKindIn)
{
    const QString kind = layerKindIn.trimmed().toLower();
    const size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const ClearanceEntry& e) {
                                     if (e.a != a || e.b != b)
                                         return false;
                                     if (layerIn >= 0 && e.layer != layerIn)
                                         return false;
                                     if (!kind.isEmpty()
                                         && e.layerKind.compare(kind, Qt::CaseInsensitive) != 0)
                                         return false;
                                     return true;
                                 }),
                  entries.end());
    return int(before - entries.size());
}

void ClearanceMatrix::clear()
{
    entries.clear();
    hasDefault = false;
    defaultMm = 0.0;
}

const ClearanceEntry* ClearanceMatrix::find(ClearanceObject a, ClearanceObject b, int layerIn,
                                             const QString& layerKindIn) const
{
    const QString kind = layerKindIn.trimmed().toLower();
    for (const ClearanceEntry& e : entries)
        if (e.sameKey(ClearanceEntry{a, b, 0.0, layerIn, kind}))
            return &e;
    return nullptr;
}

ClearanceMatrix::Match ClearanceMatrix::resolve(ClearanceObject a, ClearanceObject b,
                                                int onLayer) const
{
    Match m;
    for (const ClearanceEntry& e : entries) {
        if (!e.matches(a, b, onLayer))
            continue;
        const int spec = e.specificity();
        const QString label = QStringLiteral("%1 on %2").arg(
            e.pair(), e.layer > 0 ? QStringLiteral("layer %1").arg(e.layer)
                                  : (e.layerKind.isEmpty() ? QStringLiteral("any layer")
                                                           : e.layerKind));
        if (!m.found || spec > m.specificity) {
            m.found = true;
            m.fromDefault = false;
            m.conflict = false;
            m.mm = e.mm;
            m.specificity = spec;
            m.layer = e.layer;
            m.layerKind = e.layerKind;
            m.tied = {label};
        } else if (spec == m.specificity) {
            m.conflict = true;
            m.tied.append(label);
        }
    }
    if (m.found && m.conflict)
        m.mm = 0.0; // a tie is named, never averaged
    if (!m.found && hasDefault && defaultMm > 0.0) {
        m.found = true;
        m.fromDefault = true;
        m.mm = defaultMm;
        m.specificity = 0;
    }
    return m;
}

QStringList ClearanceMatrix::describe() const
{
    QStringList out;
    for (const ClearanceEntry& e : entries) {
        QString where = QStringLiteral("any layer");
        if (e.layer > 0)
            where = QStringLiteral("layer %1").arg(e.layer);
        else if (!e.layerKind.isEmpty())
            where = QStringLiteral("%1 layers").arg(e.layerKind);
        out << QStringLiteral("%1  %2 mm  on %3").arg(e.pair()).arg(e.mm, 0, 'f', 4).arg(where);
    }
    if (hasDefault)
        out << QStringLiteral("default  %1 mm  on any layer").arg(defaultMm, 0, 'f', 4);
    return out;
}

QJsonObject ClearanceMatrix::toJson() const
{
    QJsonObject out;
    if (hasDefault) {
        QJsonObject d;
        d.insert(QStringLiteral("mm"), defaultMm);
        out.insert(QStringLiteral("default"), d);
    }
    QJsonArray arr;
    for (const ClearanceEntry& e : entries) {
        QJsonObject o;
        o.insert(QStringLiteral("a"), clearanceObjectName(e.a));
        o.insert(QStringLiteral("b"), clearanceObjectName(e.b));
        o.insert(QStringLiteral("mm"), e.mm);
        o.insert(QStringLiteral("layer"), e.layer);
        if (!e.layerKind.isEmpty())
            o.insert(QStringLiteral("kind"), e.layerKind);
        arr.append(o);
    }
    if (!arr.isEmpty())
        out.insert(QStringLiteral("entries"), arr);
    return out;
}

ClearanceMatrix ClearanceMatrix::fromJson(const QJsonObject& obj)
{
    ClearanceMatrix m;
    if (obj.contains(QStringLiteral("default"))) {
        m.hasDefault = true;
        m.defaultMm = obj.value(QStringLiteral("default")).toObject().value(QStringLiteral("mm")).toDouble();
    }
    for (const QJsonValue& v : obj.value(QStringLiteral("entries")).toArray()) {
        const QJsonObject o = v.toObject();
        ClearanceObject a = ClearanceObject::Pad;
        ClearanceObject b = ClearanceObject::Pad;
        if (!clearanceObjectFromName(o.value(QStringLiteral("a")).toString(), a))
            continue;
        if (!clearanceObjectFromName(o.value(QStringLiteral("b")).toString(), b))
            continue;
        m.set(a, b, o.value(QStringLiteral("mm")).toDouble(),
              o.value(QStringLiteral("layer")).toInt(0),
              o.value(QStringLiteral("kind")).toString());
    }
    return m;
}

} // namespace pcb
} // namespace viki
