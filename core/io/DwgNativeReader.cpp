#include "DwgNativeReader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QSet>
#include <QStringDecoder>
#include <QStringList>

#include <drw_objects.h> // DRW::dxfColors — the ACI palette, already linked

#include "DwgRoute.h"    // the one native/converter decision (docs/LESSONS.md)
#include "DxfImporter.h" // decodeTextSymbols / decodeMtextContent
#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"

// Native R2000 (AC1015) DWG reader — palier P1 of docs/DWG_NATIF.md.
//
// The format has no public specification; the field order below was read from
// LibreDWG 0.15 (the only free implementation: src/bits.c for the bit codes,
// src/decode.c for the R13-R2000 container, src/*.spec for the per-object field
// layouts). Nothing of LibreDWG is linked or executed here: this file reads the
// bytes itself, and every geometry type it does not know is *named* rather than
// dropped (the defect libdxfrw was measured to have, DWG_NATIF.md §2.7).
//
// Layout of an R2000 file (docs/DWG_NATIF.md §4, palier P1):
//   0x00  header: version[6], codepage, section count
//   0x19  up to 6 section locators (number RC, address RL, size RL) + CRC
//         section 0  HEADER VARIABLES (not decoded here, see the note below)
//         section 1  CLASSES (names of the objects with type >= 500)
//         section 2  object map: handle -> file offset, in pages of <= 2032 B
//         section 3  ObjFreeSpace, 4 Template (MEASUREMENT), 5 AuxHeader
//   then the object stream: MSIZE(MS), type(BS), bitsize(RL), own handle(H),
//   EED, the non-handle fields, and the handle stream at `bitsize` bits.
//
// NOTE: HEADER VARIABLES are not decoded in P1. $INSUNITS therefore does not
// reach the document; geometry is taken in drawing units and the document is
// declared millimetres — which is what the DXF path does for the corpus
// ($INSUNITS = 4). The omission is named in the import messages, not silent.

namespace viki {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxObjectsFloor = 4 * 1000 * 1000;
// Above this, palier P1's "whole file in RAM + full object map" model stops
// being defensible (measured: 460 Mo RSS for 75 Mo, 8,2 Go for 520 Mo). The
// refusal is named and immediate; palier P2 replaces it with a streaming map.
constexpr qint64 kMaxInMemoryBytes = 128LL * 1024 * 1024;
// Palier P2 reads the R2004 container page by page straight from the file:
// the compressed side is never held, and each named section is decompressed
// once into a buffer of its declared size. The cap is the memory budget of
// docs/DWG_NATIF.md §5 (RSS ≤ 2 Go on the 496-594 Mo drawings: a 652 Mo
// object section plus its 8,4 M-entry map fits with room to spare).

// Ceiling on one DECOMPRESSED SECTION (paliers P2/P3), not on the file: the
// point of the native reader is to open big drawings (décision de Lex,
// 2026-12-08). The budget is a memory budget (docs/DWG_NATIF.md §5): the reader
// keeps one section plus its page buffer, measured at 1.6-1.8x the file size on
// the corpus (496 Mo -> 821 Mo RSS, 594 Mo -> 1 087 Mo). By default the budget
// is 70 % of the machine's RAM, so a 31 GiB workstation admits a ~12 GiB file
// and refuses a 30 GiB one with the numbers — a fixed GiB cap said nothing about
// the hardware and blocked the very files this reader exists for.
// `VIKICAD_DWG_MAX_MB` pins an absolute budget (the suite uses it; a smaller
// workstation can lower it).
constexpr double kRssPerFileByte = 1.8;
constexpr double kRamBudgetFraction = 0.70;
constexpr qint64 kMinBudgetBytes = 1536LL * 1024 * 1024;
constexpr qint64 kMaxSectionCap = 4LL * 1024 * 1024 * 1024;

// Décision de Lex, 2026-12-12 (option B of the DWG block note): instantiate
// block-owned entities for the block definitions an INSERT actually references,
// but never beyond this many entities. A drawing over the ceiling is REFUSED by
// name (`fatal`), never rendered partially in silence. The two 500 Mo plans of
// the corpus carry 8,4-8,7 M block entities, so an unbounded materialisation
// would trade a bounded refusal for an OOM.
constexpr int kMaxBlockEntitiesToInstantiate = 1000 * 1000;

// One lookup of /proc/meminfo, shared by the budget and by the refusal text:
// the sentence must quote the RAM the machine actually has, not the budget
// derived from it. Returns 0 when procfs cannot be read (non-Linux, sandbox).
qint64 memInfoBytes(const char* key)
{
    QFile mem(QStringLiteral("/proc/meminfo"));
    if (!mem.open(QIODevice::ReadOnly))
        return 0;
    // procfs reports size 0, so QFile::atEnd() is true right after open: read
    // until readLine() returns nothing rather than looping on atEnd().
    while (true) {
        const QByteArray line = mem.readLine();
        if (line.isEmpty())
            return 0;
        if (!line.startsWith(key))
            continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 2)
            return 0;
        bool ok = false;
        const qint64 kb = parts.at(1).toLongLong(&ok);
        return ok && kb > 0 ? kb * 1024 : 0;
    }
}

qint64 totalRamBytes()
{
    return memInfoBytes("MemTotal:");
}

qint64 availableRamBytes()
{
    return memInfoBytes("MemAvailable:");
}

// The override is a separate question from the budget's value: a budget of
// 1000 Mo can be the default on a small machine OR pinned by the variable,
// and the refusal must not claim "70 % of the RAM" in the second case.
bool memoryBudgetOverridden()
{
    bool ok = false;
    const int mb = qEnvironmentVariableIntValue("VIKICAD_DWG_MAX_MB", &ok);
    return ok && mb > 0;
}

// Palier P2 block ceiling (décision de Lex, 2026-12-12): 1 000 000 entities.
// A variable may LOWER it — constrained machines and the small fixture that
// proves the named refusal — but never raise it, so the arbitrated default is
// the one every production file is judged against.
int blockInstantiationCeiling()
{
    bool ok = false;
    const int n = qEnvironmentVariableIntValue("VIKICAD_DWG_BLOCK_MAX", &ok);
    if (!ok || n <= 0)
        return kMaxBlockEntitiesToInstantiate;
    return std::min(n, kMaxBlockEntitiesToInstantiate);
}

// One label for every byte count in the refusal, so file size, RSS estimate,
// budget and free RAM are all stated in the same unit and precision.
QString memoryBytesLabel(qint64 bytes, int decimals)
{
    if (bytes >= 1024LL * 1024 * 1024)
        return QStringLiteral("%1 Go").arg(bytes / (1024.0 * 1024.0 * 1024.0),
                                           0, 'f', decimals);
    return QStringLiteral("%1 Mo").arg(bytes / (1024.0 * 1024.0), 0, 'f', decimals);
}

qint64 dwgMemoryBudgetBytes()
{
    bool ok = false;
    const int mb = qEnvironmentVariableIntValue("VIKICAD_DWG_MAX_MB", &ok);
    if (ok && mb > 0)
        return qint64(mb) * 1024 * 1024;
    const qint64 ram = totalRamBytes();
    const qint64 budget = ram > 0 ? qint64(double(ram) * kRamBudgetFraction) : kMinBudgetBytes;
    return std::max<qint64>(budget, kMinBudgetBytes);
}

qint64 estimatedDwgRssBytes(qint64 fileBytes)
{
    return qint64(double(fileBytes) * kRssPerFileByte);
}

// Two buffers live at once (the section and its page buffer), so one section may
// take at most half the budget; the 4 GiB bound stops a corrupt header from
// asking for a terabyte.
qint64 maxSectionBytes()
{
    return std::min<qint64>(kMaxSectionCap, dwgMemoryBudgetBytes() / 2);
}

// The object map is {handle, offset} pairs (16 bytes each), bounded by the budget
// too: 4 M entries was 64 Mo, but a multi-GiB drawing legitimately holds tens of
// millions of objects.
qint64 maxObjectEntries()
{
    return std::max<qint64>(qint64(kMaxObjectsFloor), dwgMemoryBudgetBytes() / 4 / 16);
}

// ---------------------------------------------------------------------------
// Bit stream. Absolute positions over the file buffer, with a [start, end)
// window in bits. Any read past `end` sets the error flag; decoders check it.
// ---------------------------------------------------------------------------
class Bits {
public:
    Bits() = default;
    Bits(const unsigned char* data, qint64 startBit, qint64 endBit)
        : m_data(data), m_pos(startBit), m_end(endBit)
    {
    }

    qint64 pos() const { return m_pos; }
    qint64 end() const { return m_end; }
    bool failed() const { return m_err; }
    void seek(qint64 bit) { m_pos = bit; }
    void fail() { m_err = true; }

    quint8 bit()
    {
        if (m_pos + 1 > m_end) {
            m_err = true;
            return 0;
        }
        const quint8 v = quint8((m_data[m_pos >> 3] >> (7 - (m_pos & 7))) & 1u);
        ++m_pos;
        return v;
    }

    quint8 bits2()
    {
        quint8 v = 0;
        for (int i = 0; i < 2; ++i)
            v = quint8((v << 1) | bit());
        return v;
    }

    quint8 rc()
    {
        if (m_pos + 8 > m_end) {
            m_err = true;
            return 0;
        }
        if ((m_pos & 7) == 0) {
            const quint8 v = m_data[m_pos >> 3];
            m_pos += 8;
            return v;
        }
        quint8 v = 0;
        for (int i = 0; i < 8; ++i)
            v = quint8((v << 1) | bit());
        return v;
    }

    quint16 rs()
    {
        const quint8 a = rc();
        const quint8 b = rc();
        return quint16(a | (quint16(b) << 8));
    }

    // Raw short, big-endian — the object-map pages and their CRCs use it.
    quint16 rsBE()
    {
        const quint8 a = rc();
        const quint8 b = rc();
        return quint16((quint16(a) << 8) | b);
    }

    quint32 rl()
    {
        const quint16 a = rs();
        const quint16 b = rs();
        return quint32(a) | (quint32(b) << 16);
    }

    quint64 rll()
    {
        const quint32 a = rl();
        const quint32 b = rl();
        return quint64(a) | (quint64(b) << 32);
    }

    double rd()
    {
        const quint64 u = rll();
        double v = 0.0;
        std::memcpy(&v, &u, 8);
        return v;
    }

    // BS: 2-bit code, then a raw short (00), a byte (01), 0 (10), 256 (11)
    quint16 bs()
    {
        switch (bits2()) {
        case 0:
            return rs();
        case 1:
            return rc();
        case 2:
            return 0;
        default:
            return 256;
        }
    }

    // BL: same compaction, raw long instead of raw short, no 256 escape
    quint32 bl()
    {
        switch (bits2()) {
        case 0:
            return rl();
        case 1:
            return rc();
        case 2:
            return 0;
        default:
            m_err = true; // '11' is invalid for BL
            return 0;
        }
    }

    // BD: 00 raw double, 01 -> 1.0, 10 -> 0.0, 11 invalid
    double bd()
    {
        switch (bits2()) {
        case 0:
            return rd();
        case 1:
            return 1.0;
        case 2:
            return 0.0;
        default:
            m_err = true;
            return 0.0;
        }
    }

    // DD: a default double patched on the low bytes (code 01: bytes 0-3,
    // code 10: bytes 4,5 then 0-3), or a whole raw double (code 11)
    double dd(double def)
    {
        const quint8 code = bits2();
        if (code == 0)
            return def;
        if (code == 3)
            return rd();
        quint64 u = 0;
        std::memcpy(&u, &def, 8);
        if (code == 2) {
            static const int order[6] = {4, 5, 0, 1, 2, 3};
            for (int i = 0; i < 6; ++i) {
                const int shift = 8 * order[i];
                u = (u & ~(quint64(0xFF) << shift)) | (quint64(rc()) << shift);
            }
        } else { // code == 1
            for (int i = 0; i < 4; ++i) {
                const int shift = 8 * i;
                u = (u & ~(quint64(0xFF) << shift)) | (quint64(rc()) << shift);
            }
        }
        double v = 0.0;
        std::memcpy(&v, &u, 8);
        return v;
    }

    // BT (R2000+): one bit — set means "zero thickness", else a BD
    double bt(double def)
    {
        const quint8 zero = bit();
        return zero ? def : bd();
    }

    // MC: modular char, signed
    qint32 mc()
    {
        qint64 result = 0;
        bool negative = false;
        int shift = 0;
        for (int i = 0; i < 5; ++i) {
            quint8 b = rc();
            if (!(b & 0x80)) {
                if (b & 0x40) {
                    negative = true;
                    b &= 0xBF;
                }
                result |= qint64(b) << shift;
                if (negative)
                    result = -result;
                if (result > 0x7FFFFFFFLL || result < -0x7FFFFFFFLL) {
                    m_err = true;
                    return 0;
                }
                return qint32(result);
            }
            b &= 0x7F;
            result |= qint64(b) << shift;
            shift += 7;
        }
        m_err = true;
        return 0;
    }

    // UMC: modular char, unsigned (handle deltas use all 64 bits)
    quint64 umc()
    {
        quint64 result = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const quint8 b = rc();
            result |= quint64(b & 0x7F) << shift;
            if (!(b & 0x80))
                return result;
        }
        m_err = true;
        return 0;
    }

    // MS: modular short
    quint32 ms()
    {
        quint32 result = 0;
        for (int i = 0; i < 2; ++i) {
            quint16 w = rs();
            if (!(w & 0x8000)) {
                result |= quint32(w) << (i * 15);
                return result;
            }
            w &= 0x7FFF;
            result |= quint32(w) << (i * 15);
        }
        m_err = true;
        return 0;
    }

    // BOT (2010+): 2-bit code — 0: byte, 1: byte + 0x1f0, 2/3: raw short.
    quint16 bot()
    {
        switch (bits2()) {
        case 0:
            return rc();
        case 1:
            return quint16(rc() + 0x1f0);
        default:
            return rs();
        }
    }

    // BLL: 3-bit length prefix — 1: byte, 2: short, 4: long, else that many
    // little-endian bytes.
    quint64 bll()
    {
        const quint32 len = (quint32(bits2()) << 1) | bit();
        switch (len) {
        case 1:
            return rc();
        case 2:
            return rs();
        case 4:
            return rl();
        default: {
            quint64 v = 0;
            for (quint32 i = 0; i < len && i < 8; ++i)
                v |= quint64(rc()) << (8 * i);
            if (len > 8)
                m_err = true;
            return v;
        }
        }
    }

private:
    const unsigned char* m_data = nullptr;
    qint64 m_pos = 0;
    qint64 m_end = 0;
    bool m_err = false;
};

struct Handle {
    quint8 code = 0;
    quint8 size = 0;
    quint64 value = 0;
    bool valid() const { return size > 0 && size <= 8; }
};

// Handle reference: code in the high nibble, byte length in the low one, the
// value big-endian (LibreDWG bit_read_H).
Handle readHandle(Bits& b)
{
    Handle h;
    const quint8 c = b.rc();
    if (b.failed())
        return h;
    h.size = quint8(c & 0x0F);
    h.code = quint8((c >> 4) & 0x0F);
    if (h.size > 8) {
        b.fail();
        return h;
    }
    for (int i = 0; i < h.size; ++i)
        h.value = (h.value << 8) | b.rc();
    return h;
}

struct P3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

P3 read3BD(Bits& b)
{
    P3 p;
    p.x = b.bd();
    p.y = b.bd();
    p.z = b.bd();
    return p;
}

P3 read2RD(Bits& b)
{
    P3 p;
    p.x = b.rd();
    p.y = b.rd();
    return p;
}

// P3: one bit — set means the default (0,0,1) extrusion
P3 readBE(Bits& b)
{
    P3 p;
    if (b.bit()) {
        p.z = 1.0;
        return p;
    }
    p.x = b.bd();
    p.y = b.bd();
    p.z = b.bd();
    if (p.x == 0.0 && p.y == 0.0)
        p.z = (p.z <= 0.0) ? -1.0 : 1.0;
    return p;
}

// Bulged polyline vertices -> a closed polygonal ring (same approximation the
// DXF importer uses for HATCH boundary loops).
std::vector<Vec2d> flattenPolyline(const std::vector<PolyVertex>& verts)
{
    std::vector<Vec2d> ring;
    const size_t n = verts.size();
    ring.reserve(n * 4);
    for (size_t i = 0; i < n; ++i) {
        const Vec2d a = verts[i].pos;
        ring.push_back(a);
        if (nearZero(verts[i].bulge) || n < 2)
            continue;
        const Vec2d b = verts[(i + 1) % n].pos;
        const double sweep = 4.0 * std::atan(verts[i].bulge);
        const double chord = a.distanceTo(b);
        if (chord < kGeomTol)
            continue;
        const double radius = chord / (2.0 * std::fabs(std::sin(sweep / 2.0)));
        const Vec2d mid = (a + b) * 0.5;
        const Vec2d dir = (b - a) * (1.0 / chord);
        const double h =
            std::sqrt(std::max(0.0, radius * radius - chord * chord / 4.0));
        const double sign = (sweep > 0.0) ? 1.0 : -1.0;
        const Vec2d center = mid + Vec2d{-dir.y, dir.x} * (h * sign);
        const double sta = (a - center).angle();
        const int steps = std::max(2, int(std::ceil(std::fabs(sweep) / 0.2)));
        for (int k = 1; k < steps; ++k) {
            const double ang = sta + sweep * k / steps;
            ring.push_back(Vec2d{center.x + radius * std::cos(ang),
                                 center.y + radius * std::sin(ang)});
        }
    }
    return ring;
}

// ---------------------------------------------------------------------------
// Fixed object type names (LibreDWG src/classes.c, 0x00..0x52). A type >= 500
// is a class: its name comes from the CLASSES section.
// ---------------------------------------------------------------------------
const char* const kTypes[] = {
    "UNUSED",             "TEXT",              "ATTRIB",
    "ATTDEF",             "BLOCK",             "ENDBLK",
    "SEQEND",             "INSERT",            "MINSERT",
    nullptr,              "VERTEX_2D",         "VERTEX_3D",
    "VERTEX_MESH",        "VERTEX_PFACE",      "VERTEX_PFACE_FACE",
    "POLYLINE_2D",        "POLYLINE_3D",       "ARC",
    "CIRCLE",             "LINE",              "DIMENSION_ORDINATE",
    "DIMENSION_LINEAR",   "DIMENSION_ALIGNED", "DIMENSION_ANG3PT",
    "DIMENSION_ANG2LN",   "DIMENSION_RADIUS",  "DIMENSION_DIAMETER",
    "POINT",              "3DFACE",            "POLYLINE_PFACE",
    "POLYLINE_MESH",      "SOLID",             "TRACE",
    "SHAPE",              "VIEWPORT",          "ELLIPSE",
    "SPLINE",             "REGION",            "3DSOLID",
    "BODY",               "RAY",               "XLINE",
    "DICTIONARY",         "OLEFRAME",          "MTEXT",
    "LEADER",             "TOLERANCE",         "MLINE",
    "BLOCK_CONTROL",      "BLOCK_HEADER",      "LAYER_CONTROL",
    "LAYER",              "STYLE_CONTROL",     "STYLE",
    nullptr,              nullptr,              "LTYPE_CONTROL",
    "LTYPE",              nullptr,              nullptr,
    "VIEW_CONTROL",       "VIEW",              "UCS_CONTROL",
    "UCS",                "VPORT_CONTROL",     "VPORT",
    "APPID_CONTROL",      "APPID",             "DIMSTYLE_CONTROL",
    "DIMSTYLE",           "VX_CONTROL",        "VX_TABLE_RECORD",
    "GROUP",              "MLINESTYLE",        "OLE2FRAME",
    "DUMMY",              "LONG_TRANSACTION",  "LWPOLYLINE",
    "HATCH",              "XRECORD",           "PLACEHOLDER",
    "VBA_PROJECT",        "LAYOUT",
};

enum TypeCode {
    T_TEXT = 0x01,
    T_ATTRIB = 0x02,
    T_ATTDEF = 0x03,
    T_BLOCK = 0x04,
    T_ENDBLK = 0x05,
    T_SEQEND = 0x06,
    T_INSERT = 0x07,
    T_MINSERT = 0x08,
    T_VERTEX_2D = 0x0A,
    T_POLYLINE_2D = 0x0F,
    T_POLYLINE_3D = 0x10,
    T_ARC = 0x11,
    T_CIRCLE = 0x12,
    T_LINE = 0x13,
    T_POINT = 0x1B,
    T_3DFACE = 0x1C,
    T_SOLID = 0x1F,
    T_TRACE = 0x20,
    T_SHAPE = 0x21,
    T_VIEWPORT = 0x22,
    T_ELLIPSE = 0x23,
    T_SPLINE = 0x24,
    T_REGION = 0x25,
    T_3DSOLID = 0x26,
    T_BODY = 0x27,
    T_RAY = 0x28,
    T_XLINE = 0x29,
    T_MTEXT = 0x2C,
    T_LEADER = 0x2D,
    T_TOLERANCE = 0x2E,
    T_MLINE = 0x2F,
    T_BLOCK_HEADER = 0x31,
    T_LAYER = 0x33,
    T_STYLE = 0x35,
    T_LTYPE = 0x39,
    T_OLE2FRAME = 0x4A,
    T_LWPOLYLINE = 0x4D,
    T_HATCH = 0x4E,
};

bool isEntityType(int t)
{
    // 0x01..0x2f are the drawing entities; 0x4a/0x4d/0x4e are the entities
    // added later. Everything else (>= 0x30, and 0x4f+) is a table or a plain
    // object, which carries no geometry.
    if (t == 0x2A) // DICTIONARY: a plain object between the entity codes
        return false;
    return (t >= 0x01 && t <= 0x2F) || t == T_OLE2FRAME || t == T_LWPOLYLINE ||
           t == T_HATCH;
}

// ---------------------------------------------------------------------------
// The document builder
// ---------------------------------------------------------------------------
class NativeBuilder {
public:
    std::unique_ptr<Document> doc = std::make_unique<Document>();

    int imported = 0;
    int skipped = 0;
    int ignoredObjects = 0;
    int decodeErrors = 0;
    int blockEntities = 0;
    int paperSpaceEntities = 0;
    QStringList skippedTypes;
    QHash<QString, int> typeCounts;
    QHash<QString, int> skippedCounts;

    // A 2D POLYLINE is emitted when the next non-vertex object arrives: its
    // vertices follow it in the object stream.
    struct PendingPolyline {
        bool active = false;
        std::vector<PolyVertex> verts;
        bool closed = false;
        double width = 0.0;
        int colorIndex = 256;
        QString layer;
        quint64 owner = 0;
    };
    PendingPolyline pending;
    // Dry runs are the entity decoders' alignment self-check: they must not
    // touch counters or the document.
    bool dry = false;

    void count(const QString& type)
    {
        if (dry)
            return;
        ++imported;
        ++typeCounts[type];
    }

    void skip(const QString& type)
    {
        if (dry)
            return;
        ++skipped;
        ++skippedCounts[type];
        if (!skippedTypes.contains(type))
            skippedTypes.append(type);
    }

    static uint32_t aciToRgb(int aci)
    {
        if (aci < 0 || aci > 255)
            return 0xFFFFFF;
        if (aci == 7)
            return 0xFFFFFF; // white/black — white on our dark canvas
        const unsigned char* c = DRW::dxfColors[aci];
        return uint32_t(c[0]) << 16 | uint32_t(c[1]) << 8 | uint32_t(c[2]);
    }
};

// ---------------------------------------------------------------------------
// R2004 / 2010+ container (AC1018, AC1024, AC1027, AC1032)
//
// AutoCAD 2004 and *every* later generation (2010, 2013, 2018 included) store
// the drawing in the same sectioned container: a 0x100-byte file header whose
// 0x80..0xEC part is XOR-ciphered, a compressed "Section Page Map" listing the
// sections and their offsets, a compressed "Section Info" describing the named
// sections (`AcDb:Header`, `AcDb:Classes`, `AcDb:Handles`, `AcDb:AcDbObjects`…)
// and their pages, then a set of compressed pages each carrying its own
// encrypted 32-byte header and an Adler-32 (0xFFF1 seeded) of its payload.
// The Reed-Solomon page format is *only* used by R2007-R2009 (AC1021-AC1023);
// no file of the corpus is one, so it is refused by name (docs/DWG_NATIF.md).
// ---------------------------------------------------------------------------
constexpr quint32 kR2004PageType = 0x4163043bu;
constexpr quint32 kR2004SectionMapType = 0x41630e3bu;
constexpr quint32 kR2004SectionInfoType = 0x4163003bu;
constexpr quint32 kR2004PageMask = 0x4164536bu;

// LibreDWG dwg_section_page_checksum: Adler-32 over 0xFFF1, reduced every
// 0x15b0 bytes. `skipChecksum` zeroes the 4 checksum bytes of a 20-byte page
// header so the seed can be computed from the header itself.
quint32 sectionChecksum(quint32 seed, const unsigned char* data, qint64 size,
                        bool skipChecksum = false)
{
    quint32 sum1 = seed & 0xffffu;
    quint32 sum2 = seed >> 16;
    qint64 left = size;
    qint64 i = 0;
    while (left > 0) {
        const qint64 chunk = std::min<qint64>(left, 0x15b0);
        for (qint64 k = 0; k < chunk; ++k, ++i) {
            if (!skipChecksum || i < 16 || i >= 20)
                sum1 += data[i];
            sum2 += sum1;
        }
        sum1 %= 0xfff1u;
        sum2 %= 0xfff1u;
        left -= chunk;
    }
    return (sum2 << 16) | (sum1 & 0xffffu);
}

