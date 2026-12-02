#include "KicadSymIo.h"

#include <algorithm>
#include <cmath>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>

#include "io/SexpRead.h"

// KiCad symbol library (.kicad_sym) — reader and writer. The grammar is
// documented at the top of KicadSymIo.h; this file holds the implementation and
// the measured details.

namespace viki {
namespace {

QString num6(double v)
{
    double r = std::round(v * 1e6) / 1e6;
    if (r == 0.0)
        r = 0.0; // folds -0.0, which would print "-0.000000"
    return QString::number(r, 'f', 6);
}

QString deg4(double v)
{
    double r = std::round(v * 1e4) / 1e4;
    if (r == 0.0)
        r = 0.0;
    return QString::number(r, 'f', 4);
}

QString quoted(const QString& s)
{
    QString out = s;
    out.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    out.replace(QLatin1Char('"'), QLatin1String("\\\""));
    out.replace(QLatin1Char('\n'), QLatin1String("\\n"));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

// KiCad writes symbol coordinates Y UP, the same direction the document draws,
// so no flip happens here. This function exists only to keep the convention
// explicit at the one place a file coordinate becomes a document coordinate.
Vec2d kp(const sexp::Node* n) { return n ? Vec2d{n->num(0), n->num(1)} : Vec2d{}; }

// The versions KiCad has shipped for this grammar. Measured: KiCad 9.0.8 writes
// 20241209 when it upgrades a library; the UltraLibrarian/SnapEDA corpus in the
// wild is 20211014 (KiCad 6). 20220914 and 20231120 are the KiCad 7 and 8
// releases of the same record set.
const char* const kKnownVersions[] = {"20211014", "20220914", "20231120", "20241209"};

double strokeWidthOf(const sexp::Node& shape)
{
    if (const sexp::Node* stroke = shape.child("stroke"))
        return stroke->child("width") ? stroke->child("width")->num(0) : stroke->num(0, 0.0);
    if (const sexp::Node* width = shape.child("width")) // legacy form
        return width->num(0, 0.0);
    return 0.0;
}

QString fillTypeOf(const sexp::Node& shape)
{
    if (const sexp::Node* fill = shape.child("fill")) {
        if (const sexp::Node* type = fill->child("type"))
            return type->str(0);
        // Legacy `(fill yes|no)`.
        return fill->str(0).compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0
                   ? QStringLiteral("background")
                   : QStringLiteral("none");
    }
    return QStringLiteral("none");
}

// KiCad states "hidden" three ways across its own generations and writers:
// `(hide yes)` (a child list, KiCad 9), a bare `hide` atom inside `(effects …)`
// (what this writer emits, and what KiCad 6/7 wrote), and `(effects … hide)`.
// One predicate so no field of the grammar is read with a different rule.
bool hasFlag(const sexp::Node& n, const char* flag)
{
    for (const sexp::Node& k : n.kids) {
        if (k.m_list) {
            if (k.tok == QLatin1String(flag)) {
                if (k.kids.empty())
                    return true; // (hide) with nothing inside
                return k.str(0).compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0;
            }
        } else if (k.tok == QLatin1String(flag)) {
            return true;
        }
    }
    return false;
}

class Parser {
public:
    Parser(KicadSymReadResult& res) : m_res(res) {}

    bool run(const sexp::Node& root);

private:
    KicadSymReadResult& m_res;

    bool fail(const QString& why)
    {
        m_res.error = why;
        return false;
    }
    void skipped(const QString& kind)
    {
        ++m_res.skipped;
        if (!m_res.skippedTypes.contains(kind))
            m_res.skippedTypes.append(kind);
    }
    bool symbol(const sexp::Node& n, KicadSymSymbol& out);
    bool shape(const sexp::Node& n, KicadSymSymbol& out);
    bool pin(const sexp::Node& n, KicadSymSymbol& out);
    bool property(const sexp::Node& n, KicadSymSymbol& out);
};

bool Parser::property(const sexp::Node& n, KicadSymSymbol& out)
{
    KicadSymProperty p;
    p.name = n.str(0);
    p.value = n.str(1);
    if (const sexp::Node* at = n.child("at")) {
        p.at = kp(at);
        p.angleDeg = at->num(2, 0.0);
    }
    if (const sexp::Node* effects = n.child("effects"))
        p.hidden = hasFlag(*effects, "hide");
    out.properties.push_back(std::move(p));
    return true;
}

bool Parser::pin(const sexp::Node& n, KicadSymSymbol& out)
{
    KicadSymPin p;
    // (pin TYPE STYLE (at …) (length …) (name "…") (number "…") (hide yes)?)
    p.type = n.str(0);
    p.style = n.str(1);
    const sexp::Node* at = n.child("at");
    if (!at || at->count() < 2)
        return fail(QStringLiteral("pin in symbol has no (at x y)")); 
    p.at = kp(at);
    p.angleDeg = at->num(2, 0.0);
    if (const sexp::Node* len = n.child("length"))
        p.lengthMm = len->num(0, 0.0);
    if (const sexp::Node* name = n.child("name"))
        p.name = name->str(0);
    if (const sexp::Node* number = n.child("number"))
        p.number = number->str(0);
    p.hidden = hasFlag(n, "hide");
    out.pins.push_back(std::move(p));
    return true;
}

bool Parser::shape(const sexp::Node& n, KicadSymSymbol& out)
{
    KicadSymShape sh;
    sh.widthMm = strokeWidthOf(n);
    sh.fillType = fillTypeOf(n);
    const QString head = n.tok;
    if (head == QLatin1String("rectangle")) {
        sh.kind = KicadSymShape::Kind::Rect;
        sh.points = {kp(n.child("start")), kp(n.child("end"))};
    } else if (head == QLatin1String("polyline")) {
        sh.kind = KicadSymShape::Kind::Polyline;
        const sexp::Node* pts = n.child("pts");
        if (!pts)
            return fail(QStringLiteral("a polyline states no (pts …)"));
        for (const sexp::Node* xy : pts->all("xy"))
            sh.points.push_back(kp(xy));
        if (sh.points.size() < 2)
            return fail(QStringLiteral("a polyline has fewer than 2 points"));
    } else if (head == QLatin1String("circle")) {
        sh.kind = KicadSymShape::Kind::Circle;
        sh.points = {kp(n.child("center"))};
        sh.radius = n.child("radius") ? n.child("radius")->num(0, 0.0) : 0.0;
    } else if (head == QLatin1String("arc")) {
        sh.kind = KicadSymShape::Kind::Arc;
        const Vec2d a = kp(n.child("start"));
        const Vec2d m = kp(n.child("mid"));
        const Vec2d b = kp(n.child("end"));
        sh.points = {a, m, b};
    } else if (head == QLatin1String("text")) {
        sh.kind = KicadSymShape::Kind::Text;
        sh.text = n.str(0);
        const sexp::Node* at = n.child("at");
        sh.points = {kp(at)};
        sh.textAngleDeg = at ? at->num(2, 0.0) : 0.0;
        sh.textHeightMm = 1.27;
        if (const sexp::Node* effects = n.child("effects")) {
            sh.textHidden = hasFlag(*effects, "hide");
            if (const sexp::Node* font = effects->child("font"))
                if (const sexp::Node* size = font->child("size"))
                    sh.textHeightMm = size->num(0, 1.27);
        }
    } else {
        skipped(QStringLiteral("(symbol %1 …)").arg(head));
        return true;
    }
    out.shapes.push_back(std::move(sh));
    return true;
}

bool Parser::symbol(const sexp::Node& n, KicadSymSymbol& out)
{
    out.name = n.str(0);
    if (out.name.isEmpty())
        return fail(QStringLiteral("a (symbol …) states no name"));
    if (const sexp::Node* inBom = n.child("in_bom"))
        out.inBom = inBom->str(0).compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0;
    if (const sexp::Node* onBoard = n.child("on_board"))
        out.onBoard = onBoard->str(0).compare(QLatin1String("yes"), Qt::CaseInsensitive) == 0;
    out.power = n.child("power") != nullptr;
    if (const sexp::Node* pn = n.child("pin_names"))
        if (const sexp::Node* offset = pn->child("offset"))
            out.pinNameOffset = offset->num(0, 0.508);
    if (const sexp::Node* pn = n.child("pin_names"))
        out.hidePinNames = hasFlag(*pn, "hide");
    if (const sexp::Node* pnums = n.child("pin_numbers"))
        out.hidePinNumbers = hasFlag(*pnums, "hide");
    if (const sexp::Node* ext = n.child("extends"))
        out.extends = ext->str(0);

    for (const sexp::Node& kid : n.kids) {
        if (!kid.m_list)
            continue;
        if (kid.tok == QLatin1String("property")) {
            if (!property(kid, out))
                return false;
        } else if (kid.tok == QLatin1String("symbol")) {
            // A sub-symbol: `NAME_<unit>_<style>`. Unit 0 is common to every
            // unit, so its content is part of the symbol as drawn; the highest
            // unit number states how many units the part has.
            const QString sub = kid.str(0);
            const QStringList parts = sub.split(QLatin1Char('_'), Qt::SkipEmptyParts);
            if (parts.size() >= 3) {
                bool ok = false;
                const int unit = parts.at(parts.size() - 2).toInt(&ok);
                if (ok && unit > out.units)
                    out.units = unit;
            }
            for (const sexp::Node& g : kid.kids) {
                if (!g.m_list)
                    continue;
                if (g.tok == QLatin1String("pin")) {
                    if (!pin(g, out))
                        return false;
                } else if (g.tok == QLatin1String("rectangle") || g.tok == QLatin1String("polyline")
                           || g.tok == QLatin1String("circle") || g.tok == QLatin1String("arc")
                           || g.tok == QLatin1String("text")) {
                    if (!shape(g, out))
                        return false;
                } else {
                    skipped(QStringLiteral("(symbol-child %1 …)").arg(g.tok));
                }
            }
        } else if (kid.tok == QLatin1String("pin")) {
            // A pin directly under the symbol is not what KiCad writes, but a
            // hand-written file may; read it rather than dropping it.
            if (!pin(kid, out))
                return false;
        } else if (kid.tok == QLatin1String("rectangle") || kid.tok == QLatin1String("polyline")
                   || kid.tok == QLatin1String("circle") || kid.tok == QLatin1String("arc")
                   || kid.tok == QLatin1String("text")) {
            if (!shape(kid, out))
                return false;
        } else if (kid.tok == QLatin1String("description") || kid.tok == QLatin1String("keywords")
                   || kid.tok == QLatin1String("fp_filters") || kid.tok == QLatin1String("power")
                   || kid.tok == QLatin1String("pin_names") || kid.tok == QLatin1String("pin_numbers")
                   || kid.tok == QLatin1String("in_bom") || kid.tok == QLatin1String("on_board")
                   || kid.tok == QLatin1String("embedded_fonts") || kid.tok == QLatin1String("extends")
                   || kid.tok == QLatin1String("exclude_from_sim") || kid.tok == QLatin1String("unit_name")) {
            // Recognised, and carried by the fields above or by the properties
            // list; nothing is dropped silently below.
        } else {
            skipped(QStringLiteral("(symbol %1 …)").arg(kid.tok));
        }
    }
    return true;
}

bool Parser::run(const sexp::Node& root)
{
    if (!root.m_list || root.tok != QLatin1String("kicad_symbol_lib")) {
        m_res.error = QStringLiteral("top-level list is '%1', expected 'kicad_symbol_lib' "
                                     "(a .kicad_sym, not a footprint or a schematic)")
                          .arg(root.tok);
        return false;
    }
    if (const sexp::Node* v = root.child("version"))
        m_res.lib.version = v->str(0);
    if (const sexp::Node* g = root.child("generator"))
        m_res.lib.generator = g->str(0);
    if (m_res.lib.version.isEmpty()) {
        m_res.error = QStringLiteral("the library states no (version N) — refusing to guess the "
                                     "grammar");
        return false;
    }
    if (!kicadSymKnownVersions().contains(m_res.lib.version)) {
        m_res.error = QStringLiteral("KiCad symbol-library version %1 is not covered — this "
                                     "reader knows %2; refusing rather than reading it half")
                          .arg(m_res.lib.version, kicadSymKnownVersions().join(QLatin1Char(' ')));
        return false;
    }
    for (const sexp::Node& kid : root.kids) {
        if (!kid.m_list)
            continue;
        if (kid.tok == QLatin1String("symbol")) {
            KicadSymSymbol sym;
            if (!symbol(kid, sym))
                return false;
            m_res.lib.symbols.push_back(std::move(sym));
        } else if (kid.tok == QLatin1String("version") || kid.tok == QLatin1String("generator")
                   || kid.tok == QLatin1String("generator_version")
                   || kid.tok == QLatin1String("embedded_fonts")) {
            // carried above or not modelled
        } else {
            skipped(QStringLiteral("(kicad_symbol_lib %1 …)").arg(kid.tok));
        }
    }
    if (m_res.lib.symbols.empty()) {
        m_res.error = QStringLiteral("the library holds no (symbol …)");
        return false;
    }
    // A derived symbol needs its base to be read first: refuse BY NAME rather
    // than produce a symbol that is quietly missing every inherited pin.
    for (const KicadSymSymbol& sym : m_res.lib.symbols) {
        if (sym.extends.isEmpty())
            continue;
        const bool found = std::any_of(m_res.lib.symbols.begin(), m_res.lib.symbols.end(),
                                       [&sym](const KicadSymSymbol& o) {
                                           return o.name == sym.extends;
                                       });
        if (!found) {
            m_res.error = QStringLiteral("symbol '%1' extends '%2', which is not in this library "
                                         "— read as standalone it would miss every inherited pin")
                              .arg(sym.name, sym.extends);
            return false;
        }
    }
    return true;
}

} // namespace

QStringList kicadSymKnownVersions()
{
    QStringList out;
    for (const char* v : kKnownVersions)
        out << QString::fromLatin1(v);
    return out;
}

bool looksLikeKicadSym(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.read(256);
    return head.contains("kicad_symbol_lib");
}

KicadSymReadResult readKicadSymText(const QString& text)
{
    KicadSymReadResult res;
    sexp::Node root;
    QString error;
    int byte = -1;
    if (!sexp::parse(text, root, &error, &byte)) {
        res.error = byte >= 0 ? QStringLiteral("s-expression: %1 (at byte %2)").arg(error).arg(byte)
                              : QStringLiteral("s-expression: %1").arg(error);
        return res;
    }
    Parser parser(res);
    if (!parser.run(root))
        return res;
    res.records = int(res.lib.symbols.size());
    for (const KicadSymSymbol& s : res.lib.symbols) {
        res.records += int(s.pins.size()) + int(s.shapes.size()) + int(s.properties.size());
    }
    if (res.skipped > 0) {
        res.lib.warnings.append(QStringLiteral("%1 element(s) of a kind this reader does not model "
                                               "(%2)")
                                    .arg(res.skipped)
                                    .arg(res.skippedTypes.join(QLatin1Char(' '))));
    }
    res.ok = true;
    return res;
}

KicadSymReadResult readKicadSym(const QString& path)
{
    KicadSymReadResult res;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return res;
    }
    return readKicadSymText(QString::fromUtf8(f.readAll()));
}

namespace {

QStringList digestLines(const KicadSymSymbol& s)
{
    QStringList parts;
    parts << QStringLiteral("name=%1").arg(s.name);
    for (const KicadSymProperty& p : s.properties)
        parts << QStringLiteral("prop %1=%2 at %3,%4 %5 hidden=%6")
                     .arg(p.name, p.value, num6(p.at.x), num6(p.at.y), deg4(p.angleDeg))
                     .arg(p.hidden ? 1 : 0);
    for (const KicadSymPin& p : s.pins)
        parts << QStringLiteral("pin %1 %2 %3 %4 at %5,%6 len %7 hidden=%8")
                     .arg(p.number, p.name, p.type, p.style, num6(p.at.x), num6(p.at.y),
                          num6(p.lengthMm))
                     .arg(p.hidden ? 1 : 0);
    for (const KicadSymShape& sh : s.shapes) {
        QStringList geo;
        for (const Vec2d& p : sh.points)
            geo << QStringLiteral("%1,%2").arg(num6(p.x), num6(p.y));
        parts << QStringLiteral("shape %1 %2 r=%3 w=%4 fill=%5 text=%6 h=%7")
                     .arg(int(sh.kind))
                     .arg(geo.join(QLatin1Char(';')), num6(sh.radius), num6(sh.widthMm),
                          sh.fillType, sh.text, num6(sh.textHeightMm));
    }
    parts.sort();
    return parts;
}

} // namespace

QString kicadSymSymbolDigest(const KicadSymSymbol& s)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(digestLines(s).join(QLatin1Char('\n')).toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex());
}

