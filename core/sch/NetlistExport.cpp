#include "NetlistExport.h"

#include <algorithm>

#include <QFile>
#include <QFileInfo>
#include <QTextStream>

namespace viki {
namespace sch {
namespace {

// A netlist token may not carry the field separator, a newline or a trailing
// space: Altium's parser splits on '|' and trims, so anything else silently
// renames a net on the other side.
QString clean(const QString& s)
{
    QString out = s;
    out.replace(QLatin1Char('|'), QLatin1Char('_'));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return out.trimmed();
}

QString quoted(const QString& s)
{
    QString out = s;
    out.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    out.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

// A net with no name is still a net: KiCad names it after its first pin
// (`Net-(C1-Pad1)`), and so do we so the two netlists can be compared line by
// line instead of by looking away.
QString netName(const NetEntry& n, int index)
{
    if (!n.name.isEmpty())
        return n.name;
    for (const NetPin& p : n.pins) {
        if (!p.designator.isEmpty() && !p.pin.isEmpty())
            return QStringLiteral("Net-(%1-Pad%2)").arg(p.designator, p.pin);
    }
    return QStringLiteral("Net%1").arg(index + 1);
}

struct PinRef {
    QString designator;
    QString pin;
    QString name;
};

// Pins of a net, sorted: the diff against a third party must not depend on the
// order the union-find happened to visit them.
std::vector<PinRef> sortedPins(const NetEntry& n, int* skipped)
{
    std::vector<PinRef> pins;
    for (const NetPin& p : n.pins) {
        if (p.designator.isEmpty() || p.pin.isEmpty()) {
            ++*skipped;
            continue;
        }
        pins.push_back(PinRef{p.designator, p.pin, p.name});
    }
    std::sort(pins.begin(), pins.end(), [](const PinRef& a, const PinRef& b) {
        if (a.designator != b.designator)
            return a.designator < b.designator;
        return a.pin < b.pin;
    });
    return pins;
}

std::vector<const NetEntry*> sortedNets(const Netlist& nl)
{
    std::vector<const NetEntry*> nets;
    nets.reserve(nl.nets.size());
    for (const NetEntry& n : nl.nets)
        nets.push_back(&n);
    std::stable_sort(nets.begin(), nets.end(), [](const NetEntry* a, const NetEntry* b) {
        if (a->name.isEmpty() != b->name.isEmpty())
            return !a->name.isEmpty(); // named nets first
        return a->name < b->name;
    });
    return nets;
}

std::vector<const ComponentRec*> sortedComponents(const Netlist& nl)
{
    std::vector<const ComponentRec*> comps;
    comps.reserve(nl.components.size());
    for (const ComponentRec& c : nl.components)
        comps.push_back(&c);
    std::sort(comps.begin(), comps.end(),
              [](const ComponentRec* a, const ComponentRec* b) { return a->designator < b->designator; });
    return comps;
}

NetExportResult writeLines(const QStringList& lines, const QString& path, const QString& format)
{
    NetExportResult res;
    res.format = format;
    res.path = path;
    if (path.isEmpty()) {
        res.error = QStringLiteral("no output path");
        return res;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        res.error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return res;
    }
    QTextStream out(&f);
    out.setEncoding(QStringConverter::Utf8);
    for (const QString& line : lines)
        out << line << '\n';
    out.flush();
    const qint64 written = f.size();
    f.close();
    res.bytes = written;
    res.ok = true;
    return res;
}

void countInto(NetExportResult& res, const Netlist& nl)
{
    res.components = int(nl.components.size());
    res.pins = 0;
    res.nets = 0;
    for (const NetEntry& n : nl.nets) {
        int skipped = 0;
        const auto pins = sortedPins(n, &skipped);
        res.pinsSkipped += skipped;
        if (pins.empty()) {
            ++res.netsSkipped;
            if (!n.name.isEmpty())
                res.warnings << QStringLiteral("net '%1' has no pin and is not written").arg(n.name);
            continue;
        }
        ++res.nets;
        res.pins += int(pins.size());
    }
}

} // namespace

QStringList protelNetlistLines(const Netlist& nl, const QString& design)
{
    QStringList out;
    out << QStringLiteral("[");
    out << QStringLiteral("Design");
    out << QStringLiteral("Version=1.0");
    out << QStringLiteral("SheetNumber=1");
    if (!design.isEmpty())
        out << QStringLiteral("DesignName=%1").arg(clean(design));
    out << QStringLiteral("]");

    out << QStringLiteral("[Components]");
    for (const ComponentRec* c : sortedComponents(nl))
        out << QStringLiteral("%1|%2").arg(clean(c->designator), clean(c->footprint));

    out << QStringLiteral("[Designators]");
    for (const ComponentRec* c : sortedComponents(nl))
        out << QStringLiteral("%1|%2|%3")
                   .arg(clean(c->designator), clean(c->libref), clean(c->footprint));

    out << QStringLiteral("[Nets]");
    int index = 0;
    for (const NetEntry* n : sortedNets(nl)) {
        int skipped = 0;
        const auto pins = sortedPins(*n, &skipped);
        if (pins.empty())
            continue;
        QStringList fields;
        fields << clean(netName(*n, index++));
        for (const PinRef& p : pins)
            fields << QStringLiteral("%1-%2").arg(clean(p.designator), clean(p.pin));
        out << fields.join(QLatin1Char('|'));
    }
    out << QStringLiteral("]");
    return out;
}

QStringList kicadNetlistLines(const Netlist& nl, const QString& design)
{
    QStringList out;
    out << QStringLiteral("(export (version \"E\")");
    out << QStringLiteral("  (design");
    out << QStringLiteral("    (source %1)").arg(quoted(design));
    out << QStringLiteral("    (tool \"vikiCAD\")");
    out << QStringLiteral("    (sheet (number \"1\") (name \"/\")");
    out << QStringLiteral("      (title_block");
    out << QStringLiteral("        (title %1)").arg(quoted(design));
    out << QStringLiteral("        (company \"\")");
    out << QStringLiteral("        (rev \"\")");
    out << QStringLiteral("      )");
    out << QStringLiteral("    )");
    out << QStringLiteral("  )");

    out << QStringLiteral("  (components");
    for (const ComponentRec* c : sortedComponents(nl)) {
        out << QStringLiteral("    (comp (ref %1)").arg(quoted(clean(c->designator)));
        out << QStringLiteral("      (value %1)").arg(quoted(c->value));
        out << QStringLiteral("      (footprint %1)").arg(quoted(c->footprint));
        out << QStringLiteral("      (libsource (lib %1) (part %2))")
                   .arg(quoted(c->libref), quoted(c->libref));
        out << QStringLiteral("    )");
    }
    out << QStringLiteral("  )");

    out << QStringLiteral("  (nets");
    int index = 0;
    int code = 0;
    for (const NetEntry* n : sortedNets(nl)) {
        int skipped = 0;
        const auto pins = sortedPins(*n, &skipped);
        if (pins.empty())
            continue;
        out << QStringLiteral("    (net (code %1) (name %2)")
                   .arg(quoted(QString::number(++code)), quoted(netName(*n, index++)));
        for (const PinRef& p : pins) {
            out << QStringLiteral("      (node (ref %1) (pin %2))")
                       .arg(quoted(clean(p.designator)), quoted(clean(p.pin)));
        }
        out << QStringLiteral("    )");
    }
    out << QStringLiteral("  )");
    out << QStringLiteral(")");
    return out;
}

NetExportResult writeProtelNetlist(const Netlist& nl, const QString& path, const QString& design)
{
    NetExportResult res = writeLines(protelNetlistLines(nl, design), path,
                                     QStringLiteral("protel"));
    countInto(res, nl);
    res.ok = res.ok && res.error.isEmpty();
    return res;
}

NetExportResult writeKicadNetlist(const Netlist& nl, const QString& path, const QString& design)
{
    NetExportResult res = writeLines(kicadNetlistLines(nl, design), path,
                                     QStringLiteral("kicad"));
    countInto(res, nl);
    return res;
}

QString netlistFormatForPath(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("net") || suffix == QLatin1String("protel"))
        return QStringLiteral("protel");
    if (suffix == QLatin1String("kicad_net") || suffix == QLatin1String("kicadnet"))
        return QStringLiteral("kicad");
    return QString();
}

NetExportResult writeNetlist(const Netlist& nl, const QString& path, const QString& format,
                             const QString& design)
{
    const QString f = format.trimmed().toLower();
    if (f.isEmpty()) {
        const QString guessed = netlistFormatForPath(path);
        if (guessed.isEmpty()) {
            NetExportResult res;
            res.path = path;
            res.error = QStringLiteral("format not given and '%1' does not say it "
                                       "(use protel or kicad)")
                            .arg(QFileInfo(path).fileName());
            return res;
        }
        return writeNetlist(nl, path, guessed, design);
    }
    if (f == QLatin1String("protel") || f == QLatin1String("net")
        || f == QLatin1String("altium"))
        return writeProtelNetlist(nl, path, design);
    if (f == QLatin1String("kicad") || f == QLatin1String("sexpr"))
        return writeKicadNetlist(nl, path, design);
    NetExportResult res;
    res.path = path;
    res.format = f;
    res.error = QStringLiteral("unknown netlist format '%1' (protel, kicad)").arg(format);
    return res;
}

} // namespace sch
} // namespace viki
