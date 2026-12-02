#include "SchLibIo.h"

#include <algorithm>
#include <cmath>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QVector>
#include <QtEndian>

#include "io/altium/Cfb.h"
#include "io/altium/CfbWriter.h"

// Altium Designer symbol library (.SchLib) — reader and writer. The format is
// documented at the top of SchLibIo.h; this file is the implementation and the
// measured details that only make sense next to the code.

namespace viki {
namespace altium {
namespace {

constexpr double kUnitMm = 0.254;      // 1/100 inch, the record stream's unit
constexpr double kFracUnits = 100000.0; // _FRAC is 1/100000 of a unit
constexpr double kEmRatio = 0.875;      // em size / line spacing (S1, measured)

// ------------------------------------------------------------ record framing

// `u32 header + payload`: low 24 bits = payload length, high byte = format
// (0x00 text, 0x01 binary). A plain u32 read is right for every text record and
// catastrophic for the first binary one (0x01000026 reads as 16 777 254).
struct RawBlock {
    int format = 0; // 0 text, 1 binary
    QByteArray payload;
};

bool walkBlocks(const QByteArray& data, QVector<RawBlock>& out, QString& error)
{
    out.clear();
    int off = 0;
    while (off + 4 <= data.size()) {
        const quint32 header = rd32(data, off);
        const int size = int(header & 0x00FFFFFFu);
        const int format = int((header >> 24) & 0xFFu);
        if (format > 1) {
            error = QStringLiteral("unknown block format 0x%1 at offset %2")
                        .arg(format, 2, 16, QLatin1Char('0'))
                        .arg(off);
            return false;
        }
        if (off + 4 + size > data.size()) {
            error = QStringLiteral("truncated block at offset %1 (%2 bytes announced, %3 left)")
                        .arg(off)
                        .arg(size)
                        .arg(data.size() - off - 4);
            return false;
        }
        RawBlock b;
        b.format = format;
        b.payload = data.mid(off + 4, size);
        out.append(std::move(b));
        off += 4 + size;
    }
    if (off != data.size()) {
        error = QStringLiteral("%1 trailing byte(s) after the last block").arg(data.size() - off);
        return false;
    }
    return true;
}

// A text record: `|KEY=VALUE|KEY=VALUE|` in Windows-1252, NUL-terminated.
// Keys and values are trimmed of the trailing NUL the corpus carries (measured:
// `RECORD=44\0` — a reader that does not strip it sees a record type of "44\0"
// and skips every implementation list of the file).
using Props = QHash<QString, QString>;

// Keys are stored UPPER-CASED because Altium is not consistent about their
// case between its own writers: the corpus carries `COMPCOUNT=1` in a 5.0
// header and `CompCount=1` in a 5.3 one, `LIBREF0` next to `LibRef0`, and the
// same symbol's records use `LOCATION.X` where the header uses `CustomX`. A
// case-sensitive lookup silently reports "no COMPCOUNT" on a perfectly good
// library — measured on the UltraLibrarian STM32H723ZGT6.SchLib.
Props parseProps(const QByteArray& payload)
{
    Props p;
    const QString text = cp1252(payload);
    const QStringList toks = text.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    for (const QString& tok : toks) {
        const int eq = tok.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        QString key = tok.left(eq).trimmed();
        QString val = tok.mid(eq + 1);
        while (key.endsWith(QChar(0)))
            key.chop(1);
        while (val.endsWith(QChar(0)))
            val.chop(1);
        if (!key.isEmpty())
            p.insert(key.toUpper(), val);
    }
    return p;
}

QString key(const char* k) { return QString::fromLatin1(k).toUpper(); }

QString s(const Props& p, const char* k) { return p.value(key(k)); }

int i(const Props& p, const char* k, int def = 0)
{
    bool ok = false;
    const int v = p.value(key(k)).toInt(&ok);
    return ok ? v : def;
}

bool flag(const Props& p, const char* k)
{
    const QString v = s(p, k);
    return v.compare(QLatin1String("T"), Qt::CaseInsensitive) == 0 || v == QLatin1String("1");
}

// A coordinate in raw units: the integer field plus its `_FRAC` companion, which
// is a fraction of 1/100000 unit (0.254 mm / 1e5 = 2.54 nm).
double unitValue(const Props& p, const char* k)
{
    bool ok = false;
    const double base = p.value(key(k)).toDouble(&ok);
    double frac = 0.0;
    const QString fk = key(k) + QStringLiteral("_FRAC");
    if (p.contains(fk)) {
        bool ok2 = false;
        const double f = p.value(fk).toDouble(&ok2);
        if (ok2)
            frac = f;
    }
    return (ok ? base : 0.0) + frac / kFracUnits;
}

double mm(const Props& p, const char* k) { return unitValue(p, k) * kUnitMm; }

Vec2d mmPoint(const Props& p, const char* xk, const char* yk)
{
    return Vec2d{mm(p, xk), mm(p, yk)};
}

quint32 colorOf(const Props& p, const char* k = "COLOR")
{
    bool ok = false;
    const qint64 v = p.value(key(k)).toLongLong(&ok);
    return ok ? quint32(v) : 0u;
}

// LINEWIDTH is an ENUMERATION, not a width: absent = 4 mil, 1 = 10, 2 = 20,
// 3 = 40 (the table S1 proved on the sheets, reused verbatim so a symbol body
// and a sheet wire of the same code draw the same stroke).
double lineWidthMm(int code)
{
    switch (code) {
    case 1: return 0.254;
    case 2: return 0.508;
    case 3: return 1.016;
    default: return 0.1016;
    }
}

int lineWidthCode(int raw) { return (raw >= 0 && raw <= 3) ? raw : 0; }

// --------------------------------------------------------------- binary pin

bool parsePin(const QByteArray& b, SchLibPin& pin, QString& error)
{
    int off = 0;
    const auto need = [&](int n) { return off + n <= b.size(); };
    const auto u8 = [&]() { return quint8(b.at(off++)); };
    const auto i16 = [&]() {
        const qint16 v = qFromLittleEndian<qint16>(reinterpret_cast<const uchar*>(b.constData() + off));
        off += 2;
        return int(v);
    };
    const auto i32 = [&]() {
        const qint32 v = qFromLittleEndian<qint32>(reinterpret_cast<const uchar*>(b.constData() + off));
        off += 4;
        return int(v);
    };
    const auto pascal = [&]() {
        if (!need(1))
            return QString();
        const int n = u8();
        if (!need(n)) {
            off = b.size();
            return QString();
        }
        const QString v = cp1252(b.mid(off, n));
        off += n;
        return v;
    };

    if (!need(1)) {
        error = QStringLiteral("empty pin record");
        return false;
    }
    const quint8 code = u8();
    if (code != 0x02) {
        error = QStringLiteral("binary record code 0x%1 is not a pin (0x02)")
                    .arg(code, 2, 16, QLatin1Char('0'));
        return false;
    }
    if (!need(4 + 2 + 1 + 4 + 1)) {
        error = QStringLiteral("pin record truncated in its fixed part");
        return false;
    }
    i32();           // owner index (one storage per symbol: nothing to resolve)
    i16();           // owner part id
    u8();            // owner part display mode
    pin.symbolInnerEdge = u8();
    pin.symbolOuterEdge = u8();
    pin.symbolInside = u8();
    pin.symbolOutside = u8();
    pin.description = pascal();
    if (!need(3)) {
        error = QStringLiteral("pin record truncated before its electrical type");
        return false;
    }
    u8(); // formal type (logic state family; carries nothing we model)
    const quint8 elec = u8();
    if (elec > 7) {
        error = QStringLiteral("pin electrical type %1 is outside the known range 0..7").arg(elec);
        return false;
    }
    pin.elec = static_cast<PinElec>(elec);
    const quint8 cong = u8();
    pin.orientation = cong & 0x03;
    pin.hidden = (cong & 0x04) != 0;
    pin.showName = (cong & 0x08) != 0;
    pin.showDesignator = (cong & 0x10) != 0;
    pin.notAccessible = (cong & 0x20) != 0;
    if (!need(2 + 2 + 2 + 4)) {
        error = QStringLiteral("pin record truncated before its geometry");
        return false;
    }
    pin.lengthMm = i16() * kUnitMm;
    pin.location = Vec2d{i16() * kUnitMm, i16() * kUnitMm};
    pin.color = quint32(i32());
    pin.name = pascal();
    pin.designator = pascal();
    pascal(); // swap id pin    — read so the framing stays honest, not modelled
    pascal(); // swap id part
    pascal(); // default value
    if (off != b.size()) {
        error = QStringLiteral("pin record has %1 unexplained trailing byte(s)").arg(b.size() - off);
        return false;
    }
    return true;
}

QByteArray encodePin(const SchLibPin& pin)
{
    QByteArray b;
    const auto put8 = [&b](quint8 v) { b.append(char(v)); };
    const auto put16 = [&b](qint16 v) {
        char buf[2];
        qToLittleEndian<qint16>(v, buf);
        b.append(buf, 2);
    };
    const auto put32 = [&b](qint32 v) {
        char buf[4];
        qToLittleEndian<qint32>(v, buf);
        b.append(buf, 4);
    };
    const auto putPascal = [&b](const QString& text) {
        QByteArray raw = text.toLatin1();
        if (raw.size() > 254)
            raw.truncate(254);
        b.append(char(raw.size()));
        b.append(raw);
    };
    put8(0x02);
    put32(0);  // owner index
    put16(1);  // owner part id
    put8(0);   // owner part display mode
    put8(quint8(std::clamp(pin.symbolInnerEdge, 0, 255)));
    put8(quint8(std::clamp(pin.symbolOuterEdge, 0, 255)));
    put8(quint8(std::clamp(pin.symbolInside, 0, 255)));
    put8(quint8(std::clamp(pin.symbolOutside, 0, 255)));
    putPascal(pin.description);
    put8(1); // formal type
    put8(quint8(int(pin.elec)));
    quint8 cong = quint8(pin.orientation & 0x03);
    if (pin.hidden)
        cong |= 0x04;
    if (pin.showName)
        cong |= 0x08;
    if (pin.showDesignator)
        cong |= 0x10;
    if (pin.notAccessible)
        cong |= 0x20;
    put8(cong);
    put16(qint16(std::lround(pin.lengthMm / kUnitMm)));
    put16(qint16(std::lround(pin.location.x / kUnitMm)));
    put16(qint16(std::lround(pin.location.y / kUnitMm)));
    put32(qint32(pin.color));
    putPascal(pin.name);
    putPascal(pin.designator);
    putPascal(QString());
    putPascal(QStringLiteral("|&|")); // the combined swap-id string Altium writes
    putPascal(QString());
    return b;
}

// ------------------------------------------------------------ text encoding

// A coordinate pair as `KEY=<units>` plus `KEY_FRAC=<1/100000 unit>`, which is
// how Altium keeps sub-unit precision. Emitting the fraction only when it is
// not zero keeps the output a byte fixed point (re-reading gives the same pair
// back, hence the same bytes).
void putCoord(QString& out, const char* key, double vMm)
{
    const double units = vMm / kUnitMm;
    long long whole = (long long)std::floor(units);
    long long frac = std::llround((units - double(whole)) * kFracUnits);
    if (frac >= (long long)kFracUnits) {
        whole += 1;
        frac -= (long long)kFracUnits;
    } else if (frac <= -(long long)kFracUnits) {
        whole -= 1;
        frac += (long long)kFracUnits;
    }
    out += QStringLiteral("|%1=%2").arg(QString::fromLatin1(key)).arg(whole);
    if (frac != 0)
        out += QStringLiteral("|%1_FRAC=%2").arg(QString::fromLatin1(key)).arg(frac);
}

QString coordFields(double xMm, double yMm, const char* xk = "LOCATION.X",
                    const char* yk = "LOCATION.Y")
{
    QString out;
    putCoord(out, xk, xMm);
    putCoord(out, yk, yMm);
    return out;
}

QString emHeightToLineSpacing(double emMm)
{
    // SIZE_n is a LINE SPACING; the em is ~0.875 of it (S1).
    const double units = emMm / kEmRatio / kUnitMm;
    return QString::number(std::max(1LL, (long long)std::llround(units)));
}

// Deterministic 8-letter id (Altium's UNIQUEID shape). Deterministic on
// purpose: the writer's contract is a byte fixed point, so a random id would
// make every rewrite differ.
QString uniqueIdFor(const QString& seed)
{
    const QByteArray h = QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha1);
    QString id;
    for (int k = 0; k < 8; ++k)
        id += QChar(QLatin1Char('A' + char(h.at(k) & 0x0F)));
    return id;
}

QString recordTypeOf(const Props& p) { return s(p, "RECORD"); }

// ------------------------------------------------------------- reader core

struct Reader {
    SchLibReadResult* res = nullptr;