// The R2004 LZ77 variant (LibreDWG decompress_R2004_section). `dst` receives
// the page at `startOffset`; `cap` is the allocation size, which for a real
// file is the whole section (a final back-reference may run past the page's
// declared size and is never read). Returns false with a named reason.
class R2004Inflate {
public:
    R2004Inflate(const unsigned char* src, qint64 size)
        : m_src(src), m_size(size)
    {
    }

    bool run(unsigned char* dst, qint64 cap, qint64 startOffset, qint64* produced,
             QString* why)
    {
        m_dst = dst;
        m_cap = cap;
        m_pos = startOffset;
        m_start = startOffset;
        if (m_size < 2) {
            *why = QStringLiteral("compressed page is %1 bytes").arg(m_size);
            return false;
        }
        quint8 opcode = rc();
        if ((opcode & 0xf0) == 0) {
            quint32 lit = 0;
            if (!literalLength(opcode, &lit, why))
                return false;
            if (!copyLiteral(lit, why))
                return false;
            opcode = rc();
        }
        while (m_srcPos < m_size && m_pos < m_cap && opcode != 0x11) {
            qint32 compBytes = 0;
            qint64 compOffset = 0;
            if (opcode < 0x10 || opcode >= 0x40) {
                compBytes = (opcode >> 4) - 1;
                const quint8 opcode2 = rc();
                compOffset = (((opcode >> 2) & 3) | (opcode2 << 2)) + 1;
            } else if (opcode < 0x20) {
                if (!compressedBytes(opcode, 7, &compBytes, why))
                    return false;
                compOffset = (opcode & 8) << 11;
                if (!twoByteOffset(0x4000, &compOffset, &opcode, why))
                    return false;
            } else {
                if (!compressedBytes(opcode, 0x1f, &compBytes, why))
                    return false;
                if (!twoByteOffset(1, &compOffset, &opcode, why))
                    return false;
            }
            if (compBytes < 0 || compOffset <= 0) {
                *why = QStringLiteral("bad back-reference (%1 bytes, offset %2)")
                           .arg(compBytes)
                           .arg(compOffset);
                return false;
            }
            qint64 pos = m_pos;
            const qint64 end = pos + compBytes;
            if (end > m_cap || pos < compOffset) {
                *why = QStringLiteral("back-reference %1 bytes / offset %2 "
                                      "overruns the %3-byte page buffer")
                           .arg(compBytes)
                           .arg(compOffset)
                           .arg(m_cap);
                return false;
            }
            for (; pos < end; ++pos)
                m_dst[pos] = m_dst[pos - compOffset];
            m_pos = end;
            quint32 lit = opcode & 3;
            if (lit == 0) {
                opcode = rc();
                if ((opcode & 0xf0) == 0 && !literalLength(opcode, &lit, why))
                    return false;
            }
            if (lit && end + qint64(lit) <= m_cap) {
                if (!copyLiteral(lit, why))
                    return false;
                opcode = rc();
            } else if (lit) {
                break;
            }
        }
        *produced = m_pos - m_start;
        return true;
    }

private:
    quint8 rc()
    {
        if (m_srcPos >= m_size) {
            m_overrun = true;
            return 0;
        }
        return m_src[m_srcPos++];
    }

    bool literalLength(quint8 opcode, quint32* length, QString* why)
    {
        quint32 low = opcode & 0xf;
        if (low == 0) {
            quint8 last = 0;
            while ((last = rc()) == 0 && m_srcPos < m_size)
                low += 0xff;
            if (m_overrun) {
                *why = QStringLiteral("literal length runs past the page");
                return false;
            }
            low += 0xf + last;
        }
        *length = low + 3;
        return true;
    }

    bool compressedBytes(quint8 opcode, quint32 bits, qint32* bytes, QString* why)
    {
        quint32 value = opcode & bits;
        if (value == 0) {
            quint8 last = 0;
            while ((last = rc()) == 0 && m_srcPos < m_size)
                value += 0xff;
            if (m_overrun) {
                *why = QStringLiteral("compressed length runs past the page");
                return false;
            }
            value += last + bits;
        }
        *bytes = qint32(value) + 2;
        return true;
    }

    bool twoByteOffset(int plus, qint64* offset, quint8* opcode, QString* why)
    {
        const quint8 first = rc();
        const quint8 second = rc();
        if (m_overrun) {
            *why = QStringLiteral("two-byte offset runs past the page");
            return false;
        }
        *offset |= (first >> 2);
        *offset |= qint64(second) << 6;
        *offset += plus;
        *opcode = first;
        return true;
    }

    bool copyLiteral(quint32 length, QString* why)
    {
        if (m_pos + qint64(length) > m_cap) {
            *why = QStringLiteral("literal of %1 bytes overruns the page "
                                  "buffer (%2 left)")
                       .arg(length)
                       .arg(m_cap - m_pos);
            return false;
        }
        for (quint32 i = 0; i < length; ++i) {
            m_dst[m_pos++] = rc();
            if (m_overrun) {
                *why = QStringLiteral("literal runs past the compressed page");
                return false;
            }
        }
        return true;
    }

    const unsigned char* m_src = nullptr;
    qint64 m_size = 0;
    qint64 m_srcPos = 0;
    unsigned char* m_dst = nullptr;
    qint64 m_cap = 0;
    qint64 m_pos = 0;
    qint64 m_start = 0;
    bool m_overrun = false;
};

struct R2004SectionRef {
    qint64 address = 0;
    quint32 size = 0;
};

struct R2004PageRef {
    qint32 number = 0;
    quint32 size = 0;
    quint64 address = 0;
};

struct R2004Desc {
    QString name;
    quint32 type = 0;
    qint64 size = 0;
    quint32 maxDecomp = 0;
    int compressed = 0;
    QVector<R2004PageRef> pages;
};

class R2004Container {
public:
    bool open(const QString& path, QString* why);
    int find(const QString& name) const;
    const R2004Desc* desc(int index) const
    {
        return index >= 0 && index < m_descs.size() ? &m_descs.at(index) : nullptr;
    }
    // Decompresses one named section, page by page, straight from the file:
    // the compressed side is never held in RAM and the pages are written into
    // one buffer of the declared size.
    bool readSection(int index, QByteArray* out, QString* why);
    QStringList noteList() const { return m_notes; }
    int sectionCount() const { return m_sections.size(); }

private:
    bool readAt(qint64 offset, qint64 length, QByteArray* out);
    bool readSystemSection(qint64 address, quint32 declaredDecomp,
                           quint32 declaredComp, quint32 declaredChecksum,
                           QByteArray* out, QString* why);

    QFile m_file;
    qint64 m_fileSize = 0;
    QHash<qint32, R2004SectionRef> m_sections;
    QVector<R2004Desc> m_descs;
    QStringList m_notes;
    qint64 m_objectsBytes = 0;
};

bool R2004Container::readAt(qint64 offset, qint64 length, QByteArray* out)
{
    if (offset < 0 || length < 0 || offset + length > m_fileSize)
        return false;
    if (!m_file.seek(offset))
        return false;
    *out = m_file.read(length);
    return out->size() == length;
}

bool R2004Container::readSystemSection(qint64 address, quint32 decompSize,
                                       quint32 compSize, quint32 checksum,
                                       QByteArray* out, QString* why)
{
    QByteArray head;
    if (!readAt(address, 20, &head)) {
        *why = QStringLiteral("system section at %1 is outside the file").arg(address);
        return false;
    }
    // The seed is the header with its own checksum field taken as zero, then
    // the compressed payload is folded in (LibreDWG 4.3).
    const quint32 seed = sectionChecksum(0, reinterpret_cast<const unsigned char*>(head.constData()), 20, true);
    QByteArray payload;
    if (!readAt(address + 20, compSize, &payload)) {
        *why = QStringLiteral("system section payload at %1 (%2 bytes) runs "
                              "past the end of the file")
                   .arg(address + 20)
                   .arg(compSize);
        return false;
    }
    const quint32 calc = sectionChecksum(seed, reinterpret_cast<const unsigned char*>(payload.constData()), compSize);
    if (calc != checksum)
        m_notes << QStringLiteral("system section at %1 has checksum %2, computed %3")
                       .arg(address)
                       .arg(checksum, 8, 16, QLatin1Char('0'))
                       .arg(calc, 8, 16, QLatin1Char('0'));
    if (decompSize == 0 || decompSize > 64 * 1024 * 1024) {
        *why = QStringLiteral("system section at %1 declares %2 decompressed bytes")
                   .arg(address)
                   .arg(decompSize);
        return false;
    }
    out->resize(qint64(decompSize) + 1024);
    qint64 produced = 0;
    R2004Inflate inflate(reinterpret_cast<const unsigned char*>(payload.constData()), compSize);
    if (!inflate.run(reinterpret_cast<unsigned char*>(out->data()), out->size(), 0,
                     &produced, why)) {
        *why = QStringLiteral("system section at %1: %2").arg(address).arg(*why);
        return false;
    }
    out->resize(decompSize);
    return true;
}

bool R2004Container::open(const QString& path, QString* why)
{
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::ReadOnly)) {
        *why = QStringLiteral("cannot open the file");
        return false;
    }
    m_fileSize = m_file.size();
    if (m_fileSize < 0x200) {
        *why = QStringLiteral("file too short to hold an R2004 header");
        return false;
    }
    QByteArray raw;
    if (!readAt(0x80, 0x6c, &raw)) {
        *why = QStringLiteral("the 0x80 header is outside the file");
        return false;
    }
    // decrypt_R2004_header: MSVC rand() stream XOR.
    quint32 rseed = 1;
    QByteArray hdr(raw.size(), Qt::Uninitialized);
    for (int i = 0; i < raw.size(); ++i) {
        rseed = rseed * 0x343fdu + 0x269ec3u;
        hdr[i] = char(quint8(raw.at(i)) ^ quint8(rseed >> 16));
    }
    if (!hdr.startsWith("AcFssFcAJMB")) {
        *why = QStringLiteral("the R2004 header does not decrypt to its "
                              "AcFssFcAJMB signature (this is not the "
                              "sectioned container this reader knows)");
        return false;
    }
    const auto u32 = [&hdr](int off) {
        return quint32(quint8(hdr.at(off))) |
               (quint32(quint8(hdr.at(off + 1))) << 8) |
               (quint32(quint8(hdr.at(off + 2))) << 16) |
               (quint32(quint8(hdr.at(off + 3))) << 24);
    };
    const auto u64 = [&u32](int off) {
        return quint64(u32(off)) | (quint64(u32(off + 4)) << 32);
    };
    const quint64 sectionMapAddress = u64(84);
    const qint32 sectionInfoId = qint32(u32(92));
    const quint32 sectionArraySize = u32(96);

    // --- Section Page Map: the list of (number, size) that names every
    // section and gives it an absolute address, computed by accumulation.
    QByteArray head;
    if (!readAt(qint64(0x100) + qint64(sectionMapAddress), 20, &head)) {
        *why = QStringLiteral("the Section Page Map at %1 is outside the file")
                   .arg(qint64(0x100) + qint64(sectionMapAddress));
        return false;
    }
    const auto hu32 = [&head](int off) {
        return quint32(quint8(head.at(off))) |
               (quint32(quint8(head.at(off + 1))) << 8) |
               (quint32(quint8(head.at(off + 2))) << 16) |
               (quint32(quint8(head.at(off + 3))) << 24);
    };
    const quint32 mapType = hu32(0);
    if (mapType != kR2004SectionMapType) {
        *why = QStringLiteral("the Section Page Map at %1 starts with 0x%2 "
                              "instead of 0x%3")
                   .arg(qint64(0x100) + qint64(sectionMapAddress))
                   .arg(mapType, 8, 16, QLatin1Char('0'))
                   .arg(kR2004SectionMapType, 8, 16, QLatin1Char('0'));
        return false;
    }
    QByteArray pageMap;
    if (!readSystemSection(qint64(0x100) + qint64(sectionMapAddress), hu32(4),
                           hu32(8), hu32(16), &pageMap, why))
        return false;

    qint64 address = 0x100;
    int pos = 0;
    int parsed = 0;
    while (pos + 8 <= pageMap.size() && parsed <= int(sectionArraySize) + 2) {
        const qint32 number = qint32(quint32(quint8(pageMap.at(pos))) |
                                     (quint32(quint8(pageMap.at(pos + 1))) << 8) |
                                     (quint32(quint8(pageMap.at(pos + 2))) << 16) |
                                     (quint32(quint8(pageMap.at(pos + 3))) << 24));
        const quint32 size = quint32(quint8(pageMap.at(pos + 4))) |
                             (quint32(quint8(pageMap.at(pos + 5))) << 8) |
                             (quint32(quint8(pageMap.at(pos + 6))) << 16) |
                             (quint32(quint8(pageMap.at(pos + 7))) << 24);
        pos += 8;
        m_sections.insert(number, {address, size});
        if (number <= qint32(sectionArraySize))
            address += size;
        if (number < 0) // a gap record carries a 16-byte tree node
            pos += 16;
        ++parsed;
    }
    if (m_sections.isEmpty()) {
        *why = QStringLiteral("the Section Page Map decoded to no section");
        return false;
    }
    if (!m_sections.contains(sectionInfoId)) {
        *why = QStringLiteral("the Section Info section %1 is not in the "
                              "Section Page Map (%2 sections)")
                   .arg(sectionInfoId)
                   .arg(m_sections.size());
        return false;
    }

    // --- Section Info: the named sections (`AcDb:Classes`, `AcDb:Handles`,
    // `AcDb:AcDbObjects`…), each with its decompressed size and its pages.
    const R2004SectionRef info = m_sections.value(sectionInfoId);
    if (!readAt(info.address, 20, &head)) {
        *why = QStringLiteral("the Section Info at %1 is outside the file")
                   .arg(info.address);
        return false;
    }
    const auto iu32 = [&head](int off) {
        return quint32(quint8(head.at(off))) |
               (quint32(quint8(head.at(off + 1))) << 8) |
               (quint32(quint8(head.at(off + 2))) << 16) |
               (quint32(quint8(head.at(off + 3))) << 24);
    };
    if (iu32(0) != kR2004SectionInfoType) {
        *why = QStringLiteral("the Section Info at %1 starts with 0x%2 instead "
                              "of 0x%3")
                   .arg(info.address)
                   .arg(iu32(0), 8, 16, QLatin1Char('0'))
                   .arg(kR2004SectionInfoType, 8, 16, QLatin1Char('0'));
        return false;
    }
    QByteArray infoBytes;
    if (!readSystemSection(info.address, iu32(4), iu32(8), iu32(16), &infoBytes,
                           why))
        return false;

    const auto rd32 = [&infoBytes](int off) {
        return quint32(quint8(infoBytes.at(off))) |
               (quint32(quint8(infoBytes.at(off + 1))) << 8) |
               (quint32(quint8(infoBytes.at(off + 2))) << 16) |
               (quint32(quint8(infoBytes.at(off + 3))) << 24);
    };
    const auto rd64 = [&rd32](int off) {
        return quint64(rd32(off)) | (quint64(rd32(off + 4)) << 32);
    };
    if (infoBytes.size() < 20) {
        *why = QStringLiteral("the Section Info decoded to %1 bytes")
                   .arg(infoBytes.size());
        return false;
    }
    const quint32 numDesc = rd32(0);
    if (numDesc == 0 || numDesc > 4096) {
        *why = QStringLiteral("the Section Info declares %1 descriptors")
                   .arg(numDesc);
        return false;
    }
    int p = 20;
    for (quint32 i = 0; i < numDesc; ++i) {
        if (p + 96 > infoBytes.size())
            break;
        R2004Desc d;
        d.size = qint64(rd64(p));
        const quint32 numSections = rd32(p + 8);
        d.maxDecomp = rd32(p + 12);
        d.compressed = int(rd32(p + 20));
        d.type = rd32(p + 24);
        const QByteArray rawName = infoBytes.mid(p + 32, 64);
        d.name = QString::fromLatin1(rawName.constData(),
                                     int(qstrnlen(rawName.constData(), 64)));
        p += 96;
        if (numSections > 100000) {
            *why = QStringLiteral("section %1 declares %2 pages")
                       .arg(d.name)
                       .arg(numSections);
            return false;
        }
        for (quint32 k = 0; k < numSections; ++k) {
            if (p + 16 > infoBytes.size()) {
                *why = QStringLiteral("section %1 page list runs past the "
                                      "Section Info (%2 bytes)")
                           .arg(d.name)
                           .arg(infoBytes.size());
                return false;
            }
            R2004PageRef r;
            r.number = qint32(rd32(p));
            r.size = rd32(p + 4);
            r.address = rd64(p + 8);
            p += 16;
            d.pages.append(r);
        }
        if (d.name.isEmpty() && d.size == 0)
            continue;
        m_descs.append(d);
    }
    if (m_descs.isEmpty()) {
        *why = QStringLiteral("the Section Info listed no usable section");
        return false;
    }
    if (qEnvironmentVariableIsSet("VIKICAD_DWG_TRACE")) {
        for (const R2004Desc& d : m_descs)
            fprintf(stderr, "section %-24s size=%lld pages=%d max=0x%x comp=%d type=%u\n",
                    d.name.toUtf8().constData(), (long long)d.size, int(d.pages.size()),
                    d.maxDecomp, d.compressed, d.type);
    }
    return true;
}

int R2004Container::find(const QString& name) const
{
    for (int i = 0; i < m_descs.size(); ++i)
        if (m_descs.at(i).name.compare(name, Qt::CaseInsensitive) == 0)
            return i;
    return -1;
}

bool R2004Container::readSection(int index, QByteArray* out, QString* why)
{
    const R2004Desc* d = desc(index);
    if (!d) {
        *why = QStringLiteral("unknown section");
        return false;
    }
    if (d->size <= 0) {
        *out = QByteArray();
        return true;
    }
    if (d->size > maxSectionBytes()) {
        *why = QStringLiteral("section %1 declares %2 Mo decompressed, above "
                              "the %3 Mo a single section may take (half the "
                              "memory budget, VIKICAD_DWG_MAX_MB to raise it)")
                   .arg(d->name)
                   .arg(d->size / (1024.0 * 1024.0), 0, 'f', 1)
                   .arg(maxSectionBytes() / (1024.0 * 1024.0), 0, 'f', 0);
        return false;
    }
    if (d->pages.isEmpty()) {
        *why = QStringLiteral("section %1 has no page").arg(d->name);
        return false;
    }
    // The decompressor is given the *page allocation* as its bound, not the
    // section size: a compressed page legitimately produces more bytes than
    // the section keeps (a 1 055-byte page expands to 29 696 bytes on a real
    // file whose CLASSES section declares 1 232), and a final back-reference
    // may overrun the declared size. LibreDWG allocates num_pages *
    // max_decomp_size; the bytes past `size` are dropped below.
    const qint64 cap = std::max<qint64>(
                           qint64(d->pages.size()) * qint64(d->maxDecomp),
                           qint64(d->size)) +
                       1024;
    if (cap > maxSectionBytes() + 1024) {
        *why = QStringLiteral("section %1 needs a %2 Mo page buffer, above the "
                              "%3 Mo a single section may take")
                   .arg(d->name)
                   .arg(cap / (1024.0 * 1024.0), 0, 'f', 1)
                   .arg(maxSectionBytes() / (1024.0 * 1024.0), 0, 'f', 0);
        return false;
    }
    out->resize(int(cap));
    unsigned char* dst = reinterpret_cast<unsigned char*>(out->data());
    for (const R2004PageRef& page : d->pages) {
        if (!m_sections.contains(page.number)) {
            *why = QStringLiteral("section %1 needs page %2, which the "
                                  "Section Page Map does not hold")
                       .arg(d->name)
                       .arg(page.number);
            return false;
        }
        const R2004SectionRef ref = m_sections.value(page.number);
        QByteArray raw;
        if (!readAt(ref.address, 32, &raw)) {
            *why = QStringLiteral("section %1 page %2 header at %3 is outside "
                                  "the file")
                       .arg(d->name)
                       .arg(page.number)
                       .arg(ref.address);
            return false;
        }
        const quint32 mask = kR2004PageMask ^ quint32(ref.address);
        quint32 words[8];
        for (int k = 0; k < 8; ++k) {
            const quint32 w = quint32(quint8(raw.at(k * 4))) |
                              (quint32(quint8(raw.at(k * 4 + 1))) << 8) |
                              (quint32(quint8(raw.at(k * 4 + 2))) << 16) |
                              (quint32(quint8(raw.at(k * 4 + 3))) << 24);
            words[k] = w ^ mask;
        }
        const quint32 pageType = words[0];
        const quint32 dataSize = words[2];
        const quint32 pageSize = words[3];
        const quint64 dstOffset = words[4];
        const quint32 dataCrc = words[7];
        if (pageType != kR2004PageType) {
            *why = QStringLiteral("section %1 page %2 at %3 has page type "
                                  "0x%4 instead of 0x%5 (the file is corrupt "
                                  "or uses a container this reader does not "
                                  "know)")
                       .arg(d->name)
                       .arg(page.number)
                       .arg(ref.address)
                       .arg(pageType, 8, 16, QLatin1Char('0'))
                       .arg(kR2004PageType, 8, 16, QLatin1Char('0'));
            return false;
        }
        if (dataSize > 0x2000000u || dstOffset + pageSize > quint64(out->size())) {
            *why = QStringLiteral("section %1 page %2 declares %3 compressed "
                                  "bytes at offset %4 of a %5-byte section")
                       .arg(d->name)
                       .arg(page.number)
                       .arg(dataSize)
                       .arg(dstOffset)
                       .arg(d->size);
            return false;
        }
        QByteArray payload;
        if (!readAt(ref.address + 32, dataSize, &payload)) {
            *why = QStringLiteral("section %1 page %2 payload at %3 (%4 bytes) "
                                  "runs past the end of the file")
                       .arg(d->name)
                       .arg(page.number)
                       .arg(ref.address + 32)
                       .arg(dataSize);
            return false;
        }
        // Integrity: the page header carries the Adler-32 of its own
        // compressed payload. A mismatch is a real corruption, reported as
        // such, not papered over by a partial decode.
        const quint32 crc = sectionChecksum(
            0, reinterpret_cast<const unsigned char*>(payload.constData()),
            dataSize);
        if (crc != dataCrc) {
            *why = QStringLiteral("section %1 page %2 at %3 has CRC 0x%4, "
                                  "computed 0x%5: the page is corrupt")
                       .arg(d->name)
                       .arg(page.number)
                       .arg(ref.address)
                       .arg(dataCrc, 8, 16, QLatin1Char('0'))
                       .arg(crc, 8, 16, QLatin1Char('0'));
            return false;
        }
        if (d->compressed == 2) {
            qint64 produced = 0;
            R2004Inflate inflate(
                reinterpret_cast<const unsigned char*>(payload.constData()),
                dataSize);
            if (!inflate.run(dst, out->size(), qint64(dstOffset), &produced, why)) {
                *why = QStringLiteral("section %1 page %2 at %3: %4")
                           .arg(d->name)
                           .arg(page.number)
                           .arg(ref.address)
                           .arg(*why);
                return false;
            }
        } else {
            const qint64 take = std::min<qint64>(payload.size(), pageSize);
            if (qint64(dstOffset) + take > out->size()) {
                *why = QStringLiteral("section %1 page %2 overruns its buffer")
                           .arg(d->name)
                           .arg(page.number);
                return false;
            }
            std::memcpy(dst + dstOffset, payload.constData(), size_t(take));
        }
    }
    out->resize(int(d->size));
    return true;
}

// ---------------------------------------------------------------------------
// R2007 (AC1021-AC1023) container: the same section map, in Reed-Solomon pages
//
// R2007 keeps the sectioned layout — a file header, a page map, a section map
// and named sections made of fixed-size data pages — but every system page is
// a Reed-Solomon (255,239) code word and every data page a (255,251) one, both
// optionally compressed with the R2004 LZ77 variant. The parity bytes make a
// page self-correcting: a flipped byte is repaired before the page is used,
// and the reader reports what it repaired instead of trusting the bytes.
// ---------------------------------------------------------------------------
constexpr int kRsN = 255;      // code word length, in bytes
constexpr int kRsFcr = 1;      // the generator's first root is alpha^1
constexpr int kRsMaxParity = 16;

// One GF(2^8) Reed-Solomon code. The system pages carry 16 parity bytes over
// x^8+x^6+x^5+x^3+1 (8 repairs per code word), the data pages 4 parity bytes
// over x^8+x^4+x^3+x^2+1 (2 repairs). Textbook decoding — syndromes,
// Berlekamp-Massey, Chien search, Forney — the same algorithm LibreDWG 0.15
// implements in src/reedsolomon.c, which is the only published decoder for
// these pages; the byte order of a code word is data[0..k-1] then parity, and
// byte i is the coefficient of X^i.
class RsCode {
public:
    RsCode() = default;
    RsCode(quint32 poly, int nroots) : m_poly(poly), m_nroots(nroots) { build(); }

