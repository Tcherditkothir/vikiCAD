// symbolc — regenerates the symbol library shipped in share/symbols.
//
// The library is a folder of ordinary .vkd documents (one BlockDef each) plus
// an index.json. Writing those files by hand would be SQL against the native
// store; this tool builds them through the same Document API the application
// uses, so the shipped library can be reproduced, diffed and extended:
//
//     cmake --build build/debug -j12 --target symbolc
//     ./build/debug/tools/symbolc share/symbols        (default: share/symbols)
//
// A pin is a PolylineEntity drawn from the pin LOCATION (body end) to the
// electrical tip, carrying its data in extra() — see core/sch/SymbolLib.h.
// DESIGNATOR / VALUE / FOOTPRINT are AttDefEntity entries, filled in by SYMBOL.

#include <cmath>
#include <memory>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"

using namespace viki;

namespace {

struct PinSpec {
    const char* number;
    const char* name;
    const char* elec; // input | output | bidir | tristate | passive | power
    Vec2d loc;        // body end, block coordinates
    double dir;       // degrees, 0 = +X
    double len;       // mm; the tip lands on loc + dir × len
};

struct SymbolSpec {
    QString name;
    QString description;
    QString prefix;
    QString value;
    QStringList tags;
};

void addPolyline(BlockDef* def, const std::vector<Vec2d>& pts, bool closed)
{
    std::vector<PolyVertex> verts;
    verts.reserve(pts.size());
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    def->entities.push_back(std::make_unique<PolylineEntity>(std::move(verts), closed));
}

void addText(BlockDef* def, const Vec2d& at, double height, const QString& text)
{
    auto t = std::make_unique<TextEntity>(at, height, 0.0, text);
    t->hAlign = TextHAlign::Center;
    def->entities.push_back(std::move(t));
}

void addAttDef(BlockDef* def, const QString& tag, const QString& value, const Vec2d& at,
               double height)
{
    def->entities.push_back(std::make_unique<AttDefEntity>(at, height, tag, value));
}

void addPin(BlockDef* def, const PinSpec& p)
{
    const double r = p.dir * M_PI / 180.0;
    const Vec2d u{std::cos(r), std::sin(r)};
    const Vec2d tip = p.loc + u * p.len;

    auto pin = std::make_unique<PolylineEntity>(
        std::vector<PolyVertex>{PolyVertex{p.loc, 0.0}, PolyVertex{tip, 0.0}}, false);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.pinnumber"), QString::fromUtf8(p.number));
    pin->setExtraValue(QStringLiteral("sch.pinname"), QString::fromUtf8(p.name));
    pin->setExtraValue(QStringLiteral("sch.elec"), QString::fromUtf8(p.elec));
    pin->setExtraValue(QStringLiteral("sch.pindir"), p.dir);
    pin->setExtraValue(QStringLiteral("sch.pinlen"), p.len);
    def->entities.push_back(std::move(pin));

    // The number sits beside the pin line, as on the reference sheets (which
    // number their pins; the pin NAME stays data, shown by SYMBLIB / query).
    const Vec2d mid = p.loc + u * (p.len * 0.5);
    const Vec2d normal{-u.y, u.x};
    addText(def, mid + normal * 0.8, 0.9, QString::fromUtf8(p.number) + QLatin1Char(' '));
}

// R — resistor, IEC rectangle 5.08 × 2.54 mm, horizontal, pins on ±X.
void buildR(Document& doc, const BlockDef* /*unused*/, BlockDef* def)
{
    (void)doc;
    addPolyline(def, {{0.0, -1.27}, {5.08, -1.27}, {5.08, 1.27}, {0.0, 1.27}}, true);
    addPin(def, {"1", "", "passive", {0.0, 0.0}, 180.0, 2.54});
    addPin(def, {"2", "", "passive", {5.08, 0.0}, 0.0, 2.54});
    addAttDef(def, QStringLiteral("DESIGNATOR"), QStringLiteral("R?"), {1.0, 3.2}, 1.4);
    addAttDef(def, QStringLiteral("VALUE"), QStringLiteral("10k"), {1.0, -3.4}, 1.4);
    addAttDef(def, QStringLiteral("FOOTPRINT"), QString(), {1.0, -5.0}, 1.0);
}

// C — capacitor: two vertical plates 1.27 mm apart, pins on ±X.
void buildC(Document& doc, const BlockDef* /*unused*/, BlockDef* def)
{
    (void)doc;
    addPolyline(def, {{1.27, -1.27}, {1.27, 1.27}}, false);
    addPolyline(def, {{2.54, -1.27}, {2.54, 1.27}}, false);
    addPin(def, {"1", "", "passive", {1.27, 0.0}, 180.0, 1.27});
    addPin(def, {"2", "", "passive", {2.54, 0.0}, 0.0, 1.27});
    addAttDef(def, QStringLiteral("DESIGNATOR"), QStringLiteral("C?"), {0.0, 3.2}, 1.4);
    addAttDef(def, QStringLiteral("VALUE"), QStringLiteral("100n"), {0.0, -3.4}, 1.4);
    addAttDef(def, QStringLiteral("FOOTPRINT"), QString(), {0.0, -5.0}, 1.0);
}

// LED — diode triangle + cathode bar, anode left / cathode right.
void buildLed(Document& doc, const BlockDef* /*unused*/, BlockDef* def)
{
    (void)doc;
    addPolyline(def, {{1.27, -1.27}, {1.27, 1.27}, {3.81, 0.0}}, true);
    addPolyline(def, {{3.81, -1.27}, {3.81, 1.27}}, false);
    // Two arrows leaving the triangle: the emitted light.
    addPolyline(def, {{2.2, 1.6}, {3.0, 2.6}}, false);
    addPolyline(def, {{3.0, 2.6}, {3.0, 2.0}}, false);
    addPolyline(def, {{3.0, 2.6}, {2.4, 2.6}}, false);
    addPin(def, {"1", "A", "passive", {1.27, 0.0}, 180.0, 1.27});
    addPin(def, {"2", "K", "passive", {3.81, 0.0}, 0.0, 1.27});
    addAttDef(def, QStringLiteral("DESIGNATOR"), QStringLiteral("D?"), {0.5, 3.6}, 1.4);
    addAttDef(def, QStringLiteral("VALUE"), QStringLiteral("LED"), {0.5, -3.0}, 1.4);
    addAttDef(def, QStringLiteral("FOOTPRINT"), QString(), {0.5, -4.6}, 1.0);
}

// REG3 — three-pin regulator: VIN left, GND bottom, VOUT right (78xx/1117).
void buildReg3(Document& doc, const BlockDef* /*unused*/, BlockDef* def)
{
    (void)doc;
    addPolyline(def, {{0.0, 0.0}, {7.62, 0.0}, {7.62, 5.08}, {0.0, 5.08}}, true);
    addPin(def, {"1", "VIN", "input", {0.0, 3.81}, 180.0, 2.54});
    addPin(def, {"2", "GND", "power", {3.81, 0.0}, 270.0, 2.54});
    addPin(def, {"3", "VOUT", "output", {7.62, 3.81}, 0.0, 2.54});
    addAttDef(def, QStringLiteral("DESIGNATOR"), QStringLiteral("U?"), {0.5, 6.6}, 1.4);
    addAttDef(def, QStringLiteral("VALUE"), QStringLiteral("LM317"), {0.5, -4.2}, 1.4);
    addAttDef(def, QStringLiteral("FOOTPRINT"), QString(), {0.5, -5.8}, 1.0);
}

// CONN2 — two-pin header: body on the right, pins pointing left.
void buildConn2(Document& doc, const BlockDef* /*unused*/, BlockDef* def)
{
    (void)doc;
    addPolyline(def, {{0.0, 0.0}, {7.62, 0.0}, {7.62, 5.08}, {0.0, 5.08}}, true);
    addPin(def, {"1", "1", "passive", {0.0, 3.81}, 180.0, 2.54});
    addPin(def, {"2", "2", "passive", {0.0, 1.27}, 180.0, 2.54});
    addAttDef(def, QStringLiteral("DESIGNATOR"), QStringLiteral("J?"), {0.5, 6.6}, 1.4);
    addAttDef(def, QStringLiteral("VALUE"), QStringLiteral("Conn_01x02"), {0.5, -1.6}, 1.4);
    addAttDef(def, QStringLiteral("FOOTPRINT"), QString(), {0.5, -3.2}, 1.0);
}

struct Builder {
    SymbolSpec spec;
    void (*fill)(Document&, const BlockDef*, BlockDef*);
};

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QString outDir = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                    : QStringLiteral("share/symbols");
    QDir().mkpath(outDir);