QString kicadSymDigestDifference(const KicadSymSymbol& a, const KicadSymSymbol& b)
{
    const QStringList la = digestLines(a);
    const QStringList lb = digestLines(b);
    const int n = std::min(la.size(), lb.size());
    for (int k = 0; k < n; ++k)
        if (la[k] != lb[k])
            return QStringLiteral("'%1' vs '%2'").arg(la[k], lb[k]);
    if (la.size() != lb.size())
        return QStringLiteral("%1 element(s) vs %2").arg(la.size()).arg(lb.size());
    return {};
}

// ------------------------------------------------------------------- WRITER

namespace {

void writePin(QString& out, const KicadSymPin& p, const QString& indent)
{
    out += indent + QStringLiteral("(pin %1 %2 (at %3 %4 %5) (length %6)\n")
               .arg(p.type.isEmpty() ? QStringLiteral("passive") : p.type,
                    p.style.isEmpty() ? QStringLiteral("line") : p.style,
                    num6(p.at.x), num6(p.at.y), deg4(p.angleDeg), num6(p.lengthMm));
    if (p.hidden)
        out += indent + QStringLiteral("  (hide yes)\n");
    out += indent + QStringLiteral("  (name %1 (effects (font (size 1.27 1.27))))\n")
                      .arg(quoted(p.name));
    out += indent + QStringLiteral("  (number %1 (effects (font (size 1.27 1.27))))\n")
                      .arg(quoted(p.number));
    out += indent + QStringLiteral(")\n");
}

void writeShape(QString& out, const KicadSymShape& sh, const QString& indent)
{
    const QString stroke = QStringLiteral("(stroke (width %1) (type default))").arg(num6(sh.widthMm));
    const QString fill = QStringLiteral("(fill (type %1))")
                             .arg(sh.fillType.isEmpty() ? QStringLiteral("none") : sh.fillType);
    const auto pt = [](const Vec2d& p) { return QStringLiteral("%1 %2").arg(num6(p.x), num6(p.y)); };
    switch (sh.kind) {
    case KicadSymShape::Kind::Rect:
        if (sh.points.size() < 2)
            return;
        out += indent + QStringLiteral("(rectangle (start %1) (end %2) %3 %4)\n")
                          .arg(pt(sh.points[0]), pt(sh.points[1]), stroke, fill);
        return;
    case KicadSymShape::Kind::Polyline: {
        if (sh.points.size() < 2)
            return;
        QStringList pts;
        for (const Vec2d& p : sh.points)
            pts << QStringLiteral("(xy %1)").arg(pt(p));
        out += indent + QStringLiteral("(polyline (pts %1) %2 %3)\n")
                          .arg(pts.join(QLatin1Char(' ')), stroke, fill);
        return;
    }
    case KicadSymShape::Kind::Circle:
        if (sh.points.empty())
            return;
        out += indent + QStringLiteral("(circle (center %1) (radius %2) %3 %4)\n")
                          .arg(pt(sh.points[0]), num6(sh.radius), stroke, fill);
        return;
    case KicadSymShape::Kind::Arc:
        if (sh.points.size() < 3)
            return;
        out += indent + QStringLiteral("(arc (start %1) (mid %2) (end %3) %4 %5)\n")
                          .arg(pt(sh.points[0]), pt(sh.points[1]), pt(sh.points[2]), stroke, fill);
        return;
    case KicadSymShape::Kind::Text:
        if (sh.points.empty())
            return;
        out += indent + QStringLiteral("(text %1 (at %2 %3) (effects (font (size %4 %4))%5))\n")
                          .arg(quoted(sh.text), pt(sh.points[0]), deg4(sh.textAngleDeg),
                               num6(sh.textHeightMm),
                               sh.textHidden ? QStringLiteral(" hide") : QString());
        return;
    }
}

} // namespace