    void warn(const QString& w) { res->lib.warnings.append(w); }
    void noteSkipped(const QString& kind)
    {
        ++res->skipped;
        if (!res->skippedTypes.contains(kind))
            res->skippedTypes.append(kind);
    }
    bool readSymbol(const QString& storage, const QByteArray& data, SchLibSymbol& sym);
};

bool Reader::readSymbol(const QString& storage, const QByteArray& data, SchLibSymbol& sym)
{
    QVector<RawBlock> blocks;
    QString error;
    if (!walkBlocks(data, blocks, error)) {
        res->error = QStringLiteral("%1/Data: %2").arg(storage, error);
        return false;
    }
    if (blocks.isEmpty() || blocks.first().format != 0) {
        res->error = QStringLiteral("%1/Data: the stream does not start with a component record")
                         .arg(storage);
        return false;
    }
    const Props first = parseProps(blocks.first().payload);
    if (recordTypeOf(first) != QLatin1String("1")) {
        res->error = QStringLiteral("%1/Data: first record is RECORD=%2, expected 1 (component)")
                         .arg(storage, recordTypeOf(first));
        return false;
    }
    sym.name = s(first, "LIBREFERENCE");
    if (sym.name.isEmpty())
        sym.name = storage;
    sym.description = s(first, "COMPONENTDESCRIPTION");
    sym.uniqueId = s(first, "UNIQUEID");
    sym.partCount = i(first, "PARTCOUNT", 1);
    sym.displayModeCount = i(first, "DISPLAYMODECOUNT", 1);
    res->records++;

    for (int k = 1; k < blocks.size(); ++k) {
        const RawBlock& b = blocks.at(k);
        if (b.format == 1) {
            SchLibPin pin;
            if (!parsePin(b.payload, pin, error)) {
                res->error = QStringLiteral("%1/Data record %2: %3").arg(storage).arg(k).arg(error);
                return false;
            }
            sym.pins.push_back(std::move(pin));
            res->records++;
            continue;
        }
        const Props p = parseProps(b.payload);
        const QString t = recordTypeOf(p);
        res->records++;
        if (t == QLatin1String("41")) {
            const QString name = s(p, "NAME");
            if (name.compare(QLatin1String("Comment"), Qt::CaseInsensitive) == 0)
                sym.comment = s(p, "TEXT");
            else if (name.compare(QLatin1String("Value"), Qt::CaseInsensitive) == 0)
                sym.value = s(p, "TEXT");
            else {
                SchLibParameter par;
                par.name = name;
                par.text = s(p, "TEXT");
                par.hidden = flag(p, "ISHIDDEN");
                par.pos = mmPoint(p, "LOCATION.X", "LOCATION.Y");
                par.fontId = i(p, "FONTID", 1);
                par.justification = i(p, "JUSTIFICATION", 0);
                par.color = colorOf(p);
                sym.parameters.push_back(std::move(par));
            }
        } else if (t == QLatin1String("34")) {
            sym.designator = s(p, "TEXT");
        } else if (t == QLatin1String("45")) {
            // The implementation list: MODELTYPE says what kind of model, and
            // MODELNAME is the name the OTHER library knows it by. This is the
            // trio link (the symbol points at its footprint by NAME).
            const QString type = s(p, "MODELTYPE").toUpper();
            const QString model = s(p, "MODELNAME");
            if (type.contains(QLatin1String("PCBLIB")))
                sym.footprint = model;
            else if (type.contains(QLatin1String("PCB3D")))
                sym.model3d = model;
            else
                noteSkipped(QStringLiteral("implementation MODELTYPE=%1").arg(type));
        } else if (t == QLatin1String("44") || t == QLatin1String("46")
                   || t == QLatin1String("47") || t == QLatin1String("48")) {
            // Implementation list scaffolding (list, map, definer, parameter
            // list). The 45 that hangs off it is what carries the names.
        } else if (t == QLatin1String("13") || t == QLatin1String("14")
                   || t == QLatin1String("6") || t == QLatin1String("7")
                   || t == QLatin1String("12") || t == QLatin1String("8")
                   || t == QLatin1String("9") || t == QLatin1String("10")
                   || t == QLatin1String("4") || t == QLatin1String("5")
                   || t == QLatin1String("11")) {
            SchLibShape sh;
            sh.lineWidthCode = lineWidthCode(i(p, "LINEWIDTH", 0));
            sh.width = lineWidthMm(sh.lineWidthCode);
            sh.color = colorOf(p);
            sh.solid = flag(p, "ISSOLID");
            sh.areaColor = colorOf(p, "AREACOLOR");
            sh.notAccessible = flag(p, "ISNOTACCESIBLE");
            if (t == QLatin1String("13")) {
                sh.kind = ShapeKind::Line;
                sh.points = {mmPoint(p, "LOCATION.X", "LOCATION.Y"),
                             mmPoint(p, "CORNER.X", "CORNER.Y")};
                sh.lineWidthCode = lineWidthCode(i(p, "LINEWIDTH", 0));
            } else if (t == QLatin1String("14") || t == QLatin1String("10")) {
                sh.kind = t == QLatin1String("14") ? ShapeKind::Rect : ShapeKind::RoundRect;
                sh.points = {mmPoint(p, "LOCATION.X", "LOCATION.Y"),
                             mmPoint(p, "CORNER.X", "CORNER.Y")};
                if (sh.kind == ShapeKind::RoundRect)
                    sh.cornerRadius = mm(p, "CORNERRADIUS");
            } else if (t == QLatin1String("6") || t == QLatin1String("7")
                       || t == QLatin1String("5")) {
                sh.kind = t == QLatin1String("6")    ? ShapeKind::Polyline
                          : t == QLatin1String("7")  ? ShapeKind::Polygon
                                                     : ShapeKind::Bezier;
                const int n = t == QLatin1String("5") ? 4 : i(p, "LOCATIONCOUNT", 0);
                for (int v = 1; v <= n; ++v) {
                    const QByteArray xk = QStringLiteral("X%1").arg(v).toLatin1();
                    const QByteArray yk = QStringLiteral("Y%1").arg(v).toLatin1();
                    sh.points.push_back(
                        Vec2d{unitValue(p, xk.constData()) * kUnitMm,
                              unitValue(p, yk.constData()) * kUnitMm});
                }
            } else if (t == QLatin1String("12") || t == QLatin1String("9")
                       || t == QLatin1String("8") || t == QLatin1String("11")) {
                sh.kind = t == QLatin1String("12")   ? ShapeKind::Arc
                          : t == QLatin1String("9")  ? ShapeKind::Pie
                          : t == QLatin1String("8")  ? ShapeKind::Ellipse
                                                     : ShapeKind::EllipticalArc;
                sh.points = {mmPoint(p, "LOCATION.X", "LOCATION.Y")};
                sh.radius = mm(p, "RADIUS");
                sh.radius2 = p.contains(QStringLiteral("SECONDARYRADIUS"))
                                 ? mm(p, "SECONDARYRADIUS")
                                 : sh.radius;
                if (sh.kind == ShapeKind::Arc || sh.kind == ShapeKind::Pie
                    || sh.kind == ShapeKind::EllipticalArc) {
                    bool ok1 = false, ok2 = false;
                    sh.startAngle = p.value(QStringLiteral("STARTANGLE")).toDouble(&ok1);
                    sh.endAngle = p.value(QStringLiteral("ENDANGLE")).toDouble(&ok2);
                }
            } else if (t == QLatin1String("4")) {
                sh.kind = ShapeKind::Text;
                sh.text = s(p, "TEXT");
                sh.points = {mmPoint(p, "LOCATION.X", "LOCATION.Y")};
                const int fontId = std::clamp(i(p, "FONTID", 1), 1, 7);
                // The font table lives in the library header (SIZE1..SIZE7). A
                // text record states only its FONTID, so the reader resolves it
                // against the header once every symbol has been walked; until
                // then the default 10 (0.254 mm unit → 2.2225 mm em) stands.
                sh.fontId = fontId;
                sh.textHeight = 10.0 * kUnitMm * kEmRatio;
                sh.justification = i(p, "JUSTIFICATION", 0);
            }
            sym.shapes.push_back(std::move(sh));
        } else if (t == QLatin1String("3") || t == QLatin1String("30")
                   || t.isEmpty()) {
            noteSkipped(QStringLiteral("RECORD=%1").arg(t.isEmpty() ? QStringLiteral("?") : t));
        } else {
            noteSkipped(QStringLiteral("RECORD=%1").arg(t));
        }
    }
    return true;
}

// The header states the font table (SIZE1..SIZE7); every Text record refers to
// it by FONTID. Apply it once the whole file is read, so a symbol's texts carry
// the size the file actually declares.
void applyFontTable(const Props& header, SchLibLibrary& lib, int* fontCount)
{
    double sizes[8] = {0, 10, 10, 10, 10, 10, 10, 10};
    const int count = i(header, "FONTIDCOUNT", 1);
    for (int k = 1; k <= 7; ++k) {
        const QByteArray key = QStringLiteral("SIZE%1").arg(k).toLatin1();
        if (header.contains(QString::fromLatin1(key))) {
            bool ok = false;
            const double v = header.value(QString::fromLatin1(key)).toDouble(&ok);
            if (ok && v > 0.0)
                sizes[k] = v;
        }
    }
    *fontCount = count;
    for (SchLibSymbol& sym : lib.symbols)
        for (SchLibShape& sh : sym.shapes)
            if (sh.kind == ShapeKind::Text)
                sh.textHeight = sizes[std::clamp(sh.fontId, 1, 7)] * kUnitMm * kEmRatio;
}

QString headerOf(const QByteArray& bytes, bool* ok, QString& error)
{
    QVector<RawBlock> blocks;
    if (!walkBlocks(bytes, blocks, error) || blocks.isEmpty() || blocks.first().format != 0) {
        if (error.isEmpty())
            error = QStringLiteral("no header record in the FileHeader stream");
        *ok = false;
        return {};
    }
    *ok = true;
    return cp1252(blocks.first().payload);
}

} // namespace

// ------------------------------------------------------------------- names

QString pinElecName(PinElec e)
{
    switch (e) {
    case PinElec::Input: return QStringLiteral("input");
    case PinElec::InputOutput: return QStringLiteral("bidir");
    case PinElec::Output: return QStringLiteral("output");
    case PinElec::OpenCollector: return QStringLiteral("open_collector");
    case PinElec::Passive: return QStringLiteral("passive");
    case PinElec::HiZ: return QStringLiteral("tristate");
    case PinElec::OpenEmitter: return QStringLiteral("open_emitter");
    case PinElec::Power: return QStringLiteral("power");
    }
    return QStringLiteral("passive");
}

bool pinElecFromName(const QString& name, PinElec* out)
{
    const QString n = name.trimmed().toLower();
    if (n == QLatin1String("input") || n == QLatin1String("in"))
        *out = PinElec::Input;
    else if (n == QLatin1String("bidir") || n == QLatin1String("bidirectional")
             || n == QLatin1String("io"))
        *out = PinElec::InputOutput;
    else if (n == QLatin1String("output") || n == QLatin1String("out"))
        *out = PinElec::Output;
    else if (n == QLatin1String("open_collector") || n == QLatin1String("opencollector"))
        *out = PinElec::OpenCollector;
    else if (n == QLatin1String("passive"))
        *out = PinElec::Passive;
    else if (n == QLatin1String("tristate") || n == QLatin1String("tri-state")
             || n == QLatin1String("hiz") || n == QLatin1String("tri_state"))
        *out = PinElec::HiZ;
    else if (n == QLatin1String("open_emitter") || n == QLatin1String("openemitter"))
        *out = PinElec::OpenEmitter;
    else if (n == QLatin1String("power") || n == QLatin1String("pwr"))
        *out = PinElec::Power;
    else
        return false;
    return true;
}

QString shapeKindName(ShapeKind k)
{
    switch (k) {
    case ShapeKind::Line: return QStringLiteral("line");
    case ShapeKind::Rect: return QStringLiteral("rect");
    case ShapeKind::Polyline: return QStringLiteral("polyline");
    case ShapeKind::Polygon: return QStringLiteral("polygon");
    case ShapeKind::Arc: return QStringLiteral("arc");
    case ShapeKind::Ellipse: return QStringLiteral("ellipse");
    case ShapeKind::Pie: return QStringLiteral("pie");
    case ShapeKind::RoundRect: return QStringLiteral("roundrect");
    case ShapeKind::EllipticalArc: return QStringLiteral("elliptical-arc");
    case ShapeKind::Bezier: return QStringLiteral("bezier");
    case ShapeKind::Text: return QStringLiteral("text");
    }
    return QStringLiteral("line");
}

Vec2d SchLibPin::tip() const
{
    static const double dx[4] = {1, 0, -1, 0};
    static const double dy[4] = {0, 1, 0, -1};
    const int d = orientation & 3;
    return Vec2d{location.x + dx[d] * lengthMm, location.y + dy[d] * lengthMm};
}

// ------------------------------------------------------------------ reading

bool looksLikeSchLib(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.read(8);
    if (!Cfb::looksLike(head))
        return false;
    const QByteArray all = f.readAll().prepend(head);
    Cfb cfb;
    QString error;
    if (!cfb.open(all, error))
        return false;
    return cfb.stream(QStringLiteral("FileHeader")).contains("Schematic Library Editor");
}

SchLibReadResult readSchLibBytes(const QByteArray& bytes)
{
    SchLibReadResult res;
    if (bytes.isEmpty()) {
        res.error = QStringLiteral("empty file");
        return res;
    }
    Cfb cfb;
    QString error;
    if (!cfb.open(bytes, error)) {
        res.error = error;
        return res;
    }
    if (!cfb.contains(QStringLiteral("FileHeader"))) {
        res.error = QStringLiteral("no FileHeader stream — not an Altium compound document");
        return res;
    }
    bool ok = false;
    res.header = headerOf(cfb.stream(QStringLiteral("FileHeader")), &ok, error);
    if (!ok) {
        res.error = QStringLiteral("FileHeader: %1").arg(error);
        return res;
    }
    if (!res.header.contains(QLatin1String("Schematic Library Editor"))) {
        res.error = res.header.contains(QLatin1String("Schematic Capture"))
                        ? QStringLiteral("this is a schematic SHEET (.SchDoc), not a symbol "
                                         "library — open it with the schematic importer")
                        : QStringLiteral("FileHeader is not an Altium schematic library header "
                                         "(got: %1)")
                              .arg(res.header.left(80));
        return res;
    }
    // Version gate. Only the "Version 5.x" record set is covered (the whole
    // reference corpus is 5.0). A file from a version we have not measured is
    // refused BY NAME: a newer grammar carrying a record this reader skips
    // would otherwise produce a symbol that is quietly incomplete.
    const int vpos = res.header.indexOf(QLatin1String("Version "));
    if (vpos >= 0) {
        const int start = vpos + 8;
        int end = res.header.indexOf(QLatin1Char('|'), start);
        if (end < 0)
            end = res.header.size();
        res.version = res.header.mid(start, end - start).trimmed();
    }
    if (res.version.isEmpty()) {
        res.error = QStringLiteral("the header states no format version — refusing to guess the "
                                   "record set");
        return res;
    }
    const int dot = res.version.indexOf(QLatin1Char('.'));
    const int major = res.version.left(dot < 0 ? res.version.size() : dot).toInt();
    if (major != 5) {
        res.error = QStringLiteral("Altium symbol-library version %1 is not covered — this reader "
                                   "knows the Version 5.x record set (measured on 52 libraries, "
                                   "162 symbols); refusing rather than reading it half")
                        .arg(res.version);
        return res;
    }
    const Props header = parseProps(cfb.stream(QStringLiteral("FileHeader")));
    const int compCount = i(header, "COMPCOUNT", -1);
    if (compCount < 0) {
        res.error = QStringLiteral("the FileHeader states no COMPCOUNT — the symbol index is "
                                   "missing, so the library cannot be enumerated");
        return res;
    }

    // One STORAGE per symbol: every `<NAME>/Data` stream, in directory order.
    Reader reader;
    reader.res = &res;
    QStringList storages;
    for (const QString& path : cfb.paths()) {
        const int slash = path.indexOf(QLatin1Char('/'));
        if (slash <= 0)
            continue;
        const QString storage = path.left(slash);
        const QString leaf = path.mid(slash + 1);
        if (leaf != QLatin1String("Data")) {
            if (!res.sidecars.contains(leaf) && leaf != QLatin1String("Parameters")
                && leaf != QLatin1String("Header"))
                res.sidecars << leaf;
            continue;
        }
        if (!storages.contains(storage))
            storages << storage;
    }
    for (const QString& storage : storages) {
        SchLibSymbol sym;
        if (!reader.readSymbol(storage, cfb.stream(storage + QStringLiteral("/Data")), sym))
            return res;
        if (sym.name.isEmpty())
            sym.name = storage;
        res.lib.symbols.push_back(std::move(sym));
    }
    if (res.lib.symbols.empty()) {
        res.error = QStringLiteral("the library states COMPCOUNT=%1 but holds no symbol stream")
                        .arg(compCount);
        return res;
    }
    if (compCount != int(res.lib.symbols.size())) {
        res.lib.warnings.append(QStringLiteral("COMPCOUNT=%1 but %2 symbol stream(s) were read")
                                    .arg(compCount)
                                    .arg(res.lib.symbols.size()));
    }
    int fontCount = 1;
    applyFontTable(header, res.lib, &fontCount);
    if (!res.sidecars.isEmpty()) {
        res.lib.warnings.append(
            QStringLiteral("optional pin sidecar streams are present and not modelled: %1")
                .arg(res.sidecars.join(QLatin1Char(' '))));
    }
    if (res.skipped > 0) {
        res.lib.warnings.append(QStringLiteral("%1 record(s) of a kind this reader does not model "
                                               "(%2)")
                                    .arg(res.skipped)
                                    .arg(res.skippedTypes.join(QLatin1Char(' '))));
    }
    res.ok = true;
    return res;
}

SchLibReadResult readSchLib(const QString& path)
{
    SchLibReadResult res;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return res;
    }
    res = readSchLibBytes(f.readAll());
    return res;
}

