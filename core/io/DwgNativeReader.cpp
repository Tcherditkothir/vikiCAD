#include "DwgNativeReader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include <QFile>
#include <QSet>
#include <QStringDecoder>
#include <QStringList>

#include <drw_objects.h> // DRW::dxfColors — the ACI palette, already linked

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
constexpr int kMaxObjects = 4 * 1000 * 1000;
// Above this, palier P1's "whole file in RAM + full object map" model stops
// being defensible (measured: 460 Mo RSS for 75 Mo, 8,2 Go for 520 Mo). The
// refusal is named and immediate; palier P2 replaces it with a streaming map.
constexpr qint64 kMaxInMemoryBytes = 128LL * 1024 * 1024;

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
// The reader
// ---------------------------------------------------------------------------
class DwgReader {
public:
    explicit DwgReader(const QString& path) : m_path(path) {}

    DwgNativeResult run();

private:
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
        quint64 selfHandle = 0;
        Bits d;
        Bits h;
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
        QString layer;
    };

    bool load();
    bool parseHeader();
    void parseClasses();
    bool parseObjectMap();
    void decodeObjects();
    bool openObject(qint64 offset, Obj& o);
    using EntDecoder = bool (DwgReader::*)(Obj&, EntCommon&);
    bool entityPrologue(Obj& o, EntCommon& e);
    bool openEntityAt(Obj& o, EntCommon& e, qint64 dataStart);
    bool decodeEntityAuto(Obj& o, EntCommon& e, EntDecoder fn);
    void skipEed(Bits& d);
    quint64 resolveHandle(const Handle& h, quint64 self) const;

    QString typeName(int type) const;
    QString decodeText(const QByteArray& raw) const;
    QByteArray readRawString(Bits& d) const;
    QString readString(Bits& d) const;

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
    bool decodeInsert(Obj& o, EntCommon& e);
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
    QVector<QPair<quint64, qint64>> m_objMap; // handle, absolute file offset
    QHash<int, QString> m_classes;            // (type - 500) -> DXF name
    QHash<int, int> m_classKind;              // (type - 500) -> 0x1f2 / 0x1f3
    QHash<quint64, QString> m_blockNames;     // BLOCK_HEADER handle -> name
    quint64 m_modelSpaceHeader = 0;
    quint64 m_paperSpaceHeader = 0;
    bool m_tooLarge = false;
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