    // Decodes one 255-byte code word in place and returns the number of
    // repaired bytes, 0 when the word was already valid, -1 when it is beyond
    // repair (the word is left untouched in that case).
    int decode(unsigned char* blk, bool fix) const
    {
        const int np = m_nroots;
        const int t = np / 2;
        unsigned char syn[kRsMaxParity] = {};
        unsigned char lambda[kRsMaxParity + 1] = {};
        unsigned char prev[kRsMaxParity + 1] = {};
        unsigned char omega[kRsMaxParity] = {};
        int pos[kRsMaxParity] = {};
        unsigned char val[kRsMaxParity] = {};
        bool hasError = false;
        for (int j = 0; j < np; ++j) {
            unsigned char s = 0;
            for (int i = kRsN - 1; i >= 0; --i)
                s = quint8(mul(s, m_exp[(kRsFcr + j) % kRsN]) ^ blk[i]);
            syn[j] = s;
            hasError = hasError || s != 0;
        }
        if (!hasError)
            return 0;
        if (!fix)
            return -1;
        lambda[0] = 1;
        prev[0] = 1;
        int len = 0;
        int shift = 1;
        unsigned char prevD = 1;
        for (int r = 0; r < np; ++r) {
            unsigned char d = syn[r];
            for (int i = 1; i <= len; ++i)
                d ^= mul(lambda[i], syn[r - i]);
            if (!d) {
                ++shift;
                continue;
            }
            unsigned char saved[kRsMaxParity + 1] = {};
            std::memcpy(saved, lambda, sizeof(saved));
            const unsigned char f = mul(d, inv(prevD));
            for (int i = 0; i + shift <= np; ++i)
                lambda[i + shift] ^= mul(f, prev[i]);
            if (2 * len <= r) {
                std::memcpy(prev, saved, sizeof(prev));
                prevD = d;
                len = r + 1 - len;
                shift = 1;
            } else {
                ++shift;
            }
        }
        if (len > t)
            return -1;
        int deg = 0;
        for (int i = 0; i <= np; ++i)
            if (lambda[i])
                deg = i;
        if (deg != len)
            return -1;
        // Chien search: lambda(alpha^-p) == 0 puts an error at byte p.
        int nerr = 0;
        for (int i = 0; i < kRsN; ++i) {
            if (!evaluate(lambda, len + 1, m_exp[(kRsN - i) % kRsN])) {
                if (nerr >= t)
                    return -1;
                pos[nerr++] = i;
            }
        }
        if (nerr != len)
            return -1; // a root outside the field: more errors than we repair
        for (int i = 0; i < np; ++i) {
            unsigned char o = 0;
            for (int j = 0; j <= i && j <= len; ++j)
                o ^= mul(lambda[j], syn[i - j]);
            omega[i] = o;
        }
        for (int i = 0; i < nerr; ++i) {
            const unsigned char xinv = m_exp[(kRsN - pos[i]) % kRsN];
            const unsigned char xinv2 = mul(xinv, xinv);
            unsigned char num = evaluate(omega, np, xinv);
            unsigned char den = 0;
            unsigned char xp = 1;
            for (int j = 1; j <= len; j += 2) {
                den ^= mul(lambda[j], xp);
                xp = mul(xp, xinv2);
            }
            if (!den)
                return -1;
            num = mul(num, m_exp[((kRsN + 1 - kRsFcr) * pos[i]) % kRsN]);
            val[i] = mul(num, inv(den));
        }
        for (int i = 0; i < nerr; ++i)
            blk[pos[i]] ^= val[i];
        // A decoder can "repair" a block into another valid code word; the
        // syndromes are recomputed on the repaired bytes to refuse that.
        for (int j = 0; j < np; ++j) {
            unsigned char s = 0;
            for (int i = kRsN - 1; i >= 0; --i)
                s = quint8(mul(s, m_exp[(kRsFcr + j) % kRsN]) ^ blk[i]);
            if (s) {
                for (int i = 0; i < nerr; ++i)
                    blk[pos[i]] ^= val[i]; // undo
                return -1;
            }
        }
        return nerr;
    }

private:
    void build()
    {
        unsigned x = 1;
        for (int i = 0; i < kRsN; ++i) {
            m_exp[i] = quint8(x);
            m_log[x] = quint8(i);
            x <<= 1;
            if (x & 0x100)
                x ^= m_poly;
        }
        for (int i = kRsN; i < 2 * kRsN; ++i)
            m_exp[i] = m_exp[i - kRsN];
    }

    quint8 mul(quint8 a, quint8 b) const
    {
        return (a && b) ? m_exp[int(m_log[a]) + int(m_log[b])] : quint8(0);
    }

    quint8 inv(quint8 a) const { return m_exp[kRsN - int(m_log[a])]; }

    // Horner, lowest degree first.
    quint8 evaluate(const unsigned char* p, int len, quint8 x) const
    {
        quint8 r = 0;
        for (int i = len - 1; i >= 0; --i)
            r = quint8(mul(r, x) ^ p[i]);
        return r;
    }

    quint32 m_poly = 0x11du;
    int m_nroots = 4;
    quint8 m_exp[2 * kRsN] = {};
    quint8 m_log[kRsN + 1] = {};
};

// De-interleaves and decodes one page: `blockCount` code words whose byte j of
// block i sits at `src[i + j * blockCount]`, returned as their `dataSize`-byte
// payloads back to back. The parity is only present when the page holds all
// 255 bytes of every code word; a short page is de-interleaved uncorrected
// (LibreDWG decode_rs).
QByteArray decodeRs(const unsigned char* src, qint64 srcSize, int blockCount,
                    int dataSize, int* corrected, int* uncorrectable)
{
    if (blockCount <= 0 || dataSize <= 0 ||
        qint64(blockCount) * dataSize > srcSize)
        return QByteArray();
    const bool hasParity = qint64(blockCount) * kRsN <= srcSize;
    static const RsCode systemCode(0x169u, 16);
    static const RsCode dataCode(0x11du, 4);
    QByteArray out(blockCount * dataSize, '\0');
    unsigned char* dst = reinterpret_cast<unsigned char*>(out.data());
    for (int i = 0; i < blockCount; ++i) {
        if (hasParity && (dataSize == 239 || dataSize == 251)) {
            unsigned char blk[kRsN];
            for (int j = 0; j < kRsN; ++j)
                blk[j] = src[i + qint64(j) * blockCount];
            const int err = dataSize == 239 ? systemCode.decode(blk, true)
                                            : dataCode.decode(blk, true);
            if (err > 0)
                *corrected += err;
            else if (err < 0)
                ++*uncorrectable;
            std::memcpy(dst, blk, size_t(dataSize));
        } else {
            for (int j = 0; j < dataSize; ++j)
                dst[j] = src[i + qint64(j) * blockCount];
        }
        dst += dataSize;
    }
    return out;
}

// Literal runs of the R2007 compressor are stored byte-PERMUTED (spec 5.0
// page 30): short runs are written so that the decoder reverses 2- and 3-byte
// groups and swaps the halves of a 16-byte group. This is the one place the
// R2007 stream differs from the R2004 one, whose literals are copied verbatim
// (decode.c copy_bytes), and getting it wrong yields a plausible-looking header
// with its bytes swapped in pairs — which is exactly what a first reading gave.
void copyCompressedBytes(unsigned char*& dst, const unsigned char* srcIn,
                         int length)
{
    // `src` is captured by reference on purpose: the 32-byte loop below advances
    // it, and the tail case copies from where that loop stopped.
    const unsigned char* src = srcIn;
    const auto copyN = [&dst, &src](int n, int offset) {
        std::memcpy(dst, src + offset, size_t(n));
        dst += n;
    };
    const auto copy2 = [&dst, &src](int offset) {
        dst[0] = src[offset + 1];
        dst[1] = src[offset];
        dst += 2;
    };
    const auto copy3 = [&dst, &src](int offset) {
        dst[0] = src[offset + 2];
        dst[1] = src[offset + 1];
        dst[2] = src[offset];
        dst += 3;
    };
    const auto copy16 = [&dst, &src](int offset) {
        std::memcpy(dst, src + offset + 8, 8);
        std::memcpy(dst + 8, src + offset, 8);
        dst += 16;
    };
    while (length >= 32) {
        copy16(16);
        copy16(0);
        src += 32;
        length -= 32;
    }
    switch (length) {
    case 0:
        break;
    case 1: copyN(1, 0); break;
    case 2: copy2(0); break;
    case 3: copy3(0); break;
    case 4: copyN(4, 0); break;
    case 5: copyN(1, 4); copyN(4, 0); break;
    case 6: copyN(1, 5); copyN(4, 1); copyN(1, 0); break;
    case 7: copy2(5); copyN(4, 1); copyN(1, 0); break;
    case 8: copyN(8, 0); break;
    case 9: copyN(1, 8); copyN(8, 0); break;
    case 10: copyN(1, 9); copyN(8, 1); copyN(1, 0); break;
    case 11: copy2(9); copyN(8, 1); copyN(1, 0); break;
    case 12: copyN(4, 8); copyN(8, 0); break;
    case 13: copyN(1, 12); copyN(4, 8); copyN(8, 0); break;
    case 14: copyN(1, 13); copyN(4, 9); copyN(8, 1); copyN(1, 0); break;
    case 15: copy2(13); copyN(4, 9); copyN(8, 1); copyN(1, 0); break;
    case 16: copy16(0); break;
    case 17: copyN(8, 9); copyN(1, 8); copyN(8, 0); break;
    case 18: copyN(1, 17); copy16(1); copyN(1, 0); break;
    case 19: copy3(16); copy16(0); break;
    case 20: copyN(4, 16); copy16(0); break;
    case 21: copyN(1, 20); copyN(4, 16); copy16(0); break;
    case 22: copy2(20); copyN(4, 16); copy16(0); break;
    case 23: copy3(20); copyN(4, 16); copy16(0); break;
    case 24: copyN(8, 16); copy16(0); break;
    case 25: copyN(8, 17); copyN(1, 16); copy16(0); break;
    case 26: copyN(1, 25); copyN(8, 17); copyN(1, 16); copy16(0); break;
    case 27: copy2(25); copyN(8, 17); copyN(1, 16); copy16(0); break;
    case 28: copyN(4, 24); copyN(8, 16); copy16(0); break;
    case 29: copyN(1, 28); copyN(4, 24); copyN(8, 16); copy16(0); break;
    case 30: copy2(28); copyN(4, 24); copyN(8, 16); copy16(0); break;
    case 31: copyN(1, 30); copyN(4, 26); copyN(8, 18); copy16(2); copy2(0); break;
    default:
        copyN(length, 0);
        break;
    }
}

// The R2007 compressor: the same LZ77 family as the R2004 section pages, but a
// stream may open on a back-reference instead of a literal run (LibreDWG
// decompress_r2007, spec 5.1 — the 0x20..0x2f opening opcode). That is the one
// place the two variants differ, and R2004Inflate refuses such a page, so the
// R2007 pages get their own decoder rather than a guess.
class R2007Inflate {
public:
    R2007Inflate(const unsigned char* src, qint64 size) : m_src(src), m_size(size)
    {
    }

    bool run(unsigned char* dst, qint64 cap, qint64 startOffset, qint64* produced,
             QString* why)
    {
        m_dst = dst;
        m_cap = cap;
        m_pos = startOffset;
        m_start = startOffset;
        if (!dst || cap <= 0 || m_size < 2) {
            *why = QStringLiteral("compressed page is %1 bytes for a %2-byte "
                                  "buffer")
                       .arg(m_size)
                       .arg(cap);
            return false;
        }
        quint8 opcode = rc();
        quint32 length = 0;
        quint32 offset = 0;
        if ((opcode & 0xf0) == 0x20) {
            // The stream opens on a back-reference: two bytes are skipped and
            // the run length sits in the low three bits of the next byte.
            rc();
            rc();
            length = quint32(rc() & 0x07);
            if (!length || m_overrun) {
                *why = QStringLiteral("the page opens on a zero-length "
                                      "back-reference");
                return false;
            }
        }
        while (m_srcPos < m_size) {
            if (length == 0) {
                if (!literalLength(opcode, &length))
                    return false;
            }
            if (m_pos + qint64(length) > m_cap ||
                m_srcPos + qint64(length) > m_size) {
                *why = QStringLiteral("literal run of %1 bytes overruns the "
                                      "page (%2/%3)")
                           .arg(length)
                           .arg(m_pos)
                           .arg(m_cap);
                return false;
            }
            unsigned char* out = m_dst + m_pos;
            const unsigned char* in = m_src + m_srcPos;
            copyCompressedBytes(out, in, int(length));
            m_pos += length;
            m_srcPos += length;
            length = 0;
            if (m_srcPos >= m_size)
                break;
            opcode = rc();
            if (!instructions(&opcode, &offset, &length))
                return false;
            while (true) {
                if (m_pos + qint64(length) > m_cap) {
                    *why = QStringLiteral("back-reference of %1 bytes overruns "
                                          "the %2-byte page buffer")
                               .arg(length)
                               .arg(m_cap);
                    return false;
                }
                if (offset == 0 || offset > quint32(m_pos - m_start)) {
                    *why = QStringLiteral("back-reference offset %1 underflows "
                                          "the page")
                               .arg(offset);
                    return false;
                }
                for (quint32 i = 0; i < length; ++i)
                    m_dst[m_pos + i] = m_dst[m_pos + i - offset];
                m_pos += length;
                length = opcode & 7;
                if (length != 0 || m_srcPos >= m_size)
                    break;
                opcode = rc();
                if ((opcode >> 4) == 0)
                    break;
                if ((opcode >> 4) == 0x0f)
                    opcode &= 0xf;
                if (!instructions(&opcode, &offset, &length))
                    return false;
            }
        }
        *produced = m_pos - m_start;
        return true;
    }

private:
    quint8 rc()
    {
        if (m_srcPos >= m_size) {
            m_overrun = true;
            return 0;
        }
        return m_src[m_srcPos++];
    }

    // A literal run is announced by its length minus eight.
    bool literalLength(quint8 opcode, quint32* length)
    {
        quint32 value = quint32(opcode) + 8;
        if (value == 0x17) {
            quint32 n = rc();
            value += n;
            if (n == 0xff) {
                do {
                    n = quint32(rc()) | (quint32(rc()) << 8);
                    if (m_overrun)
                        return false;
                    value += n;
                } while (n == 0xffff);
            }
        }
        *length = value;
        return !m_overrun;
    }

    // A back-reference: length and distance, packed four ways.
    bool instructions(quint8* opcode, quint32* offset, quint32* length)
    {
        switch (*opcode >> 4) {
        case 0:
            *length = quint32(*opcode & 0xf) + 0x13;
            *offset = rc();
            *opcode = rc();
            *length += quint32((*opcode >> 3) & 0x10);
            *offset = quint32((*opcode & 0x78) << 5) + 1 + *offset;
            break;
        case 1:
            *length = quint32(*opcode & 0xf) + 3;
            *offset = rc();
            *opcode = rc();
            *offset = quint32((*opcode & 0xf8) << 5) + 1 + *offset;
            break;
        case 2: {
            *offset = rc();
            *offset = (quint32(rc()) << 8 & 0xff00) | *offset;
            *length = quint32(*opcode & 7);
            if ((*opcode & 8) == 0) {
                *opcode = rc();
                *length = quint32(*opcode & 0xf8) + *length;
            } else {
                ++(*offset);
                *length = (quint32(rc()) << 3) + *length;
                *opcode = rc();
                *length = ((quint32(*opcode & 0xf8) << 8) + *length) + 0x100;
            }
            break;
        }
        default:
            *length = quint32(*opcode >> 4);
            *offset = quint32(*opcode & 15);
            *opcode = rc();
            *offset = ((quint32(*opcode & 0xf8) << 1) + *offset) + 1;
            break;
        }
        if (m_overrun) {
            return false;
        }
        return true;
    }

    const unsigned char* m_src = nullptr;
    qint64 m_size = 0;
    qint64 m_srcPos = 0;
    unsigned char* m_dst = nullptr;
    qint64 m_cap = 0;
    qint64 m_pos = 0;
    qint64 m_start = 0;
    bool m_overrun = false;
};

struct R2007SectionPage {
    qint64 offset = 0;     // destination offset inside the section
    qint64 size = 0;       // page size declared by the section map
    qint64 id = 0;         // page id, looked up in the page map
    qint64 uncompSize = 0;
    qint64 compSize = 0;
};

struct R2007Desc {
    QString name;
    qint64 size = 0;       // decompressed section size
    qint64 maxSize = 0;
    qint64 encoded = 0;    // 4 = Reed-Solomon coded, 1 = stored
    QVector<R2007SectionPage> pages;
};

// On-disk size of a Reed-Solomon coded data page holding `compSize` payload
// bytes: 251-byte blocks expanded to 255, then padded to 32 (LibreDWG
// page_size_if_rs_coded). This is what tells a coded page from a stored one,
// the section header's `encoded` field not being reliable enough to decide.
qint64 r2007RsCodedSize(qint64 compSize)
{
    const qint64 pesize = (compSize + 7) & ~qint64(7);
    const qint64 blocks = (pesize + 250) / 251;
    return (blocks * kRsN + 31) & ~qint64(31);
}

class R2007Container {
public:
    bool open(const QString& path, QString* why);
    int find(const QString& name) const
    {
        for (int i = 0; i < m_descs.size(); ++i)
            if (m_descs.at(i).name == name)
                return i;
        return -1;
    }
    const R2007Desc* desc(int index) const
    {
        return index >= 0 && index < m_descs.size() ? &m_descs.at(index) : nullptr;
    }
    // Decompresses one named section, page by page, straight from the file.
    bool readSection(int index, QByteArray* out, QString* why);
    QStringList noteList() const { return m_notes; }
    // The Reed-Solomon verdict, read AFTER the sections have been decompressed:
    // the pages only pass through the decoder in readSection, so a note built
    // while opening the container would always claim zero repairs.
    QStringList rsSummary() const
    {
        QStringList out;
        out << QStringLiteral("%1 bytes repaired by the Reed-Solomon parity, "
                              "%2 code words beyond repair")
                   .arg(m_corrected)
                   .arg(m_uncorrectable);
        if (m_uncorrectable > 0)
            out << QStringLiteral("%1 code words of this file are beyond "
                                  "repair: the pages are corrupt and the reading "
                                  "that follows may be wrong")
                       .arg(m_uncorrectable);
        return out;
    }
    int sectionCount() const { return m_descs.size(); }

private:
    bool readAt(qint64 offset, qint64 length, QByteArray* out);
    bool systemPage(qint64 address, qint64 sizeComp, qint64 sizeUncomp,
                    qint64 repeat, QByteArray* out, QString* why);
    bool dataPage(qint64 address, qint64 rsSize, qint64 compSize,
                  qint64 uncompSize, unsigned char* dst, qint64 cap, QString* why);

    QFile m_file;
    qint64 m_fileSize = 0;
    QHash<qint64, QPair<qint64, qint64>> m_pageMap; // id -> (offset, size)
    QVector<R2007Desc> m_descs;
    QStringList m_notes;
    int m_corrected = 0;      // bytes repaired by the parity
    int m_uncorrectable = 0;  // code words beyond repair
};

bool R2007Container::readAt(qint64 offset, qint64 length, QByteArray* out)
{
    if (offset < 0 || length < 0 || offset + length > m_fileSize)
        return false;
    if (!m_file.seek(offset))
        return false;
    *out = m_file.read(length);
    return out->size() == length;
}

bool R2007Container::systemPage(qint64 address, qint64 sizeComp,
                                qint64 sizeUncomp, qint64 repeat,
                                QByteArray* out, QString* why)
{
    if (sizeComp <= 0 || sizeUncomp <= 0 || repeat <= 0 || repeat > 1024) {
        *why = QStringLiteral("system page at %1 declares %2/%3 bytes x%4")
                   .arg(address)
                   .arg(sizeComp)
                   .arg(sizeUncomp)
                   .arg(repeat);
        return false;
    }
    const qint64 pesize = ((sizeComp + 7) & ~qint64(7)) * repeat;
    const qint64 blockCount = (pesize + 238) / 239;
    const qint64 pageSize = (blockCount * kRsN + 7) & ~qint64(7);
    if (blockCount > 100000 || pageSize > m_fileSize) {
        *why = QStringLiteral("system page at %1 needs %2 bytes of Reed-Solomon "
                              "blocks, more than the file holds")
                   .arg(address)
                   .arg(pageSize);
        return false;
    }
    QByteArray raw;
    if (!readAt(address, pageSize, &raw)) {
        *why = QStringLiteral("system page at %1 (%2 bytes) runs past the end "
                              "of the file")
                   .arg(address)
                   .arg(pageSize);
        return false;
    }
    const QByteArray data = decodeRs(
        reinterpret_cast<const unsigned char*>(raw.constData()), raw.size(),
        int(blockCount), 239, &m_corrected, &m_uncorrectable);
    if (data.isEmpty()) {
        *why = QStringLiteral("system page at %1 could not be de-interleaved")
                   .arg(address);
        return false;
    }
    if (sizeComp < sizeUncomp) {
        const qint64 srcLen = std::min<qint64>(data.size(), sizeComp);
        R2007Inflate inflate(
            reinterpret_cast<const unsigned char*>(data.constData()), srcLen);
        out->resize(int(sizeUncomp));
        QString inner;
        qint64 produced = 0;
        if (!inflate.run(reinterpret_cast<unsigned char*>(out->data()),
                         sizeUncomp, 0, &produced, &inner)) {
            *why = QStringLiteral("system page at %1 does not decompress: %2")
                       .arg(address)
                       .arg(inner);
            return false;
        }
    } else {
        *out = data.left(int(sizeUncomp));
    }
    return true;
}

bool R2007Container::dataPage(qint64 address, qint64 rsSize, qint64 compSize,
                              qint64 uncompSize, unsigned char* dst, qint64 cap,
                              QString* why)
{
    if (rsSize <= 0 || rsSize > m_fileSize || compSize <= 0 || uncompSize <= 0) {
        *why = QStringLiteral("data page at %1 declares %2 on-disk bytes for "
                              "%3/%4 payload bytes")
                   .arg(address)
                   .arg(rsSize)
                   .arg(compSize)
                   .arg(uncompSize);
        return false;
    }
    const qint64 pesize = (compSize + 7) & ~qint64(7);
    const qint64 blockCount = (pesize + 250) / 251;
    if (blockCount > 100000) {
        *why = QStringLiteral("data page at %1 needs %2 code words")
                   .arg(address)
                   .arg(blockCount);
        return false;
    }
    QByteArray raw;
    if (!readAt(address, rsSize, &raw)) {
        *why = QStringLiteral("data page at %1 (%2 bytes) runs past the end of "
                              "the file")
                   .arg(address)
                   .arg(rsSize);
        return false;
    }
    const QByteArray data = decodeRs(
        reinterpret_cast<const unsigned char*>(raw.constData()), raw.size(),
        int(blockCount), 251, &m_corrected, &m_uncorrectable);
    if (data.isEmpty()) {
        *why = QStringLiteral("data page at %1 could not be de-interleaved")
                   .arg(address);
        return false;
    }
    if (compSize < uncompSize) {
        R2007Inflate inflate(
            reinterpret_cast<const unsigned char*>(data.constData()),
            std::min<qint64>(data.size(), compSize));
        QString inner;
        qint64 produced = 0;
        if (!inflate.run(dst, cap, 0, &produced, &inner)) {
            *why = QStringLiteral("data page at %1 does not decompress: %2")
                       .arg(address)
                       .arg(inner);
            return false;
        }
    } else {
        if (uncompSize > qint64(data.size()) || uncompSize > cap) {
            *why = QStringLiteral("data page at %1 yields %2 bytes where the "
                                  "buffer holds %3")
                       .arg(address)
                       .arg(uncompSize)
                       .arg(cap);
            return false;
        }
        std::memcpy(dst, data.constData(), size_t(uncompSize));
    }
    return true;
}