QString kicadSymText(const std::vector<KicadSymSymbol>& symbols, QString* error)
{
    if (symbols.empty()) {
        if (error)
            *error = QStringLiteral("no symbol to write");
        return {};
    }
    QString out;
    out += QStringLiteral("(kicad_symbol_lib (version 20211014) (generator vikicad)\n");
    for (const KicadSymSymbol& sym : symbols) {
        if (sym.name.isEmpty()) {
            if (error)
                *error = QStringLiteral("a symbol has no name");
            return {};
        }
        out += QStringLiteral("  (symbol %1\n").arg(quoted(sym.name));
        out += QStringLiteral("    (pin_names (offset %1)%2)\n")
                   .arg(num6(sym.pinNameOffset),
                        sym.hidePinNames ? QStringLiteral(" hide") : QString());
        if (sym.hidePinNumbers)
            out += QStringLiteral("    (pin_numbers hide)\n");
        out += QStringLiteral("    (in_bom %1) (on_board %2)\n")
                   .arg(sym.inBom ? QStringLiteral("yes") : QStringLiteral("no"),
                        sym.onBoard ? QStringLiteral("yes") : QStringLiteral("no"));
        if (sym.power)
            out += QStringLiteral("    (power)\n");
        for (const KicadSymProperty& p : sym.properties) {
            out += QStringLiteral("    (property %1 %2 (at %3 %4 %5)\n")
                       .arg(quoted(p.name), quoted(p.value), num6(p.at.x), num6(p.at.y),
                            deg4(p.angleDeg));
            out += QStringLiteral("      (effects (font (size 1.27 1.27))%1)\n")
                       .arg(p.hidden ? QStringLiteral(" hide") : QString());
            out += QStringLiteral("    )\n");
        }
        out += QStringLiteral("    (symbol %1\n").arg(quoted(sym.name + QStringLiteral("_0_1")));
        for (const KicadSymShape& sh : sym.shapes)
            writeShape(out, sh, QStringLiteral("      "));
        for (const KicadSymPin& p : sym.pins)
            writePin(out, p, QStringLiteral("      "));
        out += QStringLiteral("    )\n");
        out += QStringLiteral("  )\n");
    }
    out += QStringLiteral(")\n");
    if (error)
        error->clear();
    return out;
}