    const std::vector<Builder> builders = {
        {{QStringLiteral("R"), QStringLiteral("Resistor, IEC rectangle (5.08 x 2.54 mm)"),
          QStringLiteral("R"), QStringLiteral("10k"),
          {QStringLiteral("resistor"), QStringLiteral("passive")}},
         &buildR},
        {{QStringLiteral("C"), QStringLiteral("Capacitor, two plates"),
          QStringLiteral("C"), QStringLiteral("100n"),
          {QStringLiteral("capacitor"), QStringLiteral("passive")}},
         &buildC},
        {{QStringLiteral("LED"), QStringLiteral("LED, diode triangle with cathode bar"),
          QStringLiteral("D"), QStringLiteral("LED"),
          {QStringLiteral("led"), QStringLiteral("diode")}},
         &buildLed},
        {{QStringLiteral("REG3"), QStringLiteral("Three-pin regulator, VIN / GND / VOUT"),
          QStringLiteral("U"), QStringLiteral("LM317"),
          {QStringLiteral("regulator"), QStringLiteral("ic")}},
         &buildReg3},
        {{QStringLiteral("CONN2"), QStringLiteral("Two-pin header (1x02)"),
          QStringLiteral("J"), QStringLiteral("Conn_01x02"),
          {QStringLiteral("connector")}},
         &buildConn2},
    };

