#include "DwgRoute.h"

#include <QFile>
#include <QHash>

namespace viki {

namespace {

// The one generation table. Everything that has to turn an ACnnnn signature
// into a human label ("AC1027 (2013)") or into a routing decision reads it
// here — `dwgFormatLabel`, the import report, the refusals, the CLI's
// `dwg-route` verb and (through it) the Obsidian plugin.
const QHash<QString, QString>& generations()
{
    static const QHash<QString, QString> table{
        {QStringLiteral("AC1009"), QStringLiteral("R11/R12")},
        {QStringLiteral("AC1012"), QStringLiteral("R13")},
        {QStringLiteral("AC1014"), QStringLiteral("R14")},
        {QStringLiteral("AC1015"), QStringLiteral("2000")},
        {QStringLiteral("AC1018"), QStringLiteral("2004")},
        {QStringLiteral("AC1021"), QStringLiteral("2007")},
        {QStringLiteral("AC1022"), QStringLiteral("2008")},
        {QStringLiteral("AC1023"), QStringLiteral("2009")},
        {QStringLiteral("AC1024"), QStringLiteral("2010")},
        {QStringLiteral("AC1027"), QStringLiteral("2013")},
        {QStringLiteral("AC1032"), QStringLiteral("2018")},
    };
    return table;
}

// What the in-tree reader decodes (docs/DWG_NATIF.md §4): R2000 (P1), the
// R2007 Reed-Solomon container (P3) and the sectioned R2004 container with the
// 2010+ object header — R2010, R2013, R2018 (P2).
bool nativeDecodes(const QString& signature)
{
    return signature == QLatin1String("AC1015") ||
           (signature >= QLatin1String("AC1021") &&
            signature <= QLatin1String("AC1023")) ||
           signature == QLatin1String("AC1024") ||
           signature == QLatin1String("AC1027") ||
           signature == QLatin1String("AC1032");
}

} // namespace

QString dwgGenerationLabel(const QString& signature)
{
    return generations().value(signature);
}

QString DwgRoute::label() const
{
    if (signature.isEmpty())
        return QString();
    if (generation.isEmpty())
        return signature;
    return QStringLiteral("%1 (%2)").arg(signature, generation);
}

QString dwgReaderName(DwgReaderKind kind)
{
    switch (kind) {
    case DwgReaderKind::Native:
        return QStringLiteral("native");
    case DwgReaderKind::Converter:
        return QStringLiteral("converter");
    case DwgReaderKind::Refused:
        break;
    }
    return QStringLiteral("refused");
}

DwgRoute dwgRouteForSignature(const QString& signature)
{
    DwgRoute route;
    route.signature = signature;
    route.generation = dwgGenerationLabel(signature);

    if (signature.isEmpty() || !signature.startsWith(QLatin1String("AC"))) {
        route.reader = DwgReaderKind::Refused;
        route.reason = QStringLiteral("this file does not start with a DWG "
                                      "signature (ACnnnn)");
        route.remedy = QStringLiteral(
            "if the drawing is really a DXF under a .dwg name, open it as "
            ".dxf — vikiCAD reads DXF natively");
        return route;
    }

    if (nativeDecodes(signature)) {
        route.reader = DwgReaderKind::Native;
        route.reason = QStringLiteral(
            "decoded by the in-tree reader: no DXF is written and no "
            "converter process is started");
        return route;
    }

    // Every other DWG generation goes down the historic chain, which is the
    // documented safety net (libdxfrw for R13-R2013, then GNU LibreDWG's
    // dwg2dxf when it is installed).
    route.reader = DwgReaderKind::Converter;
    if (signature == QLatin1String("AC1018")) {
        // Shares the sectioned container but carries neither the R2007 nor
        // the 2010+ object header, and the corpus holds no AC1018 file: read
        // on a guess would be exactly the silence this work exists to remove.
        route.reason = QStringLiteral(
            "AC1018 uses the sectioned container with the R2004 object "
            "header, which the native reader does not decode yet (no test "
            "file in the corpus: docs/DWG_NATIF.md §5) — the converter chain "
            "reads it");
    } else if (route.generation.isEmpty()) {
        route.reason = QStringLiteral(
            "generation %1 is not one the native reader knows — the converter "
            "chain takes it")
                           .arg(signature);
    } else {
        route.reason = QStringLiteral(
            "the native reader covers R2000 (AC1015), R2007 (AC1021-AC1023) "
            "and R2010-R2018 (AC1024/AC1027/AC1032); this file is %1 — the "
            "converter chain takes it")
                           .arg(route.label());
    }
    return route;
}

DwgRoute dwgRoute(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        DwgRoute route;
        route.reason = QStringLiteral("the file cannot be opened for reading");
        route.remedy = QStringLiteral("check the path and the read permission");
        return route;
    }
    const QByteArray head = f.read(6);
    if (head.size() != 6) {
        DwgRoute route;
        route.reason = QStringLiteral("the file is %1 bytes long — too short "
                                      "to carry a DWG header")
                           .arg(f.size());
        route.remedy = QStringLiteral("the file is truncated; ask for a fresh "
                                      "copy of the drawing");
        return route;
    }
    return dwgRouteForSignature(QString::fromLatin1(head));
}

QJsonObject dwgRouteJson(const DwgRoute& route)
{
    QJsonObject out;
    out[QStringLiteral("version")] = route.signature;
    out[QStringLiteral("generation")] = route.generation;
    out[QStringLiteral("label")] = route.label();
    out[QStringLiteral("reader")] = dwgReaderName(route.reader);
    out[QStringLiteral("native")] = route.isNative();
    out[QStringLiteral("reason")] = route.reason;
    if (!route.remedy.isEmpty())
        out[QStringLiteral("remedy")] = route.remedy;
    return out;
}

QString dwgRouteLine(const DwgRoute& route)
{
    const QString what =
        route.label().isEmpty() ? QStringLiteral("unknown signature")
                                : route.label();
    switch (route.reader) {
    case DwgReaderKind::Native:
        return QStringLiteral("%1 -> native reader").arg(what);
    case DwgReaderKind::Converter:
        return QStringLiteral("%1 -> converter chain (libdxfrw, then dwg2dxf)")
            .arg(what);
    case DwgReaderKind::Refused:
        break;
    }
    return QStringLiteral("%1 -> refused").arg(what);
}

} // namespace viki
