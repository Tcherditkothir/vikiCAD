#include "Cfb.h"

#include <QVector>
#include <QtEndian>

namespace viki {
namespace altium {

namespace {

constexpr quint32 kNoStream = 0xFFFFFFFA; // >= this = end of chain
constexpr quint32 kMaxChain = 1u << 22;   // sanity cap on any sector chain

} // namespace

quint16 rd16(const QByteArray& d, int o)
{
    if (o < 0 || o + 2 > d.size())
        return 0;
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

quint32 rd32(const QByteArray& d, int o)
{
    if (o < 0 || o + 4 > d.size())
        return 0;
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

quint64 rd64(const QByteArray& d, int o)
{
    if (o < 0 || o + 8 > d.size())
        return 0;
    return qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

QString cp1252(const QByteArray& b)
{
    static const ushort c1[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    QString out;
    out.reserve(b.size());
    for (const char ch : b) {
        const uchar u = uchar(ch);
        if (u == 0)
            continue; // record terminator
        out.append(QChar(u >= 0x80 && u <= 0x9F ? c1[u - 0x80] : u));
    }
    return out;
}

bool Cfb::looksLike(const QByteArray& d)
{
    static const uchar magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    if (d.size() < 8)
        return false;
    for (int i = 0; i < 8; ++i)
        if (uchar(d[i]) != magic[i])
            return false;
    return true;
}

QByteArray Cfb::sector(quint32 i) const
{
    const qint64 off = 512 + qint64(i) * m_secSize;
    if (off < 0 || off >= m_data.size())
        return {};
    return m_data.mid(int(off), m_secSize);
}

QVector<quint32> Cfb::chain(quint32 start) const
{
    QVector<quint32> out;
    quint32 cur = start;
    while (cur < kNoStream && out.size() < kMaxChain) {
        if (int(cur) >= m_fat.size())
            break;
        out.append(cur);
        cur = m_fat[int(cur)];
    }
    return out;
}

bool Cfb::open(const QByteArray& data, QString& error)
{
    m_data = data;
    m_streams.clear();
    m_order.clear();
    if (!looksLike(data) || data.size() < 512) {
        error = QStringLiteral("not an OLE2 compound document");
        return false;
    }
    const int shift = rd16(data, 0x1E);
    if (shift < 7 || shift > 12) {
        error = QStringLiteral("bad OLE sector size (2^%1)").arg(shift);
        return false;
    }
    m_secSize = 1 << shift;
    const int mshift = rd16(data, 0x20);
    m_miniSize = (mshift >= 2 && mshift <= 12) ? (1 << mshift) : 64;
    m_cutoff = rd32(data, 0x38);
    if (m_cutoff == 0)
        m_cutoff = 4096;

    const quint32 nFat = rd32(data, 0x2C);
    const quint32 dirStart = rd32(data, 0x30);
    const quint32 miniFatStart = rd32(data, 0x3C);
    const quint32 difatStart = rd32(data, 0x44);
    const quint32 nDifat = rd32(data, 0x48);

    // DIFAT: 109 header slots, then a chain of sectors.
    QVector<quint32> difat;
    difat.reserve(109 + int(nDifat) * (m_secSize / 4));
    for (int i = 0; i < 109; ++i)
        difat.append(rd32(data, 0x4C + 4 * i));
    quint32 d = difatStart;
    for (quint32 n = 0; n < nDifat && d < kNoStream; ++n) {
        const QByteArray s = sector(d);
        if (s.size() < m_secSize)
            break;
        for (int i = 0; i < m_secSize / 4 - 1; ++i)
            difat.append(rd32(s, 4 * i));
        d = rd32(s, m_secSize - 4);
    }

    int fatSectors = 0;
    for (const quint32 fs : difat) {
        if (nFat && fatSectors >= int(nFat))
            break;
        if (fs >= kNoStream)
            continue;
        const QByteArray s = sector(fs);
        if (s.size() < m_secSize)
            continue;
        ++fatSectors;
        for (int i = 0; i < m_secSize / 4; ++i)
            m_fat.append(rd32(s, 4 * i));
    }
    if (m_fat.isEmpty()) {
        error = QStringLiteral("empty OLE allocation table");
        return false;
    }

    QByteArray dir;
    for (const quint32 s : chain(dirStart))
        dir += sector(s);
    if (dir.isEmpty()) {
        error = QStringLiteral("empty OLE directory");
        return false;
    }

    QVector<DirEntry> entries;
    for (int o = 0; o + 128 <= dir.size(); o += 128) {
        DirEntry e;
        const int nameLen = rd16(dir, o + 64);
        e.type = uchar(dir[o + 66]);
        e.left = rd32(dir, o + 68);
        e.right = rd32(dir, o + 72);
        e.child = rd32(dir, o + 76);
        e.start = rd32(dir, o + 116);
        e.size = rd64(dir, o + 120);
        if (nameLen >= 2 && nameLen <= 64) {
            const QByteArray raw = dir.mid(o, nameLen - 2);
            e.name = QString::fromUtf16(reinterpret_cast<const char16_t*>(raw.constData()),
                                        (nameLen - 2) / 2);
        }
        // Altium prefixes directory names with a control byte (0x01/0x02/0x05)
        // in some writers; the name people see is the rest.
        while (!e.name.isEmpty() && e.name.at(0).unicode() < 0x20)
            e.name.remove(0, 1);
        entries.append(e);
    }

    const DirEntry* root = nullptr;
    for (const DirEntry& e : entries)
        if (e.type == 5) {
            root = &e;
            break;
        }
    if (!root) {
        error = QStringLiteral("OLE document has no root entry");
        return false;
    }
    if (root->start < kNoStream)
        for (const quint32 s : chain(root->start))
            m_miniStream += sector(s);

    if (miniFatStart < kNoStream) {
        QByteArray mf;
        for (const quint32 s : chain(miniFatStart))
            mf += sector(s);
        m_miniFat.reserve(mf.size() / 4);
        for (int o = 0; o + 4 <= mf.size(); o += 4)
            m_miniFat.append(rd32(mf, o));
    }

    // Directory entries live in `entries`, but walk() needs random access, so
    // keep them reachable through a member-local copy for the traversal.
    m_entries = entries;
    QVector<bool> seen(entries.size(), false);
    walk(root->child, QString(), seen);

    // Everything the tree did not reach. Real Altium files have a complete
    // red-black directory tree, but a hand-built (test fixture) or slightly
    // damaged container may have no links at all: those streams are still
    // readable, so take them by bare name rather than losing the whole
    // document. A duplicate name gets a #n suffix instead of overwriting.
    for (int i = 0; i < entries.size(); ++i) {
        const DirEntry& e = entries.at(i);
        if (seen.value(i) || e.type != 2 || e.name.isEmpty())
            continue;
        QString path = e.name;
        for (int n = 2; m_streams.contains(path); ++n)
            path = e.name + QLatin1Char('#') + QString::number(n);
        m_streams.insert(path, readStream(e));
        m_order.append(path);
    }

    m_entries.clear();
    return true;
}

void Cfb::walk(quint32 index, const QString& prefix, QVector<bool>& seen)
{
    if (index >= kNoStream || int(index) >= m_entries.size())
        return;
    if (seen[int(index)])
        return; // malformed tree: a node reachable twice
    seen[int(index)] = true;

    const DirEntry& e = m_entries[int(index)];
    walk(e.left, prefix, seen);

    if (e.type == 2 && !e.name.isEmpty()) {
        const QString path = prefix + e.name;
        m_streams.insert(path, readStream(e));
        m_order.append(path);
    } else if (e.type == 1 && !e.name.isEmpty()) {
        walk(e.child, prefix + e.name + QLatin1Char('/'), seen);
    }

    walk(e.right, prefix, seen);
}

QByteArray Cfb::readStream(const DirEntry& e) const
{
    QByteArray out;
    if (e.size < m_cutoff) {
        quint32 cur = e.start;
        quint32 guard = 0;
        while (cur < kNoStream && guard++ < kMaxChain) {
            out += m_miniStream.mid(int(cur) * m_miniSize, m_miniSize);
            if (int(cur) >= m_miniFat.size())
                break;
            cur = m_miniFat[int(cur)];
        }
    } else {
        for (const quint32 s : chain(e.start))
            out += sector(s);
    }
    if (e.size < quint64(out.size()))
        out.truncate(int(e.size));
    return out;
}

} // namespace altium
} // namespace viki