// ------------------------------------------------------------------ digests

QString number(double v, int decimals = 6)
{
    if (std::abs(v) < 5e-7)
        v = 0.0; // -0.000000 and 0.000000 are the same point
    return QString::number(v, 'f', decimals);
}

QString SchLibPinDigest(const SchLibPin& p)
{
    return QStringLiteral("%1|%2|%3|%4|%5,%6|%7")
        .arg(p.designator, p.name, pinElecName(p.elec))
        .arg(p.orientation)
        .arg(number(p.location.x), number(p.location.y))
        .arg(number(p.lengthMm));
}

QString schLibPinTableDigest(const std::vector<SchLibPin>& pins)
{
    QStringList lines;
    lines.reserve(int(pins.size()));
    for (const SchLibPin& p : pins)
        lines << SchLibPinDigest(p);
    lines.sort();
    return QString::fromLatin1(
        QCryptographicHash::hash(lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256)
            .toHex());
}

namespace {

// One line per fact, sorted where the file's ORDER is not a fact (pins). The
// digest hashes these; the writer and the tests compare them line by line, so a
// refusal can say WHICH field did not survive instead of only that one did not.
QStringList digestLines(const SchLibSymbol& s)
{
    QStringList parts;
    parts << QStringLiteral("name=%1").arg(s.name);
    parts << QStringLiteral("descr=%1").arg(s.description);
    parts << QStringLiteral("designator=%1").arg(s.designator);
    parts << QStringLiteral("comment=%1").arg(s.comment);
    parts << QStringLiteral("value=%1").arg(s.value);
    parts << QStringLiteral("footprint=%1").arg(s.footprint);
    parts << QStringLiteral("model3d=%1").arg(s.model3d);
    parts << QStringLiteral("parts=%1").arg(s.partCount);
    for (const SchLibPin& p : s.pins)
        parts << QStringLiteral("pin %1").arg(SchLibPinDigest(p));
    std::sort(parts.begin() + 8, parts.end()); // pin order is the file's, not data
    for (const SchLibShape& sh : s.shapes) {
        const bool text = sh.kind == ShapeKind::Text;
        QStringList geo;
        for (const Vec2d& p : sh.points)
            // 1e-4 mm: the format's own grid is 2.54 nm (a `_FRAC` is 1/100000
            // of a 1/100 inch), so a value written and read back can differ in
            // the 6th decimal and still be the SAME point. The digest rounds
            // above that grid on purpose; a real difference in a symbol body is
            // never 0.1 µm.
            geo << QStringLiteral("%1,%2").arg(number(p.x, 4), number(p.y, 4));
        parts << QStringLiteral("shape %1 %2 r=%3/%4 a=%5..%6 cr=%7 w=%8 c=%9 ac=%10 solid=%11 "
                                "text=%12 h=%13")
                     .arg(shapeKindName(sh.kind), geo.join(QLatin1Char(';')))
                     .arg(number(sh.radius, 4), number(sh.radius2, 4))
                     .arg(number(sh.startAngle, 4), number(sh.endAngle, 4))
                     .arg(number(sh.cornerRadius, 4))
                     // A text states no stroke in the record (only a FONTID), so
                     // its width code carries nothing and is left out of the
                     // contract rather than compared as noise.
                     .arg(text ? QStringLiteral("-") : QString::number(sh.lineWidthCode))
                     .arg(sh.color)
                     .arg(sh.areaColor)
                     .arg(sh.solid ? 1 : 0)
                     .arg(sh.text)
                     .arg(number(sh.textHeight, 4));
    }
    for (const SchLibParameter& p : s.parameters)
        parts << QStringLiteral("param %1=%2 hidden=%3 pos=%4,%5")
                     .arg(p.name, p.text)
                     .arg(p.hidden ? 1 : 0)
                     .arg(number(p.pos.x, 4), number(p.pos.y, 4));
    return parts;
}

} // namespace

