#pragma once

#include <QString>

namespace viki {
namespace pcb {

// The five object families the 2D canvas can show or hide as a group
// (PCBVIS). They are GROUPS over the reader's own `pcb.role` vocabulary
// (S5) — no new per-entity tag is invented:
//
//   tracks   track, arc            routed copper: a straight segment or the
//                                 16-segment polyline that stands for an arc
//   vias     via
//   pads     pad
//   texts    text, designator, comment
//   regions  fill, region, region_hole
//
// Anything else (an unknown role) belongs to no group and stays visible:
// hiding a family must never be a way to lose an object the reader did not
// classify.
enum class ObjKind { Tracks, Vias, Pads, Texts, Regions, None };

inline ObjKind kindOfRole(const QString& role)
{
    if (role == QLatin1String("track") || role == QLatin1String("arc"))
        return ObjKind::Tracks;
    if (role == QLatin1String("via"))
        return ObjKind::Vias;
    if (role == QLatin1String("pad"))
        return ObjKind::Pads;
    if (role == QLatin1String("text") || role == QLatin1String("designator") ||
        role == QLatin1String("comment"))
        return ObjKind::Texts;
    if (role == QLatin1String("fill") || role == QLatin1String("region") ||
        role == QLatin1String("region_hole"))
        return ObjKind::Regions;
    return ObjKind::None;
}

// The single-token name used by PCBVIS and by the layer panel checkboxes.
inline const char* kindToken(ObjKind kind)
{
    switch (kind) {
    case ObjKind::Tracks: return "tracks";
    case ObjKind::Vias: return "vias";
    case ObjKind::Pads: return "pads";
    case ObjKind::Texts: return "texts";
    case ObjKind::Regions: return "regions";
    case ObjKind::None: break;
    }
    return "";
}

// Case-insensitive lookup; ObjKind::None when `token` names no group.
inline ObjKind kindFromToken(const QString& token)
{
    const QString t = token.trimmed().toLower();
    if (t == QLatin1String("tracks") || t == QLatin1String("track") ||
        t == QLatin1String("arcs"))
        return ObjKind::Tracks;
    if (t == QLatin1String("vias") || t == QLatin1String("via"))
        return ObjKind::Vias;
    if (t == QLatin1String("pads") || t == QLatin1String("pad"))
        return ObjKind::Pads;
    if (t == QLatin1String("texts") || t == QLatin1String("text") ||
        t == QLatin1String("silk"))
        return ObjKind::Texts;
    if (t == QLatin1String("regions") || t == QLatin1String("region") ||
        t == QLatin1String("fills") || t == QLatin1String("fill"))
        return ObjKind::Regions;
    return ObjKind::None;
}

} // namespace pcb
} // namespace viki