    QJsonArray indexSymbols;
    int written = 0;
    for (const Builder& b : builders) {
        Document doc;
        BlockDef* def = doc.createBlock(b.spec.name, Vec2d{0.0, 0.0});
        b.fill(doc, def, def);

        QJsonObject entry;
        entry.insert(QStringLiteral("name"), b.spec.name);
        entry.insert(QStringLiteral("file"), b.spec.name + QStringLiteral(".vkd"));
        entry.insert(QStringLiteral("description"), b.spec.description);
        entry.insert(QStringLiteral("prefix"), b.spec.prefix);
        entry.insert(QStringLiteral("value"), b.spec.value);
        QJsonArray tags;
        for (const QString& t : b.spec.tags)
            tags.append(t);
        entry.insert(QStringLiteral("tags"), tags);
        indexSymbols.append(entry);

        const QString path = QDir(outDir).filePath(b.spec.name + QStringLiteral(".vkd"));
        QString error;
        if (!NativeStore::save(doc, path, error)) {
            fprintf(stderr, "symbolc: cannot write %s: %s\n", qPrintable(path),
                    qPrintable(error));
            return 1;
        }
        ++written;
    }

    QJsonObject index;
    index.insert(QStringLiteral("version"), 1);
    index.insert(QStringLiteral("generator"),
                 QStringLiteral("tools/symbols-gen.cpp (symbolc) — do not edit by hand"));
    index.insert(QStringLiteral("units"), QStringLiteral("mm"));
    index.insert(QStringLiteral("symbols"), indexSymbols);

    const QString indexPath = QDir(outDir).filePath(QStringLiteral("index.json"));
    QFile f(indexPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fprintf(stderr, "symbolc: cannot write %s\n", qPrintable(indexPath));
        return 1;
    }
    f.write(QJsonDocument(index).toJson());
    f.close();

    printf("symbolc: %d symbols written to %s\n", written, qPrintable(outDir));
    return 0;
}
