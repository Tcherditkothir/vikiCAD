#pragma once

#include <QJsonObject>
#include <QString>

namespace viki {

// The one decision every channel makes about a DWG: read it with the in-tree
// reader, or hand it to the historic converter chain (libdxfrw, then GNU
// LibreDWG's dwg2dxf), or refuse it outright. CLI `import`/`open`, File>Open
// and the Obsidian plugin (through `vikicad-cli dwg-route`) all read THIS
// decision — there is no second copy of the version table (docs/LESSONS.md:
// two routers drift, and the user gets two answers for one file).
enum class DwgReaderKind {
    Native,     // core/io/DwgNativeReader — decoded in-tree, no process
    Converter,  // libdxfrw first, then dwg2dxf when it is installed
    Refused,    // not a DWG at all: no reader can take it
};

struct DwgRoute {
    QString signature;   // "AC1027"
    QString generation;  // "2013"; empty when the signature is unknown
    DwgReaderKind reader = DwgReaderKind::Refused;
    // Why this reader, in one line, with the measured reason the native reader
    // declines a generation it does not decode.
    QString reason;
    // What the user can do when `reader == Refused` (empty otherwise).
    QString remedy;

    bool isNative() const { return reader == DwgReaderKind::Native; }
    bool isConverter() const { return reader == DwgReaderKind::Converter; }
    // "AC1027 (2013)" — the label refusal messages and import reports carry.
    QString label() const;
};

// Reads the six-byte signature and decides. Cheap: six bytes, no parse.
DwgRoute dwgRoute(const QString& path);

// The same decision from an already-read signature ("AC1027"). The native
// reader calls THIS, so its support table is the route's table and cannot
// drift from it.
DwgRoute dwgRouteForSignature(const QString& signature);

// "native" / "converter" / "refused" — the token every channel publishes.
QString dwgReaderName(DwgReaderKind kind);

// The decision as the CLI publishes it (`vikicad-cli dwg-route`, and the
// `route` object of an import reply).
QJsonObject dwgRouteJson(const DwgRoute& route);

// "AC1027 (2013) -> native reader" — one human line for messages.
QString dwgRouteLine(const DwgRoute& route);

// The generation a DWG signature stands for ("2013" for "AC1027"), empty when
// the signature is not one we know. The single table behind `dwgFormatLabel`
// and the route decision.
QString dwgGenerationLabel(const QString& signature);

} // namespace viki
