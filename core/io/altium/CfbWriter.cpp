#include "CfbWriter.h"

#include <algorithm>

#include <QVector>
#include <QtEndian>

namespace viki {
namespace altium {
namespace {

// Version 3 container: what both reference .PcbDoc files are (7-Zip reports
// "Cluster Size = 512"), so a written board is the same animal Altium produced.
constexpr int kSec = 512;
constexpr int kMiniSec = 64;
constexpr quint64 kCutoff = 4096;

constexpr quint32 kFree = 0xFFFFFFFF;   // free FAT slot / unused DIFAT slot
constexpr quint32 kEnd = 0xFFFFFFFE;    // end of a chain
constexpr quint32 kFatSec = 0xFFFFFFFD; // this sector holds the FAT
constexpr quint32 kNoEntry = 0xFFFFFFFF; // "no left/right/child" in the directory
constexpr int kMaxName = 31;            // UTF-16 characters the name field holds

void put16(QByteArray& d, int o, quint16 v)
{
    qToLittleEndian<quint16>(v, reinterpret_cast<uchar*>(d.data()) + o);
}

void put32(QByteArray& d, int o, quint32 v)
{
    qToLittleEndian<quint32>(v, reinterpret_cast<uchar*>(d.data()) + o);
}

void put64(QByteArray& d, int o, quint64 v)
{
    qToLittleEndian<quint64>(v, reinterpret_cast<uchar*>(d.data()) + o);
}

int ceilDiv(int n, int d) { return (n + d - 1) / d; }
int ceilDiv64(quint64 n, int d) { return int((n + quint64(d) - 1) / quint64(d)); }

struct Node {
    QString name;
    int type = 2; // 1 = storage, 2 = stream, 5 = root
    QVector<int> children;
    QByteArray data;   // streams only
    quint32 start = kEnd;
    quint64 size = 0;
    quint32 left = kNoEntry, right = kNoEntry, child = kNoEntry;
};

// Balanced BST over an already-sorted range: every reader walks the directory
// as a search tree, and a degenerate chain would work but is a hazard for a
// recursive walker. All nodes are BLACK (named in the header).
int buildTree(std::vector<Node>& nodes, QVector<int>& ids, int lo, int hi)
{
    if (lo > hi)
        return int(kNoEntry);
    const int mid = (lo + hi) / 2;
    const int id = ids.at(mid);
    nodes[size_t(id)].left = quint32(buildTree(nodes, ids, lo, mid - 1));
    nodes[size_t(id)].right = quint32(buildTree(nodes, ids, mid + 1, hi));
    return id;
}

} // namespace

// The comparison the CFB directory is SEARCHED with: the shorter name first,
// then the upper-cased UTF-16 name. A tree built on any other order is
// unreadable by olefile/7-Zip even though it is a valid tree.
int cfbNameCompare(const QString& a, const QString& b)
{
    if (a.size() != b.size())
        return a.size() < b.size() ? -1 : 1;
    for (int i = 0; i < a.size(); ++i) {
        const ushort ca = a.at(i).toUpper().unicode();
        const ushort cb = b.at(i).toUpper().unicode();
        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
    return 0;
}

bool writeCfb(const std::vector<CfbStreamBytes>& streams, QByteArray& out, QString& error)
{
    if (streams.empty()) {
        error = QStringLiteral("no stream to write");
        return false;
    }

    // ------------------------------------------------------------- the tree
    std::vector<Node> nodes;
    {
        Node root;
        root.name = QStringLiteral("Root Entry");
        root.type = 5;
        nodes.push_back(root);
    }
    // Find-or-create a child storage by name, one path component at a time.
    const auto childStorage = [&nodes](int parent, const QString& name) -> int {
        for (const int c : nodes[size_t(parent)].children)
            if (nodes[size_t(c)].name.compare(name, Qt::CaseInsensitive) == 0
                && nodes[size_t(c)].type == 1)
                return c;
        return -1;
    };
    for (const CfbStreamBytes& s : streams) {
        const QStringList parts = s.path.split(QLatin1Char('/'));
        if (parts.isEmpty()) {
            error = QStringLiteral("empty stream path");
            return false;
        }
        int cur = 0; // root
        for (int i = 0; i + 1 < parts.size(); ++i) {
            const QString& part = parts.at(i);
            if (part.isEmpty() || part.size() > kMaxName) {
                error = QStringLiteral("stream path '%1': storage name '%2' cannot be stored "
                                       "(1..%3 characters)")
                            .arg(s.path, part)
                            .arg(kMaxName);
                return false;
            }
            int next = childStorage(cur, part);
            if (next < 0) {
                Node n;
                n.name = part;
                n.type = 1;
                nodes.push_back(n);
                next = int(nodes.size()) - 1;
                nodes[size_t(cur)].children.append(next);
            }
            cur = next;
        }
        const QString leaf = parts.last();
        if (leaf.isEmpty() || leaf.size() > kMaxName) {
            error = QStringLiteral("stream path '%1': stream name '%2' cannot be stored "
                                   "(1..%3 characters)")
                        .arg(s.path, leaf)
                        .arg(kMaxName);
            return false;
        }
        for (const int c : nodes[size_t(cur)].children) {
            if (nodes[size_t(c)].name.compare(leaf, Qt::CaseInsensitive) == 0) {
                error = QStringLiteral("duplicate stream '%1'").arg(s.path);
                return false;
            }
        }
        Node n;
        n.name = leaf;
        n.type = 2;
        n.data = s.data;
        n.size = quint64(s.data.size());
        nodes.push_back(n);
        nodes[size_t(cur)].children.append(int(nodes.size()) - 1);
    }

    // ------------------------------------------------- mini stream and FATs
    QByteArray miniData;
    QVector<quint32> miniFat;
    quint64 bigSectors = 0;
    for (Node& n : nodes) {
        if (n.type != 2 || n.size == 0)
            continue;
        if (n.size < kCutoff) {
            const int count = ceilDiv64(n.size, kMiniSec);
            const quint32 first = quint32(miniFat.size());
            for (int i = 0; i < count; ++i)
                miniFat.append(i + 1 < count ? first + quint32(i) + 1 : kEnd);
            n.start = first;
            // The tail of the last 64-byte slot is padding: QByteArray::resize
            // leaves new bytes UNDEFINED, so it is written out explicitly. Left
            // alone, two exports of the same board differed byte for byte in the
            // mini stream (uninitialised heap in the file) while every stream
            // still extracted identically.
            miniData += n.data;
            miniData += QByteArray(count * kMiniSec - n.data.size(), '\0');
        } else {
            bigSectors += quint64(ceilDiv64(n.size, kSec));
        }
    }

    const int dirSectors = ceilDiv(int(nodes.size()) * 128, kSec);
    const int miniFatSectors = miniFat.isEmpty() ? 0 : ceilDiv(miniFat.size() * 4, kSec);
    const int miniSectors = miniData.isEmpty() ? 0 : ceilDiv(miniData.size(), kSec);

    // The FAT must be able to name every sector, itself included — so its own
    // size is a fixed point: grow it until 128 entries per sector cover the
    // total.
    int fatSectors = 1;
    int total = 0;
    for (;;) {
        total = fatSectors + dirSectors + miniFatSectors + miniSectors + int(bigSectors);
        const int need = ceilDiv(total, kSec / 4);
        if (need <= fatSectors)
            break;
        fatSectors = need;
    }

    QVector<quint32> fat(fatSectors * (kSec / 4), kFree);
    for (int i = 0; i < fatSectors; ++i)
        fat[i] = kFatSec;

    int cursor = fatSectors;
    const auto chain = [&fat](quint32 start, int count) {
        for (int i = 0; i < count; ++i)
            fat[int(start) + i] = i + 1 < count ? start + quint32(i) + 1 : kEnd;
    };

    const quint32 dirStart = quint32(cursor);
    chain(dirStart, dirSectors);
    cursor += dirSectors;
    const quint32 miniFatStart = miniFatSectors > 0 ? quint32(cursor) : kEnd;
    chain(miniFatStart, miniFatSectors);
    cursor += miniFatSectors;
    const quint32 miniStart = miniSectors > 0 ? quint32(cursor) : kEnd;
    chain(miniStart, miniSectors);
    cursor += miniSectors;
    for (Node& n : nodes) {
        if (n.type != 2 || n.size < kCutoff || n.size == 0)
            continue;
        const int count = ceilDiv64(n.size, kSec);
        n.start = quint32(cursor);
        chain(n.start, count);
        cursor += count;
    }

    // ------------------------------------------------------ the body sectors
    QByteArray body(total * kSec, '\0');
    const auto sectorAt = [&body](quint32 index) { return int(index) * kSec; };
    for (int i = 0; i < fat.size(); ++i)
        put32(body, i * 4, fat[i]);
    for (int i = 0; i < miniFat.size(); ++i)
        put32(body, sectorAt(miniFatStart) + i * 4, miniFat[i]);
    if (!miniData.isEmpty())
        std::copy(miniData.begin(), miniData.end(), body.begin() + sectorAt(miniStart));
    for (const Node& n : nodes) {
        if (n.type != 2 || n.size == 0 || n.size < kCutoff)
            continue;
        std::copy(n.data.begin(), n.data.end(), body.begin() + sectorAt(n.start));
    }

    // ------------------------------------------------- the directory sectors
    // Children are sorted by the CFB order and linked into a balanced tree.
    for (Node& n : nodes) {
        if (n.children.isEmpty())
            continue;
        QVector<int> ids = n.children;
        std::sort(ids.begin(), ids.end(), [&nodes](int a, int b) {
            return cfbNameCompare(nodes[size_t(a)].name, nodes[size_t(b)].name) < 0;
        });
        n.child = quint32(buildTree(nodes, ids, 0, ids.size() - 1));
    }
    // The root's own sector/size describe the MINI stream (spec rule).
    nodes[0].start = miniStart;
    nodes[0].size = quint64(miniData.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node& n = nodes[i];
        const int at = sectorAt(dirStart) + int(i) * 128;
        const QString name = n.name;
        for (int k = 0; k < name.size(); ++k)
            put16(body, at + 2 * k, name.at(k).unicode());
        put16(body, at + 64, quint16((name.size() + 1) * 2));
        body[at + 66] = char(n.type);
        body[at + 67] = 1; // black: the tree is balanced, colouring is not checked
        put32(body, at + 68, n.left);
        put32(body, at + 72, n.right);
        put32(body, at + 76, n.child);
        // CLSID (80..95), state (96..99) and the two timestamps (100..115)
        // stay zero: a .PcbDoc carries no per-entry CLSID and readers ignore it.
        // A STORAGE's start sector is 0, not "end of chain" — measured: with
        // 0xFFFFFFFE there, 7-Zip refuses the whole file ("Cannot open the file
        // as archive") while every stream inside is intact, and 0 makes it list
        // all 107 streams of S5M0PCBA1. The reference boards write 0 too.
        put32(body, at + 116, n.type == 1 ? 0u : n.start);
        put64(body, at + 120, n.size);
    }

    // ------------------------------------------------------------- the header
    QByteArray head(kSec, '\0');
    static const uchar magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    for (int i = 0; i < 8; ++i)
        head[i] = char(magic[i]);
    put16(head, 0x18, 0x003E);              // minor version
    put16(head, 0x1A, 0x0003);              // major version 3 = 512-byte sectors
    put16(head, 0x1C, 0xFFFE);              // little-endian byte order mark
    put16(head, 0x1E, 9);                   // sector shift: 2^9
    put16(head, 0x20, 6);                   // mini sector shift: 2^6
    put32(head, 0x28, 0);                   // directory sector count (0 in v3)
    put32(head, 0x2C, quint32(fatSectors));
    put32(head, 0x30, dirStart);
    put32(head, 0x34, 0);                   // transaction signature
    put32(head, 0x38, quint32(kCutoff));
    put32(head, 0x3C, miniFatStart);
    put32(head, 0x40, quint32(miniFatSectors));
    put32(head, 0x44, kEnd);                // no DIFAT sector: 109 slots suffice
    put32(head, 0x48, 0);                   // (this writer caps the file well below
                                            //  109 * 128 sectors)
    for (int i = 0; i < 109; ++i)
        put32(head, 0x4C + 4 * i, i < fatSectors ? quint32(i) : kFree);

    out = head + body;
    return true;
}

} // namespace altium
} // namespace viki
