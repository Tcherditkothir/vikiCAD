#pragma once

#include <QString>
#include <QStringList>

#include "doc/Block.h"
#include "io/altium/PcbLibIo.h"

// THE BRIDGE: a footprint READ from an Altium library becomes a footprint
// BLOCK — the one geometry model this repository has (pcb/FootprintLib.h).
//
// Why a bridge and not a second model. The reader (io/altium/PcbLibIo.h) is a
// read result: it states name, pads, contour, texts, height and anchor, field
// by field. A `BlockDef` is where a footprint LIVES (card LIB-1). The two are
// not rivals: this file copies one into the other, and every entity it builds is
// the one the `.PcbDoc` reader builds for the same thing —
//
//   pad     closed zero-width polyline (or a circle) through pcb::padGeometry,
//           i.e. the SAME outline the board's pads have, on the layer the
//           record states, tagged `pcb.role="pad"` + `pcb.pad` + `pcb.layer`;
//   track   two-vertex polyline with the record's width, `pcb.role="track"`;
//   arc     sixteen-segment polyline, the reader's own declared approximation
//           (io/PcbDocIo.cpp `addArc` — an arc is not a new entity kind);
//   fill    closed four-vertex polyline, `pcb.role="fill"`;
//   region  closed polyline on the outline ring, `pcb.role="region"`;
//   text    TextEntity at its recorded height and rotation, `pcb.role="text"`.
//
// The block's `meta` carries what the library states ABOUT the footprint (the
// bag pcb/FootprintLib.h reads): name, height, description, courtyard and the
// copper side — each DERIVED by the reader and named as such there, never
// invented here. No 3D geometry: the reader exposes the model as a REFERENCE
// (name + GUID + stream), and a reference is not a mesh.
//
// What it does NOT do: write a `.vkd`, choose a designator, or place anything.
// Those are the pour's business (pcb::insertPcbLibFootprint) and the caller's.
namespace viki {

struct PcbLibBlockResult {
    bool ok = false;
    QString error;
    QStringList notes;   // what could not be carried, named (holes, 3D bodies)
    int pads = 0;
    int strokes = 0;     // tracks + arcs + fills + regions
    int texts = 0;
    Vec2d basePoint;     // the block's base point = the library anchor
};

// Fills `block` (its entities and its metadata) from `fp`. The block is CLEARED
// first: this builds a definition, it does not merge into one. False with a
// reason when the footprint states nothing a block could carry (no name).
PcbLibBlockResult buildPcbLibBlock(const PcbLibFootprint& fp, BlockDef& block);

} // namespace viki
