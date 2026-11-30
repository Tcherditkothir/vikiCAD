#include "io/PcbDocPadStack.h"

#include <cmath>

#include "pcb/LayerTable.h"

namespace viki {
namespace io {

namespace {

int u8(const QByteArray& d, int o)
{
    return o >= 0 && o < d.size() ? int(static_cast<unsigned char>(d.at(o))) : 0;
}

qint32 s32(const QByteArray& d, int o)
{
    if (o < 0 || o + 4 > d.size())
        return 0;
    const quint32 v = quint32(static_cast<unsigned char>(d.at(o)))
                      | (quint32(static_cast<unsigned char>(d.at(o + 1))) << 8)
                      | (quint32(static_cast<unsigned char>(d.at(o + 2))) << 16)
                      | (quint32(static_cast<unsigned char>(d.at(o + 3))) << 24);
    return qint32(v);
}

pcb::PadSize sizeAt(const QByteArray& sub5, int offset, double unitMm)
{
    return pcb::PadSize{double(s32(sub5, offset)) * unitMm,
                        double(s32(sub5, offset + 4)) * unitMm};
}

bool sameSize(const pcb::PadSize& a, const pcb::PadSize& b)
{
    // One file unit (2.54e-6 mm): two lengths that differ by less than a unit
    // are the same number written twice, and an entry that repeats the drawing
    // is not information.
    constexpr double kUnit = 1e-6;
    return std::abs(a.w - b.w) < kUnit && std::abs(a.h - b.h) < kUnit;
}

} // namespace

PadStackRead readPadStackTable(const QByteArray& sub5, const QByteArray& sub6, double unitMm)
{
    PadStackRead r;
    if (sub5.size() < 63) {
        r.error = QStringLiteral("pad sub-record 5 is %1 byte(s); the pad mode sits at byte 62")
                      .arg(sub5.size());
        return r;
    }
    const pcb::PadSize top = sizeAt(sub5, 21, unitMm);
    r.padMode = u8(sub5, 62);
    if (r.padMode < 0 || r.padMode > 2) {
        r.error = QStringLiteral("pad mode %1 is not one of SIMPLE(0), TOP_MIDDLE_BOTTOM(1), "
                                 "FULL_STACK(2)")
                      .arg(r.padMode);
        return r;
    }

    // The per-layer copper of a pad, as (layer key, size). SIMPLE pads have one
    // size everywhere and Altium still writes a table for them (52 of the 202
    // pads on S5M0PCBA1); it repeats the top size and KiCad's importer ignores
    // it, so this reader ignores it too — that is what keeps every existing
    // board's digest where it was.
    std::vector<std::pair<int, pcb::PadSize>> stated;
    if (r.padMode == 1 || r.padMode == 2) {
        stated.emplace_back(pcb::PadStack::kInnerLayer, sizeAt(sub5, 29, unitMm)); // "mid"
        stated.emplace_back(32, sizeAt(sub5, 37, unitMm));                         // bottom
    }
    if (r.padMode == 2) {
        if (sub6.size() < 596) {
            // FULL_STACK without the table is a record that cannot be honoured:
            // the sizes it promises are exactly what is missing.
            r.unreadable = true;
            r.error = QStringLiteral("sub-record 6 is %1 byte(s); the 29-layer table of a "
                                     "full-stack pad needs 596")
                          .arg(sub6.size());
            return r;
        }
        r.hasInnerTable = true;
        for (int i = 0; i < 29; ++i) {
            const pcb::PadSize sz{double(s32(sub6, i * 4)) * unitMm,
                                  double(s32(sub6, 116 + i * 4)) * unitMm};
            stated.emplace_back(i + 3, sz); // inner_size[0] is Altium layer 3 (MID2)
        }
    } else if (!sub6.isEmpty()) {
        // A table on a non-full-stack pad: legal in the file, ignored by the pad
        // mode that owns the pad — but its length is checked, so a framing bug
        // is reported rather than skipped.
        if (sub6.size() != 596 && sub6.size() != 628 && sub6.size() != 651) {
            r.unreadable = true;
            r.error = QStringLiteral("sub-record 6 is %1 byte(s); this reader knows 596, 628 "
                                     "and 651")
                          .arg(sub6.size());
            return r;
        }
        r.hasInnerTable = true;
    }

    // The per-layer SHAPES, read only to be counted: byte 50 is the mid shape,
    // 51 the bottom shape, and inner_shape[29] starts at 232.
    const int topShape = u8(sub5, 49);
    if (u8(sub5, 50) != topShape || u8(sub5, 51) != topShape)
        r.shapeDiffers = true;
    if (sub6.size() >= 261) {
        for (int i = 0; i < 29; ++i)
            if (u8(sub6, 232 + i) != topShape)
                r.shapeDiffers = true;
    }

    r.entries = int(stated.size());
    for (const auto& it : stated) {
        if (sameSize(it.second, top))
            continue; // the drawing already says it
        pcb::PadLayerEntry e;
        e.hasSize = true;
        e.size = it.second;
        // A later, more specific key wins: the exact inner layers (3..31) are
        // pushed after the INNER one, so a full-stack pad keeps both.
        r.stack.setEntry(it.first, e);
        r.applied += 1;
    }
    return r;
}

} // namespace io
} // namespace viki