bool R2007Container::open(const QString& path, QString* why)
{
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::ReadOnly)) {
        *why = QStringLiteral("cannot open the file");
        return false;
    }
    m_fileSize = m_file.size();
    // The file header: 0x3d8 bytes at 0x80, three (255,239) code words holding
    // 32 bytes of framing and the compressed header behind them.
    QByteArray raw;
    if (!readAt(0x80, 0x3d8, &raw)) {
        *why = QStringLiteral("the file is too short to hold the R2007 header");
        return false;
    }
    const QByteArray header = decodeRs(
        reinterpret_cast<const unsigned char*>(raw.constData()), raw.size(), 3,
        239, &m_corrected, &m_uncorrectable);
    if (header.size() < 32 + 272) {
        *why = QStringLiteral("the R2007 file header could not be decoded");
        return false;
    }
    const auto* h = reinterpret_cast<const unsigned char*>(header.constData());
    const qint32 comprLen = qint32(quint32(h[24]) | (quint32(h[25]) << 8) |
                                   (quint32(h[26]) << 16) |
                                   (quint32(h[27]) << 24));
    // The decompressed header is a run of 34 int64 fields (LibreDWG
    // Dwg_R2007_Header); the ones this reader needs are named below by index.
    QByteArray fields(272, '\0');
    if (comprLen > 0) {
        R2007Inflate inflate(h + 32,
                             std::min<qint64>(comprLen, header.size() - 32));
        QString inner;
        qint64 produced = 0;
        if (!inflate.run(reinterpret_cast<unsigned char*>(fields.data()),
                         fields.size(), 0, &produced, &inner)) {
            *why = QStringLiteral("the R2007 file header does not decompress: %1")
                       .arg(inner);
            return false;
        }
    } else {
        std::memcpy(fields.data(), h + 32, size_t(fields.size()));
    }
    const auto i64 = [&fields](int index) {
        const auto* p =
            reinterpret_cast<const unsigned char*>(fields.constData()) + index * 8;
        qint64 v = 0;
        for (int k = 7; k >= 0; --k)
            v = (v << 8) | qint64(p[k]);
        return v;
    };
    const qint64 fileSize = i64(1);
    const qint64 pagesMapCorrection = i64(3);
    const qint64 pagesMapOffset = i64(7);
    const qint64 pagesMapSizeComp = i64(10);
    const qint64 pagesMapSizeUncomp = i64(11);
    const qint64 numSections = i64(20);
    const qint64 sectionsMapSizeComp = i64(22);
    const qint64 sectionsMapId = i64(24);
    const qint64 sectionsMapSizeUncomp = i64(25);
    const qint64 sectionsMapCorrection = i64(27);
    if (fileSize <= 0 || pagesMapOffset < 0 || pagesMapSizeComp <= 0 ||
        pagesMapSizeUncomp < pagesMapSizeComp || numSections <= 0 ||
        numSections > 4096 || sectionsMapSizeComp <= 0 ||
        sectionsMapSizeUncomp < sectionsMapSizeComp) {
        *why = QStringLiteral("the R2007 file header is inconsistent (file %1 "
                              "bytes, page map %2/%3 at %4, %5 sections)")
                   .arg(fileSize)
                   .arg(pagesMapSizeComp)
                   .arg(pagesMapSizeUncomp)
                   .arg(pagesMapOffset)
                   .arg(numSections);
        return false;
    }
    // The page map lists every page of the file in physical order; its pages
    // start where the map itself sits (LibreDWG read_pages_map: offset 0x480
    // plus the map's own offset field).
    QByteArray pagesMap;
    const qint64 mapBase = 0x480 + pagesMapOffset;
    if (!systemPage(mapBase, pagesMapSizeComp, pagesMapSizeUncomp,
                    pagesMapCorrection, &pagesMap, why))
        return false;
    qint64 offset = mapBase;
    Bits mb(reinterpret_cast<const unsigned char*>(pagesMap.constData()), 0,
            qint64(pagesMap.size()) * 8);
    while (mb.pos() + 128 <= mb.end() && !mb.failed()) {
        const quint64 size = mb.rll();
        const qint64 id = qint64(mb.rll());
        if (mb.failed() || size == 0)
            break;
        // LibreDWG's linear get_page returns the FIRST page carrying an id; a
        // duplicate id (a rewritten file) must not shadow the original.
        if (!m_pageMap.contains(id))
            m_pageMap.insert(id, {offset, qint64(size)});
        offset += qint64(size);
    }
    if (m_pageMap.isEmpty()) {
        *why = QStringLiteral("the R2007 page map holds no page");
        return false;
    }
    if (!m_pageMap.contains(sectionsMapId)) {
        *why = QStringLiteral("the R2007 page map has no page %1 (the section "
                              "map)")
                   .arg(sectionsMapId);
        return false;
    }
    const auto secPage = m_pageMap.value(sectionsMapId);
    QByteArray sectionsMap;
    if (!systemPage(secPage.first, sectionsMapSizeComp, sectionsMapSizeUncomp,
                    sectionsMapCorrection, &sectionsMap, why))
        return false;
    Bits sb(reinterpret_cast<const unsigned char*>(sectionsMap.constData()), 0,
            qint64(sectionsMap.size()) * 8);
    while (sb.pos() + 64 <= sb.end() && !sb.failed() && m_descs.size() < 4096) {
        R2007Desc d;
        d.size = qint64(sb.rll());
        d.maxSize = qint64(sb.rll());
        sb.rll(); // encrypted
        sb.rll(); // hash code
        const qint64 nameLength = qint64(sb.rll());
        sb.rll(); // unknown
        d.encoded = qint64(sb.rll());
        const qint64 numPages = qint64(sb.rll());
        if (sb.failed())
            break;
        if (nameLength < 0 || nameLength > 1024 || (nameLength & 1)) {
            m_notes << QStringLiteral("a section declares a %1-byte name")
                           .arg(nameLength);
            break;
        }
        for (qint64 i = 0; i + 1 < nameLength; i += 2) {
            const quint16 lo = sb.rc();
            const quint16 hi = sb.rc();
            d.name.append(QChar(ushort(lo | (hi << 8))));
        }
        // The stored length counts the terminating UTF-16 NUL.
        while (d.name.endsWith(QChar(0)))
            d.name.chop(1);
        if (numPages > 0 && numPages <= 0xf0000) {
            for (qint64 i = 0; i < numPages; ++i) {
                R2007SectionPage p;
                p.offset = qint64(sb.rll());
                p.size = qint64(sb.rll());
                p.id = qint64(sb.rll());
                p.uncompSize = qint64(sb.rll());
                p.compSize = qint64(sb.rll());
                sb.rll(); // checksum
                sb.rll(); // crc
                if (sb.failed())
                    break;
                d.pages.append(p);
            }
        }
        m_descs.append(d);
        if (sb.pos() >= sb.end())
            break;
    }
    if (m_descs.isEmpty()) {
        *why = QStringLiteral("the R2007 section map holds no section");
        return false;
    }
    m_notes << QStringLiteral("R2007 container (Reed-Solomon pages): %1 pages "
                              "in the page map, %2 sections in the section map")
                   .arg(m_pageMap.size())
                   .arg(m_descs.size());
    return true;
}

