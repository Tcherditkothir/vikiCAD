#pragma once

#include <cstring>

#include <QByteArray>

#include <zlib.h>

#include "geom/Vec2d.h"

// THE ALTIUM CONTAINER FIXTURE — written by our own CfbWriter
// (io/altium/CfbWriter.h), never stored, never a vendor's bytes.
//
// This header holds the RECORD FRAMING only: the length-prefixed property
// record, the pad record with its six sub-records, the track record and the
// zlib wrapper an `.IntLib` uses. Two test files build libraries out of it —
// `test_pcblib.cpp` (the reader, judged on geometry) and `test_pcb_eco.cpp` (the
// bridge and the `comp.add` pour). Extracted so the framing has ONE definition:
// a change made for one of them cannot silently move the other, which is exactly
// what a copy-paste would let happen.
//
// The offsets are the ones `io/PcbDocIo.cpp` decodes and the reader was measured
// against: pad sub-record 5 (layer 0, position 13, sizes 21/29/37, hole 45,
// shapes 49-51, rotation 52, plated 60, pad mode 62), track sub-record (layer 0,
// net at 3, ends 13/21, width 29). Units are Altium's 1/10 000 mil.
namespace altiumfixture {

inline qint32 units(double mm)
{
    return qint32(std::llround(mm / (0.0254 * 1e-4)));
}

inline void put32(QByteArray& d, int v)
{
    for (int i = 0; i < 4; ++i)
        d.append(char((v >> (8 * i)) & 0xFF));
}

// The frame every Altium property record uses: u32 length, then the ASCII text.
inline QByteArray propRecord(const char* body)
{
    QByteArray out;
    put32(out, int(std::strlen(body)));
    out.append(body);
    return out;
}

// Sub-record 5 of a pad: the drawn geometry. 110 bytes = the short form, so the
// hole-rotation field is absent and the reader must answer 0 for it.
// `holeMm` and `plated` are stated so a fixture can carry a DRILLED pad (card
// LIB-6) and a BARE hole (card LIB-9: `plated=false`, what Altium writes for a
// mounting hole and what KiCad calls `np_thru_hole`). Defaults keep every
// existing fixture byte-identical.
inline QByteArray padSub5(int layer, viki::Vec2d pos, viki::Vec2d size, int shape,
                          double holeMm = 0.0, bool plated = true)
{
    QByteArray s(110, '\0');
    const auto w8 = [&s](int at, int v) { s[at] = char(v & 0xFF); };
    const auto w16 = [&s](int at, int v) {
        s[at] = char(v & 0xFF);
        s[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&s](int at, int v) {
        for (int i = 0; i < 4; ++i)
            s[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w8(0, layer);
    w16(3, 0xFFFF);  // no net: a library pad is on none
    w16(5, 0xFFFF);  // no polygon
    w16(7, 0xFFFF);  // no component
    w32(13, units(pos.x));
    w32(17, units(pos.y));
    w32(21, units(size.x));
    w32(25, units(size.y));
    w32(29, units(size.x));
    w32(33, units(size.y));
    w32(37, units(size.x));
    w32(41, units(size.y));
    w32(45, units(holeMm)); // 0 = surface mount
    w8(49, shape);
    w8(50, shape);
    w8(51, shape);
    char rot[8] = {0};
    std::memcpy(s.data() + 52, rot, 8);
    w8(60, plated ? 1 : 0); // the file's flag; the reader keeps it
    w8(62, 0);      // simple pad
    return s;
}

// One pad record: type byte 2, then SIX length-prefixed sub-records.
inline QByteArray padRecord(const char* designator, viki::Vec2d pos, viki::Vec2d size,
                            int layer = 1, int shape = 1, double holeMm = 0.0,
                            bool plated = true)
{
    QByteArray out;
    out.append(char(2));
    QByteArray name;
    name.append(char(std::strlen(designator)));
    name.append(designator);
    put32(out, name.size());
    out += name;
    for (int i = 0; i < 3; ++i) // sub-records 2, 3, 4: empty in these fixtures
        put32(out, 0);
    const QByteArray sub5 = padSub5(layer, pos, size, shape, holeMm, plated);
    put32(out, sub5.size());
    out += sub5;
    put32(out, 0); // sub-record 6: the per-layer table, absent here
    return out;
}

// One track record: type byte 4, one sub-record.
inline QByteArray trackRecord(int layer, viki::Vec2d a, viki::Vec2d b, double widthMm)
{
    QByteArray sub(36, '\0');
    sub[0] = char(layer);
    const auto w16 = [&sub](int at, int v) {
        sub[at] = char(v & 0xFF);
        sub[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&sub](int at, int v) {
        for (int i = 0; i < 4; ++i)
            sub[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w16(3, 0xFFFF);
    w32(13, units(a.x));
    w32(17, units(a.y));
    w32(21, units(b.x));
    w32(25, units(b.y));
    w32(29, units(widthMm));
    QByteArray out;
    out.append(char(4));
    put32(out, sub.size());
    out += sub;
    return out;
}

// The zlib stream an .IntLib carries in front of the byte that precedes it.
// Empty when zlib refuses (the caller asserts non-empty).
inline QByteArray deflateBytes(const QByteArray& in)
{
    uLongf cap = compressBound(uLong(in.size()));
    QByteArray out(int(cap), '\0');
    if (compress2(reinterpret_cast<Bytef*>(out.data()), &cap,
                  reinterpret_cast<const Bytef*>(in.constData()), uLong(in.size()),
                  Z_BEST_COMPRESSION)
        != Z_OK)
        return QByteArray();
    out.resize(int(cap));
    return out;
}

} // namespace altiumfixture
