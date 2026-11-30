#pragma once

#include <QString>

#include <cstdint>

#include "doc/Document.h"

// The Altium layer table, in ONE place.
//
// Altium numbers the layers the way the .PcbDoc file does (1 = top copper,
// 32 = bottom copper, 2..31 = the inner copper, 33/34 = the silkscreens,
// 35..38 = paste and mask, 55 = drill guide, 73 = drill drawing, 74 = the
// multi-layer code a through pad carries, 57..72 = mechanical). Two callers need
// that mapping — the .PcbDoc reader, which creates the layers, and the router,
// which has to put a new track on the layer the user named — so it lives here
// instead of in one of them. The colours and paint ranks are the CAM palette of
// doc/GerberRole.h, not an independent set: a board opened here reads exactly
// like the same board opened as a Gerber kit.
namespace viki {
namespace pcb {

struct PcbLayerInfo {
    QString name;      // "PCB_Cu_Top", "PCB_Overlay_Top", ...
    quint32 rgb = 0x808080;
    int rank = 10;     // paint order, lower paints first
};

PcbLayerInfo pcbLayerInfo(int layer);

// Copper is layers 1..32 (the multi-layer code 74 is not a copper layer, it is
// "every copper layer" and every caller treats it separately).
bool isCopperLayer(int layer);

// The layer's name as a report should say it: "TOP", "BOTTOM", "MID3",
// "OVERLAY_TOP", ... Empty for a number this table does not know.
QString pcbLayerField(int layer);

// The inverse: "TOP" -> 1, "BOTTOM" -> 32, "MID3" -> 4, "PLANE1" -> 39, or a
// decimal number read as the Altium layer code itself. 0 when the token names no
// layer — a caller that has to refuse must be able to say so.
int pcbLayerFromField(const QString& field);

// Finds the document layer for an Altium layer number, creating it (with its
// palette colour and paint rank) when the document does not carry it yet. This
// is what makes a NEW track land on a layer the layer panel already knows,
// instead of on layer "0" where no one would look for it.
LayerId ensureBoardLayer(Document& doc, int layer);

} // namespace pcb
} // namespace viki