bool R2007Container::readSection(int index, QByteArray* out, QString* why)
{
    const R2007Desc* d = desc(index);
    if (!d) {
        *why = QStringLiteral("unknown section");
        return false;
    }
    if (d->size <= 0) {
        *out = QByteArray();
        return true;
    }
    if (d->size > maxSectionBytes()) {
        *why = QStringLiteral("section %1 declares %2 Mo decompressed, above "
                              "the %3 Mo a single section may take (half the "
                              "memory budget, VIKICAD_DWG_MAX_MB to raise it)")
                   .arg(d->name)
                   .arg(d->size / (1024.0 * 1024.0), 0, 'f', 1)
                   .arg(maxSectionBytes() / (1024.0 * 1024.0), 0, 'f', 0);
        return false;
    }
    if (d->pages.isEmpty()) {
        *why = QStringLiteral("section %1 has no page").arg(d->name);
        return false;
    }
    out->resize(int(d->size));
    unsigned char* dst = reinterpret_cast<unsigned char*>(out->data());
    for (const R2007SectionPage& page : d->pages) {
        if (!m_pageMap.contains(page.id)) {
            *why = QStringLiteral("section %1 needs page %2, which the page "
                                  "map does not hold")
                       .arg(d->name)
                       .arg(page.id);
            return false;
        }
        const auto ref = m_pageMap.value(page.id);
        if (page.offset < 0 || page.uncompSize <= 0 ||
            page.offset + page.uncompSize > qint64(out->size())) {
            *why = QStringLiteral("section %1 page %2 writes %3 bytes at %4 of "
                                  "a %5-byte section")
                       .arg(d->name)
                       .arg(page.id)
                       .arg(page.uncompSize)
                       .arg(page.offset)
                       .arg(d->size);
            return false;
        }
        // Reed-Solomon coding is independent of compression, so a stored page
        // can still be coded. The section header's `encoded` field is not
        // trusted; the on-disk page size is what decides (LibreDWG rule).
        if (page.compSize != page.uncompSize ||
            ref.second == r2007RsCodedSize(page.compSize)) {
            if (!dataPage(ref.first, ref.second, page.compSize,
                          page.uncompSize, dst + page.offset,
                          qint64(out->size()) - page.offset, why))
                return false;
        } else {
            QByteArray stored;
            if (!readAt(ref.first, page.uncompSize, &stored)) {
                *why = QStringLiteral("section %1 page %2 (%3 bytes) runs past "
                                      "the end of the file")
                           .arg(d->name)
                           .arg(page.id)
                           .arg(page.uncompSize);
                return false;
            }
            std::memcpy(dst + page.offset, stored.constData(),
                        size_t(page.uncompSize));
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// The reader
// ---------------------------------------------------------------------------
class DwgReader {
public:
    explicit DwgReader(const QString& path) : m_path(path) {}

    DwgNativeResult run();

private:
    // The body of run(), timed by the wrapper above so every verdict (success,
    // named refusal, unsupported generation) carries its wall time.
    DwgNativeResult runImpl();
    struct Section {
        int number = 0;
        quint32 address = 0;
        quint32 size = 0;
    };

    struct Obj {
        int type = 0;
        quint32 size = 0;
        qint64 dataStart = 0;
        qint64 handleStart = 0;
        qint64 dataEnd = 0; // end of the data stream (== handleStart for P1)
        quint64 selfHandle = 0;
        Bits d;
        Bits h;
        Bits s; // R2007+ string stream (inside the object, before the handles)
        bool hasStrings = false;
    };

    struct EntCommon {
        QVector<qint64> dataStarts; // candidate data offsets (EED ambiguity)
        quint64 owner = 0;
        int entmode = 0;
        quint32 numReactors = 0;
        bool nolinks = false;
        int colorIndex = 256;
        int ltypeFlags = 0;
        int plotstyleFlags = 0;
        bool trueColor = false; // R2004+ ENC flag 0x80: the colour is an RGB
        quint32 rgb = 0;
        QString layer;
    };

    bool load();
    // Both sectioned containers (R2004 pages, R2007 Reed-Solomon pages) expose
    // the same surface — find/readSection/desc/noteList — so the section
    // plumbing is written once.
    template <class Container>
    bool loadSectioned(Container& rc);
    bool loadSectionedDispatch();
    void noteModelSpace();
    bool parseHeader();
    void parseClasses();
    bool parseObjectMap();
    void decodeObjects();
    bool openObject(qint64 offset, Obj& o);
    using EntDecoder = bool (DwgReader::*)(Obj&, EntCommon&);
    // Own handle, EED list, string stream (R2007+) and data window of an object
    // of the sectioned families; from 2010 on openObject has already read the
    // size and the handle-stream size, before the type.
    bool openSectionedObject(Obj& o, const char* what);
    bool readObjectCommon(Obj& o);
    bool entityPrologue(Obj& o, EntCommon& e);
    bool openEntityAt(Obj& o, EntCommon& e, qint64 dataStart);
    bool decodeEntityAuto(Obj& o, EntCommon& e, EntDecoder fn);
    void skipEed(Bits& d);
    quint64 resolveHandle(const Handle& h, quint64 self) const;

    QJsonObject buildReport(const QString& version) const;
    QString typeName(int type) const;
    QString decodeText(const QByteArray& raw) const;
    QByteArray readRawString(Bits& d) const;
    QString readString(Bits& d) const;
    QString readTU(Bits& d) const;
    // Palier P2: from R2007 on, an object keeps its strings in a third stream
    // at the end of its data window, encoded in UTF-16 (TU) instead of the
    // drawing codepage. `readStringObj` picks the right stream by generation.
    QString readStringObj(Obj& o) const;
    void setupStringStream(Obj& o);
    void skipEedList(Bits& d);

    bool decodeLine(Obj& o, EntCommon& e);
    bool decodePoint(Obj& o, EntCommon& e);
    bool decodeCircle(Obj& o, EntCommon& e);
    bool decodeArc(Obj& o, EntCommon& e);
    bool decodeEllipse(Obj& o, EntCommon& e);
    bool decodeLwPolyline(Obj& o, EntCommon& e);
    bool decodePolyline2D(Obj& o, EntCommon& e);
    bool decodeVertex2D(Obj& o);
    bool decodeVertex2DWrapper(Obj& o, EntCommon& e);
    bool decodeSolidLikeWrapper(Obj& o, EntCommon& e);
    bool decodeTextEntity(Obj& o, EntCommon& e);
    bool decodeMText(Obj& o, EntCommon& e);
    bool decodeSpline(Obj& o, EntCommon& e);
    bool decodeInsert(Obj& o, EntCommon& e);
    // The pure parse of an INSERT: resolves the block header and the geometry
    // without touching the document. `decodeInsert` places the entity,
    // `probeInsert` only records the referenced block name.
    struct InsertData {
        QString blockName;
        Vec2d position;
        double rotation = 0.0;
        double scaleX = 1.0;
        double scaleY = 1.0;
    };
    bool parseInsert(Obj& o, EntCommon& e, InsertData& out);
    bool probeInsert(Obj& o, EntCommon& e);
    // Palier P2 block policy, decided BEFORE any geometry is materialised:
    // learn which named definitions an INSERT references and count the
    // block-owned entities that would be instantiated. Past the ceiling the
    // reader refuses by name instead of rendering a partial drawing.
    bool blockOwnedEntity(Obj& o, EntCommon& e, QString& ownerName);
    void prepareBlockInstantiation();
    bool decodeAttrib(Obj& o, EntCommon& e, bool isDef);
    bool decodeAttribWrapper(Obj& o, EntCommon& e);
    bool decodeAttDefWrapper(Obj& o, EntCommon& e);
    bool decodeHatch(Obj& o, EntCommon& e);
    bool decodeXLine(Obj& o, EntCommon& e);
    bool decodeSolidLike(Obj& o, const QString& name);

    bool decodeLayer(Obj& o);
    bool readLayerAt(Obj& o, qint64 start, QString& name, int& flag0, int& aci,
                     qint64& endBit) const;
    bool readBlockHeaderAt(Obj& o, qint64 start, QString& name, P3& base,
                           qint64& endBit) const;
    bool decodeTableNameOnly(Obj& o);
    bool decodeBlockHeader(Obj& o);

    void emitPendingPolyline();
    void place(std::unique_ptr<Entity> e, const EntCommon& common,
               const QString& type);

    QString m_path;
    QByteArray m_bytes;
    const unsigned char* m_data = nullptr;
    qint64 m_sizeBits = 0;
    int m_codepage = 30;
    int m_sections = 0;
    Section m_sec[6];
    // Palier P2: the sectioned container (AC1018 -> AC1032) is read page by
    // page; m_bytes then holds the decompressed AcDb:AcDbObjects section.
    // Palier P3 adds the Reed-Solomon pages of R2007 (AC1021-AC1023): same
    // objects, same handles section, different page coding.
    bool m_r2004 = false;     // sectioned container, either page coding
    bool m_r2007 = false;     // AC1021-AC1023: Reed-Solomon pages, R2007 header
    bool m_is2010 = false;    // 2010+ object header (handle-stream size + BOT)
    bool m_is2013 = false;    // AC1027/AC1032: the R2013 object fields
    QString m_version;
    quint8 m_maintVersion = 0;
    R2004Container m_rc;
    R2007Container m_rc7;
    QByteArray m_classesBytes;
    QByteArray m_handlesBytes;
    int m_tableObjects = 0;               // LAYER/STYLE/LTYPE/BLOCK_HEADER records
    int m_mergedObjects = 0;              // VERTEX_2D/SEQEND taken into a polyline
    int m_blockOwned = 0;                 // entities owned by a block, counted
    QHash<QString, int> m_blockOwnedTypes; // …and per type
    // Palier P2 block instantiation (décision de Lex, 2026-12-12): the named
    // definitions an INSERT references, the entities that will be materialised
    // and the ceiling verdict, all known before the first block entity decodes.
    QSet<QString> m_referencedBlocks;
    int m_blockToInstantiate = 0;
    int m_blockCeiling = blockInstantiationCeiling();
    QString m_insertProbeName;
    QStringList m_containerNotes;
    // A refusal the reader must state itself (corrupt page, unsupported
    // container) rather than let the fallback chain answer instead.
    bool m_namedRefusal = false;
    QString m_refusal;
    QString m_containerFailure;
    // Object-generation switches for the R2004+ family.
    bool m_strings = false;  // R2007+: strings in a separate UTF-16 stream
    bool m_is2018 = false;    // AC1032: fields added by the 2018 generation
    bool m_hasDsData = false; // R2013+: has_ds_data bit in the common data
    QVector<QPair<quint64, qint64>> m_objMap; // handle, absolute file offset
    QHash<int, QString> m_classes;            // (type - 500) -> DXF name
    QHash<int, int> m_classKind;              // (type - 500) -> 0x1f2 / 0x1f3
    QHash<quint64, QString> m_blockNames;     // BLOCK_HEADER handle -> name
    quint64 m_modelSpaceHeader = 0;
    quint64 m_paperSpaceHeader = 0;
    bool m_tooLarge = false;
    // VIKICAD_DWG_TRACE=1 prints the reader's own diagnosis to stderr (the
    // fallback chain otherwise swallows it). Same switch as palier P1's
    // per-object trace.
    bool m_trace = false;
    QHash<quint64, QString> m_layerNames;     // LAYER handle -> name
    NativeBuilder m_b;
    QString m_openReason;
    QStringList m_notes;
};

// ---------------------------------------------------------------------------
// Container
// ---------------------------------------------------------------------------
bool DwgReader::load()
{
    if (m_r2004)
        return loadSectionedDispatch();
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly)) {
        m_notes << QStringLiteral("cannot open the file");
        return false;
    }
    if (f.size() < 0x100) {
        m_notes << QStringLiteral("file too short to hold an R2000 header");
        return false;
    }
    // Palier P1 holds the whole file and its object map in memory: measured
    // 460 Mo RSS for a 75 Mo drawing, 8,2 Go and a refusal after 113 s on a
    // 520 Mo one. Above this ceiling the reader declines *before* allocating
    // anything, and the dispatch falls through to the historic chain — the
    // streaming object map is palier P2's job, not a silent memory blow-up.
    if (f.size() > kMaxInMemoryBytes) {
        m_tooLarge = true;
        m_notes << QStringLiteral("this DWG is %1 Mo; the native R2000 reader "
                                  "keeps the whole file and its object map in "
                                  "memory and declines above %2 Mo")
                       .arg(f.size() / (1024.0 * 1024.0), 0, 'f', 1)
                       .arg(kMaxInMemoryBytes / (1024.0 * 1024.0), 0, 'f', 0);
        return false;
    }
    m_bytes = f.readAll();
    m_data = reinterpret_cast<const unsigned char*>(m_bytes.constData());
    m_sizeBits = qint64(m_bytes.size()) * 8;
    return true;
}

// Palier P2/P3 container: the compressed (or Reed-Solomon coded) pages are
// read one at a time from the file — the 520 Mo drawings are never loaded
// whole — and only the sections the reader actually needs are decompressed.
// Peak RAM is the object section plus the object map, both bounded by
// docs/DWG_NATIF.md §5.
template <class Container>
bool DwgReader::loadSectioned(Container& rc)
{
    QString why;
    if (!rc.open(m_path, &why)) {
        m_notes << why;
        m_namedRefusal = true;
        m_refusal = QStringLiteral("%1: %2").arg(m_version, why);
        return false;
    }
    m_containerNotes = rc.noteList();
    QStringList unavailable;
    const auto take = [this, &rc, &unavailable](const char* name,
                                                QByteArray* out) -> bool {
        const int idx = rc.find(QString::fromLatin1(name));
        if (idx < 0) {
            unavailable << QString::fromLatin1(name);
            return false;
        }
        QString why;
        if (!rc.readSection(idx, out, &why)) {
            m_containerFailure = QStringLiteral("%1: %2")
                                     .arg(QString::fromLatin1(name), why);
            return false;
        }
        return true;
    };
    // Classes and handles are small (a few Mo); the object section is the one
    // that can be huge, and it is decompressed once, in place.
    if (!take("AcDb:Classes", &m_classesBytes))
        return false;
    if (!take("AcDb:Handles", &m_handlesBytes))
        return false;
    if (!take("AcDb:AcDbObjects", &m_bytes))
        return false;
    if (m_bytes.isEmpty()) {
        m_containerFailure =
            QStringLiteral("AcDb:AcDbObjects decoded to nothing");
        return false;
    }
    m_data = reinterpret_cast<const unsigned char*>(m_bytes.constData());
    m_sizeBits = qint64(m_bytes.size()) * 8;
    if (!unavailable.isEmpty())
        m_containerNotes << QStringLiteral("sections absent, skipped by name: %1")
                                .arg(unavailable.join(QStringLiteral(", ")));
    if (m_r2007) {
        // The parity verdict belongs to the reading that just happened, not to
        // the container's own opening.
        for (const QString& line : m_rc7.rsSummary())
            m_containerNotes << line;
    }
    const auto* objects = rc.desc(rc.find(QStringLiteral("AcDb:AcDbObjects")));
    m_containerNotes << QStringLiteral(
                            "%1 container: %2 sections in the map, %3 bytes of "
                            "objects decompressed in %4 pages")
                            .arg(m_r2007 ? QStringLiteral("R2007 Reed-Solomon")
                                         : QStringLiteral("R2004"))
                            .arg(rc.sectionCount())
                            .arg(objects ? objects->size : 0)
                            .arg(objects ? objects->pages.size() : 0);
    return true;
}

bool DwgReader::loadSectionedDispatch()
{
    return m_r2007 ? loadSectioned(m_rc7) : loadSectioned(m_rc);
}

void DwgReader::noteModelSpace()
{
    m_containerNotes << (m_modelSpaceHeader
                             ? QStringLiteral("model-space block header: %1 "
                                              "(%2 named blocks)")
                                   .arg(m_modelSpaceHeader)
                                   .arg(m_blockNames.size())
                             : QStringLiteral("model-space block header NOT "
                                              "found (%1 named blocks)")
                                   .arg(m_blockNames.size()));
}

bool DwgReader::parseHeader()
{
    if (m_r2004) {
        // The 0x00..0x80 header of a sectioned file is plain (only the block at
        // 0x80 is ciphered). The reader needs two fields from it: the
        // maintenance release and the codepage (irrelevant from R2007 on,
        // where every string is UTF-16, but kept for the messages). R2007
        // keeps the R2000 header layout (dwg version at 0x0c, maintenance at
        // 0x0d, codepage at 0x0e) while 2010+ moved both fields.
        QFile f(m_path);
        if (!f.open(QIODevice::ReadOnly)) {
            m_notes << QStringLiteral("cannot open the file");
            return false;
        }
        const QByteArray head = f.read(0x80);
        if (head.size() < 0x15) {
            m_notes << QStringLiteral("file too short to hold a header");
            return false;
        }
        if (m_r2007) {
            m_maintVersion = quint8(head.at(0x0d));
            m_codepage = int(quint8(head.at(0x0e))) |
                         (int(quint8(head.at(0x0f))) << 8);
            return true;
        }
        m_maintVersion = quint8(head.at(0x0b));
        m_codepage = int(quint8(head.at(0x13))) |
                     (int(quint8(head.at(0x14))) << 8);
        return true;
    }
    Bits b(m_data, 0, m_sizeBits);
    b.seek(6 * 8);
    for (int i = 0; i < 5; ++i)
        b.rc();
    b.rc();  // maintenance release
    b.rc();  // zero / one / three
    b.rl();  // thumbnail address
    b.rc();  // writer's DWG version
    b.rc();  // maintenance version
    m_codepage = b.rs();
    m_sections = int(b.rl());
    if (b.failed())
        return false;
    if (m_sections < 3 || m_sections > 6) {
        m_notes << QStringLiteral("implausible section count %1").arg(m_sections);
        return false;
    }
    if (b.pos() != 0x19 * 8) {
        m_notes << QStringLiteral("section locators do not start at 0x19");
        return false;
    }
    for (int i = 0; i < m_sections; ++i) {
        m_sec[i].number = b.rc();
        m_sec[i].address = b.rl();
        m_sec[i].size = b.rl();
        if (quint64(m_sec[i].address) + m_sec[i].size > quint64(m_bytes.size())) {
            m_notes << QStringLiteral("section %1 points outside the file "
                                      "(%2+%3 > %4)")
                           .arg(i)
                           .arg(m_sec[i].address)
                           .arg(m_sec[i].size)
                           .arg(m_bytes.size());
            return false;
        }
    }
    return !b.failed();
}

void DwgReader::parseClasses()
{
    if (m_r2004) {
        // Palier P2/P3: the CLASSES section of a sectioned file. The section
        // starts with a 16-byte sentinel, then the payload size, an optional
        // handle size (2010 maint > 3 and 2018 only), the string-stream size
        // (R2007+), the maximum class number, two bytes and one bit, then the
        // records. From R2007 on the names live in a section-level UTF-16
        // string stream at the tail, so they are read from a second cursor;
        // R2007 also closes each record with five BL counters that 2010+
        // dropped (LibreDWG read_2007_section_classes).
        static const unsigned char kClassBegin[16] = {
            0x8D, 0xA1, 0xC4, 0xB8, 0xC4, 0xA9, 0xF8, 0xC5,
            0xC0, 0xDC, 0xF4, 0x5F, 0xE7, 0xCF, 0xB6, 0x8A};
        if (m_classesBytes.size() < 40)
            return;
        if (std::memcmp(m_classesBytes.constData(), kClassBegin, 16) != 0) {
            m_notes << QStringLiteral("the CLASSES section does not start "
                                      "with its sentinel");
            return;
        }
        Bits sec(reinterpret_cast<const unsigned char*>(m_classesBytes.constData()),
                 16 * 8, qint64(m_classesBytes.size()) * 8);
        const quint32 payload = sec.rl();
        Q_UNUSED(payload)
        if (!m_r2007) {
            const quint32 handleSize = sec.rl();
            Q_UNUSED(handleSize)
        }
        const quint32 bitsize = sec.rl();
        const quint16 maxNum = sec.bs();
        sec.rc();
        sec.rc();
        sec.bit();
        if (sec.failed() || maxNum < 500 || maxNum > 20000) {
            m_notes << QStringLiteral("the CLASSES section declares %1 as its "
                                      "maximum class number")
                           .arg(maxNum);
            return;
        }
        // Section string stream (LibreDWG section_string_stream): the strings
        // end `bitsize` bits after the 24-byte sentinel+size+hsize block, which
        // is 159 bits for R2007 and 191 for 2010+.
        const qint64 streamTail = qint64(bitsize) + (m_r2007 ? 159 : 191);
        Bits str(reinterpret_cast<const unsigned char*>(m_classesBytes.constData()),
                 streamTail, qint64(m_classesBytes.size()) * 8);
        const quint8 endbit = str.bit();
        if (endbit) {
            Bits sizeBits(
                reinterpret_cast<const unsigned char*>(m_classesBytes.constData()),
                streamTail - 16,
                qint64(m_classesBytes.size()) * 8);
            quint32 dataSize = sizeBits.rc() | (quint32(sizeBits.rc()) << 8);
            qint64 gap = 16;
            if (dataSize & 0x8000) {
                dataSize &= 0x7fff;
                Bits hiBits(
                    reinterpret_cast<const unsigned char*>(m_classesBytes.constData()),
                    streamTail - 32,
                    qint64(m_classesBytes.size()) * 8);
                dataSize |= quint32(hiBits.rc() | (hiBits.rc() << 8)) << 15;
                gap = 32;
            }
            const qint64 start = streamTail - gap - qint64(dataSize);
            if (start >= 0)
                str = Bits(
                    reinterpret_cast<const unsigned char*>(m_classesBytes.constData()),
                    start, streamTail - gap);
        } else {
            str = Bits(nullptr, 0, 0);
        }
        const int count = maxNum - 499;
        int index = 0;
        for (int i = 0; i < count && !sec.failed(); ++i) {
            sec.bs(); // class number
            sec.bs(); // proxy flag
            readTU(str); // application name
            readTU(str); // C++ class name
            const QString dxfName = readTU(str);
            sec.bit();          // is_zombie
            const quint16 kind = sec.bs(); // 0x1f2 entity / 0x1f3 object
            if (m_r2007) {
                // R2007 closes the record with the instance count, the writer
                // versions and two unknown counters (all BL, all unused here).
                for (int k = 0; k < 5 && !sec.failed(); ++k)
                    sec.bl();
            }
            if (!dxfName.isEmpty()) {
                m_classes.insert(index, dxfName);
                m_classKind.insert(index, kind);
            }
            ++index;
        }
        return;
    }
    // Section 1: an optional 16-byte sentinel, an RL payload size, then per
    // class: BS number, BS proxyflag, TV appname, TV cppname, TV dxfname,
    // B is_zombie, BS item_class_id (0x1f2 entity / 0x1f3 object).
    const Section& s = m_sec[1];
    if (s.size < 30)
        return;
    static const unsigned char kClassBegin[16] = {
        0x8D, 0xA1, 0xC4, 0xB8, 0xC4, 0xA9, 0xF8, 0xC5,
        0xC0, 0xDC, 0xF4, 0x5F, 0xE7, 0xCF, 0xB6, 0x8A};
    Bits b(m_data, 0, m_sizeBits);
    b.seek(qint64(s.address) * 8);
    bool hasSentinel = true;
    for (int i = 0; i < 16; ++i) {
        if (b.rc() != kClassBegin[i]) {
            hasSentinel = false;
            break;
        }
    }
    if (!hasSentinel)
        b.seek(qint64(s.address) * 8);
    const quint32 payload = b.rl();
    const qint64 dataStart = qint64(s.address) + (hasSentinel ? 20 : 4);
    const qint64 endpos =
        std::min(dataStart + qint64(payload), qint64(s.address) + s.size);
    if (b.failed() || endpos <= dataStart)
        return;
    int index = 0;
    while (b.pos() < endpos * 8 && !b.failed()) {
        b.bs(); // class number
        b.bs(); // proxy flag
        if (b.pos() >= endpos * 8)
            break;
        readRawString(b); // application name
        readRawString(b); // C++ class name
        const QByteArray dxfName = readRawString(b);
        b.bit();                            // is_zombie
        const quint16 itemClassId = b.bs(); // 0x1f2 entity / 0x1f3 object
        if (!dxfName.isEmpty()) {
            m_classes.insert(index, decodeText(dxfName));
            m_classKind.insert(index, itemClassId);
        }
        ++index;
        if (index > 5000)
            break;
    }
}

bool DwgReader::parseObjectMap()
{
    if (m_r2004) {
        // Palier P2: the AcDb:Handles section. Same entry encoding as R2000
        // (UMC handle delta, MC offset delta) but the deltas restart at zero on
        // each page, so a page's first MC value is its first object's absolute
        // address. LibreDWG's resync rule is kept: a zero handle byte that
        // cannot be a real delta is re-read one byte later.
        if (m_handlesBytes.size() < 16) {
            m_notes << QStringLiteral("the AcDb:Handles section is %1 bytes")
                           .arg(m_handlesBytes.size());
            return false;
        }
        const unsigned char* data =
            reinterpret_cast<const unsigned char*>(m_handlesBytes.constData());
        const qint64 size = qint64(m_handlesBytes.size()) * 8;
        qint64 pos = 0;
        int pages = 0;
        int resyncs = 0;
        while (pos + 16 <= size) {
            Bits page(data, pos, size);
            const qint64 secpos = pos;
            const quint16 pageSize = page.rsBE();
            if (pageSize <= 2)
                break; // end-of-map terminator
            if (pageSize > 2040) {
                m_notes << QStringLiteral("object-map page %1 at %2 declares "
                                          "%3 bytes (above 2040)")
                               .arg(pages)
                               .arg(secpos / 8)
                               .arg(pageSize);
                return false;
            }
            const qint64 pageEnd = secpos + qint64(pageSize) * 8;
            if (pageEnd > size) {
                m_notes << QStringLiteral("object-map page %1 at %2 runs past "
                                          "the AcDb:Handles section")
                               .arg(pages)
                               .arg(secpos / 8);
                return false;
            }
            qint64 offset = 0;
            while (page.pos() < pageEnd) {
                const qint64 entryPos = page.pos();
                quint64 handleOff = page.umc();
                if (handleOff == 0 && entryPos + 8 < size) {
                    page.seek(entryPos + 8);
                    handleOff = page.umc();
                    ++resyncs;
                }
                const qint32 delta = page.mc();
                if (page.failed() || page.pos() <= entryPos)
                    break;
                offset += delta;
                if (offset <= 0 || offset >= qint64(m_bytes.size())) {
                    m_notes << QStringLiteral("object-map entry %1 addresses "
                                              "%2, outside the %3-byte object "
                                              "section")
                                   .arg(m_objMap.size())
                                   .arg(offset)
                                   .arg(m_bytes.size());
                    return false;
                }
                m_objMap.append({0, offset});
                if (m_objMap.size() > 64 * 1000 * 1000) {
                    m_notes << QStringLiteral("object map over %1 entries")
                                   .arg(m_objMap.size());
                    return false;
                }
            }
            pos = pageEnd + 16; // page CRC
            ++pages;
        }
        if (m_objMap.isEmpty()) {
            m_notes << QStringLiteral("the AcDb:Handles section decoded to no "
                                      "object");
            return false;
        }
        if (resyncs > 0)
            m_notes << QStringLiteral("%1 object-map entries needed a one-byte "
                                      "resync")
                           .arg(resyncs);
        std::sort(m_objMap.begin(), m_objMap.end(),
                  [](const auto& a, const auto& z) { return a.second < z.second; });
        m_containerNotes << QStringLiteral("AcDb:Handles: %1 objects in %2 pages")
                                .arg(m_objMap.size())
                                .arg(pages);
        return true;
    }
    // Section 2: pages. A page is RS_BE size (the byte count of the page,
    // including that size field), then entries of (UMC handle delta, MC offset
    // delta), then a byte-aligned RS_BE CRC.
    const Section& s = m_sec[2];
    Bits b(m_data, 0, m_sizeBits);
    qint64 pos = qint64(s.address) * 8;
    const qint64 end = (qint64(s.address) + s.size) * 8;
    while (pos < end) {
        b.seek(pos);
        const quint16 pageSize = b.rsBE();
        if (pageSize <= 2)
            break; // end-of-map terminator (LibreDWG: `while (section_size > 2)`)
        if (b.failed() || pageSize > 2040) {
            m_notes << QStringLiteral("object-map page has an implausible size "
                                      "%1 at %2")
                           .arg(pageSize)
                           .arg(pos / 8);
            return false;
        }
        const qint64 pageEnd = pos + qint64(pageSize) * 8;
        quint64 handle = 0;
        qint64 offset = 0;
        while (b.pos() < pageEnd) {
            const quint64 dh = b.umc();
            const qint32 doff = b.mc();
            if (b.failed())
                break;
            handle += dh;
            offset += doff;
            if (offset <= 0 || offset >= m_bytes.size())
                break;
            m_objMap.append({handle, offset});
            if (m_objMap.size() > maxObjectEntries()) {
                m_notes << QStringLiteral("object map over %1 entries")
                               .arg(maxObjectEntries());
                return false;
            }
        }
        pos = pageEnd + 16; // RS_BE CRC of the page
    }
    if (m_objMap.isEmpty()) {
        m_notes << QStringLiteral("the object map is empty");
        return false;
    }
    std::sort(m_objMap.begin(), m_objMap.end(),
              [](const auto& a, const auto& z) { return a.second < z.second; });
    return true;
}

QString DwgReader::decodeText(const QByteArray& raw) const
{
    if (raw.isEmpty())
        return QString();
    QByteArray trimmed = raw;
    while (trimmed.endsWith('\0'))
        trimmed.chop(1);
    if (trimmed.isEmpty())
        return QString();
    // R2000 stores text in the drawing codepage; 29/30 are ANSI_1252.
    if (m_codepage == 29 || m_codepage == 30) {
        QStringDecoder dec("Windows-1252");
        if (dec.isValid())
            return dec.decode(trimmed);
    }
    const QString utf8 = QString::fromUtf8(trimmed);
    if (!utf8.contains(QChar(0xFFFD)))
        return utf8;
    return QString::fromLatin1(trimmed);
}

QByteArray DwgReader::readRawString(Bits& d) const
{
    const quint16 len = d.bs();
    QByteArray raw;
    if (len == 0)
        return raw;
    if (len > 8192) { // a wrong alignment can produce a huge bogus length
        d.fail();
        return raw;
    }
    raw.resize(len);
    for (int i = 0; i < len; ++i)
        raw[i] = char(d.rc());
    return raw;
}

QString DwgReader::readString(Bits& d) const
{
    return decodeText(readRawString(d));
}

// TU (UTF-16LE): BS length in code units, then that many 16-bit code units.
// Used from R2007 on for every string of an object.
QString DwgReader::readTU(Bits& d) const
{
    const quint16 len = d.bs();
    if (d.failed() || len > 8192) {
        d.fail();
        return QString();
    }
    QString out;
    out.reserve(len);
    for (quint16 i = 0; i < len; ++i) {
        const quint16 lo = d.rc();
        const quint16 hi = d.rc();
        out.append(QChar(ushort(lo | (hi << 8))));
    }
    if (d.failed())
        return QString();
    // A DWG text length MAY count its NUL terminator (the R2004+ writers do
    // not agree: AutoCAD's TU lengths exclude it, GNU LibreDWG's dxf2dwg
    // include it). A NUL is never payload, so a trailing run of them is
    // dropped here rather than reaching a name guard — measured on the
    // per-version fixtures: without this, every LAYER name of a LibreDWG-
    // written AC1024/AC1027/AC1032 decoded as "HACHURE\0" and was rejected by
    // decodeLayer's control-character guard, i.e. four tables lost in silence.
    while (out.endsWith(QChar(0)))
        out.chop(1);
    return out;
}

// From R2007 the strings of an object live at the tail of its data window:
// [string data][16-bit length][1 has-strings bit], the bit being the last one
// before the handle stream. LibreDWG obj_string_stream.
void DwgReader::setupStringStream(Obj& o)
{
    o.hasStrings = false;
    const qint64 bitsize = o.handleStart - o.dataStart;
    if (bitsize < 17 || o.handleStart > o.dataEnd)
        return;
    Bits flag(m_data, o.handleStart - 1, o.dataEnd);
    if (flag.bit() == 0)
        return;
    Bits lenBits(m_data, o.handleStart - 17, o.dataEnd);
    quint32 dataSize = lenBits.rc() | (quint32(lenBits.rc()) << 8);
    qint64 gap = 16;
    if (dataSize & 0x8000) {
        dataSize &= 0x7fff;
        Bits hiBits(m_data, o.handleStart - 33, o.dataEnd);
        dataSize |= quint32(hiBits.rc() | (hiBits.rc() << 8)) << 15;
        gap = 32;
    }
    const qint64 start = o.handleStart - 1 - gap - qint64(dataSize);
    if (start < o.dataStart || qint64(dataSize) == 0) {
        o.hasStrings = false;
        return;
    }
    o.hasStrings = true;
    o.s = Bits(m_data, start, o.handleStart - 1 - gap);
}

QString DwgReader::readStringObj(Obj& o) const
{
    if (m_strings)
        return readTU(o.s);
    return readString(o.d);
}

// Candidate starts for a table record. `base` is where the EED skipper left
// the stream and is right in the overwhelming majority of records; the small
// +-64 bit window around it absorbs the records whose EED prefix is a couple of
// bits shorter or longer. The wide upward window is the safety net for an EED
// skip that went wrong altogether (a long EED block pushes the record far below
// `base`, as measured on the 10 Mo band where 291 BLOCK_HEADERs carry a 2 088
// byte preview and a 17-byte handle stream).
static QList<qint64> tableStarts(qint64 base, qint64 handleStart)
{
    QList<qint64> starts;
    starts.reserve(100);
    starts.append(base);
    for (qint64 delta = 2; delta <= 64; delta += 2) {
        if (base - delta >= 0)
            starts.append(base - delta);
        starts.append(base + delta);
    }
    for (qint64 start = std::max(base + 66, handleStart - 1024);
         start <= handleStart; start += 2) {
        starts.append(start);
    }
    return starts;
}

// Handle codes 6..13 are *relative* references: the absolute handle is the
// owner's own handle minus the stored value (ODA's handle encoding). The corpus
// rewrites produced by dxf2dwg use them for block ownership, while the AutoCAD
// plans use absolute codes 4/5.
quint64 DwgReader::resolveHandle(const Handle& h, quint64 self) const
{
    if (h.code >= 6 && h.value != 0 && h.value <= self)
        return self - h.value;
    return h.value;
}

void DwgReader::skipEed(Bits& d)
{
    // EED: a *list* of blocks, each [BS size][H appid][size*8 bits of payload],
    // terminated by a zero-size BS (LibreDWG decode.c dwg_decode_eed). Two
    // measured facts decide this loop, both read off LibreDWG 0.15's own trace
    // of the 10 Mo band:
    //  - the payload is a raw *bit* run, not a byte run: it starts at the bit
    //    the handle left the stream on (the C1b objects carried a 3-byte block
    //    starting mid-byte), so `size` bytes are `size * 8` bits and no
    //    alignment happens;
    //  - a record can carry several blocks (3 on the failing HATCHes), and a
    //    record with none still ends with the zero-size BS, which belongs to
    //    the prefix and must be consumed.
    // Skipping only the first block, or byte-aligning the payload, left the
    // data start inside the EED with a handful of bits before the handle
    // stream: that is the C1b defect (HATCH/ATTDEF_UNDECODED).
    for (int guard = 0; guard < 64; ++guard) {
        if (d.pos() >= d.end()) {
            d.fail();
            return;
        }
        const quint16 size = d.bs();
        if (d.failed())
            return;
        if (!size)
            return; // zero-size block: end of the EED list
        readHandle(d);
        if (d.failed())
            return;
        const qint64 payload = qint64(size) * 8;
        if (d.pos() + payload > d.end()) {
            d.fail(); // a bogus size: fail the record, never run past it
            return;
        }
        d.seek(d.pos() + payload);
    }
    d.fail();
}

bool DwgReader::openObject(qint64 offset, Obj& o)
{
    Bits b(m_data, 0, m_sizeBits);
    b.seek(offset * 8);
    const quint32 msize = b.ms();
    if (b.failed() || msize < 4) {
        m_notes << QStringLiteral("object at %1 has an implausible size %2")
                       .arg(offset)
                       .arg(msize);
        return false;
    }
    o.size = msize;
    if (m_is2010) {
        // 2010+ object header: MSIZE(MS), handle-stream size(UMC), type(BOT).
        // The data window is `size` bytes from the object's address, its
        // handle stream is the last `handle-stream size` bits of that window
        // and its strings (R2007+) sit at the tail of the data part.
        const quint32 hsize = b.umc();
        if (b.failed() || hsize > msize * 8) {
            m_notes << QStringLiteral("object at %1 declares a %2-bit handle "
                                      "stream in %3 bytes")
                           .arg(offset)
                           .arg(hsize)
                           .arg(msize);
            return false;
        }
        o.dataStart = b.pos();
        const qint64 objAddress = o.dataStart >> 3;
        o.dataEnd = (objAddress + qint64(msize)) * 8;
        if (o.dataEnd > m_sizeBits)
            return false;
        const qint64 bitsize = qint64(msize) * 8 - qint64(hsize);
        if (bitsize <= 0)
            return false;
        o.handleStart = objAddress * 8 + bitsize;
        o.d = Bits(m_data, o.dataStart, o.handleStart);
        o.type = o.d.bot();
        if (o.d.failed())
            return false;
        o.d = Bits(m_data, o.d.pos(), o.handleStart);
        o.h = Bits(m_data, o.handleStart, o.dataEnd);
        return true;
    }
    o.dataStart = b.pos();
    const qint64 dataByte = o.dataStart >> 3;
    const qint64 endBit = std::min((dataByte + qint64(msize)) * 8, m_sizeBits);
    if (endBit <= o.dataStart)
        return false;
    o.dataEnd = endBit;
    o.d = Bits(m_data, o.dataStart, endBit);
    o.type = o.d.bs();
    return !o.d.failed();
}

// EED as LibreDWG decodes it for R13+: a list of (BS size, H app id, `size`
// bytes) blocks, terminated by a zero size. The byte cursor advances by `size`
// from the byte the handle ended in, and the sub-byte offset is *kept* (ODA
// quirk read from decode.c:dwg_decode_eed) — aligning to the next byte instead
// shifts every following field and turned 3 838 objects of a real plan into
// `*_UNDECODED` (measured on TEMPLATE COMPLET YVES).
void DwgReader::skipEedList(Bits& d)
{
    for (int guard = 0; guard < 64; ++guard) {
        const quint16 size = d.bs();
        if (d.failed() || size == 0)
            return;
        readHandle(d);
        if (d.failed())
            return;
        const qint64 bit = d.pos() & 7;
        const qint64 bytePos = d.pos() >> 3;
        d.seek((bytePos + qint64(size)) * 8 + bit);
    }
}

// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------
// Own handle, EED list, string stream (R2007+) and data window of an object of
// the sectioned families — entities, tables and block headers all start this
// way (LibreDWG dwg_decode_entity / dwg_decode_object). The one difference is
// the handle-stream start: from 2010 on openObject already read the size and
// the handle-stream size before the type, while R2007 stores the object's own
// bitsize (RL) as the first field of the data part.
bool DwgReader::openSectionedObject(Obj& o, const char* what)
{
    if (m_r2007) {
        const quint32 bitsize = o.d.rl();
        if (o.d.failed() || bitsize < 32 ||
            qint64(bitsize) > o.dataEnd - o.dataStart) {
            m_openReason = QStringLiteral("%1 bitsize=%2 does not fit the "
                                          "object (size=%3)")
                               .arg(QLatin1String(what))
                               .arg(bitsize)
                               .arg(o.size);
            return false;
        }
        const qint64 handleStart = o.dataStart + qint64(bitsize);
        const Handle self = readHandle(o.d);
        if (!self.valid() || o.d.failed()) {
            m_openReason = QStringLiteral("%1 self-handle").arg(QLatin1String(what));
            return false;
        }
        o.handleStart = handleStart;
        o.h = Bits(m_data, handleStart, o.dataEnd);
        o.selfHandle = self.value;
        // The EED skip is the byte-granular one: LibreDWG's dwg_decode_eed
        // advances `size` bytes and keeps the sub-byte offset, which is what
        // skipEed does (the 2010 path uses the bit-granular variant it was
        // measured with; the two agree whenever the handle left the stream on
        // a byte boundary).
        skipEed(o.d);
        if (o.d.failed()) {
            m_openReason = QStringLiteral("%1 EED runs past the object")
                               .arg(QLatin1String(what));
            return false;
        }
        setupStringStream(o);
    } else {
        const Handle self = readHandle(o.d);
        if (!self.valid() || o.d.failed()) {
            m_openReason = QStringLiteral("%1 self-handle").arg(QLatin1String(what));
            return false;
        }
        skipEedList(o.d);
        if (o.d.failed()) {
            m_openReason = QStringLiteral("%1 EED runs past the object")
                               .arg(QLatin1String(what));
            return false;
        }
        o.selfHandle = self.value;
        setupStringStream(o);
    }
    const qint64 dataStart = o.d.pos();
    const qint64 dataLimit = o.hasStrings ? o.s.pos() : o.handleStart;
    if (dataLimit <= dataStart || dataLimit > o.dataEnd) {
        m_openReason = QStringLiteral("%1 data window %2-%3 is empty")
                           .arg(QLatin1String(what))
                           .arg(dataStart)
                           .arg(dataLimit);
        if (m_trace)
            fprintf(stderr,
                    "openSectionedObject %s: %s (size=%u dataStart=%lld "
                    "handleStart=%lld dataEnd=%lld hasStrings=%d s.pos=%lld)\n",
                    what, m_openReason.toUtf8().constData(), o.size,
                    (long long)dataStart, (long long)o.handleStart,
                    (long long)o.dataEnd, int(o.hasStrings),
                    (long long)o.s.pos());
        return false;
    }
    o.d = Bits(m_data, dataStart, dataLimit);
    return true;
}

// The prefix every TABLE object carries before its own record (LibreDWG
// common_object_handle_data.spec): the reactor count and the two flags in the
// data stream, then the owner, the extension dictionary and the reactors in the
// handle stream. Leaving it out — which this reader did while it had no
// measured table layout — shifts the record by four or five bits, enough to
// read a plausible-but-wrong block name and a base point from another field.
bool DwgReader::readObjectCommon(Obj& o)
{
    const quint32 numReactors = o.d.bl();
    bool xdicMissing = true;
    if (m_r2004)
        xdicMissing = o.d.bit() != 0; // SINCE R_2004a
    if (m_is2013)
        o.d.bit(); // has_ds_data (SINCE R_2013)
    if (o.d.failed() || numReactors > 4096) {
        m_openReason = QStringLiteral("object common: %1 reactors").arg(numReactors);
        return false;
    }
    readHandle(o.h); // ownerhandle
    if (!xdicMissing)
        readHandle(o.h); // xdicobjhandle
    for (quint32 i = 0; i < numReactors; ++i)
        readHandle(o.h);
    if (o.h.failed()) {
        m_openReason = QStringLiteral("object common: handle stream exhausted");
        return false;
    }
    return true;
}

bool DwgReader::entityPrologue(Obj& o, EntCommon& e)
{
    if (m_r2004) {
        // Sectioned families: the prologue is shared with the tables; the data
        // starts where it leaves the stream and there is no EED ambiguity left
        // (the bitsize and the handle-stream size are known).
        if (!openSectionedObject(o, "entity"))
            return false;
        e.dataStarts = {o.d.pos()};
        return true;
    }
    // dwg_decode_entity: bitsize, own handle, EED, then the common part; the
    // handle stream starts `bitsize` bits after the object data start.
    const quint32 bitsize = o.d.rl();
    const Handle self = readHandle(o.d);
    if (!self.valid() || o.d.failed()) {
        m_openReason = QStringLiteral("self-handle bitsize=%1").arg(bitsize);
        return false;
    }
    const qint64 beforeEed = o.d.pos();
    skipEed(o.d);
    const qint64 eedEnd = o.d.pos();
    const qint64 handleStart = o.dataStart + qint64(bitsize);
    if (handleStart < o.dataStart || handleStart > o.d.end()) {
        m_openReason = QStringLiteral("bitsize=%1 out of the object (size=%2)")
                           .arg(bitsize).arg(o.size);
        return false;
    }
    o.handleStart = handleStart;
    o.selfHandle = self.value;
    o.h = Bits(m_data, handleStart, o.d.end());
    // The EED prefix is now skipped exactly (see skipEed), so the position it
    // leaves is the record's data start. The small window around it stays as a
    // safety net for a record whose EED is not what the spec says, and comes
    // *after* `eedEnd` so that the exact candidate wins a slack tie.
    e.dataStarts = {eedEnd,                eedEnd + 2, eedEnd - 2,
                    eedEnd + 4,            eedEnd - 4, eedEnd + 6,
                    beforeEed};
    return true;
}

bool DwgReader::openEntityAt(Obj& o, EntCommon& e, qint64 dataStart)
{
    if (m_r2004) {
        // Common entity data, sectioned order (LibreDWG common_entity_data.spec
        // with its R2004a / R2007a / R2010b / R2013 branches).
        o.d.seek(dataStart);
        if (o.d.bit()) { // preview_exists
            // R2007 keeps the R2000 width for this field (a raw long); 2010+
            // writes it as a BLL (FIELD_CAST preview_size, RL -> BLL).
            const quint64 preview =
                m_r2007 ? quint64(o.d.rl()) : quint64(o.d.bll());
            if (o.d.failed() || preview > quint64(o.size))
                return false;
            o.d.seek(o.d.pos() + qint64(preview) * 8);
        }
        e.entmode = o.d.bits2();
        e.numReactors = o.d.bl();
        const quint8 xdicMissing = o.d.bit();
        if (m_hasDsData)
            o.d.bit(); // has_ds_data
        // ENC colour: BS raw = index | flags << 8. Flags 0x40 (a colour book
        // reference) and 0x80 (true colour) are *exclusive*: the ODA layout
        // reads the RGB long only when 0x40 is clear, and the colour handle
        // follows in the handle stream when it is set (common_entity_data.spec
        // `if (flags & 0x40) … else if (flags & 0x80)`). Reading both shifted
        // every following field by a long on the corpus.
        const quint16 rawColor = o.d.bs();
        e.colorIndex = rawColor & 0x1ff;
        const quint16 colorFlags = quint16(rawColor >> 8);
        if (colorFlags & 0x40) {
            // colour book / name: handle in the handle stream, names in the
            // string stream (read below, in field order)
        } else if (colorFlags & 0x80) {
            e.trueColor = true;
            e.rgb = quint32(o.d.bl()) & 0x00ffffffu;
        }
        if (colorFlags & 0x20)
            o.d.bl(); // alpha
        if ((colorFlags & 0x41) == 0x41)
            readStringObj(o); // colour name
        if ((colorFlags & 0x42) == 0x42)
            readStringObj(o); // colour book name
        o.d.bd(); // ltype scale
        e.ltypeFlags = o.d.bits2();
        const int materialFlags = o.d.bits2();
        e.plotstyleFlags = o.d.bits2();
        const quint8 shadowFlags = o.d.rc();
        // The three visual-style flags are SINCE R_2010b: R2007 has neither.
        const quint8 hasFullVisual = m_r2007 ? 0 : o.d.bit();
        const quint8 hasFaceVisual = m_r2007 ? 0 : o.d.bit();
        const quint8 hasEdgeVisual = m_r2007 ? 0 : o.d.bit();
        o.d.bs();  // invisible
        o.d.rc();  // lineweight
        if (o.d.failed() || e.numReactors > 4096) {
            m_openReason = QStringLiteral("common data pos=%1 limit=%2 "
                                          "reactors=%3")
                               .arg(o.d.pos())
                               .arg(o.d.end())
                               .arg(e.numReactors);
            return false;
        }
        e.owner = e.entmode == 0 ? resolveHandle(readHandle(o.h), o.selfHandle)
                                  : (e.entmode == 1 ? m_paperSpaceHeader
                                                    : m_modelSpaceHeader);
        for (quint32 i = 0; i < e.numReactors; ++i)
            readHandle(o.h);
        if (!xdicMissing)
            readHandle(o.h);
        if (colorFlags & 0x40)
            readHandle(o.h); // colour handle
        const quint64 layer = resolveHandle(readHandle(o.h), o.selfHandle);
        e.layer = m_layerNames.value(layer, QStringLiteral("0"));
        if (e.ltypeFlags == 3)
            readHandle(o.h);
        if (materialFlags == 3)
            readHandle(o.h);
        if (shadowFlags == 3)
            readHandle(o.h);
        if (e.plotstyleFlags == 3)
            readHandle(o.h);
        if (hasFullVisual)
            readHandle(o.h);
        if (hasFaceVisual)
            readHandle(o.h);
        if (hasEdgeVisual)
            readHandle(o.h);
        if (o.h.failed()) {
            m_openReason = QStringLiteral("handle stream pos=%1 end=%2 "
                                          "entmode=%3 reactors=%4 xdic_missing=%5 "
                                          "colorFlags=0x%6 ltype=%7 material=%8 "
                                          "plot=%9 shadow=%10 vs=%11%12%13")
                               .arg(o.h.pos())
                               .arg(o.h.end())
                               .arg(e.entmode)
                               .arg(e.numReactors)
                               .arg(xdicMissing)
                               .arg(colorFlags, 0, 16)
                               .arg(e.ltypeFlags)
                               .arg(materialFlags)
                               .arg(e.plotstyleFlags)
                               .arg(shadowFlags)
                               .arg(hasFullVisual)
                               .arg(hasFaceVisual)
                               .arg(hasEdgeVisual);
            return false;
        }
        return true;
    }
    // The entity data cannot run past the handle stream: capping here makes a
    // wrong alignment fail immediately instead of wandering into the handles.
    o.d = Bits(m_data, dataStart, o.handleStart);
    o.d.seek(dataStart);
    if (o.d.bit()) { // preview_exists
        const quint32 preview = o.d.rl();
        if (preview > o.size)
            return false;
        o.d.seek(o.d.pos() + qint64(preview) * 8);
    }
    e.entmode = o.d.bits2();
    e.numReactors = o.d.bl();
    e.nolinks = o.d.bit() != 0;
    e.colorIndex = o.d.bs();
    o.d.bd(); // ltype scale (not rendered)
    e.ltypeFlags = o.d.bits2();
    e.plotstyleFlags = o.d.bits2();
    o.d.bs(); // invisible
    o.d.rc(); // lineweight
    if (o.d.failed() || e.numReactors > 4096) {
        m_openReason = QStringLiteral("common data pos=%1 end=%2 reactors=%3")
                           .arg(o.d.pos()).arg(o.d.end()).arg(e.numReactors);
        return false;
    }

    // Handle stream: the owner handle exists only for entmode 0 (an entity
    // that names its owner); entmode 1/2 mean paper space / model space and the
    // owner is implicit (LibreDWG common_entity_handle_data.spec).
    e.owner = e.entmode == 0
                  ? resolveHandle(readHandle(o.h), o.selfHandle)
                  : (e.entmode == 1 ? m_paperSpaceHeader : m_modelSpaceHeader);
    for (quint32 i = 0; i < e.numReactors; ++i)
        readHandle(o.h);
    readHandle(o.h); // xdic
    if (!e.nolinks) {
        readHandle(o.h); // previous entity
        readHandle(o.h); // next entity
    }
    const quint64 layer = resolveHandle(readHandle(o.h), o.selfHandle);
    e.layer = m_layerNames.value(layer, QStringLiteral("0"));
    if (e.ltypeFlags == 3)
        readHandle(o.h);
    if (e.plotstyleFlags == 3)
        readHandle(o.h);
    if (o.h.failed()) {
        m_openReason = QStringLiteral("handle stream pos=%1 end=%2")
                           .arg(o.h.pos()).arg(o.h.end());
        return false;
    }
    return true;
}

void DwgReader::place(std::unique_ptr<Entity> e, const EntCommon& common,
                      const QString& type)
{
    if (m_b.dry)
        return; // alignment probe: no counter, no document, no block mutation
    const LayerId layer = m_b.doc->ensureLayer(common.layer, 0xFFFFFF);
    e->setLayerId(layer);
    ColorSpec color; // default by layer
    if (common.trueColor) {
        color.byLayer = false;
        color.rgb = common.rgb;
    } else if (common.colorIndex > 0 && common.colorIndex < 256) {
        color.byLayer = false;
        color.rgb = NativeBuilder::aciToRgb(common.colorIndex);
    }
    e->setColor(color);

    // Route by owner handle: the model-space block header is the document,
    // a named block header is that block's definition, paper space and the
    // anonymous *D…/*U… blocks hold no model geometry (the DXF path drops them
    // too — but here they are counted before being dropped).
    const QString owner = m_blockNames.value(common.owner);
    // Block content is not a document entity: the DXF builder places it in the
    // BlockDef without incrementing `imported`, and both readers must agree or
    // a corpus row's entityCount would stop matching its imported counter.
    BlockDef* def = nullptr;
    if (!owner.isEmpty() && !owner.startsWith(QLatin1Char('*')))
        def = m_b.doc->blockByName(owner);
    if (def) {
        def->entities.push_back(std::move(e));
        ++m_b.blockEntities;
        return;
    }
    m_b.count(type);
    if (owner.compare(QStringLiteral("*Model_Space"), Qt::CaseInsensitive) == 0) {
        m_b.doc->restoreEntity(std::move(e), m_b.doc->nextId());
        m_b.doc->setNextId(m_b.doc->nextId() + 1);
        return;
    }
    if (owner.isEmpty()) {
        // No owner name: model space is the only sane destination.
        m_b.doc->restoreEntity(std::move(e), m_b.doc->nextId());
        m_b.doc->setNextId(m_b.doc->nextId() + 1);
        return;
    }
    if (owner.startsWith(QLatin1Char('*'))) {
        if (owner.contains(QStringLiteral("Paper"), Qt::CaseInsensitive)) {
            // Paper space is drawing content too: the DXF chain shows it (its
            // ENTITIES section carries both spaces), so the native reader
            // places it and merely counts it apart. A block definition's
            // anonymous *D…/*U… content is not instanced here (policy of P2).
            ++m_b.paperSpaceEntities;
            m_b.doc->restoreEntity(std::move(e), m_b.doc->nextId());
            m_b.doc->setNextId(m_b.doc->nextId() + 1);
        }
        return;
    }
}

bool DwgReader::decodeLine(Obj& o, EntCommon& e)
{
    const bool zZero = o.d.bit() != 0;
    const double x1 = o.d.rd();
    const double x2 = o.d.dd(x1);
    const double y1 = o.d.rd();
    const double y2 = o.d.dd(y1);
    if (!zZero) {
        const double z1 = o.d.rd();
        o.d.dd(z1);
    }
    o.d.bt(0.0); // thickness
    readBE(o.d);
    if (o.d.failed())
        return false;
    place(std::make_unique<LineEntity>(Vec2d{x1, y1}, Vec2d{x2, y2}), e,
          QStringLiteral("LINE"));
    return true;
}

bool DwgReader::decodePoint(Obj& o, EntCommon& e)
{
    const double x = o.d.bd();
    const double y = o.d.bd();
    o.d.bd();    // z
    o.d.bt(0.0); // thickness
    readBE(o.d);
    o.d.bd(); // x axis angle
    if (o.d.failed())
        return false;
    place(std::make_unique<PointEntity>(Vec2d{x, y}), e,
          QStringLiteral("POINT"));
    return true;
}

bool DwgReader::decodeCircle(Obj& o, EntCommon& e)
{
    const P3 c = read3BD(o.d);
    const double r = o.d.bd();
    o.d.bt(0.0);
    readBE(o.d);
    if (o.d.failed())
        return false;
    place(std::make_unique<CircleEntity>(Vec2d{c.x, c.y}, r), e,
          QStringLiteral("CIRCLE"));
    return true;
}

bool DwgReader::decodeArc(Obj& o, EntCommon& e)
{
    const P3 c = read3BD(o.d);
    const double r = o.d.bd();
    o.d.bt(0.0);
    readBE(o.d);
    const double start = o.d.bd();
    const double end = o.d.bd();
    if (o.d.failed())
        return false;
    place(std::make_unique<ArcEntity>(Vec2d{c.x, c.y}, r,
                                      normalizeAngle(start),
                                      ccwSweep(start, end)),
          e, QStringLiteral("ARC"));
    return true;
}

bool DwgReader::decodeEllipse(Obj& o, EntCommon& e)
{
    const P3 c = read3BD(o.d);
    const P3 major = read3BD(o.d);
    const P3 ext = read3BD(o.d); // FIELD_3BD, not a bit-extrusion
    const double ratio = o.d.bd();
    double sta = o.d.bd();
    double end = o.d.bd();
    if (o.d.failed())
        return false;
    // Same convention as the DXF importer: an extrusion pointing into the
    // screen reverses the parametric sweep of the ellipse.
    if (ext.z < 0.0) {
        const double s = -end;
        const double en = -sta;
        sta = s;
        end = en;
    }
    if (nearEqual(sta, end) || (nearZero(sta) && nearEqual(end, 2.0 * kPi)))
        sta = 0.0, end = 2.0 * kPi;
    else if (end < sta)
        end += 2.0 * kPi;
    place(std::make_unique<EllipseEntity>(Vec2d{c.x, c.y},
                                          Vec2d{major.x, major.y}, ratio, sta,
                                          end),
          e, QStringLiteral("ELLIPSE"));
    return true;
}

bool DwgReader::decodeLwPolyline(Obj& o, EntCommon& e)
{
    const quint16 flag = o.d.bs();
    double constWidth = 0.0;
    if (flag & 4)
        constWidth = o.d.bd();
    if (flag & 8)
        o.d.bd(); // elevation
    if (flag & 2)
        o.d.bd(); // thickness
    if (flag & 1)
        read3BD(o.d); // extrusion
    const quint32 numPoints = o.d.bl();
    quint32 numBulges = 0, numWidths = 0, numVertexIds = 0;
    if (flag & 16)
        numBulges = o.d.bl();
    if (m_is2010 && (flag & 1024))
        numVertexIds = o.d.bl(); // R2010b+ writes one id per vertex
    if (flag & 32)
        numWidths = o.d.bl();
    if (numBulges > 20000 || numWidths > 20000 || numVertexIds > 20000)
        return false;
    if (o.d.failed() || numPoints > 20000)
        return false;
    std::vector<PolyVertex> verts;
    verts.reserve(numPoints);
    if (numPoints > 0) {
        double x = 0.0, y = 0.0;
        for (quint32 i = 0; i < numPoints; ++i) {
            if (i == 0) {
                x = o.d.rd();
                y = o.d.rd();
            } else {
                x = o.d.dd(x);
                y = o.d.dd(y);
            }
            verts.push_back({Vec2d{x, y}, 0.0});
        }
    }
    for (quint32 i = 0; i < numBulges && i < numPoints; ++i)
        verts[i].bulge = o.d.bd();
    for (quint32 i = 0; i < numVertexIds && i < numPoints; ++i)
        o.d.bl(); // vertex id (DXF 91): not a geometry field
    for (quint32 i = 0; i < numWidths && i < numPoints; ++i) {
        o.d.bd(); // start width
        o.d.bd(); // end width
        if (o.d.failed())
            break;
    }
    if (o.d.failed())
        return false;
    if (verts.size() < 2) {
        m_b.skip(QStringLiteral("LWPOLYLINE_DEGENERATE"));
        return true;
    }
    auto pl = std::make_unique<PolylineEntity>(std::move(verts),
                                               (flag & 512) != 0);
    if (constWidth > 0.0)
        pl->setWidth(constWidth);
    place(std::move(pl), e, QStringLiteral("LWPOLYLINE"));
    return true;
}

bool DwgReader::decodePolyline2D(Obj& o, EntCommon& e)
{
    // flag BS, curve_type BS, start/end width BD, thickness BT, elevation BD,
    // extrusion BE. The vertices are separate VERTEX_2D objects, then a SEQEND.
    const quint16 flag = o.d.bs();
    o.d.bs();    // curve type
    o.d.bd();    // start width
    o.d.bd();    // end width
    o.d.bt(0.0); // thickness
    o.d.bd();    // elevation
    readBE(o.d);
    if (m_r2004)
        o.d.bl(); // R2004a+ number of owned vertices (the handles follow)
    if (o.d.failed())
        return false;
    if (m_b.dry)
        return true;
    emitPendingPolyline();
    m_b.pending.active = true;
    m_b.pending.verts.clear();
    m_b.pending.closed = (flag & 1) != 0;
    m_b.pending.width = 0.0;
    m_b.pending.colorIndex = e.colorIndex;
    m_b.pending.layer = e.layer;
    m_b.pending.owner = e.owner;
    return true;
}

bool DwgReader::decodeVertex2DWrapper(Obj& o, EntCommon&)
{
    return decodeVertex2D(o);
}

bool DwgReader::decodeSolidLikeWrapper(Obj& o, EntCommon&)
{
    return decodeSolidLike(o, typeName(o.type));
}

bool DwgReader::decodeVertex2D(Obj& o)
{
    if (!m_b.pending.active) {
        m_b.skip(QStringLiteral("VERTEX_2D_ORPHAN"));
        return true;
    }
    o.d.rc(); // flags
    const P3 p = read3BD(o.d);
    double startWidth = o.d.bd();
    if (startWidth < 0.0) {
        startWidth = -startWidth;
    } else {
        o.d.bd(); // end width
    }
    const double bulge = o.d.bd();
    if (m_is2010)
        o.d.bl(); // R2010b+ vertex id (DXF 91)
    o.d.bd(); // tangent direction
    if (o.d.failed())
        return false;
    m_b.pending.verts.push_back({Vec2d{p.x, p.y}, bulge});
    if (startWidth > 0.0)
        m_b.pending.width = startWidth;
    return true;
}

void DwgReader::emitPendingPolyline()
{
    if (m_b.dry || !m_b.pending.active)
        return;
    m_b.pending.active = false;
    if (m_b.pending.verts.size() < 2) {
        m_b.skip(QStringLiteral("POLYLINE_DEGENERATE"));
        return;
    }
    auto pl = std::make_unique<PolylineEntity>(std::move(m_b.pending.verts),
                                               m_b.pending.closed);
    if (m_b.pending.width > 0.0)
        pl->setWidth(m_b.pending.width);
    EntCommon common;
    common.layer = m_b.pending.layer.isEmpty()
                       ? QStringLiteral("0")
                       : m_b.pending.layer;
    common.colorIndex = m_b.pending.colorIndex;
    common.owner = m_b.pending.owner;
    place(std::move(pl), common, QStringLiteral("POLYLINE_2D"));
}

bool DwgReader::decodeTextEntity(Obj& o, EntCommon& e)
{
    // TEXT (R2000): a `dataflags` byte says which optional fields are absent.
    const quint8 dataflags = o.d.rc();
    if (!(dataflags & 0x01))
        o.d.rd(); // elevation
    const P3 ins = read2RD(o.d);
    double alignX = ins.x, alignY = ins.y;
    if (!(dataflags & 0x02)) {
        alignX = o.d.dd(ins.x);
        alignY = o.d.dd(ins.y);
    }
    readBE(o.d);
    o.d.bt(0.0); // thickness
    if (!(dataflags & 0x04))
        o.d.rd(); // oblique angle
    double rotation = 0.0;
    if (!(dataflags & 0x08))
        rotation = o.d.rd();
    const double height = o.d.rd();
    if (!(dataflags & 0x10))
        o.d.rd(); // width factor
    const QString text = readStringObj(o);
    if (!(dataflags & 0x20))
        o.d.bs(); // generation
    quint16 horiz = 0, vert = 0;
    if (!(dataflags & 0x40))
        horiz = o.d.bs();
    if (!(dataflags & 0x80))
        vert = o.d.bs();
    readHandle(o.h); // style
    if (o.d.failed())
        return false;
    Vec2d pos{ins.x, ins.y};
    TextHAlign h = TextHAlign::Left;
    TextVAlign v = TextVAlign::Baseline;
    if (horiz != 0 || vert != 0) {
        // Justified text anchors at the alignment point (code 11).
        pos = Vec2d{alignX, alignY};
        switch (horiz) {
        case 1: h = TextHAlign::Center; break;
        case 2: h = TextHAlign::Right; break;
        case 4: h = TextHAlign::Center; v = TextVAlign::Middle; break;
        default: break;
        }
        switch (vert) {
        case 1: v = TextVAlign::Bottom; break;
        case 2: v = TextVAlign::Middle; break;
        case 3: v = TextVAlign::Top; break;
        default: break;
        }
    }
    auto t = std::make_unique<TextEntity>(pos, height, rotation * kPi / 180.0,
                                          decodeTextSymbols(text));
    t->hAlign = h;
    t->vAlign = v;
    place(std::move(t), e, QStringLiteral("TEXT"));
    return true;
}

bool DwgReader::decodeMText(Obj& o, EntCommon& e)
{
    const P3 ins = read3BD(o.d);
    read3BD(o.d); // extrusion (FIELD_3BD)
    const P3 dir = read3BD(o.d);
    o.d.bd(); // reference rectangle width
    if (m_r2004)
        o.d.bd(); // reference rectangle height (R2007a+)
    const double height = o.d.bd();
    const quint16 attachment = o.d.bs();
    o.d.bs(); // flow direction
    o.d.bd(); // extents height
    o.d.bd(); // extents width
    const QString text = readStringObj(o);
    readHandle(o.h); // style
    o.d.bs();        // line spacing style
    const double linespace = o.d.bd();
    o.d.bit();       // unknown_b0
    if (m_r2004) {
        // R2004a+ background fill: a flag, then its scale, colour and
        // transparency when it is set.
        const quint32 bgFlag = o.d.bl();
        if (bgFlag & 1) {
            o.d.bd();    // background scale
            o.d.bs();    // background colour (ACI)
            o.d.bl();    // transparency
        }
    }
    if (m_is2018) {
        // AC1032 appends the annotative block: measured on the corpus
        // (A-30 ET RTE 116): is_not_annotative 1, class_version 4,
        // default_flag 1, an appid handle, then the redundant geometry and
        // the column layout.
        if (o.d.bit()) { // is_not_annotative
            o.d.bs();        // class_version
            o.d.bit();       // default_flag
            readHandle(o.h); // appid
            o.d.bl();        // ignore_attachment
            read3BD(o.d);    // x_axis_dir (binary order)
            read3BD(o.d);    // ins_pt
            o.d.bd();        // rect_width
            o.d.bd();        // rect_height
            o.d.bd();        // extents_width
            o.d.bd();        // extents_height
            const quint16 columnType = o.d.bs();
            if (columnType) {
                const quint32 numColumns = o.d.bl();
                o.d.bd();  // column width
                o.d.bd();  // gutter
                const quint8 autoHeight = o.d.bit();
                o.d.bit(); // flow reversed
                if (!autoHeight && columnType == 2) {
                    for (quint32 i = 0; i < numColumns && i < 4096; ++i)
                        o.d.bd(); // per-column heights
                }
            }
        }
    }
    if (o.d.failed())
        return false;
    double rotation = 0.0;
    if (std::abs(dir.x) > 1e-12 || std::abs(dir.y) > 1e-12)
        rotation = std::atan2(dir.y, dir.x);
    auto t = std::make_unique<TextEntity>(Vec2d{ins.x, ins.y}, height, rotation,
                                          decodeMtextContent(text));
    const int attach = std::clamp(int(attachment), 1, 9);
    switch ((attach - 1) % 3) {
    case 0: t->hAlign = TextHAlign::Left; break;
    case 1: t->hAlign = TextHAlign::Center; break;
    case 2: t->hAlign = TextHAlign::Right; break;
    }
    switch ((attach - 1) / 3) {
    case 0: t->vAlign = TextVAlign::Top; break;
    case 1: t->vAlign = TextVAlign::Middle; break;
    case 2: t->vAlign = TextVAlign::Bottom; break;
    }
    t->lineSpacing = (linespace > 0.0 ? linespace : 1.0) * (5.0 / 3.0);
    place(std::move(t), e, QStringLiteral("MTEXT"));
    return true;
}

bool DwgReader::parseInsert(Obj& o, EntCommon& e, InsertData& out)
{
    const P3 ins = read3BD(o.d);
    double sx = 1.0, sy = 1.0;
    const quint8 scaleFlag = o.d.bits2();
    if (scaleFlag == 3) {
        // unity scale
    } else if (scaleFlag == 1) {
        sy = o.d.dd(1.0);
        o.d.dd(1.0); // z scale, unused in 2D
    } else if (scaleFlag == 2) {
        sx = o.d.rd();
        sy = sx;
    } else {
        sx = o.d.rd();
        sy = o.d.dd(sx);
        o.d.dd(sx); // z scale
    }
    const double rotation = o.d.bd();
    read3BD(o.d); // extrusion (FIELD_3DPOINT)
    const bool hasAttribs = o.d.bit() != 0;
    quint32 numOwned = 0;
    if (m_r2004 && hasAttribs)
        numOwned = o.d.bl(); // R2004a+: the owned attributes, one handle each
    if (o.d.failed())
        return false;
    const quint64 blockHeader = resolveHandle(readHandle(o.h), o.selfHandle);
    if (hasAttribs) {
        if (m_r2004) {
            for (quint32 i = 0; i < numOwned && i < 65535; ++i)
                readHandle(o.h);
            readHandle(o.h); // seqend
        } else {
            readHandle(o.h); // first attribute
            readHandle(o.h); // last attribute
            readHandle(o.h); // seqend
        }
    }
    out.blockName = m_blockNames.value(blockHeader);
    out.position = Vec2d{ins.x, ins.y};
    out.rotation = rotation;
    out.scaleX = sx;
    out.scaleY = sy;
    return true;
}

bool DwgReader::probeInsert(Obj& o, EntCommon& e)
{
    InsertData data;
    if (!parseInsert(o, e, data))
        return false;
    m_insertProbeName = data.blockName;
    return true;
}

bool DwgReader::decodeInsert(Obj& o, EntCommon& e)
{
    InsertData data;
    if (!parseInsert(o, e, data))
        return false;
    if (data.blockName.isEmpty()) {
        m_b.skip(QStringLiteral("INSERT_WITHOUT_BLOCK"));
        return true;
    }
    auto entity = std::make_unique<InsertEntity>();
    entity->blockName = data.blockName;
    entity->position = data.position;
    entity->rotation = data.rotation;
    entity->scale = data.scaleX;
    entity->scaleY = data.scaleY;
    place(std::move(entity), e, QStringLiteral("INSERT"));
    return true;
}

bool DwgReader::decodeAttribWrapper(Obj& o, EntCommon& e)
{
    return decodeAttrib(o, e, false);
}

bool DwgReader::decodeAttDefWrapper(Obj& o, EntCommon& e)
{
    return decodeAttrib(o, e, true);
}

bool DwgReader::decodeAttrib(Obj& o, EntCommon& e, bool isDef)
{
    // ATTRIB and ATTDEF share the TEXT layout, then tag/flags (+ prompt).
    // Both carry a text string here: ATTRIB's value, ATTDEF's default value.
    // C1 skipped the ATTDEF one, which shifted every following field and left
    // the record short of the handle stream — the other half of the C1b defect.
    const quint8 dataflags = o.d.rc();
    if (!(dataflags & 0x01))
        o.d.rd(); // elevation
    const P3 ins = read2RD(o.d);
    if (!(dataflags & 0x02)) {
        o.d.dd(ins.x); // alignment x
        o.d.dd(ins.y); // alignment y
    }
    readBE(o.d);
    o.d.bt(0.0);
    if (!(dataflags & 0x04))
        o.d.rd(); // oblique
    double rotation = 0.0;
    if (!(dataflags & 0x08))
        rotation = o.d.rd();
    const double height = o.d.rd();
    if (!(dataflags & 0x10))
        o.d.rd(); // width factor
    // Value (ATTRIB) / default value (ATTDEF): both carry a string here, and
    // from R2007 it lives in the object's string stream (palier P2).
    const QString text = readStringObj(o);
    if (!(dataflags & 0x20))
        o.d.bs(); // generation
    if (!(dataflags & 0x40))
        o.d.bs(); // horizontal alignment
    if (!(dataflags & 0x80))
        o.d.bs(); // vertical alignment
    const QString tag = readStringObj(o);
    o.d.bs(); // field length
    o.d.rc(); // flags
    if (isDef)
        readStringObj(o); // prompt
    readHandle(o.h); // style
    if (o.d.failed())
        return false;
    if (isDef) {
        place(std::make_unique<AttDefEntity>(Vec2d{ins.x, ins.y}, height, tag,
                                             text),
              e, QStringLiteral("ATTDEF"));
    } else {
        // INSERT attributes are not merged into their block reference yet; the
        // value is visible text, so it is kept as text rather than dropped.
        place(std::make_unique<TextEntity>(Vec2d{ins.x, ins.y}, height,
                                           rotation * kPi / 180.0,
                                           decodeTextSymbols(text)),
              e, QStringLiteral("ATTRIB"));
    }
    return true;
}

bool DwgReader::decodeSpline(Obj& o, EntCommon& e)
{
    // The layout is the same from R13 to R2018: `scenario` (still written),
    // then from R2013 two fields that *redefine* it (a flag word and the knot
    // parametrization: 15 = custom knots, i.e. the control points are
    // present), then the degree, then one of the two point sets.
    // Measured on the corpus (TEMPLATE COMPLET YVES): scenario 1, splineflags
    // 0, knotparam 15, degree 3, 10 knots / 6 control points.
    quint32 scenario = o.d.bl();
    if (m_is2013) {
        // SINCE R_2013: a flag word and the knot parametrization redefine the
        // scenario the pre-2013 field announced.
        const quint32 splineFlags = o.d.bl();
        const quint32 knotParam = o.d.bl();
        if (splineFlags & 1)
            scenario = 2;
        if (knotParam == 15)
            scenario = 1;
    }
    auto sp = std::make_unique<SplineEntity>();
    sp->degree = int(o.d.bl());
    if (o.d.failed())
        return false;
    if ((scenario & 1) != 0) {
        const bool rational = o.d.bit() != 0;
        const bool closed = o.d.bit() != 0;
        o.d.bit(); // periodic
        o.d.bd();  // knot tolerance
        o.d.bd();  // control-point tolerance
        const quint32 numKnots = o.d.bl();
        const quint32 numCtrl = o.d.bl();
        const bool weighted = o.d.bit() != 0;
        if (o.d.failed() || numKnots > 100000 || numCtrl > 100000)
            return false;
        sp->knots.reserve(numKnots);
        for (quint32 i = 0; i < numKnots; ++i)
            sp->knots.push_back(o.d.bd());
        sp->controlPoints.reserve(numCtrl);
        for (quint32 i = 0; i < numCtrl; ++i) {
            const P3 p = read3BD(o.d);
            sp->controlPoints.push_back(Vec2d{p.x, p.y});
            if (weighted)
                sp->weights.push_back(o.d.bd());
        }
        sp->closed = closed;
        if (rational && !weighted)
            sp->weights.assign(numCtrl, 1.0);
    } else {
        o.d.bd(); // fit tolerance
        read3BD(o.d); // start tangent
        read3BD(o.d); // end tangent
        const quint32 numFit = o.d.bl();
        if (o.d.failed() || numFit > 100000)
            return false;
        sp->fitPoints.reserve(numFit);
        for (quint32 i = 0; i < numFit; ++i) {
            const P3 p = read3BD(o.d);
            sp->fitPoints.push_back(Vec2d{p.x, p.y});
        }
    }
    if (o.d.failed())
        return false;
    if (sp->controlPoints.size() < 2 && sp->fitPoints.size() < 2) {
        m_b.skip(QStringLiteral("SPLINE_DEGENERATE"));
        return true;
    }
    place(std::move(sp), e, QStringLiteral("SPLINE"));
    return true;
}

bool DwgReader::decodeHatch(Obj& o, EntCommon& e)
{
    if (m_r2004) {
        // SINCE R_2004a the record opens with the gradient block, and from
        // R2007 the pattern name lives in the string stream (LibreDWG
        // dwg.spec, HATCH_gradientfill): seven fields, then one
        // (shift value, colour) pair per gradient colour, then the name.
        o.d.bl(); // is_gradient_fill
        o.d.bl(); // reserved
        o.d.bd(); // gradient angle
        o.d.bd(); // gradient shift
        o.d.bl(); // single colour gradient
        o.d.bd(); // gradient tint
        const quint32 numColors = o.d.bl();
        if (o.d.failed() || numColors > 1024)
            return false;
        for (quint32 i = 0; i < numColors; ++i) {
            o.d.bd(); // shift value
            const quint16 raw = o.d.bs(); // CMC colour
            const quint16 colorFlags = quint16(raw >> 8);
            if (colorFlags & 0x80)
                o.d.bl(); // true colour
            if ((colorFlags & 0x41) == 0x41)
                readStringObj(o); // colour name
            if ((colorFlags & 0x42) == 0x42)
                readStringObj(o); // colour book name
        }
        readStringObj(o); // gradient name
        if (o.d.failed())
            return false;
    }
    o.d.bd();    // elevation
    read3BD(o.d); // extrusion (FIELD_3BD)
    const QString patternName = readStringObj(o);
    const bool solid = o.d.bit() != 0;
    o.d.bit(); // associative
    const quint32 numPaths = o.d.bl();
    if (o.d.failed() || numPaths > 10000)
        return false;
    auto hatch = std::make_unique<HatchEntity>();
    hatch->pattern = solid ? QStringLiteral("SOLID") : patternName.toUpper();
    bool derived = false;
    for (quint32 p = 0; p < numPaths; ++p) {
        const quint32 flag = o.d.bl();
        derived = derived || (flag & 0x4) != 0;
        std::vector<Vec2d> ring;
        if (!(flag & 2)) {
            // Edge-defined path: lines, arcs, elliptical arcs, splines.
            const quint32 numSegs = o.d.bl();
            if (o.d.failed() || numSegs > 10000)
                return false;
            for (quint32 s = 0; s < numSegs; ++s) {
                const quint8 curve = o.d.rc();
                if (curve == 1) {
                    const P3 a = read2RD(o.d);
                    const P3 b = read2RD(o.d);
                    if (ring.empty())
                        ring.push_back(Vec2d{a.x, a.y});
                    ring.push_back(Vec2d{b.x, b.y});
                } else if (curve == 2) {
                    const P3 c = read2RD(o.d);
                    const double radius = o.d.bd();
                    const double sta = o.d.bd();
                    const double end = o.d.bd();
                    const bool ccw = o.d.bit() != 0;
                    double sweep = ccw ? (end - sta) : (sta - end);
                    while (sweep <= 0.0)
                        sweep += 2.0 * kPi;
                    const int steps =
                        std::max(2, int(std::ceil(sweep / 0.2)));
                    for (int i = 0; i <= steps; ++i) {
                        const double a =
                            sta + (ccw ? 1.0 : -1.0) * sweep * i / steps;
                        ring.push_back(Vec2d{c.x + radius * std::cos(a),
                                             c.y + radius * std::sin(a)});
                    }
                } else if (curve == 3) {
                    const P3 c = read2RD(o.d);
                    const P3 majorEnd = read2RD(o.d);
                    const double ratio = o.d.bd();
                    const double sta = o.d.bd();
                    const double end = o.d.bd();
                    const bool ccw = o.d.bit() != 0;
                    const Vec2d major{majorEnd.x - c.x, majorEnd.y - c.y};
                    const double rmaj = major.length();
                    const double rmin = rmaj * ratio;
                    const double base = major.angle();
                    double sweep = ccw ? (end - sta) : (sta - end);
                    while (sweep <= 0.0)
                        sweep += 2.0 * kPi;
                    const int steps =
                        std::max(2, int(std::ceil(sweep / 0.2)));
                    for (int i = 0; i <= steps; ++i) {
                        const double a =
                            base + (ccw ? 1.0 : -1.0) * sweep * i / steps;
                        ring.push_back(
                            Vec2d{c.x + rmaj * std::cos(a) * std::cos(base) -
                                      rmin * std::sin(a) * std::sin(base),
                                  c.y + rmaj * std::cos(a) * std::sin(base) +
                                      rmin * std::sin(a) * std::cos(base)});
                    }
                } else if (curve == 4) {
                    // Spline edge: the control polygon is its P1 approximation.
                    o.d.bl();            // degree
                    const bool rational = o.d.bit() != 0;
                    o.d.bit();           // periodic
                    const quint32 numKnots = o.d.bl();
                    const quint32 numCtrl = o.d.bl();
                    if (o.d.failed() || numKnots > 10000 || numCtrl > 10000)
                        return false;
                    for (quint32 i = 0; i < numKnots; ++i)
                        o.d.bd();
                    for (quint32 i = 0; i < numCtrl; ++i) {
                        const P3 pt = read2RD(o.d);
                        if (rational)
                            o.d.bd();
                        ring.push_back(Vec2d{pt.x, pt.y});
                    }
                } else {
                    m_b.skip(QStringLiteral("HATCH_EDGE_%1").arg(curve));
                    return true;
                }
            }
        } else {
            // Polyline path: bulge bit, closed bit, then the vertices.
            const bool bulges = o.d.bit() != 0;
            o.d.bit(); // closed
            const quint32 numPts = o.d.bl();
            if (o.d.failed() || numPts > 10000)
                return false;
            std::vector<PolyVertex> verts;
            verts.reserve(numPts);
            for (quint32 i = 0; i < numPts; ++i) {
                const P3 pt = read2RD(o.d);
                double bulge = 0.0;
                if (bulges)
                    bulge = o.d.bd();
                verts.push_back({Vec2d{pt.x, pt.y}, bulge});
            }
            ring = flattenPolyline(verts);
        }
        const quint32 boundaryHandles = o.d.bl();
        if (o.d.failed() || boundaryHandles > 10000)
            return false;
        for (quint32 i = 0; i < boundaryHandles; ++i)
            readHandle(o.h);
        if (ring.size() >= 2)
            hatch->rings.push_back(std::move(ring));
    }
    // Pattern parameters follow the paths.
    o.d.bs(); // style
    o.d.bs(); // pattern type
    if (!solid) {
        const double angle = o.d.bd();
        const double scale = o.d.bd();
        o.d.bit(); // double flag
        const quint16 numDefLines = o.d.bs();
        for (int i = 0; i < numDefLines && i < 10000; ++i) {
            o.d.bd(); // angle
            o.d.bd(); // base x
            o.d.bd(); // base y
            o.d.bd(); // offset x
            o.d.bd(); // offset y
            const quint16 dashes = o.d.bs();
            for (int k = 0; k < dashes && k < 10000; ++k)
                o.d.bd();
        }
        hatch->angle = angle * kPi / 180.0;
        if (scale > 0.0)
            hatch->scale = scale;
    }
    // has_derived is NOT a stream bit for R2000: LibreDWG derives it from the
    // path flags (bit 0x4), and only pixel_size is written when it is set.
    if (derived)
        o.d.bd(); // pixel size
    const quint32 numSeeds = o.d.bl();
    for (quint32 i = 0; i < numSeeds && i < 10000; ++i) {
        o.d.rd();
        o.d.rd();
    }
    if (o.d.failed())
        return false;
    if (hatch->rings.empty()) {
        m_b.skip(QStringLiteral("HATCH_WITHOUT_BOUNDARY"));
        return true;
    }
    place(std::move(hatch), e, QStringLiteral("HATCH"));
    return true;
}

bool DwgReader::decodeXLine(Obj& o, EntCommon& e)
{
    const P3 origin = read3BD(o.d);
    const P3 dir = read3BD(o.d);
    if (o.d.failed())
        return false;
    place(std::make_unique<XLineEntity>(Vec2d{origin.x, origin.y},
                                        Vec2d{dir.x, dir.y}),
          e, QStringLiteral("XLINE"));
    return true;
}

bool DwgReader::decodeSolidLike(Obj& o, const QString& name)
{
    // SOLID/TRACE/3DFACE: thickness, elevation, four corners, extrusion.
    // vikiCAD has no filled solid entity yet; the DXF path skips them too —
    // but it names them, and so does this.
    o.d.bt(0.0);
    o.d.bd(); // elevation
    for (int i = 0; i < 4; ++i) {
        o.d.rd();
        o.d.rd();
    }
    readBE(o.d);
    if (o.d.failed())
        return false;
    m_b.skip(name);
    return true;
}

// ---------------------------------------------------------------------------
// Tables
// ---------------------------------------------------------------------------

// A LAYER record read from `start`: name, xref bits, flag0, ACI colour.
// The caller keeps the attempt whose end lands on the handle-stream offset
// (obj->bitsize) — that is what pins the EED prefix length.
bool DwgReader::readLayerAt(Obj& o, qint64 start, QString& name, int& flag0,
                            int& aci, qint64& endBit) const
{
    Bits d = o.d;
    d.seek(start);
    name = readString(d);
    d.bit(); // is_xref_ref
    d.bs();  // is_xref_resolved
    d.bit(); // is_xref_dep
    flag0 = d.bs();
    aci = d.bs();
    endBit = d.pos();
    if (d.failed() || name.isEmpty() || name.size() > 512)
        return false;
    for (const QChar c : name)
        if (c.unicode() < 0x20)
            return false;
    return true;
}

// A BLOCK_HEADER record read from `start`: everything before the preview blob.
bool DwgReader::readBlockHeaderAt(Obj& o, qint64 start, QString& name, P3& base,
                                  qint64& endBit) const
{
    Bits d = o.d;
    d.seek(start);
    name = readString(d);
    d.bit(); // is_xref_ref
    d.bs();  // is_xref_resolved
    d.bit(); // is_xref_dep
    d.bit(); // anonymous
    d.bit(); // hasattrs
    d.bit(); // blkisxref
    d.bit(); // xrefoverlaid
    d.bit(); // xref_loaded (R2000)
    base = read3BD(d);
    readString(d); // xref path name
    for (int guard = 0; guard < 4096; ++guard) {
        if (d.rc() == 0) // insert-count chain, zero-terminated
            break;
    }
    readString(d); // description
    const quint32 preview = d.bl();
    if (d.failed() || preview > o.size)
        return false;
    d.seek(d.pos() + qint64(preview) * 8);
    endBit = d.pos();
    if (d.failed() || name.isEmpty() || name.size() > 512)
        return false;
    for (const QChar c : name)
        if (c.unicode() < 0x20)
            return false;
    return true;
}

bool DwgReader::decodeLayer(Obj& o)
{
    if (m_r2004) {
        // Sectioned table object: own handle, EED list, then the record. The
        // record's name is the object's first string (in the string stream
        // from R2007 on), then is_xref_ref, is_xref_resolved, is_xref_dep,
        // the flag byte and the ACI colour.
        if (!openSectionedObject(o, "LAYER")) {
            if (m_openReason.isEmpty())
                m_openReason = QStringLiteral("LAYER object header");
            return false;
        }
        if (!readObjectCommon(o)) {
            m_openReason = QStringLiteral("LAYER common data");
            return false;
        }
        const QString name = o.hasStrings ? readTU(o.s) : readString(o.d);
        o.d.bs();        // is_xref_resolved (256 => is_xref_dep)
        readHandle(o.h); // xref
        const quint16 flag0 = o.d.bs();
        const quint16 raw = o.d.bs(); // colour (CMC)
        const quint16 colorFlags = quint16(raw >> 8);
        quint16 aci = quint16(raw & 0xff);
        if (colorFlags & 0x80) {
            // A true colour layer: the ACI is gone, the RGB long follows.
            o.d.bl();
            aci = 7;
        }
        if ((colorFlags & 0x41) == 0x41) {
            readHandle(o.h); // colour handle
            readStringObj(o); // colour name
        }
        if ((colorFlags & 0x42) == 0x42)
            readStringObj(o); // colour book name
        if (o.d.failed() || o.h.failed() || name.isEmpty() || name.size() > 512) {
            m_openReason = QStringLiteral("LAYER name '%1' (len %2, data=%3 "
                                          "handle=%4)")
                               .arg(name.left(16))
                               .arg(name.size())
                               .arg(o.d.failed())
                               .arg(o.h.failed());
            return false;
        }
        for (const QChar c : name) {
            if (c.unicode() < 0x20) {
                m_openReason = QStringLiteral("LAYER name '%1' carries control "
                                              "chars")
                                   .arg(name.left(16));
                return false;
            }
        }
        m_layerNames.insert(o.selfHandle, name);
        const bool frozen = (flag0 & 1) != 0;
        const bool off = (flag0 & 2) != 0;
        const bool locked = (flag0 & 8) != 0;
        m_b.doc->ensureLayer(name, NativeBuilder::aciToRgb(aci & 0xFF),
                             !(frozen || off), locked);
        return true;
    }
    // A table object: bitsize, own handle, EED, then the record. The EED prefix
    // has an ambiguous length (see skipEed), so four alignments are tried and
    // the one that closes exactly on the handle stream is kept.
    const quint32 bitsize = o.d.rl();
    const Handle self = readHandle(o.d);
    skipEed(o.d);
    if (bitsize > o.size * 8 || o.d.failed())
        return false;
    const qint64 handleStart = o.dataStart + qint64(bitsize);
    o.handleStart = handleStart;
    const qint64 base = o.d.pos();
    QString name;
    int flag0 = 0, aci = 0;
    bool found = false;
    qint64 endBit = 0;
    // The EED block's length is not fully reverse-engineered (records carry one
    // or several entries, and the payload is byte-aligned), so the record is
    // located by its own closure instead: every 2-bit alignment of the data
    // window is tried and the one that ends exactly on the handle stream is
    // kept. A LAYER record is ~60 bits, so this is a few hundred cheap tries
    // per table object — tables are rare, unlike entities.
    for (const qint64 start : tableStarts(base, handleStart)) {
        QString n;
        int f = 0, a = 0;
        qint64 e = 0;
        if (!readLayerAt(o, start, n, f, a, e))
            continue;
        if (e != handleStart)
            continue;
        name = n, flag0 = f, aci = a, endBit = e;
        found = true;
        break;
    }
    if (!found)
        return false;
    Q_UNUSED(endBit);
    m_layerNames.insert(self.value, name);
    const bool frozen = (flag0 & 1) != 0;
    const bool off = (flag0 & 2) != 0;
    const bool locked = (flag0 & 8) != 0;
    m_b.doc->ensureLayer(name, NativeBuilder::aciToRgb(aci & 0xFF),
                         !(frozen || off), locked);
    return true;
}

bool DwgReader::decodeTableNameOnly(Obj& o)
{
    // STYLE and LTYPE records are not needed for P1: their names reach no
    // entity field we map (vikiCAD renders neither text styles nor dashes).
    // They are counted as objects without geometry, never as data loss.
    Q_UNUSED(o);
    return true;
}

bool DwgReader::decodeBlockHeader(Obj& o)
{
    if (m_r2004) {
        // Sectioned BLOCK_HEADER: the name is the object's first string (in the
        // string stream from R2007 on), then the table-record flags, the owned
        // entity count and the base point. The layout is stated once, from
        // LibreDWG's spec, and a record that does not close is named rather
        // than guessed: naming a block from a wrong base point is worse than
        // not naming it.
        if (!openSectionedObject(o, "BLOCK_HEADER") || !readObjectCommon(o)) {
            if (m_trace)
                fprintf(stderr, "BLOCK_HEADER: %s\n",
                        m_openReason.toUtf8().constData());
            return false;
        }
        const QString name = o.hasStrings ? readTU(o.s) : readString(o.d);
        if (name.isEmpty() || name.size() > 512)
            return false;
        for (const QChar c : name)
            if (c.unicode() < 0x20)
                return false;
        // The table-record common flags of a sectioned file (LibreDWG spec.h
        // COMMON_TABLE_FLAGS): the name, then is_xref_resolved as a BS (the
        // value 256 *is* is_xref_dep — there is no separate bit from R2004 on),
        // then the xref handle in the handle stream. Reading is_xref_ref and
        // is_xref_dep as bits — what this reader did while it had no measured
        // layout — shifted every following field by two bits, which is why most
        // BLOCK_HEADERs of a real AC1032 plan were left unnamed.
        o.d.bs(); // is_xref_resolved (256 => is_xref_dep)
        readHandle(o.h); // xref
        o.d.bit(); // anonymous
        o.d.bit(); // hasattrs
        const bool blkIsXref = o.d.bit() != 0;
        const bool xrefOverlaid = o.d.bit() != 0;
        o.d.bit(); // xref_loaded (SINCE R_2000b)
        if (!blkIsXref && !xrefOverlaid)
            o.d.bl(); // num_owned (SINCE R_2004a)
        const P3 basePt = read3BD(o.d);
        const auto plausible = [](const P3& p) {
            const auto ok = [](double v) {
                return std::isfinite(v) && std::abs(v) < 1e9;
            };
            return ok(p.x) && ok(p.y) && ok(p.z);
        };
        if (o.d.failed() || o.h.failed() || !plausible(basePt)) {
            if (m_trace)
                fprintf(stderr,
                        "BLOCK_HEADER %llu '%s': unreadable record "
                        "(base %g,%g,%g failed=%d d=%lld/%lld h=%lld/%lld)\n",
                        (unsigned long long)o.selfHandle,
                        name.toUtf8().constData(), basePt.x, basePt.y, basePt.z,
                        int(o.d.failed()), (long long)o.d.pos(),
                        (long long)o.d.end(), (long long)o.h.pos(),
                        (long long)o.h.end());
            return false;
        }
        m_blockNames.insert(o.selfHandle, name);
        if (name.compare(QStringLiteral("*Model_Space"), Qt::CaseInsensitive) == 0)
            m_modelSpaceHeader = o.selfHandle;
        else if (name.compare(QStringLiteral("*Paper_Space"), Qt::CaseInsensitive) == 0)
            m_paperSpaceHeader = o.selfHandle;
        if (name.startsWith(QLatin1Char('*')))
            return true; // model/paper space and anonymous blocks need no def
        m_b.doc->createBlock(name, Vec2d{basePt.x, basePt.y});
        return true;
    }
    const quint32 bitsize = o.d.rl();
    const Handle self = readHandle(o.d);
    skipEed(o.d);
    if (bitsize > o.size * 8 || o.d.failed())
        return false;
    const qint64 handleStart = o.dataStart + qint64(bitsize);
    o.handleStart = handleStart;
    const qint64 base = o.d.pos();
    QString name;
    P3 basePt;
    bool found = false;
    // Same closure-driven search as the LAYER record above.
    for (const qint64 start : tableStarts(base, handleStart)) {
        QString n;
        P3 b;
        qint64 e = 0;
        if (!readBlockHeaderAt(o, start, n, b, e))
            continue;
        if (e != handleStart)
            continue;
        name = n;
        basePt = b;
        found = true;
        break;
    }
    if (!found) {
        return false;
    }
    m_blockNames.insert(self.value, name);
    if (name.compare(QStringLiteral("*Model_Space"), Qt::CaseInsensitive) == 0)
        m_modelSpaceHeader = self.value;
    else if (name.compare(QStringLiteral("*Paper_Space"), Qt::CaseInsensitive) == 0)
        m_paperSpaceHeader = self.value;
    if (name.startsWith(QLatin1Char('*')))
        return true; // model/paper space and anonymous blocks need no def
    m_b.doc->createBlock(name, Vec2d{basePt.x, basePt.y});
    return true;
}

// Runs one entity decoder over the candidate data offsets and keeps the one
// whose stream closes on the handle-stream start. That self-check is what makes
// the ambiguous EED prefix harmless: a wrong alignment cannot place a bogus
// entity, it fails the closure test and the next candidate is tried.
bool DwgReader::decodeEntityAuto(Obj& o, EntCommon& e, EntDecoder fn)
{
    const Obj pristine = o;
    qint64 bestCand = -1;
    qint64 bestSlack = 0;
    QString trace;
    for (const qint64 cand : e.dataStarts) {
        Obj probe = pristine;
        EntCommon common = e;
        if (!openEntityAt(probe, common, cand)) {
            trace += QStringLiteral(" cand=%1 open:%2").arg(cand).arg(m_openReason);
            continue;
        }
        m_b.dry = true;
        const bool okDry = (this->*fn)(probe, common);
        m_b.dry = false;
        if (!okDry || probe.d.failed()) {
            trace += QStringLiteral(" cand=%1 dry:%2/%3")
                         .arg(cand)
                         .arg(probe.d.pos())
                         .arg(probe.d.end());
            continue;
        }
        const qint64 slack = probe.d.pos() - probe.d.end();
        if (slack < -8 || slack > 8) {
            // The decoder ran but did not close on the handle stream: the record
            // was read from the wrong place. Named, so a palier can be judged.
            trace += QStringLiteral(" cand=%1 slack=%2").arg(cand).arg(slack);
            continue;
        }
        if (bestCand < 0 || std::abs(slack) < std::abs(bestSlack)) {
            bestCand = cand;
            bestSlack = slack;
        }
    }
    if (bestCand < 0) {
        if (m_trace) {
            fprintf(stderr,
                    "FAIL type=%s size=%u cands=%d dataStart=%lld dataEnd=%lld "
                    "handleStart=%lld bit=%d open=%s |%s\n",
                    typeName(o.type).toUtf8().constData(), o.size,
                    int(e.dataStarts.size()), (long long)o.dataStart,
                    (long long)o.dataEnd,
                    (long long)o.handleStart, o.type,
                    m_openReason.toUtf8().constData(),
                    trace.toUtf8().constData());
        }
        return false;
    }
    Obj real = pristine;
    EntCommon committed = e;
    if (!openEntityAt(real, committed, bestCand))
        return false;
    o = real;
    e = committed;
    return (this->*fn)(o, e);
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------
QString DwgReader::typeName(int type) const
{
    if (type >= 0 && type < int(sizeof(kTypes) / sizeof(kTypes[0])) &&
        kTypes[type])
        return QString::fromLatin1(kTypes[type]);
    if (type >= 500) {
        const QString cls = m_classes.value(type - 500);
        if (!cls.isEmpty())
            return cls;
        return QStringLiteral("CLASS_%1").arg(type - 500);
    }
    return QStringLiteral("TYPE_%1").arg(type);
}

// Is this entity owned by a BLOCK_HEADER rather than by model/paper space?
// The probe is the same closure-driven one the main pass uses: an entity whose
// prologue cannot be trusted must never silently become block content.
bool DwgReader::blockOwnedEntity(Obj& o, EntCommon& e, QString& ownerName)
{
    if (!m_r2004 || !isEntityType(o.type))
        return false;
    if (!entityPrologue(o, e) || e.dataStarts.isEmpty())
        return false;
    if (!openEntityAt(o, e, e.dataStarts.first()))
        return false;
    const bool drawingContent =
        e.entmode != 0 ||
        (e.entmode == 0 && e.owner == m_modelSpaceHeader) ||
        (e.entmode == 0 && e.owner == m_paperSpaceHeader);
    if (drawingContent)
        return false;
    ownerName = m_blockNames.value(e.owner);
    // Anonymous owners (*Model_Space, *Paper_Space, *D…/*U…) are block content
    // too: place() has no BlockDef for them, so they stay counted-and-skipped
    // rather than being decoded and dropped after incrementing `imported`.
    return true;
}

void DwgReader::prepareBlockInstantiation()
{
    if (!m_r2004)
        return;
    // (a) Which definitions does an INSERT actually reference? Every INSERT of
    // the object map counts, including one nested inside a block: a nested
    // reference is part of the graph the renderer will walk. A dry parse keeps
    // the document untouched at this stage.
    for (const auto& entry : m_objMap) {
        Obj o;
        if (!openObject(entry.second, o) || o.type != T_INSERT)
            continue;
        EntCommon e;
        if (!entityPrologue(o, e))
            continue;
        m_insertProbeName.clear();
        if (decodeEntityAuto(o, e, &DwgReader::probeInsert) &&
            !m_insertProbeName.isEmpty() &&
            !m_insertProbeName.startsWith(QLatin1Char('*')))
            m_referencedBlocks.insert(m_insertProbeName);
    }
    m_insertProbeName.clear();

    // (b) How many block-owned entities would be materialised? The verdict is
    // taken BEFORE the first one decodes, so a file over the ceiling never
    // leaves a partial drawing on screen. Counting stops at the first excess.
    for (const auto& entry : m_objMap) {
        Obj o;
        if (!openObject(entry.second, o))
            continue;
        Obj probe = o;
        EntCommon pe;
        QString owner;
        if (!blockOwnedEntity(probe, pe, owner))
            continue;
        // Anonymous owners have no BlockDef to instantiate into; leaving them
        // out of the budget keeps it equal to the entities actually placed.
        if (owner.isEmpty() || owner.startsWith(QLatin1Char('*')) ||
            !m_referencedBlocks.contains(owner))
            continue;
        if (++m_blockToInstantiate > m_blockCeiling) {
            m_namedRefusal = true;
            m_refusal = QStringLiteral(
                            "%1: %2 exceeds the block-instantiation ceiling: "
                            "%3 entities belong to the %4 block definitions "
                            "referenced by an INSERT, past the limit of %5. "
                            "Refusing by name instead of drawing a partial "
                            "plan; VIKICAD_DWG_BLOCK_MAX can only lower the "
                            "limit (décision de Lex, 2026-12-12)")
                            .arg(m_version, m_path)
                            .arg(m_blockToInstantiate)
                            .arg(m_referencedBlocks.size())
                            .arg(m_blockCeiling);
            return;
        }
    }
}

void DwgReader::decodeObjects()
{
    // Pass 1: tables and block headers, so layers and block names exist before
    // the geometry that references them.
    for (const auto& entry : m_objMap) {
        Obj o;
        if (!openObject(entry.second, o))
            continue;
        bool ok = true;
        switch (o.type) {
        case T_LAYER:
            ++m_tableObjects;
            ok = decodeLayer(o);
            break;
        case T_STYLE:
        case T_LTYPE:
            ++m_tableObjects;
            ok = decodeTableNameOnly(o);
            break;
        case T_BLOCK_HEADER:
            ++m_tableObjects;
            ok = decodeBlockHeader(o);
            break;
        default:
            break;
        }
        if (!ok && m_trace)
            fprintf(stderr, "table object type=%d handle=%llu failed: %s\n",
                    int(o.type), (unsigned long long)o.selfHandle,
                    m_openReason.toUtf8().constData());
        Q_UNUSED(ok)
    }

    // Décision de Lex, 2026-12-12 (option B): decide the block policy now that
    // pass 1 has named the block headers, but BEFORE the first geometry entity
    // decodes. Over the ceiling this is a FINAL refusal: no partial drawing.
    prepareBlockInstantiation();
    if (m_namedRefusal)
        return;

    // Pass 2: geometry, in file order. Every entity is decoded through
    // decodeEntityAuto, which tries the few plausible EED alignments and keeps
    // the one whose data stream closes on the handle stream.
    for (const auto& entry : m_objMap) {
        Obj o;
        if (!openObject(entry.second, o))
            continue;
        // A pending 2D polyline ends as soon as anything but its vertices or
        // its SEQEND shows up.
        if (o.type != T_VERTEX_2D && o.type != T_SEQEND)
            emitPendingPolyline();
        const QString name = typeName(o.type);
        EntCommon e;
        bool ok = true;
        // Palier P2 block policy (décision de Lex, 2026-12-12): only the
        // definitions an INSERT references are materialised, into their
        // BlockDef by place(). The others are counted by type and named in the
        // report. The 1 000 000 ceiling was checked BEFORE any geometry was
        // decoded (prepareBlockInstantiation), so this pass cannot leave a
        // partial drawing behind.
        Obj probe = o;
        EntCommon pe;
        QString owner;
        if (blockOwnedEntity(probe, pe, owner) &&
            !m_referencedBlocks.contains(owner)) {
            ++m_blockOwned;
            ++m_blockOwnedTypes[name];
            continue;
        }
        switch (o.type) {
        case T_LAYER: case T_STYLE: case T_LTYPE: case T_BLOCK_HEADER:
            continue; // done in pass 1
        case T_LINE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeLine);
            break;
        case T_POINT:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodePoint);
            break;
        case T_CIRCLE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeCircle);
            break;
        case T_ARC:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeArc);
            break;
        case T_ELLIPSE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeEllipse);
            break;
        case T_SPLINE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeSpline);
            break;
        case T_LWPOLYLINE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeLwPolyline);
            break;
        case T_POLYLINE_2D:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodePolyline2D);
            break;
        case T_VERTEX_2D:
            ok = entityPrologue(o, e) &&
                 decodeEntityAuto(o, e, &DwgReader::decodeVertex2DWrapper);
            break;
        case T_SEQEND:
            ok = entityPrologue(o, e) && (emitPendingPolyline(), true);
            break;
        case T_TEXT:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeTextEntity);
            break;
        case T_MTEXT:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeMText);
            break;
        case T_INSERT:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeInsert);
            break;
        case T_ATTRIB:
            ok = entityPrologue(o, e) &&
                 decodeEntityAuto(o, e, &DwgReader::decodeAttribWrapper);
            break;
        case T_ATTDEF:
            ok = entityPrologue(o, e) &&
                 decodeEntityAuto(o, e, &DwgReader::decodeAttDefWrapper);
            break;
        case T_HATCH:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeHatch);
            break;
        case T_RAY:
        case T_XLINE:
            ok = entityPrologue(o, e) && decodeEntityAuto(o, e, &DwgReader::decodeXLine);
            break;
        case T_SOLID:
        case T_TRACE:
        case T_3DFACE:
            ok = entityPrologue(o, e) &&
                 decodeEntityAuto(o, e, &DwgReader::decodeSolidLikeWrapper);
            break;
        case T_BLOCK:
        case T_ENDBLK:
            // Structural markers: the owner handle routes the content, so the
            // pair itself carries nothing to place.
            ok = entityPrologue(o, e);
            break;
        default:
            if (isEntityType(o.type) || m_classKind.value(o.type - 500) == 0x1f2)
                m_b.skip(name); // named, counted, never silent
            else
                ++m_b.ignoredObjects; // table/object without geometry
            continue;
        }
        // Structural objects that carry no geometry of their own: a 2D
        // polyline's vertices and SEQEND, and the BLOCK/ENDBLK markers of a
        // block definition. They are consumed, never lost, and counting them is
        // what makes the report add up to the object map.
        if (ok && (o.type == T_VERTEX_2D || o.type == T_SEQEND ||
                   o.type == T_BLOCK || o.type == T_ENDBLK))
            ++m_mergedObjects;
        if (!ok) {
            ++m_b.decodeErrors;
            // A type the reader could not close is data loss like any other:
            // it goes in the named counters, not only in the note list, so no
            // import can ever report ok:true with unaccounted geometry.
            m_b.skip(name + QStringLiteral("_UNDECODED"));
            if (m_notes.size() < 64)
                m_notes << QStringLiteral("%1 at offset %2 could not be decoded")
                               .arg(name)
                               .arg(entry.second);
        }
    }
    emitPendingPolyline();
}