bool DwgReader::parseHeader()
{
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
            if (m_objMap.size() > kMaxObjects) {
                m_notes << QStringLiteral("object map over %1 entries")
                               .arg(kMaxObjects);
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
    o.dataStart = b.pos();
    const qint64 dataByte = o.dataStart >> 3;
    const qint64 endBit = std::min((dataByte + qint64(msize)) * 8, m_sizeBits);
    if (endBit <= o.dataStart)
        return false;
    o.d = Bits(m_data, o.dataStart, endBit);
    o.type = o.d.bs();
    return !o.d.failed();
}

// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------
bool DwgReader::entityPrologue(Obj& o, EntCommon& e)
{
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
    if (common.colorIndex > 0 && common.colorIndex < 256) {
        color.byLayer = false;
        color.rgb = NativeBuilder::aciToRgb(common.colorIndex);
    }
    e->setColor(color);
    m_b.count(type);

    // Route by owner handle: the model-space block header is the document,
    // a named block header is that block's definition, paper space and the
    // anonymous *D…/*U… blocks hold no model geometry (the DXF path drops them
    // too — but here they are counted before being dropped).
    const QString owner = m_blockNames.value(common.owner);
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
        if (owner.contains(QStringLiteral("Paper"), Qt::CaseInsensitive))
            ++m_b.paperSpaceEntities;
        return;
    }
    if (BlockDef* def = m_b.doc->blockByName(owner)) {
        def->entities.push_back(std::move(e));
        ++m_b.blockEntities;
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
    quint32 numBulges = 0, numWidths = 0;
    if (flag & 16)
        numBulges = o.d.bl();
    if (flag & 32)
        numWidths = o.d.bl();
    if (numBulges > 20000 || numWidths > 20000)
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
    const QString text = readString(o.d);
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
    o.d.bd();    // reference rectangle width
    const double height = o.d.bd();
    const quint16 attachment = o.d.bs();
    o.d.bs(); // flow direction
    o.d.bd(); // extents height
    o.d.bd(); // extents width
    const QString text = readString(o.d);
    readHandle(o.h); // style
    o.d.bs();        // line spacing style
    const double linespace = o.d.bd();
    o.d.bit();       // unknown_b0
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

bool DwgReader::decodeInsert(Obj& o, EntCommon& e)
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
    if (o.d.failed())
        return false;
    const quint64 blockHeader = resolveHandle(readHandle(o.h), o.selfHandle);
    if (hasAttribs) {
        readHandle(o.h); // first attribute
        readHandle(o.h); // last attribute
        readHandle(o.h); // seqend
    }
    auto entity = std::make_unique<InsertEntity>();
    entity->blockName = m_blockNames.value(blockHeader);
    entity->position = Vec2d{ins.x, ins.y};
    entity->rotation = rotation;
    entity->scale = sx;
    entity->scaleY = sy;
    if (entity->blockName.isEmpty()) {
        m_b.skip(QStringLiteral("INSERT_WITHOUT_BLOCK"));
        return true;
    }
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
    const QString text = readString(o.d); // value (ATTRIB) / default (ATTDEF)
    if (!(dataflags & 0x20))
        o.d.bs(); // generation
    if (!(dataflags & 0x40))
        o.d.bs(); // horizontal alignment
    if (!(dataflags & 0x80))
        o.d.bs(); // vertical alignment
    const QString tag = readString(o.d);
    o.d.bs();     // field length
    o.d.rc();     // flags
    if (isDef)
        readString(o.d); // prompt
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

bool DwgReader::decodeHatch(Obj& o, EntCommon& e)
{
    o.d.bd();    // elevation
    read3BD(o.d); // extrusion (FIELD_3BD)
    const QString patternName = readString(o.d);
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
    for (const qint64 cand : e.dataStarts) {
        Obj probe = pristine;
        EntCommon common = e;
        if (!openEntityAt(probe, common, cand))
            continue;
        m_b.dry = true;
        const bool okDry = (this->*fn)(probe, common);
        m_b.dry = false;
        if (!okDry || probe.d.failed())
            continue;
        const qint64 slack = probe.d.pos() - probe.handleStart;
        if (slack < -8 || slack > 8)
            continue;
        if (bestCand < 0 || std::abs(slack) < std::abs(bestSlack)) {
            bestCand = cand;
            bestSlack = slack;
        }
    }
    if (bestCand < 0)
        return false;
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
            ok = decodeLayer(o);
            break;
        case T_STYLE:
        case T_LTYPE:
            ok = decodeTableNameOnly(o);
            break;
        case T_BLOCK_HEADER:
            ok = decodeBlockHeader(o);
            break;
        default:
            break;
        }
    }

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

DwgNativeResult DwgReader::run()
{
    DwgNativeResult result;
    const QString version = dwgNativeVersion(m_path);
    if (version.isEmpty()) {
        result.error = QStringLiteral("not a DWG file (no ACnnnn signature)");
        return result;
    }
    if (version != QLatin1String("AC1015")) {
        result.unsupported = true;
        result.error = QStringLiteral(
                           "the native reader covers R2000 (AC1015) only; this "
                           "file is %1")
                           .arg(version);
        return result;
    }
    if (!load()) {
        result.error = m_notes.join(QStringLiteral("; "));
        result.detail = m_notes.join(QLatin1Char('\n'));
        result.unsupported = m_tooLarge;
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

    // Model units: the corpus is millimetres, and the DXF path defaults to mm
    // ($INSUNITS = 4). $INSUNITS itself is not decoded yet (see the header note).
    m_b.doc->setDisplayUnits(DisplayUnits::Millimeters);

    result.ok = true;
    result.imported = m_b.imported;
    result.skipped = m_b.skipped;
    result.skippedTypes = m_b.skippedTypes;
    result.typeCounts = m_b.typeCounts;
    result.skippedCounts = m_b.skippedCounts;
    result.document = std::move(m_b.doc);
    QStringList messages;
    messages << QStringLiteral("native R2000 reader: %1 objects in the map, %2 "
                               "entities placed, %3 typed out, %4 objects "
                               "without geometry, %5 block entities, %6 "
                               "paper-space entities")
                    .arg(m_objMap.size())
                    .arg(m_b.imported)
                    .arg(m_b.skipped)
                    .arg(m_b.ignoredObjects)
                    .arg(m_b.blockEntities)
                    .arg(m_b.paperSpaceEntities);
    if (m_b.decodeErrors > 0)
        messages << QStringLiteral("%1 objects could not be decoded")
                        .arg(m_b.decodeErrors);
    if (!m_b.skippedTypes.isEmpty())
        messages << QStringLiteral("types left out (named, counted): %1")
                        .arg(m_b.skippedTypes.join(QStringLiteral(", ")));
    messages << QStringLiteral("$INSUNITS is not decoded yet: geometry taken in "
                               "drawing units, document declared in mm");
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
    return dwgNativeVersion(path) == QLatin1String("AC1015");
}

DwgNativeResult importDwgNative(const QString& path)
{
    DwgReader reader(path);
    return reader.run();
}

} // namespace viki