KicadSymWriteReport writeKicadSym(const QString& path,
                                 const std::vector<KicadSymSymbol>& symbols)
{
    KicadSymWriteReport rep;
    rep.path = path;
    QString error;
    const QString text = kicadSymText(symbols, &error);
    if (text.isEmpty()) {
        rep.error = error;
        return rep;
    }
    const QByteArray bytes = text.toUtf8();
    // Same contract as every other writer here: the bytes are read back by the
    // same reader, every symbol must come back identical, and writing that
    // reading again must give the same bytes.
    const KicadSymReadResult back = readKicadSymText(text);
    if (!back.ok) {
        rep.error = QStringLiteral("the text just built does not read back: %1").arg(back.error);
        return rep;
    }
    if (back.lib.symbols.size() != symbols.size()) {
        rep.error = QStringLiteral("wrote %1 symbol(s), read back %2")
                        .arg(symbols.size())
                        .arg(back.lib.symbols.size());
        return rep;
    }
    for (size_t k = 0; k < symbols.size(); ++k) {
        if (kicadSymSymbolDigest(symbols[k]) != kicadSymSymbolDigest(back.lib.symbols[k])) {
            rep.error = QStringLiteral("symbol '%1' does not read back as it was handed in (%2)")
                            .arg(symbols[k].name,
                                 kicadSymDigestDifference(symbols[k], back.lib.symbols[k]));
            return rep;
        }
    }
    const QString again = kicadSymText(back.lib.symbols, &error);
    if (again.toUtf8() != bytes) {
        rep.error = QStringLiteral("the file is not a byte fixed point");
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
    rep.symbols = int(symbols.size());
    for (const KicadSymSymbol& s : symbols) {
        rep.pins += int(s.pins.size());
        rep.shapes += int(s.shapes.size());
    }
    rep.bytes = int(bytes.size());
    for (const QString& w : back.lib.warnings)
        rep.notes << w;
    return rep;
}

QString kicadSymSummary(const KicadSymReadResult& r)
{
    if (!r.ok)
        return QStringLiteral("kicad_sym: %1").arg(r.error);
    QStringList out;
    out << QStringLiteral("KiCad symbol library — %1 symbol(s), version %2, generator %3")
               .arg(r.lib.symbols.size())
               .arg(r.lib.version, r.lib.generator.isEmpty() ? QStringLiteral("?") : r.lib.generator);
    for (const KicadSymSymbol& s : r.lib.symbols) {
        QString footprint;
        QString reference;
        QString value;
        for (const KicadSymProperty& p : s.properties) {
            if (p.name.compare(QLatin1String("Footprint"), Qt::CaseInsensitive) == 0)
                footprint = p.value;
            else if (p.name.compare(QLatin1String("Reference"), Qt::CaseInsensitive) == 0)
                reference = p.value;
            else if (p.name.compare(QLatin1String("Value"), Qt::CaseInsensitive) == 0)
                value = p.value;
        }
        out << QStringLiteral("  symbol %1 — %2 pin(s), %3 shape(s), %4 unit(s), reference '%5', "
                              "footprint '%6'")
                   .arg(s.name)
                   .arg(s.pins.size())
                   .arg(s.shapes.size())
                   .arg(s.units)
                   .arg(reference, footprint.isEmpty() ? QStringLiteral("(none)") : footprint);
        if (!value.isEmpty())
            out << QStringLiteral("    value: %1").arg(value);
        if (!s.extends.isEmpty())
            out << QStringLiteral("    extends: %1").arg(s.extends);
    }
    for (const QString& w : r.lib.warnings)
        out << QStringLiteral("  warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

} // namespace viki