QString schLibSymbolDigest(const SchLibSymbol& s)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(digestLines(s).join(QLatin1Char('\n')).toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex());
}

// The first fact that differs between what was handed in and what came back —
// "symbol X does not read back" without this is a riddle, with it it is a bug
// report.
QString schLibDigestDifference(const SchLibSymbol& a, const SchLibSymbol& b)
{
    const QStringList la = digestLines(a);
    const QStringList lb = digestLines(b);
    const int n = std::min(la.size(), lb.size());
    for (int k = 0; k < n; ++k)
        if (la[k] != lb[k])
            return QStringLiteral("'%1' vs '%2'").arg(la[k], lb[k]);
    if (la.size() != lb.size())
        return QStringLiteral("%1 fact(s) vs %2").arg(la.size()).arg(lb.size());
    return {};
}

// ------------------------------------------------------------------ writing

namespace {

QString propsPrefix(const QString& recordType) { return QStringLiteral("|RECORD=%1").arg(recordType); }

// Altium states a text's size ONLY through the library's font table, and a
// font size is an integer number of line spacings (1/100 inch). A native text
// of 0.900 mm is therefore not statable: the nearest legal size is 4 ×
// 0.254 × 0.875 = 0.889 mm. The writer snaps to that grid BEFORE it verifies —
// what it verifies is what the file can hold — and every snap is reported as a
// note, never left for a reader to discover.
constexpr double kFontGridMm = kUnitMm * kEmRatio; // 0.22225 mm

double snapTextHeight(double mm, bool* changed)
{
    const long long units = std::max(1LL, (long long)std::llround(mm / kFontGridMm));
    const double snapped = double(units) * kFontGridMm;
    if (changed)
        *changed = std::abs(snapped - mm) > 1e-9;
    return snapped;
}

// The distinct font sizes the file must declare, in units, in ascending order.
// Returns false when more than seven are needed: the header holds SIZE1..SIZE7
// and inventing an eighth would bend the format.
bool legalizeFonts(std::vector<SchLibSymbol>& symbols, QVector<int>& sizesUnits,
                   QStringList* notes)
{
    QVector<double> heights;
    for (SchLibSymbol& sym : symbols) {
        for (SchLibShape& sh : sym.shapes) {
            if (sh.kind != ShapeKind::Text)
                continue;
            bool changed = false;
            const double snapped = snapTextHeight(sh.textHeight, &changed);
            if (changed && notes)
                *notes << QStringLiteral("%1: text '%2' height %3 mm snapped to %4 mm (the "
                                         "format states an integer font size)")
                              .arg(sym.name, sh.text)
                              .arg(sh.textHeight, 0, 'f', 4)
                              .arg(snapped, 0, 'f', 4);
            sh.textHeight = snapped;
            if (!heights.contains(snapped))
                heights.push_back(snapped);
        }
    }
    std::sort(heights.begin(), heights.end());
    sizesUnits.clear();
    for (double h : heights)
        sizesUnits.push_back(int(std::llround(h / kFontGridMm)));
    return sizesUnits.size() <= 7;
}

// Packs one symbol into its `Data` stream: component record, parameters, the
// drawing records in file order, the binary pins, the designator, the comment,
// then the implementation list naming the footprint. That ORDER is Altium's
// (measured), and it is also why the pins come after the drawing: the reader
// resolves nothing by OWNERINDEX inside a symbol storage.
QByteArray encodeSymbolData(const SchLibSymbol& sym, const QVector<int>& fontSizes,
                           QString* error)
{
    QVector<RawBlock> blocks;
    const auto text = [&blocks](const QString& line) {
        RawBlock b;
        b.format = 0;
        b.payload = line.toLatin1() + '\0';
        blocks.append(std::move(b));
    };

    const QString uid = sym.uniqueId.isEmpty() ? uniqueIdFor(sym.name) : sym.uniqueId;
    QString head = propsPrefix(QStringLiteral("1"));
    head += QStringLiteral("|LIBREFERENCE=%1").arg(sym.name);
    head += QStringLiteral("|COMPONENTDESCRIPTION=%1").arg(sym.description);
    head += QStringLiteral("|PARTCOUNT=%1").arg(std::max(1, sym.partCount));
    head += QStringLiteral("|DISPLAYMODECOUNT=%1").arg(std::max(1, sym.displayModeCount));
    head += QStringLiteral("|INDEXINSHEET=-1|OWNERPARTID=-1|CURRENTPARTID=1");
    head += QStringLiteral("|LIBRARYPATH=*|SOURCELIBRARYNAME=*|SHEETPARTFILENAME=*"
                           "|TARGETFILENAME=*");
    head += QStringLiteral("|UNIQUEID=%1").arg(uid);
    head += QStringLiteral("|AREACOLOR=11599871|COLOR=128|PARTIDLOCKED=T|ALLPINCOUNT=%1")
                .arg(sym.pins.size());
    text(head);

    int indexed = 0;
    for (const SchLibParameter& p : sym.parameters) {
        QString line = propsPrefix(QStringLiteral("41"));
        line += QStringLiteral("|INDEXINSHEET=%1|OWNERPARTID=-1").arg(indexed++);
        line += coordFields(p.pos.x, p.pos.y);
        line += QStringLiteral("|JUSTIFICATION=%1|COLOR=%2|FONTID=%3")
                    .arg(p.justification)
                    .arg(p.color)
                    .arg(p.fontId);
        if (p.hidden)
            line += QStringLiteral("|ISHIDDEN=T");
        line += QStringLiteral("|TEXT=%1|NAME=%2|UNIQUEID=%3")
                    .arg(p.text, p.name, uniqueIdFor(sym.name + p.name));
        text(line);
    }

    // Drawing records, in the order the reader produced them: that is what
    // makes read → write → read the same digest.
    int shapeIndex = indexed;
    for (const SchLibShape& sh : sym.shapes) {
        const auto common = [&sh, &shapeIndex](QString& line) {
            line += QStringLiteral("|ISNOTACCESIBLE=%1|INDEXINSHEET=%2|OWNERPARTID=1")
                        .arg(sh.notAccessible ? QStringLiteral("T") : QStringLiteral("F"))
                        .arg(shapeIndex++);
        };
        QString line;
        switch (sh.kind) {
        case ShapeKind::Line: {
            line = propsPrefix(QStringLiteral("13"));
            const Vec2d a = sh.points.size() > 0 ? sh.points[0] : Vec2d{};
            const Vec2d b = sh.points.size() > 1 ? sh.points[1] : Vec2d{};
            common(line);
            line += coordFields(a.x, a.y);
            line += coordFields(b.x, b.y, "CORNER.X", "CORNER.Y");
            line += QStringLiteral("|LINEWIDTH=%1|COLOR=%2").arg(sh.lineWidthCode).arg(sh.color);
            break;
        }
        case ShapeKind::Rect:
        case ShapeKind::RoundRect: {
            line = propsPrefix(sh.kind == ShapeKind::Rect ? QStringLiteral("14")
                                                          : QStringLiteral("10"));
            const Vec2d a = sh.points.size() > 0 ? sh.points[0] : Vec2d{};
            const Vec2d b = sh.points.size() > 1 ? sh.points[1] : Vec2d{};
            common(line);
            line += coordFields(a.x, a.y);
            line += coordFields(b.x, b.y, "CORNER.X", "CORNER.Y");
            if (sh.kind == ShapeKind::RoundRect)
                putCoord(line, "CORNERRADIUS", sh.cornerRadius);
            line += QStringLiteral("|LINEWIDTH=%1|COLOR=%2|AREACOLOR=%3")
                        .arg(sh.lineWidthCode)
                        .arg(sh.color)
                        .arg(sh.areaColor);
            if (sh.solid)
                line += QStringLiteral("|ISSOLID=T");
            break;
        }
        case ShapeKind::Polyline:
        case ShapeKind::Polygon:
        case ShapeKind::Bezier: {
            line = propsPrefix(sh.kind == ShapeKind::Polyline ? QStringLiteral("6")
                              : sh.kind == ShapeKind::Polygon   ? QStringLiteral("7")
                                                                : QStringLiteral("5"));
            common(line);
            line += QStringLiteral("|LOCATIONCOUNT=%1").arg(sh.points.size());
            for (int k = 0; k < int(sh.points.size()); ++k) {
                putCoord(line, QStringLiteral("X%1").arg(k + 1).toLatin1().constData(),
                         sh.points[size_t(k)].x);
                putCoord(line, QStringLiteral("Y%1").arg(k + 1).toLatin1().constData(),
                         sh.points[size_t(k)].y);
            }
            line += QStringLiteral("|LINEWIDTH=%1|COLOR=%2").arg(sh.lineWidthCode).arg(sh.color);
            if (sh.kind == ShapeKind::Polygon) {
                line += QStringLiteral("|AREACOLOR=%1").arg(sh.areaColor);
                if (sh.solid)
                    line += QStringLiteral("|ISSOLID=T");
            }
            break;
        }
        case ShapeKind::Arc:
        case ShapeKind::Pie:
        case ShapeKind::Ellipse:
        case ShapeKind::EllipticalArc: {
            line = propsPrefix(sh.kind == ShapeKind::Arc    ? QStringLiteral("12")
                              : sh.kind == ShapeKind::Pie   ? QStringLiteral("9")
                              : sh.kind == ShapeKind::Ellipse ? QStringLiteral("8")
                                                              : QStringLiteral("11"));
            const Vec2d c = sh.points.empty() ? Vec2d{} : sh.points[0];
            common(line);
            line += coordFields(c.x, c.y);
            putCoord(line, "RADIUS", sh.radius);
            if (sh.kind == ShapeKind::Ellipse || sh.kind == ShapeKind::EllipticalArc)
                putCoord(line, "SECONDARYRADIUS", sh.radius2);
            if (sh.kind != ShapeKind::Ellipse)
                line += QStringLiteral("|STARTANGLE=%1|ENDANGLE=%2")
                            .arg(number(sh.startAngle, 2), number(sh.endAngle, 2));
            line += QStringLiteral("|LINEWIDTH=%1|COLOR=%2").arg(sh.lineWidthCode).arg(sh.color);
            if (sh.kind != ShapeKind::Arc && sh.solid) {
                line += QStringLiteral("|AREACOLOR=%1|ISSOLID=T").arg(sh.areaColor);
            }
            break;
        }
        case ShapeKind::Text: {
            line = propsPrefix(QStringLiteral("4"));
            const Vec2d a = sh.points.empty() ? Vec2d{} : sh.points[0];
            common(line);
            line += coordFields(a.x, a.y);
            // The FONTID is the position of this text's height in the table the
            // header declares — not the FONTID the source stated, which may name
            // a size this library does not carry.
            int fontId = 1;
            double best = 1e30;
            for (int k = 0; k < fontSizes.size(); ++k) {
                const double sizeMm = double(fontSizes[k]) * kFontGridMm;
                const double d = std::abs(sizeMm - sh.textHeight);
                if (d < best) {
                    best = d;
                    fontId = k + 1;
                }
            }
            line += QStringLiteral("|COLOR=%1|FONTID=%2|JUSTIFICATION=%3")
                        .arg(sh.color)
                        .arg(fontId)
                        .arg(sh.justification);
            line += QStringLiteral("|TEXT=%1").arg(sh.text);
            break;
        }
        }
        text(line);
    }

    for (const SchLibPin& pin : sym.pins) {
        RawBlock b;
        b.format = 1;
        b.payload = encodePin(pin);
        blocks.append(std::move(b));
    }

    {
        QString line = propsPrefix(QStringLiteral("34"));
        line += QStringLiteral("|INDEXINSHEET=-1|OWNERPARTID=-1");
        line += coordFields(0.0, 0.0);
        line += QStringLiteral("|COLOR=8388608|FONTID=1|TEXT=%1|NAME=Designator"
                               "|READONLYSTATE=1|UNIQUEID=%2")
                    .arg(sym.designator.isEmpty() ? QStringLiteral("U?") : sym.designator,
                         uniqueIdFor(sym.name + QStringLiteral("DESIGNATOR")));
        text(line);
    }
    // The two pseudo-parameters that carry the symbol's own text. Altium shows
    // the COMMENT on the symbol and keeps VALUE as the optional machine value;
    // both are emitted when the caller states both, because a reader that folds
    // them would make the round trip lossy.
    const auto textField = [&text, &sym](const char* name, const QString& value, double y) {
        if (value.isEmpty())
            return;
        QString line = propsPrefix(QStringLiteral("41"));
        line += QStringLiteral("|INDEXINSHEET=-1|OWNERPARTID=-1");
        line += coordFields(0.0, y);
        line += QStringLiteral("|COLOR=8388608|FONTID=1|TEXT=%1|NAME=%2|UNIQUEID=%3")
                    .arg(value, QString::fromLatin1(name),
                         uniqueIdFor(sym.name + QString::fromLatin1(name)));
        text(line);
    };
    textField("Comment", sym.comment, -5.08);
    textField("Value", sym.value, -7.62);
    if (!sym.footprint.isEmpty() || !sym.model3d.isEmpty()) {
        const int owner = int(blocks.size());
        text(propsPrefix(QStringLiteral("44")));
        const auto model = [&text, &sym, owner](const QString& name, const char* type) {
            QString line = propsPrefix(QStringLiteral("45"));
            line += QStringLiteral("|OWNERINDEX=%1|INDEXINSHEET=-1|MODELNAME=%2|MODELTYPE=%3"
                                   "|DATAFILECOUNT=1|MODELDATAFILEENTITY0=%2"
                                   "|MODELDATAFILEKIND0=%4|ISCURRENT=T|UNIQUEID=%5")
                        .arg(owner)
                        .arg(name, QString::fromLatin1(type), QString::fromLatin1(type == "PCBLIB"
                                                                                      ? "PCBLib"
                                                                                      : "PCB3D"))
                        .arg(uniqueIdFor(sym.name + QString::fromLatin1(type)));
            text(line);
            text(propsPrefix(QStringLiteral("46")) + QStringLiteral("|OWNERINDEX=%1").arg(owner + 1));
            text(propsPrefix(QStringLiteral("48")) + QStringLiteral("|OWNERINDEX=%1").arg(owner + 1));
        };
        if (!sym.footprint.isEmpty())
            model(sym.footprint, "PCBLIB");
        if (!sym.model3d.isEmpty())
            model(sym.model3d, "PCB3D");
    }

    QByteArray out;
    for (const RawBlock& b : blocks) {
        const quint32 header = (quint32(b.format) << 24) | (quint32(b.payload.size()) & 0x00FFFFFFu);
        char buf[4];
        qToLittleEndian<quint32>(header, buf);
        out.append(buf, 4);
        out.append(b.payload);
    }
    Q_UNUSED(error)
    return out;
}

} // namespace

