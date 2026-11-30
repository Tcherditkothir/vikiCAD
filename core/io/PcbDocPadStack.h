#pragma once

#include <QByteArray>
#include <QString>

#include "pcb/PadStack.h"

// Pads6 PER-LAYER TABLE → pcb/PadStack (M9, PCB-B5).
//
// MEASURED, not supposed. The Pads6 stream of both reference boards was read
// byte by byte (2026-11-30) and the layout below is what the file says; KiCad
// 9's ALTIUM_DESIGNER importer (pcbnew/pcb_io/altium/altium_parser_pcb.cpp,
// APAD6::APAD6 and APAD6_SIZE_AND_SHAPE) reads the same bytes the same way and
// is the third-party judge for the format.
//
//   sub-record 5 (>= 110 bytes; both boards write 171)
//     0     layer code: 1 top, 32 bottom, 74 = every copper layer
//     21    top size, int32 X then int32 Y, 1/10 000 mil
//     29    mid size (the "inner layers" size of a top/middle/bottom pad)
//     37    bottom size
//     45    hole size
//     49    top shape, 50 mid shape, 51 bottom shape (1 circle/oval, 2 rect,
//           3 octagon — the reader's own mapping)
//     52    rotation, double, degrees
//     62    PAD MODE: 0 = simple (one size everywhere), 1 = top/middle/bottom,
//           2 = full stack (the table below carries each inner layer)
//   sub-record 6 (0, 596, 628 or 651 bytes — 651 on these boards)
//     0     inner_size[29].x, int32 each   (Altium copper layers 3..31)
//     116   inner_size[29].y, int32 each
//     232   inner_shape[29], one byte each
//     261   skip 1, hole shape 1, slot size 4, slot rotation 8
//     275   holeoffset[32].x (128 bytes), then holeoffset[32].y (128 bytes)
//     531   skip 1
//     532   alt_shape[32]   (rounded-rectangle codes; not a pad shape we model)
//     564   cornerradius[32]
//     ----  596 bytes read; the remaining bytes of a 651-byte record are the
//           newer tail Altium appends, which this reader does not interpret.
//
// WHAT IS KEPT, AND WHAT IS NOT. The table is read for the layers the pad
// really has more than one copper size on — a mode-1 pad's mid size, a
// full-stack pad's inner entries — and only the entries that DIFFER from the
// drawn (top) size are written, because an entry that repeats the drawing is
// not information: it is the same pad written twice, and writing it would move
// a document digest for nothing.
//
// The per-layer SHAPE table (inner_shape, alt_shape) is READ and COUNTED but not
// applied: this card's mandate is dimensions, and on both reference boards the
// only pads that differ per layer differ in SHAPE (2 pads on S5M0PCBA1, 3 on
// S5M0PCBB1, top rect / mid circle / bottom rect, sizes equal). The count is
// reported so that gap is visible, never silent.
namespace viki {
namespace io {

struct PadStackRead {
    pcb::PadStack stack;        // only the entries that differ from the drawn size
    bool hasInnerTable = false; // sub-record 6 carried the 29-layer table
    int entries = 0;            // layer entries the record states, differing or not
    int applied = 0;            // entries kept (they state a different size)
    bool shapeDiffers = false;  // some layer's SHAPE differs from the top shape
    int padMode = 0;            // 0 simple, 1 top/middle/bottom, 2 full stack
    bool unreadable = false;    // a sub-record 6 length this reader does not know
    QString error;              // set when the record cannot be read at all
};

// `sub5`, `sub6` are the raw Pads6 sub-records; `unitMm` is the file's length
// quantum (1e-4 mil = 2.54e-6 mm) — passed in so a test can read the fixture
// without reaching into the importer's internals.
PadStackRead readPadStackTable(const QByteArray& sub5, const QByteArray& sub6, double unitMm);

} // namespace io
} // namespace viki
