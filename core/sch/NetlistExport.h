#pragma once

#include <QString>
#include <QStringList>

#include "sch/Netlist.h"

// S4 — NETLIST GATEWAYS.
//
// A netlist is worth nothing if the rest of the world cannot read it, so this
// file only knows two formats that OTHER tools open:
//
//  * "protel" — the Tango/Protel `.NET` dialect Altium Designer writes and
//    every board tool of that generation imports: four bracketed sections
//    `[Design] [Components] [Designators] [Nets]`, one `REF|FOOTPRINT` line per
//    component and one `NET|REF-PIN|REF-PIN` line per net.
//  * "kicad" — the s-expression netlist KiCad 6+ emits (`(export (version
//    "E"))`), so a diff against `kicad-cli sch export netlist` is a textual
//    diff and not a translation exercise.
//
// Both writers take a `Netlist` — the SAME object `NETLIST` prints and the GUI
// shows. That is the point: an export cannot disagree with the screen, because
// there is one netlist builder (sch/Netlist) and these are two renderings of
// it.
//
// Determinism is a contract, not a nicety: components are sorted by
// designator, nets by name, pins by designator then pin, and NO date/time is
// written (Altium stamps its netlists, which makes two exports of the same
// design differ on line 4 — a file that changes every run cannot be diffed,
// and the card asks for a diff). `design` is the sheet/project name written in
// the header; empty means "the document's own name" is unknown and the header
// stays generic.
namespace viki {
namespace sch {

struct NetExportResult {
    bool ok = false;
    QString error;
    QString format;  // "protel" | "kicad"
    QString path;
    int components = 0;
    int nets = 0;
    int pins = 0;
    int netsSkipped = 0; // nets with no pin at all (drawn but unconnected)
    int pinsSkipped = 0; // pins with no designator — named in `warnings`
    qint64 bytes = 0;
    QStringList warnings;
};

// One line per net, as the file will contain it — the CLI prints this so the
// operator sees the same strings the third party will parse.
QStringList protelNetlistLines(const Netlist& nl, const QString& design = QString());
QStringList kicadNetlistLines(const Netlist& nl, const QString& design = QString());

NetExportResult writeProtelNetlist(const Netlist& nl, const QString& path,
                                   const QString& design = QString());
NetExportResult writeKicadNetlist(const Netlist& nl, const QString& path,
                                  const QString& design = QString());

// `format` is "protel" | "net" | "altium" (all the same dialect) or "kicad" |
// "sexpr". Anything else is refused BY NAME.
NetExportResult writeNetlist(const Netlist& nl, const QString& path,
                             const QString& format, const QString& design = QString());

// The format a path's extension implies: `.NET` -> protel, `.kicad_net` /
// `.kicadnet` / `.net-kicad` -> kicad, "" when the extension says nothing.
QString netlistFormatForPath(const QString& path);

} // namespace sch
} // namespace viki