QByteArray buildSchLibBytes(std::vector<SchLibSymbol>& symbols, QStringList* notes,
                            QString* error)
{
    if (symbols.empty()) {
        if (error)
            *error = QStringLiteral("no symbol to write");
        return {};
    }
    QVector<int> fontSizes;
    if (!legalizeFonts(symbols, fontSizes, notes)) {
        if (error)
            *error = QStringLiteral("the library needs %1 distinct text sizes and an Altium "
                                    "header holds 7 (SIZE1..SIZE7)")
                         .arg(fontSizes.size());
        return {};
    }
    // The font table the header declares: one SIZE_n per distinct text height,
    // in units. A text that states no size this library carries takes the
    // nearest one (the legalisation above already snapped them, so this is an
    // exact match in practice).
    QString fontTable;
    for (int k = 0; k < fontSizes.size(); ++k)
        fontTable += QStringLiteral("|SIZE%1=%2|FONTNAME%1=Times New Roman")
                         .arg(k + 1)
                         .arg(fontSizes[k]);

    // The header. Names are the library's index (LIBREF0.., COMPDESCR0..), and
    // VERSION 5.0 is stated because that is the record set this writer emits.
    QString header = QStringLiteral("|HEADER=Protel for Windows - Schematic Library Editor "
                                    "Binary File Version 5.0|WEIGHT=19|MINORVERSION=2"
                                    "|UNIQUEID=%1|FONTIDCOUNT=%3%4"
                                    "|USEMBCS=T|ISBOC=T|SHEETSTYLE=9|BORDERON=T"
                                    "|SHEETNUMBERSPACESIZE=12|AREACOLOR=16317695|SNAPGRIDON=T"
                                    "|SNAPGRIDSIZE=10|VISIBLEGRIDON=T|VISIBLEGRIDSIZE=10"
                                    "|CUSTOMX=18000|CUSTOMY=18000|USECUSTOMSHEET=T"
                                    "|REFERENCEZONESON=T|DISPLAY_UNIT=0|COMPCOUNT=%2")
                         .arg(uniqueIdFor(QStringLiteral("vikicad-schlib")))
                         .arg(symbols.size())
                         .arg(fontSizes.size())
                         .arg(fontTable);
    for (int k = 0; k < int(symbols.size()); ++k) {
        header += QStringLiteral("|LIBREF%1=%2").arg(k).arg(symbols[size_t(k)].name);
        header += QStringLiteral("|COMPDESCR%1=%2").arg(k).arg(symbols[size_t(k)].description);
        header += QStringLiteral("|PARTCOUNT%1=%2")
                      .arg(k)
                      .arg(std::max(1, symbols[size_t(k)].partCount));
    }

    std::vector<CfbStreamBytes> streams;
    CfbStreamBytes fh;
    fh.path = QStringLiteral("FileHeader");
    QByteArray fhPayload = header.toLatin1() + '\0';
    {
        char buf[4];
        qToLittleEndian<quint32>(quint32(fhPayload.size()), buf);
        fh.data.append(buf, 4);
        fh.data.append(fhPayload);
    }
    streams.push_back(std::move(fh));

    for (const SchLibSymbol& sym : symbols) {
        QString name = sym.name;
        if (name.isEmpty()) {
            if (error)
                *error = QStringLiteral("a symbol has no name — a library storage needs one");
            return {};
        }
        if (name.size() > 31) {
            if (error)
                *error = QStringLiteral("symbol name '%1' is longer than the 31 UTF-16 "
                                        "characters an MS-CFB storage name holds")
                             .arg(name);
            return {};
        }
        CfbStreamBytes data;
        data.path = name + QStringLiteral("/Data");
        data.data = encodeSymbolData(sym, fontSizes, error);
        if (data.data.isEmpty())
            return {};
        streams.push_back(std::move(data));
    }

    QByteArray out;
    QString why;
    if (!writeCfb(streams, out, why)) {
        if (error)
            *error = why;
        return {};
    }
    return out;
}

