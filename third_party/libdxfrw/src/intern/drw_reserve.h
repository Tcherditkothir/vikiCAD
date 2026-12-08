/******************************************************************************
**  libDXFrw - Library to read/write DXF files (ascii & binary)              **
**                                                                           **
**  Copyright (C) 2016-2022 A. Stebich (librecad@mail.lordofbikes.de)        **
**  Copyright (C) 2011-2015 José F. Soriano, rallazz@gmail.com               **
**                                                                           **
**  This library is free software, licensed under the terms of the GNU       **
**  General Public License as published by the Free Software Foundation,     **
**  either version 2 of the License, or (at your option) any later version.  **
**  You should have received a copy of the GNU General Public License        **
**  along with this program.  If not, see <http://www.gnu.org/licenses/>.    **
******************************************************************************/

#ifndef DRW_RESERVE_H
#define DRW_RESERVE_H

#include <vector>
#include "drw_dbg.h"

namespace DRW
{
    /**
     * Template to protect vector<>.reserve() calls.
     * Malformed or suspicious input files can cause std::exceptions,
     * which are caught here to avoid crashes or other vulnerabilities.
     */
    template <typename T>
    bool reserve(std::vector<T> &list, const int size)
    {
        try {
            list.reserve( size);
        }
        catch (const std::exception& e) {
            DRW_DBG( "std::exception : ");
            DRW_DBG( e.what());
            DRW_DBG( " - ");
            DRW_DBG( size);
            DRW_DBG( "\n");
            return false;
        }
        catch (...) {
            DRW_DBG( "vector<>.reserve() exception : ");
            DRW_DBG( size);
            DRW_DBG( "\n");
            return false;
        }

        return true;
    }

    /**
     * A count read from a damaged stream is not a promise.
     *
     * reserve() catches an impossible ALLOCATION, not an impossible COUNT: a
     * corrupt record announcing 50 million spline control points reserves 400 MB
     * without complaint, then pushes past the end of the buffer for minutes
     * (measured 2026-12-07 on `TEMPLATE COMPLET YVES REV.6.dwg`, 10,5 Mo: the
     * import of the untouched origin/main binary does not return in 120 s).
     *
     * The bound has to be the WEAKEST true one, because a false refusal costs a
     * healthy drawing: measured the same day on `papineau -marie-anne.dwg`
     * (AC1027, 68 671 entities), a `minBytesPerItem` of 8 refused the whole file
     * — DWG 2010+ stores coordinates bit-packed (a repeated value takes a couple
     * of bits), so "8 bytes per vertex" is simply false. What cannot be false is
     * this: every item of a record is written inside the record's stream, so a
     * record cannot hold more items than its remaining bits. One bit per item is
     * the floor for any bit-packed encoding, and a corrupt 50-million count on a
     * 44-byte tail still fails it by five orders of magnitude.
     */
    template <typename Buffer>
    bool plausibleCount(const Buffer *buf, const long long count,
                        const int /*minBytesPerItem*/ = 1)
    {
        if (count < 0)
            return false;
        if (nullptr == buf)
            return true;
        const long long remainingBytes = buf->numRemainingBytes();
        if (remainingBytes < 0)
            return 0 == count;
        // One bit per item is the weakest assumption a bit-packed stream can
        // break; the 64-bit slack covers a reader that has already consumed part
        // of a header the count refers to.
        return count <= remainingBytes * 8 + 64;
    }
}
#endif // DRW_RESERVE_H