// The published report of an import: which container was read, how many
// objects the map held, what the reader placed (per type) and every object it
// left out with its DWG name and population. Two imports of the same file
// produce the same JSON, so a report can be compared, diffed and stored; the
// arrays are sorted (population desc, then name) for that reason.
QJsonObject DwgReader::buildReport(const QString& version) const
{
    QJsonObject report;
    report[QStringLiteral("format")] = version;
    report[QStringLiteral("container")] =
        m_r2007 ? QStringLiteral("R2007 Reed-Solomon")
                : (m_r2004 ? QStringLiteral("R2004") : QStringLiteral("R2000"));
    report[QStringLiteral("objectsInMap")] = qint64(m_objMap.size());
    report[QStringLiteral("placed")] = m_b.imported;
    report[QStringLiteral("unknownTotal")] = m_b.skipped;
    report[QStringLiteral("objectsWithoutGeometry")] = m_b.ignoredObjects;
    // Table records (LAYER, STYLE, LTYPE, BLOCK_HEADER) are decoded for their
    // names and are neither placed entities nor unknown objects; counting them
    // closes the arithmetic: placed + unknown + block-owned + without-geometry
    // + table records == objectsInMap.
    report[QStringLiteral("tableRecords")] = m_tableObjects;
    // A 2D polyline keeps its vertices and its SEQEND in the object stream but
    // places one entity; those objects are consumed, not lost, and counting
    // them keeps the arithmetic exact.
    report[QStringLiteral("mergedObjects")] = m_mergedObjects;

    QList<QPair<QString, int>> sorted;
    for (auto it = m_b.skippedCounts.constBegin(); it != m_b.skippedCounts.constEnd();
         ++it)
        sorted.append({it.key(), it.value()});
    std::sort(sorted.begin(), sorted.end(),
              [](const QPair<QString, int>& a, const QPair<QString, int>& b) {
                  if (a.second != b.second)
                      return a.second > b.second;
                  return a.first < b.first;
              });
    QJsonArray unknown;
    for (const auto& entry : sorted)
        unknown.append(QJsonObject{{QStringLiteral("type"), entry.first},
                                   {QStringLiteral("count"), entry.second}});
    report[QStringLiteral("unknownObjects")] = unknown;

    QList<QPair<QString, int>> mapped;
    for (auto it = m_b.typeCounts.constBegin(); it != m_b.typeCounts.constEnd(); ++it)
        mapped.append({it.key(), it.value()});
    std::sort(mapped.begin(), mapped.end(),
              [](const QPair<QString, int>& a, const QPair<QString, int>& b) {
                  if (a.second != b.second)
                      return a.second > b.second;
                  return a.first < b.first;
              });
    QJsonArray placed;
    for (const auto& entry : mapped)
        placed.append(QJsonObject{{QStringLiteral("type"), entry.first},
                                  {QStringLiteral("count"), entry.second}});
    report[QStringLiteral("mappedObjects")] = placed;

    report[QStringLiteral("blockOwnedEntities")] = m_blockOwned;
    // The block policy, as numbers: which definitions an INSERT references,
    // how many of their entities were instantiated, and the ceiling that was
    // checked before the first one was decoded (décision de Lex, 2026-12-12).
    report[QStringLiteral("blockReferencedDefinitions")] = m_referencedBlocks.size();
    report[QStringLiteral("blockEntitiesToInstantiate")] = m_blockToInstantiate;
    report[QStringLiteral("blockEntitiesInstantiated")] = m_b.blockEntities;
    report[QStringLiteral("blockInstantiationCeiling")] = m_blockCeiling;
    return report;
}