QByteArray schLibBytes(const std::vector<SchLibSymbol>& symbols, QString* error)
{
    std::vector<SchLibSymbol> work = symbols;
    return buildSchLibBytes(work, nullptr, error);
}

SchLibWriteReport writeSchLib(const QString& path, const std::vector<SchLibSymbol>& symbols)
{
    SchLibWriteReport rep;
    rep.path = path;
    QString error;
    // What the writer verifies is what the FILE CAN HOLD: the text sizes are
    // snapped to the integer font grid first, and every snap becomes a note, so
    // a caller is told about the loss instead of reading it in a digest.
    std::vector<SchLibSymbol> work = symbols;
    QStringList snapNotes;
    const QByteArray bytes = buildSchLibBytes(work, &snapNotes, &error);
    rep.notes = snapNotes;
    if (bytes.isEmpty()) {
        rep.error = error;
        return rep;
    }
    // The file is judged by what it SAYS when read back, before it is written:
    // every symbol handed in must come back pin-for-pin, shape-for-shape, and
    // writing that reading again must give the same bytes (a fixed point — the
    // same contract the `.PcbLib` and `.kicad_mod` writers answer to).
    const SchLibReadResult first = readSchLibBytes(bytes);
    if (!first.ok) {
        rep.error = QStringLiteral("the bytes just built do not read back: %1").arg(first.error);
        return rep;
    }
    if (first.lib.symbols.size() != work.size()) {
        rep.error = QStringLiteral("wrote %1 symbol(s), read back %2")
                        .arg(work.size())
                        .arg(first.lib.symbols.size());
        return rep;
    }
    for (size_t k = 0; k < work.size(); ++k) {
        const QString a = schLibSymbolDigest(work[k]);
        const QString b = schLibSymbolDigest(first.lib.symbols[k]);
        if (a != b) {
            rep.error = QStringLiteral("symbol '%1' does not read back as it was handed in (%2)")
                            .arg(work[k].name,
                                 schLibDigestDifference(work[k], first.lib.symbols[k]));
            return rep;
        }
    }
    const QByteArray again = schLibBytes(first.lib.symbols, &error);
    if (again != bytes) {
        rep.error = QStringLiteral("the file is not a byte fixed point (%1 vs %2 bytes)")
                        .arg(bytes.size())
                        .arg(again.size());
        return rep;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        rep.error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return rep;
    }
    if (f.write(bytes) != bytes.size()) {
        rep.error = QStringLiteral("short write on %1").arg(path);
        return rep;
    }
    f.close();
    rep.ok = true;
    rep.verified = true;
    rep.symbols = int(work.size());
    for (const SchLibSymbol& s : work) {
        rep.pins += int(s.pins.size());
        rep.shapes += int(s.shapes.size());
    }
    rep.bytes = int(bytes.size());
    for (const QString& w : first.lib.warnings)
        rep.notes << w;
    return rep;
}

