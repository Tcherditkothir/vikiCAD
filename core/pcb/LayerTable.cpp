#include "pcb/LayerTable.h"

#include <algorithm>

namespace viki {
namespace pcb {

PcbLayerInfo pcbLayerInfo(int layer)
{
    const QString prefix = QStringLiteral("PCB_");
    if (layer == 1)
        return {prefix + QStringLiteral("Cu_Top"), 0xE53935, 20}; // Copper-Top
    if (layer == 32)
        return {prefix + QStringLiteral("Cu_Bottom"), 0x3D7EFF, 10}; // Copper-Bottom
    if (layer >= 2 && layer <= 31) {
        // Inner copper: distinct hues, all painted between bottom (10) and
        // top (20). Two-layer boards never reach this branch.
        static const quint32 hues[] = {0x2FBF71, 0x00BFA5, 0x8BC34A, 0xFFA000,
                                       0x9C27B0, 0x00ACC1, 0xAFB42B, 0xE64A19};
        const int i = (layer - 2) % 8;
        return {prefix + QStringLiteral("Cu_Mid%1").arg(layer - 1), hues[i],
                14 + std::min(layer - 2, 5)};
    }
    switch (layer) {
    case 33: return {prefix + QStringLiteral("Overlay_Top"), 0xF2D544, 40}; // Silk
    // Bottom silk is the same ink as top silk, one shade down so the two
    // overlays are never mistaken for one another; it paints under the top
    // side (rank 39) because that is where the bottom of the board is.
    // The whole BOTTOM side rides between the bottom copper (10) and the
    // inner layers (14): it is the far side of the board, so nothing of it
    // may paint over anything of the near side.
    case 34: return {prefix + QStringLiteral("Overlay_Bottom"), 0xB89B1E, 11};
    case 36: return {prefix + QStringLiteral("Paste_Bottom"), 0x8A9199, 12};
    case 38: return {prefix + QStringLiteral("Solder_Bottom"), 0x1F8F55, 13};
    case 35: return {prefix + QStringLiteral("Paste_Top"), 0xB0B7BD, 30};
    case 37: return {prefix + QStringLiteral("Solder_Top"), 0x2FBF71, 35}; // Mask
    case 55: return {prefix + QStringLiteral("DrillGuide"), 0x808080, 95};
    case 56: return {prefix + QStringLiteral("KeepOut"), 0xE000E0, 45};
    case 73: return {prefix + QStringLiteral("DrillDrawing"), 0x606060, 96};
    case 74: return {prefix + QStringLiteral("Multi"), 0xB0B0B0, 25};
    case 75: return {prefix + QStringLiteral("Connections"), 0x606060, 3};
    case 0: break;
    default: break;
    }
    if (layer >= 39 && layer <= 54)
        return {prefix + QStringLiteral("Plane%1").arg(layer - 38), 0x00A000, 20};
    if (layer >= 57 && layer <= 72) {
        // Mechanical layers never carry board features, but six identical grey
        // swatches in the Layers panel is how a real layer gets clicked by
        // mistake. Muted, still distinct hues.
        static const quint32 mechHues[] = {0x8FA3B0, 0x9E8FB0, 0xB09F8F,
                                           0x8FB09A, 0xA8B08F, 0xB08F9E,
                                           0x8F9EB0, 0xB0A88F};
        return {prefix + QStringLiteral("Mech%1").arg(layer - 56),
                mechHues[(layer - 57) % 8], 6};
    }
    return {prefix + QStringLiteral("Layer%1").arg(layer), 0x808080, 6};
}

bool isCopperLayer(int layer) { return layer >= 1 && layer <= 32; }

QString pcbLayerField(int layer)
{
    if (layer == 1) return QStringLiteral("TOP");
    if (layer == 32) return QStringLiteral("BOTTOM");
    if (layer >= 2 && layer <= 31) return QStringLiteral("MID%1").arg(layer - 1);
    switch (layer) {
    case 33: return QStringLiteral("OVERLAY_TOP");
    case 34: return QStringLiteral("OVERLAY_BOTTOM");
    case 35: return QStringLiteral("PASTE_TOP");
    case 36: return QStringLiteral("PASTE_BOTTOM");
    case 37: return QStringLiteral("SOLDER_TOP");
    case 38: return QStringLiteral("SOLDER_BOTTOM");
    case 55: return QStringLiteral("DRILL_GUIDE");
    case 56: return QStringLiteral("KEEPOUT");
    case 73: return QStringLiteral("DRILL_DRAWING");
    case 74: return QStringLiteral("MULTI");
    case 75: return QStringLiteral("CONNECTIONS");
    default: break;
    }
    if (layer >= 39 && layer <= 54) return QStringLiteral("PLANE%1").arg(layer - 38);
    if (layer >= 57 && layer <= 72) return QStringLiteral("MECH%1").arg(layer - 56);
    return QString();
}

int pcbLayerFromField(const QString& field)
{
    const QString f = field.trimmed().toUpper();
    if (f.isEmpty())
        return 0;
    bool numeric = false;
    const int asNumber = f.toInt(&numeric);
    if (numeric)
        return (asNumber > 0 && asNumber <= 1024) ? asNumber : 0;
    if (f == QLatin1String("TOP"))
        return 1;
    if (f == QLatin1String("BOTTOM"))
        return 32;
    if (f.startsWith(QLatin1String("MID"))) {
        bool ok = false;
        const int n = f.mid(3).toInt(&ok);
        return (ok && n >= 1 && n <= 30) ? n + 1 : 0;
    }
    if (f.startsWith(QLatin1String("PLANE"))) {
        bool ok = false;
        const int n = f.mid(5).toInt(&ok);
        return (ok && n >= 1 && n <= 16) ? n + 38 : 0;
    }
    // The full field name of every other layer ("OVERLAY_TOP", "MECH13", ...):
    // walk the table once rather than duplicate its numbering here.
    static const int kCandidates[] = {33, 34, 35, 36, 37, 38, 55, 56, 73, 74, 75};
    for (const int layer : kCandidates)
        if (pcbLayerField(layer) == f)
            return layer;
    for (int layer = 57; layer <= 72; ++layer)
        if (pcbLayerField(layer) == f)
            return layer;
    return 0;
}

std::vector<int> copperLayersFor(int layer, const std::vector<int>& boardLayers)
{
    if (layer == 74)
        return boardLayers.empty() ? std::vector<int>{1} : boardLayers;
    if (isCopperLayer(layer))
        return {layer};
    return {};
}

LayerId ensureBoardLayer(Document& doc, int layer)
{
    const PcbLayerInfo info = pcbLayerInfo(layer);
    const LayerId id = doc.ensureLayer(info.name, info.rgb);
    doc.setLayerRank(id, info.rank);
    return id;
}

} // namespace pcb
} // namespace viki