DwgNativeResult DwgReader::run()
{
    QElapsedTimer timer;
    timer.start();
    DwgNativeResult result = runImpl();
    result.elapsedMs = timer.elapsed();
    // Time is part of the published account (docs/DWG_NATIF.md §5, "Perf"):
    // it goes in the report and on the last message line, so a corpus table
    // is rebuilt from the product and not from a `time` wrapper.
    result.report[QStringLiteral("elapsedMs")] = result.elapsedMs;
    if (result.ok)
        result.detail += QStringLiteral("\nread in %1 s")
                             .arg(result.elapsedMs / 1000.0, 0, 'f', 2);
    return result;
}

DwgNativeResult DwgReader::runImpl()
{
    DwgNativeResult result;
    m_trace = qEnvironmentVariableIsSet("VIKICAD_DWG_TRACE");
    const QString version = dwgNativeVersion(m_path);
    if (version.isEmpty()) {
        result.error = QStringLiteral("not a DWG file (no ACnnnn signature)");
        return result;
    }
    // The router is the only place that knows which generations this reader
    // decodes (core/io/DwgRoute.cpp): the reader never keeps a second table.
    const DwgRoute route = dwgRouteForSignature(version);
    if (!route.isNative()) {
        result.unsupported = true;
        result.error = route.reason;
        return result;
    }
    const bool r2004 = version == QLatin1String("AC1024") ||
                       version == QLatin1String("AC1027") ||
                       version == QLatin1String("AC1032");
    const bool r2007 = version >= QLatin1String("AC1021") &&
                       version <= QLatin1String("AC1023");
    // Memory budget (docs/DWG_NATIF.md §5): the guard is RAM, not a GiB cap —
    // the point of this reader is to open big drawings (décision de Lex,
    // 2026-12-08). The measured model costs 1.6-1.8x the file size; the budget is
    // 70 % of the machine's RAM (VIKICAD_DWG_MAX_MB pins it). A 31 GiB
    // workstation opens a ~12 GiB drawing and refuses a 30 GiB one with the
    // numbers. The refusal is FINAL (`fatal`): the converter chain is not a way
    // to make an oversized drawing fit, it costs ten gigabytes more.
    const qint64 fileBytes = QFileInfo(m_path).size();
    const qint64 budgetBytes = dwgMemoryBudgetBytes();
    const qint64 needBytes = estimatedDwgRssBytes(fileBytes);
    const qint64 freeBytes = availableRamBytes();
    const bool overridden = memoryBudgetOverridden();
    // A budget under 1 GiB is written whole ("1 Mo") as in the earlier
    // refusals; sizes and estimates keep one decimal ("5120.0 Mo").
    const QString budgetLabel = memoryBytesLabel(budgetBytes, 0);
    const QString needLabel = memoryBytesLabel(needBytes, 1);
    const QString freeLabel = freeBytes > 0 ? memoryBytesLabel(freeBytes, 1)
                                            : QStringLiteral("unknown");
    // The override changes what the budget MEANS, not just its value: with
    // VIKICAD_DWG_MAX_MB the 70 % model is gone, so saying it here is false.
    const QString budgetOrigin =
        overridden
            ? QStringLiteral("fixed by VIKICAD_DWG_MAX_MB")
            : QStringLiteral("70 % of the machine's RAM (no VIKICAD_DWG_MAX_MB set)");
    // The value that lifts the guard is the one this file actually needs,
    // rounded up to whole megabytes so the user can paste it as-is.
    const qint64 neededMb = (needBytes + 1024 * 1024 - 1) / (1024 * 1024);
    if (needBytes > budgetBytes) {
        result.fatal = true;
        // Everything Lex asked to see (chemin, taille, besoin, budget, RAM
        // libre, variable) goes in the cause: `dwgUnreadableMessage` puts it in
        // the CLI `message`, not in the raw `detail` where it can be missed.
        result.error = QStringLiteral(
                           "%1: %2 is %3; reading it costs about %4 of RAM on "
                           "the measured 1.8x model, past the native reader's "
                           "budget of %5, %6 (%7 RAM free). Set "
                           "VIKICAD_DWG_MAX_MB=%8 Mo to force this file "
                           "(docs/DWG_NATIF.md §5) — refused by name instead of "
                           "pushing the session into swap")
                           .arg(route.label(), m_path, memoryBytesLabel(fileBytes, 1),
                                needLabel, budgetLabel, budgetOrigin, freeLabel)
                           .arg(neededMb);
        result.detail = QStringLiteral(
                            "file: %1\nsize: %2\nestimated RSS: %3\n"
                            "budget: %4 (%5)\nMemAvailable: %6\n"
                            "VIKICAD_DWG_MAX_MB: %7 Mo to force the file")
                            .arg(m_path, memoryBytesLabel(fileBytes, 1), needLabel,
                                 budgetLabel, budgetOrigin, freeLabel)
                            .arg(neededMb);
        return result;
    }
    m_r2004 = r2004 || r2007;
    m_r2007 = r2007;
    m_is2010 = r2004;
    m_version = version;
    m_strings = m_r2004;  // R2007+: strings in a separate UTF-16 stream
    m_is2018 = version == QLatin1String("AC1032");
    m_is2013 = version == QLatin1String("AC1027") || m_is2018;
    // has_ds_data is SINCE R_2013: a 2010 file does not carry the bit.
    m_hasDsData = m_is2013;
    if (!load()) {
        if (m_namedRefusal) {
            // A corrupt page or a container this reader does not know: the
            // verdict is stated here, it is not handed to the fallback chain.
            result.error = m_refusal;
            result.detail = m_containerNotes.join(QLatin1Char('\n'));
            if (m_trace)
                fprintf(stderr, "native DWG refusal: %s\n",
                        result.error.toUtf8().constData());
            return result;
        }
        result.error = m_containerFailure.isEmpty()
                           ? m_notes.join(QStringLiteral("; "))
                           : m_containerFailure;
        result.detail = m_notes.join(QLatin1Char('\n'));
        result.unsupported = m_tooLarge;
        if (m_trace)
            fprintf(stderr, "native DWG load failure: %s\n%s\n",
                    result.error.toUtf8().constData(),
                    result.detail.toUtf8().constData());
        return result;
    }
    if (!parseHeader()) {
        result.error = QStringLiteral(
                           "this %1 DWG has a header the native reader cannot "
                           "trust: %2")
                           .arg(version, m_notes.join(QStringLiteral("; ")));
        result.detail = m_notes.join(QLatin1Char('\n'));
        return result;
    }
    parseClasses();
    if (!parseObjectMap()) {
        result.error = QStringLiteral(
                           "this %1 DWG has no usable object map: %2")
                           .arg(version, m_notes.join(QStringLiteral("; ")));
        result.detail = m_notes.join(QLatin1Char('\n'));
        return result;
    }
    decodeObjects();
    if (m_namedRefusal) {
        // The block ceiling was crossed between pass 1 and pass 2: no geometry
        // was decoded, so there is nothing partial to publish. FINAL refusal.
        result.fatal = true;
        result.error = m_refusal;
        result.detail = m_containerNotes.join(QLatin1Char('\n'));
        if (m_trace)
            fprintf(stderr, "native DWG block ceiling refusal: %s\n",
                    result.error.toUtf8().constData());
        return result;
    }
    noteModelSpace();

    // Model units: the corpus is millimetres, and the DXF path defaults to mm
    // ($INSUNITS = 4). $INSUNITS itself is not decoded yet (see the header note).
    m_b.doc->setDisplayUnits(DisplayUnits::Millimeters);

    result.ok = true;
    result.imported = m_b.imported;
    result.skipped = m_b.skipped;
    result.skippedTypes = m_b.skippedTypes;
    result.typeCounts = m_b.typeCounts;
    result.skippedCounts = m_b.skippedCounts;
    result.report = buildReport(version);
    result.document = std::move(m_b.doc);
    QStringList messages;
    // The generation and the reader first: a success names what read the file
    // (docs/DWG_NATIF.md §5, "Critère transverse"), then the counts. One line,
    // not two — the summary sentence already carries the version, so this one
    // leads with it and keeps the "native R2000/R2004-container reader" phrase
    // the older assertions and the bench tables key on.
    messages << QStringLiteral("%1: native %2 reader: %3 objects in the map, %4 "
                               "entities placed, %5 typed out, %6 objects "
                               "without geometry, %7 block entities, %8 "
                               "paper-space entities")
                    .arg(route.label())
                    .arg(m_r2007 ? QStringLiteral("R2007 Reed-Solomon")
                                 : (m_r2004 ? QStringLiteral("R2004-container")
                                            : QStringLiteral("R2000")))
                    .arg(m_objMap.size())
                    .arg(m_b.imported)
                    .arg(m_b.skipped)
                    .arg(m_b.ignoredObjects)
                    .arg(m_b.blockEntities)
                    .arg(m_b.paperSpaceEntities);
    if (m_r2004) {
        // The block policy, stated with its numbers (décision de Lex,
        // 2026-12-12): what was materialised for the INSERTs, and what was
        // counted but not instantiated because no INSERT references it.
        if (m_b.blockEntities > 0)
            messages << QStringLiteral("%1 block-owned entities instantiated "
                                       "into %2 block definitions referenced "
                                       "by an INSERT (ceiling %3)")
                            .arg(m_b.blockEntities)
                            .arg(m_referencedBlocks.size())
                            .arg(m_blockCeiling);
        if (m_blockOwned > 0) {
            QStringList top;
            QList<QPair<int, QString>> sorted;
            for (auto it = m_blockOwnedTypes.constBegin();
                 it != m_blockOwnedTypes.constEnd(); ++it)
                sorted.append({-it.value(), it.key()});
            std::sort(sorted.begin(), sorted.end());
            for (int i = 0; i < sorted.size() && i < 12; ++i)
                top << QStringLiteral("%1 %2").arg(-sorted[i].first).arg(sorted[i].second);
            messages << QStringLiteral("%1 block-owned entities counted, not "
                                       "instantiated (no INSERT references "
                                       "their block; top types: %2)")
                            .arg(m_blockOwned)
                            .arg(top.join(QStringLiteral(", ")));
        }
    }
    if (m_b.decodeErrors > 0)
        messages << QStringLiteral("%1 objects could not be decoded")
                        .arg(m_b.decodeErrors);
    if (!m_b.skippedTypes.isEmpty()) {
        // With their counts: "types left out" is a verdict, so it carries the
        // population that made it (a type named once is not a defect, a type
        // named 3 000 times is).
        QStringList named;
        for (const QString& t : m_b.skippedTypes)
            named << QStringLiteral("%1 %2").arg(m_b.skippedCounts.value(t)).arg(t);
        messages << QStringLiteral("types left out (named, counted): %1")
                        .arg(named.join(QStringLiteral(", ")));
    }
    messages << QStringLiteral("$INSUNITS is not decoded yet: geometry taken in "
                               "drawing units, document declared in mm");
    messages << m_containerNotes;
    if (!m_notes.isEmpty())
        messages << m_notes.mid(0, 8);
    result.detail = messages.join(QLatin1Char('\n'));
    if (m_b.imported == 0 && m_b.skipped == 0) {
        result.ok = false;
        result.error = QStringLiteral(
                           "this %1 DWG decoded to no entity at all: %2")
                           .arg(version, m_notes.value(0, QStringLiteral(
                                                     "empty object stream")));
        return result;
    }
    return result;
}

} // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
QString dwgNativeVersion(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray sig = f.read(6);
    if (sig.size() != 6 || !sig.startsWith("AC"))
        return QString();
    return QString::fromLatin1(sig);
}

bool dwgNativeHandles(const QString& path)
{
    return dwgRoute(path).isNative();
}

DwgNativeResult importDwgNative(const QString& path)
{
    DwgReader reader(path);
    return reader.run();
}

} // namespace viki