QString schLibSummary(const SchLibReadResult& r)
{
    if (!r.ok)
        return QStringLiteral("schlib: %1").arg(r.error);
    QStringList out;
    out << QStringLiteral("Altium symbol library — %1 symbol(s), %2 record(s), version %3")
               .arg(r.lib.symbols.size())
               .arg(r.records)
               .arg(r.version);
    for (const SchLibSymbol& s : r.lib.symbols) {
        out << QStringLiteral("  symbol %1 — %2 pin(s), %3 shape(s), designator '%4', "
                              "footprint '%5'%6")
                   .arg(s.name)
                   .arg(s.pins.size())
                   .arg(s.shapes.size())
                   .arg(s.designator)
                   .arg(s.footprint.isEmpty() ? QStringLiteral("(none)") : s.footprint)
                   .arg(s.model3d.isEmpty() ? QString()
                                            : QStringLiteral(", 3D '%1'").arg(s.model3d));
        out << QStringLiteral("    %1").arg(s.description);
    }
    if (!r.sidecars.isEmpty())
        out << QStringLiteral("  sidecar streams not modelled: %1")
                   .arg(r.sidecars.join(QLatin1Char(' ')));
    for (const QString& w : r.lib.warnings)
        out << QStringLiteral("  warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

} // namespace altium
} // namespace viki
