#include "KicadModIo.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>

#include "io/SexpRead.h"

namespace viki {
namespace {

constexpr double kDegToRad = M_PI / 180.0;
constexpr double kRadToDeg = 180.0 / M_PI;

// KiCad writes millimetres with Y DOWN; the document draws Y UP. One flip, at
// the single point where a file coordinate becomes a world coordinate.
Vec2d kp(double x, double y)
{
    return Vec2d{x, -y};
}
Vec2d kp(const sexp::Node* n)
{
    return n ? kp(n->num(0), n->num(1)) : Vec2d{};
}

QString num6(double v)
{
    double r = std::round(v * 1e6) / 1e6;
    if (r == 0.0)
        r = 0.0; // folds -0.0, which would otherwise print "-0.000000"
    return QString::number(r, 'f', 6);
}
QString deg4(double v)
{
    double r = std::round(v * 1e4) / 1e4;
    if (r == 0.0)
        r = 0.0;
    return QString::number(r, 'f', 4);
}

// -------------------------------------------------------------- the parse rig
// One object carrying the footprint under construction, the refusal, and the
// "what I did not model" tally, so no parse function has to thread four
// out-parameters through.
class Parser {
public:
    Parser(KicadModFootprint& fp, const QString& label) : m_fp(fp), m_label(label) {}

    bool run(const sexp::Node& root);

    const QString& error() const { return m_fp.error; }
    bool failed() const { return !m_fp.error.isEmpty(); }

private:
    bool fail(const QString& why)
    {
        if (m_fp.error.isEmpty())
            m_fp.error = why;
        return false;
    }
    void unknown(const QString& head);

    // A number that must be a plain number in millimetres. This is the "no unit
    // can be assumed" refusal: a token like "1.5mm" states no unit the format
    // defines, and a reader that stripped the suffix would be inventing one.
    bool number(const sexp::Node* n, int i, double& out, const QString& what);
    bool coord(const sexp::Node* n, Vec2d& out, const QString& what);
    bool layerOf(const sexp::Node* owner, QString& name, int& code, const QString& what);
    double strokeWidth(const sexp::Node& g);
    bool filled(const sexp::Node& g, bool legacyDefault);

    bool parsePad(const sexp::Node& n);
    bool parseGraphic(const sexp::Node& n, KicadGraphicKind kind);
    bool parsePoly(const sexp::Node& n);
    bool parseText(const sexp::Node& n, const QString& kind);
    void parseModel(const sexp::Node& n);
    void parseProperty(const sexp::Node& n);
    void parseEffects(const sexp::Node& text, KicadModText& out);

    KicadModFootprint& m_fp;
    QString m_label;
    QStringList m_unknown;
};

void Parser::unknown(const QString& head)
{
    ++m_fp.skipped;
    if (m_unknown.size() < 8 && !m_unknown.contains(head))
        m_unknown << head;
}

bool Parser::number(const sexp::Node* n, int i, double& out, const QString& what)
{
    const sexp::Node* k = n ? n->at(i) : nullptr;
    if (!k || k->m_list) {
        return fail(QStringLiteral("%1: %2 states no value").arg(m_label, what));
    }
    bool ok = false;
    const double v = k->tok.toDouble(&ok);
    if (!ok) {
        return fail(QStringLiteral("%1: %2 is not a plain number in millimetres ('%3') — no unit "
                                   "can be assumed").arg(m_label, what, k->tok));
    }
    out = v;
    return true;
}

bool Parser::coord(const sexp::Node* n, Vec2d& out, const QString& what)
{
    double x = 0.0, y = 0.0;
    if (!number(n, 0, x, what + QStringLiteral(" (x)")))
        return false;
    if (!number(n, 1, y, what + QStringLiteral(" (y)")))
        return false;
    out = kp(x, y);
    return true;
}

bool Parser::layerOf(const sexp::Node* owner, QString& name, int& code, const QString& what)
{
    const sexp::Node* l = owner ? owner->child("layer") : nullptr;
    if (!l || l->count() < 1)
        return fail(QStringLiteral("%1: %2 states no layer").arg(m_label, what));
    name = l->str(0);
    code = kicadLayerCode(name);
    return true;
}

double Parser::strokeWidth(const sexp::Node& g)
{
    if (const sexp::Node* stroke = g.child("stroke")) {
        if (const sexp::Node* w = stroke->child("width"))
            return w->num(0, 0.0);
    }
    if (const sexp::Node* w = g.child("width")) // the legacy positional form
        return w->num(0, 0.0);
    return 0.0;
}

bool Parser::filled(const sexp::Node& g, bool legacyDefault)
{
    const sexp::Node* f = g.child("fill");
    if (!f)
        return legacyDefault;
    const QString v = f->str(0).toLower();
    return v == QLatin1String("yes") || v == QLatin1String("solid")
        || v == QLatin1String("true");
}

// ------------------------------------------------------------------ the pads
bool Parser::parsePad(const sexp::Node& n)
{
    KicadModPad pad;
    pad.number = n.str(0);
    if (pad.number.isEmpty())
        return fail(QStringLiteral("%1: a pad states no number").arg(m_label));

    const QString kindTok = n.str(1).toLower();
    if (!kicadPadKindFromToken(kindTok, pad.kind))
        return fail(QStringLiteral("%1: pad '%2' states the kind '%3', which this reader does not "
                                   "model (smd, thru_hole, np_thru_hole, connect)")
                        .arg(m_label, pad.number, n.str(1)));

    const QString shapeTok = n.str(2).toLower();
    if (shapeTok == QLatin1String("custom")) {
        return fail(QStringLiteral("%1: pad '%2' states a custom shape — its primitives are "
                                   "geometry this reader does not model").arg(m_label, pad.number));
    }
    if (shapeTok == QLatin1String("circle"))
        pad.shape = KicadPadShape::Circle;
    else if (shapeTok == QLatin1String("rect"))
        pad.shape = KicadPadShape::Rect;
    else if (shapeTok == QLatin1String("oval"))
        pad.shape = KicadPadShape::Oval;
    else if (shapeTok == QLatin1String("roundrect"))
        pad.shape = KicadPadShape::RoundRect;
    else if (shapeTok == QLatin1String("trapezoid"))
        pad.shape = KicadPadShape::Trapezoid;
    else
        return fail(QStringLiteral("%1: pad '%2' states the shape '%3', which this reader does "
                                   "not know").arg(m_label, pad.number, n.str(2)));

    const QString what = QStringLiteral("pad '%1'").arg(pad.number);
    const sexp::Node* at = n.child("at");
    if (!at || !coord(at, pad.position, what + QStringLiteral(" (at)")))
        return false;
    if (at->has(2)) {
        if (!number(at, 2, pad.rotationDeg, what + QStringLiteral(" (at angle)")))
            return false;
    }

    const sexp::Node* size = n.child("size");
    if (!size)
        return fail(QStringLiteral("%1: %2 states no size").arg(m_label, what));
    if (!number(size, 0, pad.size.x, what + QStringLiteral(" size (w)")))
        return false;
    if (!number(size, 1, pad.size.y, what + QStringLiteral(" size (h)")))
        return false;
    if (pad.size.x <= 0.0 || pad.size.y <= 0.0)
        return fail(QStringLiteral("%1: %2 states a non-positive size").arg(m_label, what));

    if (const sexp::Node* drill = n.child("drill")) {
        // (drill d) | (drill oval dx dy) [offset (offset x y)]
        int i = 0;
        bool oval = false;
        if (drill->str(0).compare(QLatin1String("oval"), Qt::CaseInsensitive) == 0) {
            oval = true;
            i = 1;
        }
        if (!number(drill, i, pad.drillX, what + QStringLiteral(" drill")))
            return false;
        if (oval) {
            if (!number(drill, i + 1, pad.drillY, what + QStringLiteral(" drill (second side)")))
                return false;
        }
        if (const sexp::Node* off = drill->child("offset")) {
            if (!coord(off, pad.drillOffset, what + QStringLiteral(" drill offset")))
                return false;
        }
    }

    const sexp::Node* layers = n.child("layers");
    if (!layers || layers->count() < 1)
        return fail(QStringLiteral("%1: %2 states no layers").arg(m_label, what));
    for (const sexp::Node& l : layers->kids)
        pad.layers << l.tok;
    const bool everyCopper = pad.layers.contains(QLatin1String("*.Cu"));
    const bool front = pad.layers.contains(QLatin1String("F.Cu"));
    const bool back = pad.layers.contains(QLatin1String("B.Cu"));
    if (everyCopper || (front && back))
        pad.copperLayer = 74;
    else if (front)
        pad.copperLayer = 1;
    else if (back)
        pad.copperLayer = 32;
    else
        return fail(QStringLiteral("%1: %2 states no copper layer (%3)")
                        .arg(m_label, what, pad.layers.join(QLatin1Char(' '))));

    if (const sexp::Node* r = n.child("roundrect_rratio")) {
        if (!number(r, 0, pad.roundrectRatio, what + QStringLiteral(" roundrect ratio")))
            return false;
    }
    if (const sexp::Node* d = n.child("rect_delta")) {
        if (!number(d, 0, pad.rectDeltaX, what + QStringLiteral(" rect delta (x)")))
            return false;
        if (!number(d, 1, pad.rectDeltaY, what + QStringLiteral(" rect delta (y)")))
            return false;
    }

    // Everything else on a pad is a fact this reader does not carry (uuid,
    // remove_unused_layers, zone_connect, solder mask margins, …). Counted and
    // named, never silently dropped.
    static const char* const known[] = {"at",    "size",              "drill",
                                        "layers", "roundrect_rratio", "rect_delta"};
    for (const sexp::Node& k : n.kids) {
        if (!k.m_list)
            continue;
        bool isKnown = false;
        for (const char* key : known)
            if (k.tok == QLatin1String(key))
                isKnown = true;
        if (!isKnown)
            unknown(k.tok);
    }

    m_fp.pads.push_back(std::move(pad));
    return true;
}

// -------------------------------------------------------------- the graphics
bool Parser::parseGraphic(const sexp::Node& n, KicadGraphicKind kind)
{
    KicadModGraphic g;
    g.kind = kind;
    const QString what = QStringLiteral("%1").arg(kicadGraphicKindToken(kind));

    if (kind == KicadGraphicKind::Line) {
        const sexp::Node* a = n.child("start");
        const sexp::Node* b = n.child("end");
        Vec2d p0, p1;
        if (!a || !coord(a, p0, what + QStringLiteral(" start")))
            return false;
        if (!b || !coord(b, p1, what + QStringLiteral(" end")))
            return false;
        g.pts = {p0, p1};
    } else if (kind == KicadGraphicKind::Arc) {
        const sexp::Node* a = n.child("start");
        const sexp::Node* b = n.child("end");
        if (!a || !b)
            return fail(QStringLiteral("%1: an arc states no start/end").arg(m_label));
        const sexp::Node* angle = n.child("angle");
        if (angle) {
            // THE LEGACY FORM: (start CENTRE) (end POINT ON THE ARC) (angle
            // SWEEP). The sweep is the visual counter-clockwise angle (which is
            // the document's own sense), so the midpoint is the start point
            // turned by half of it about the centre.
            Vec2d centre, point;
            double sweep = 0.0;
            if (!coord(a, centre, what + QStringLiteral(" start")))
                return false;
            if (!coord(b, point, what + QStringLiteral(" end")))
                return false;
            if (!number(angle, 0, sweep, what + QStringLiteral(" angle")))
                return false;
            const Vec2d v = point - centre;
            const double a0 = std::atan2(v.y, v.x);
            const double half = (sweep * 0.5) * kDegToRad;
            const double r = v.length();
            g.pts = {point,
                     Vec2d{centre.x + r * std::cos(a0 + half),
                           centre.y + r * std::sin(a0 + half)},
                     Vec2d{centre.x + r * std::cos(a0 + 2.0 * half),
                           centre.y + r * std::sin(a0 + 2.0 * half)}};
            g.legacyArc = true;
        } else {
            const sexp::Node* m = n.child("mid");
            Vec2d p0, p1, p2;
            if (!coord(a, p0, what + QStringLiteral(" start")))
                return false;
            if (!m || !coord(m, p1, what + QStringLiteral(" mid")))
                return false;
            if (!coord(b, p2, what + QStringLiteral(" end")))
                return false;
            g.pts = {p0, p1, p2};
        }
    } else if (kind == KicadGraphicKind::Circle) {
        const sexp::Node* c = n.child("center");
        const sexp::Node* e = n.child("end");
        Vec2d centre, rim;
        if (!c || !coord(c, centre, what + QStringLiteral(" center")))
            return false;
        if (!e || !coord(e, rim, what + QStringLiteral(" end")))
            return false;
        g.pts = {centre, rim};
    } else if (kind == KicadGraphicKind::Rect) {
        const sexp::Node* a = n.child("start");
        const sexp::Node* b = n.child("end");
        Vec2d p0, p1;
        if (!a || !coord(a, p0, what + QStringLiteral(" start")))
            return false;
        if (!b || !coord(b, p1, what + QStringLiteral(" end")))
            return false;
        g.pts = {p0, p1};
    } else {
        return fail(QStringLiteral("%1: internal — poly handled elsewhere").arg(m_label));
    }

    g.width = strokeWidth(n);
    g.filled = filled(n, false);
    if (!layerOf(&n, g.layerName, g.layer, what))
        return false;
    m_fp.graphics.push_back(std::move(g));
    return true;
}

bool Parser::parsePoly(const sexp::Node& n)
{
    const sexp::Node* pts = n.child("pts");
    if (!pts)
        return fail(QStringLiteral("%1: an fp_poly states no (pts …)").arg(m_label));

    KicadModGraphic g;
    g.kind = KicadGraphicKind::Poly;
    for (const sexp::Node& k : pts->kids) {
        if (!k.m_list || k.tok != QLatin1String("xy")) {
            // A point that refers to something other than a coordinate — an arc
            // in the ring, a nested list. The ring cannot be resolved without
            // guessing what it means, so it is refused by name.
            return fail(QStringLiteral("%1: an fp_poly states a point that is not an (xy x y) "
                                       "('%2'): the ring cannot be resolved without guessing")
                            .arg(m_label, k.m_list ? k.tok : k.tok));
        }
        Vec2d p;
        if (!coord(&k, p, QStringLiteral("fp_poly point")))
            return false;
        g.pts.push_back(p);
    }
    if (g.pts.size() < 3)
        return fail(QStringLiteral("%1: an fp_poly states %2 point(s) — a ring needs three")
                        .arg(m_label)
                        .arg(g.pts.size()));
    // A ring that comes back to its own first vertex before closing is two rings
    // in one record, i.e. a self-referring loop: its area is ambiguous.
    for (size_t i = 1; i + 1 < g.pts.size(); ++i) {
        if ((g.pts[i] - g.pts.front()).length() < 1e-9) {
            return fail(QStringLiteral("%1: an fp_poly returns to its first vertex at point %2 "
                                       "before closing — a self-referring ring has no single "
                                       "area, so it is refused rather than repaired")
                            .arg(m_label)
                            .arg(int(i) + 1));
        }
    }

    g.width = strokeWidth(n);
    // KiCad 5 stated no fill on a polygon because a polygon WAS a filled zone;
    // KiCad 6+ states it. The default follows the generation of the file.
    g.filled = filled(n, m_fp.version == 0);
    if (!layerOf(&n, g.layerName, g.layer, QStringLiteral("fp_poly")))
        return false;
    m_fp.graphics.push_back(std::move(g));
    return true;
}

// ----------------------------------------------------------------- the texts
void Parser::parseEffects(const sexp::Node& text, KicadModText& out)
{
    const sexp::Node* effects = text.child("effects");
    if (!effects)
        return;
    const sexp::Node* font = effects->child("font");
    if (!font)
        return;
    if (const sexp::Node* size = font->child("size")) {
        out.height = size->num(0, out.height);
        out.width = size->num(1, out.height);
    }
    if (const sexp::Node* th = font->child("thickness"))
        out.thickness = th->num(0, out.thickness);
    const sexp::Node* hide = effects->child("hide");
    if (hide)
        out.hidden = hide->count() == 0 || hide->str(0).compare(QLatin1String("no"),
                                                                Qt::CaseInsensitive) != 0;
}

bool Parser::parseText(const sexp::Node& n, const QString& kind)
{
    KicadModText t;
    t.kind = kind;
    t.text = n.str(1);
    const sexp::Node* at = n.child("at");
    if (at) {
        if (!coord(at, t.position, QStringLiteral("text (at)")))
            return false;
        if (at->has(2))
            t.rotationDeg = at->num(2, 0.0);
    }
    if (!layerOf(&n, t.layerName, t.layer, QStringLiteral("text")))
        return false;
    parseEffects(n, t);
    // The legacy form spells hide as a bare `(hide)` on the text itself.
    if (const sexp::Node* h = n.child("hide"))
        t.hidden = h->count() == 0 || h->str(0).compare(QLatin1String("no"),
                                                        Qt::CaseInsensitive) != 0;
    m_fp.texts.push_back(std::move(t));
    return true;
}

// ---------------------------------------------------------------- the 3D link
void Parser::parseModel(const sexp::Node& n)
{
    KicadModModel m;
    m.path = n.str(0);
    if (const sexp::Node* off = n.child("offset"))
        if (const sexp::Node* xyz = off->child("xyz")) {
            m.offsetX = xyz->num(0, 0.0);
            m.offsetY = xyz->num(1, 0.0);
            m.offsetZ = xyz->num(2, 0.0);
        }
    if (const sexp::Node* sc = n.child("scale"))
        if (const sexp::Node* xyz = sc->child("xyz")) {
            m.scaleX = xyz->num(0, 1.0);
            m.scaleY = xyz->num(1, 1.0);
            m.scaleZ = xyz->num(2, 1.0);
        }
    if (const sexp::Node* rot = n.child("rotate"))
        if (const sexp::Node* xyz = rot->child("xyz")) {
            m.rotateX = xyz->num(0, 0.0);
            m.rotateY = xyz->num(1, 0.0);
            m.rotateZ = xyz->num(2, 0.0);
        }
    if (m_fp.version == 0) {
        m_fp.warnings << QStringLiteral("a legacy (module …) 3D model states its offset in the "
                                        "legacy unit: carried verbatim, not converted");
    }
    m_fp.models.push_back(std::move(m));
}

// ------------------------------------------------------ the named properties
void Parser::parseProperty(const sexp::Node& n)
{
    const QString key = n.str(0);
    const QString value = n.str(1);
    if (key.compare(QLatin1String("Height"), Qt::CaseInsensitive) == 0) {
        bool ok = false;
        const double h = value.toDouble(&ok);
        if (ok && h >= 0.0)
            m_fp.heightMm = h;
        else
            m_fp.warnings << QStringLiteral("the Height property states '%1', which is not a "
                                            "height in mm: left at 0").arg(value);
        return;
    }
    // KiCad 9 writes the reference and the value as properties instead of
    // `fp_text`. They are texts with a placement, so they are read as such.
    if (key.compare(QLatin1String("Reference"), Qt::CaseInsensitive) == 0
        || key.compare(QLatin1String("Value"), Qt::CaseInsensitive) == 0) {
        KicadModText t;
        t.kind = key.toLower();
        t.text = value;
        if (const sexp::Node* at = n.child("at")) {
            t.position = kp(at->num(0), at->num(1));
            t.rotationDeg = at->num(2, 0.0);
        }
        if (const sexp::Node* l = n.child("layer")) {
            t.layerName = l->str(0);
            t.layer = kicadLayerCode(t.layerName);
        }
        parseEffects(n, t);
        if (const sexp::Node* h = n.child("hide"))
            t.hidden = h->count() == 0 || h->str(0).compare(QLatin1String("no"),
                                                            Qt::CaseInsensitive) != 0;
        m_fp.texts.push_back(std::move(t));
        return;
    }
    // Datasheet, Description, ki_keywords, ki_fp_filters, a user field …: the
    // document model carries no property bag on a footprint block yet.
    unknown(QStringLiteral("property:") + key);
}

// --------------------------------------------------------------- the footprint
bool Parser::run(const sexp::Node& root)
{
    const bool legacy = root.tok == QLatin1String("module");
    if (!legacy && root.tok != QLatin1String("footprint"))
        return fail(QStringLiteral("%1: this is a '%2' list, not a KiCad footprint "
                                   "(footprint/module)").arg(m_label, root.tok));

    m_fp.name = root.str(0);
    if (m_fp.name.isEmpty())
        return fail(QStringLiteral("%1: the footprint states no name").arg(m_label));

    if (legacy) {
        m_fp.version = 0;
    } else {
        const sexp::Node* v = root.child("version");
        if (!v)
            return fail(QStringLiteral("%1: a (footprint …) that states no (version …) — this "
                                       "reader will not guess the grammar").arg(m_label));
        m_fp.version = int(v->num(0, 0.0));
        if (!kicadModKnownVersions().contains(QString::number(m_fp.version))) {
            return fail(QStringLiteral("%1: syntax version %2 is not one this reader knows "
                                       "(legacy (module …), or version %3) — refusing to guess")
                            .arg(m_label)
                            .arg(m_fp.version)
                            .arg(kicadModKnownVersions().join(QLatin1String(", "))));
        }
    }

    if (const sexp::Node* g = root.child("generator"))
        m_fp.generator = g->str(0);
    if (const sexp::Node* l = root.child("layer")) {
        m_fp.layerName = l->str(0);
        m_fp.layer = kicadLayerCode(m_fp.layerName);
    }
    if (const sexp::Node* a = root.child("attr"))
        for (const sexp::Node& k : a->kids)
            m_fp.attr = m_fp.attr.isEmpty() ? k.tok : m_fp.attr + QLatin1Char(' ') + k.tok;
    if (const sexp::Node* d = root.child("descr"))
        m_fp.descr = d->str(0);
    if (const sexp::Node* t = root.child("tags"))
        m_fp.tags = t->str(0);

    // A library footprint's anchor IS its origin. A file that states a placed
    // position is a footprint lifted off a board, and reading it as a library
    // one would silently move every pad.
    if (const sexp::Node* at = root.child("at")) {
        const double x = at->num(0, 0.0);
        const double y = at->num(1, 0.0);
        const double rot = at->num(2, 0.0);
        if (std::abs(x) > 1e-9 || std::abs(y) > 1e-9 || std::abs(rot) > 1e-9) {
            return fail(QStringLiteral("%1: the footprint states a placement ((at %2 %3 %4)) — a "
                                       "library footprint's anchor is its origin, and reading a "
                                       "placed one would move every pad")
                            .arg(m_label)
                            .arg(x)
                            .arg(y)
                            .arg(rot));
        }
    }

    static const char* const consumed[] = {"version",    "generator", "generator_version",
                                           "layer",      "attr",      "descr",
                                           "tags",       "at",        "tedit",
                                           "tstamp",     "uuid",      "locked",
                                           "placed",     "path",      "sheetname",
                                           "sheetfile",  "autoplace_cost90",
                                           "autoplace_cost180",       "solder_mask_margin",
                                           "solder_paste_margin",     "solder_paste_ratio",
                                           "clearance",  "zone_connect", "thermal_width",
                                           "thermal_gap"};

    for (const sexp::Node& k : root.kids) {
        if (!k.m_list)
            continue;
        const QString head = k.tok;
        if (head == QLatin1String("pad")) {
            if (!parsePad(k))
                return false;
        } else if (head == QLatin1String("fp_line")) {
            if (!parseGraphic(k, KicadGraphicKind::Line))
                return false;
        } else if (head == QLatin1String("fp_arc")) {
            if (!parseGraphic(k, KicadGraphicKind::Arc))
                return false;
        } else if (head == QLatin1String("fp_circle")) {
            if (!parseGraphic(k, KicadGraphicKind::Circle))
                return false;
        } else if (head == QLatin1String("fp_rect")) {
            if (!parseGraphic(k, KicadGraphicKind::Rect))
                return false;
        } else if (head == QLatin1String("fp_poly")) {
            if (!parsePoly(k))
                return false;
        } else if (head == QLatin1String("fp_text")) {
            const QString kind = k.str(0).toLower();
            if (kind != QLatin1String("reference") && kind != QLatin1String("value")
                && kind != QLatin1String("user")) {
                unknown(head + QLatin1Char(':') + kind);
                continue;
            }
            if (!parseText(k, kind))
                return false;
        } else if (head == QLatin1String("property")) {
            parseProperty(k);
        } else if (head == QLatin1String("model")) {
            parseModel(k);
        } else {
            bool isConsumed = false;
            for (const char* key : consumed)
                if (head == QLatin1String(key))
                    isConsumed = true;
            if (!isConsumed)
                unknown(head);
        }
    }

    if (m_fp.pads.empty() && m_fp.graphics.empty() && m_fp.texts.empty())
        return fail(QStringLiteral("%1: the footprint states no pad, no drawing and no text")
                        .arg(m_label));
    if (!m_unknown.isEmpty()) {
        m_fp.warnings << QStringLiteral("%1 element(s) this reader does not model: %2")
                             .arg(m_fp.skipped)
                             .arg(m_unknown.join(QLatin1Char(' ')));
    }
    return true;
}

} // namespace

// ------------------------------------------------------------------ the table
const std::vector<KicadLayerMap>& kicadLayerTable()
{
    static const std::vector<KicadLayerMap> table = {
        {QStringLiteral("F.Cu"), QString(), 1},
        {QStringLiteral("B.Cu"), QString(), 32},
        {QStringLiteral("F.Silkscreen"), QStringLiteral("F.SilkS"), 33},
        {QStringLiteral("B.Silkscreen"), QStringLiteral("B.SilkS"), 34},
        {QStringLiteral("F.Paste"), QString(), 35},
        {QStringLiteral("B.Paste"), QString(), 36},
        {QStringLiteral("F.Mask"), QString(), 37},
        {QStringLiteral("B.Mask"), QString(), 38},
        {QStringLiteral("F.Fab"), QString(), 69},
        {QStringLiteral("B.Fab"), QString(), 69},
        {QStringLiteral("F.CrtYd"), QString(), 71},
        {QStringLiteral("B.CrtYd"), QString(), 71},
        {QStringLiteral("User.Drawings"), QStringLiteral("Dwgs.User"), 70},
        {QStringLiteral("User.Comments"), QStringLiteral("Cmts.User"), 72},
        {QStringLiteral("User.Eco1"), QStringLiteral("Eco1.User"), 57},
        {QStringLiteral("User.Eco2"), QStringLiteral("Eco2.User"), 58},
        {QStringLiteral("Margin"), QString(), 56},
    };
    return table;
}

int kicadLayerCode(const QString& name)
{
    const QString n = name.trimmed();
    if (n.isEmpty())
        return 0;
    // In1.Cu … In30.Cu are the document's MID1..MID30 (Altium codes 2..31).
    if (n.startsWith(QLatin1String("In")) && n.endsWith(QLatin1String(".Cu"))) {
        bool ok = false;
        const int k = n.mid(2, n.size() - 5).toInt(&ok);
        return (ok && k >= 1 && k <= 30) ? k + 1 : 0;
    }
    if (n == QLatin1String("*.Cu"))
        return 74;
    for (const KicadLayerMap& m : kicadLayerTable())
        if (n == m.name || (!m.legacy.isEmpty() && n == m.legacy))
            return m.code;
    return 0;
}

QString kicadLayerName(int code)
{
    if (code >= 2 && code <= 31)
        return QStringLiteral("In%1.Cu").arg(code - 1);
    if (code == 74)
        return QStringLiteral("*.Cu");
    for (const KicadLayerMap& m : kicadLayerTable())
        if (m.code == code)
            return m.name;
    return QString();
}

QStringList kicadModKnownVersions()
{
    // The four the format has shipped: KiCad 6, 7, 8, 9. Measured on real files:
    // a SnapEDA footprint converted by pcbnew states 20221018, and kicad-cli
    // 9.0.8 writes 20241229.
    return {QStringLiteral("20211014"), QStringLiteral("20221018"),
            QStringLiteral("20240108"), QStringLiteral("20241229")};
}

QString kicadPadKindToken(KicadPadKind k)
{
    switch (k) {
    case KicadPadKind::Smd: return QStringLiteral("smd");
    case KicadPadKind::ThroughHole: return QStringLiteral("thru_hole");
    case KicadPadKind::NpThroughHole: return QStringLiteral("np_thru_hole");
    case KicadPadKind::Connect: return QStringLiteral("connect");
    }
    return QStringLiteral("smd");
}

bool kicadPadKindFromToken(const QString& t, KicadPadKind& out)
{
    if (t == QLatin1String("smd"))
        out = KicadPadKind::Smd;
    else if (t == QLatin1String("thru_hole"))
        out = KicadPadKind::ThroughHole;
    else if (t == QLatin1String("np_thru_hole"))
        out = KicadPadKind::NpThroughHole;
    else if (t == QLatin1String("connect"))
        out = KicadPadKind::Connect;
    else
        return false;
    return true;
}

QString kicadPadShapeToken(KicadPadShape s)
{
    switch (s) {
    case KicadPadShape::Circle: return QStringLiteral("circle");
    case KicadPadShape::Rect: return QStringLiteral("rect");
    case KicadPadShape::Oval: return QStringLiteral("oval");
    case KicadPadShape::RoundRect: return QStringLiteral("roundrect");
    case KicadPadShape::Trapezoid: return QStringLiteral("trapezoid");
    }
    return QStringLiteral("rect");
}

QString kicadGraphicKindToken(KicadGraphicKind k)
{
    switch (k) {
    case KicadGraphicKind::Line: return QStringLiteral("line");
    case KicadGraphicKind::Arc: return QStringLiteral("arc");
    case KicadGraphicKind::Circle: return QStringLiteral("circle");
    case KicadGraphicKind::Rect: return QStringLiteral("rect");
    case KicadGraphicKind::Poly: return QStringLiteral("poly");
    }
    return QStringLiteral("line");
}

// ------------------------------------------------------------ the descriptions
QString KicadModPad::describe() const
{
    const QString pos = QStringLiteral("(%1,%2)")
                            .arg(position.x, 0, 'f', 3)
                            .arg(position.y, 0, 'f', 3);
    QString s = QStringLiteral("%1 %2 %3 %4x%5 @ %6")
                    .arg(number, kicadPadKindToken(kind), kicadPadShapeToken(shape))
                    .arg(size.x, 0, 'f', 3)
                    .arg(size.y, 0, 'f', 3)
                    .arg(pos);
    if (rotationDeg != 0.0)
        s += QStringLiteral(" rot %1").arg(rotationDeg, 0, 'f', 1);
    if (hasDrill()) {
        s += ovalDrill() ? QStringLiteral(" drill %1x%2").arg(drillX, 0, 'f', 3).arg(drillY, 0, 'f', 3)
                         : QStringLiteral(" drill %1").arg(drillX, 0, 'f', 3);
    }
    if (shape == KicadPadShape::RoundRect)
        s += QStringLiteral(" rratio %1").arg(roundrectRatio, 0, 'f', 3);
    s += QStringLiteral(" [%1]").arg(layers.join(QLatin1Char(' ')));
    return s;
}

QStringList KicadModFootprint::padDescription() const
{
    QStringList out;
    for (const KicadModPad& p : pads)
        out << p.describe();
    return out;
}

bool KicadModFootprint::padBounds(Vec2d& min, Vec2d& max) const
{
    if (pads.empty())
        return false;
    // The pad's own extent: a rotated pad is bounded by its circumscribed radius.
    min = Vec2d{1e300, 1e300};
    max = Vec2d{-1e300, -1e300};
    for (const KicadModPad& p : pads) {
        const double r = 0.5 * std::sqrt(p.size.x * p.size.x + p.size.y * p.size.y);
        min = Vec2d{std::min(min.x, p.position.x - r), std::min(min.y, p.position.y - r)};
        max = Vec2d{std::max(max.x, p.position.x + r), std::max(max.y, p.position.y + r)};
    }
    return true;
}

bool KicadModFootprint::courtyard(Vec2d& min, Vec2d& max) const
{
    bool any = false;
    min = Vec2d{1e300, 1e300};
    max = Vec2d{-1e300, -1e300};
    const auto grow = [&](const Vec2d& p) {
        min = Vec2d{std::min(min.x, p.x), std::min(min.y, p.y)};
        max = Vec2d{std::max(max.x, p.x), std::max(max.y, p.y)};
        any = true;
    };
    for (const KicadModGraphic& g : graphics) {
        if (g.layer != 71)
            continue;
        for (const Vec2d& p : g.pts)
            grow(p);
        if (g.kind == KicadGraphicKind::Circle && g.pts.size() == 2) {
            const double r = (g.pts[1] - g.pts[0]).length();
            grow(Vec2d{g.pts[0].x - r, g.pts[0].y - r});
            grow(Vec2d{g.pts[0].x + r, g.pts[0].y + r});
        }
    }
    return any;
}

int KicadModFootprint::referenceLayer() const
{
    if (layer == 1 || layer == 32)
        return layer;
    int front = 0, back = 0, through = 0;
    for (const KicadModPad& p : pads) {
        if (p.copperLayer == 1)
            ++front;
        else if (p.copperLayer == 32)
            ++back;
        else if (p.copperLayer == 74)
            ++through;
    }
    // A through-hole part has no side: top is the conventional answer, and the
    // derivation says so by naming the pads it counted.
    if (front == 0 && back > 0)
        return 32;
    if (front == 0 && back == 0 && through > 0)
        return 1;
    return front > 0 ? 1 : 32;
}

// ---------------------------------------------------------------- the digest
QStringList kicadModFootprintDigestLines(const KicadModFootprint& fp)
{
    QStringList out;
    // The SYNTAX GENERATION is not part of the footprint's identity: the same
    // pads written as `(module …)` (KiCad 5) and as `(footprint …)` (KiCad 6+)
    // are the same footprint, and our writer only ever emits the modern form.
    // The digest therefore folds what the footprint IS, never how this file
    // happened to spell it.
    out << QStringLiteral("name=%1").arg(fp.name);
    out << QStringLiteral("layer=%1/%2").arg(fp.layer).arg(fp.layerName);
    out << QStringLiteral("attr=%1").arg(fp.attr);
    out << QStringLiteral("descr=%1").arg(fp.descr);
    out << QStringLiteral("tags=%1").arg(fp.tags);
    out << QStringLiteral("height=%1").arg(num6(fp.heightMm));
    out << QStringLiteral("pads=%1").arg(fp.pads.size());
    for (const KicadModPad& p : fp.pads) {
        out << QStringLiteral("pad %1 %2 %3 at %4,%5 rot %6 size %7x%8 drill %9/%10 off %11,%12 "
                              "layer %13 rratio %14 delta %15/%16 layers %17")
                   .arg(p.number, kicadPadKindToken(p.kind), kicadPadShapeToken(p.shape),
                        num6(p.position.x), num6(p.position.y), deg4(p.rotationDeg),
                        num6(p.size.x), num6(p.size.y), num6(p.drillX), num6(p.drillY),
                        num6(p.drillOffset.x), num6(p.drillOffset.y))
                   .arg(p.copperLayer)
                   .arg(num6(p.roundrectRatio), num6(p.rectDeltaX), num6(p.rectDeltaY),
                        p.layers.join(QLatin1Char(',')));
    }
    out << QStringLiteral("graphics=%1").arg(fp.graphics.size());
    for (const KicadModGraphic& g : fp.graphics) {
        QStringList pts;
        for (const Vec2d& p : g.pts)
            pts << QStringLiteral("%1,%2").arg(num6(p.x), num6(p.y));
        out << QStringLiteral("graphic %1 layer %2/%3 width %4 filled %5 pts %6")
                   .arg(kicadGraphicKindToken(g.kind), QString::number(g.layer), g.layerName,
                        num6(g.width))
                   .arg(g.filled ? 1 : 0)
                   .arg(pts.join(QLatin1Char(' ')));
    }
    out << QStringLiteral("texts=%1").arg(fp.texts.size());
    for (const KicadModText& t : fp.texts) {
        out << QStringLiteral("text %1 '%2' at %3,%4 rot %5 font %6x%7/%8 layer %9/%10 hidden %11")
                   .arg(t.kind, t.text, num6(t.position.x), num6(t.position.y), deg4(t.rotationDeg),
                        num6(t.height), num6(t.width), num6(t.thickness),
                        QString::number(t.layer), t.layerName)
                   .arg(t.hidden ? 1 : 0);
    }
    out << QStringLiteral("models=%1").arg(fp.models.size());
    for (const KicadModModel& m : fp.models) {
        out << QStringLiteral("model '%1' offset %2,%3,%4 scale %5,%6,%7 rotate %8,%9,%10")
                   .arg(m.path, num6(m.offsetX), num6(m.offsetY), num6(m.offsetZ),
                        num6(m.scaleX), num6(m.scaleY), num6(m.scaleZ), deg4(m.rotateX),
                        deg4(m.rotateY), deg4(m.rotateZ));
    }
    return out;
}

QString kicadModFootprintDigest(const KicadModFootprint& fp)
{
    const QByteArray folded = kicadModFootprintDigestLines(fp).join(QLatin1Char('\n')).toUtf8();
    return QString::fromLatin1(
        QCryptographicHash::hash(folded, QCryptographicHash::Sha256).toHex());
}

// ------------------------------------------------------------------- the read
KicadModFootprint readKicadModText(const QString& text, const QString& pathForMessages)
{
    KicadModFootprint fp;
    QString parseError;
    int byte = 0;
    sexp::Node root;
    if (!sexp::parse(text, root, &parseError, &byte)) {
        fp.error = QStringLiteral("%1: not a KiCad footprint: %2 (at byte %3)")
                       .arg(pathForMessages.isEmpty() ? QStringLiteral("text") : pathForMessages,
                            parseError)
                       .arg(byte);
        return fp;
    }
    const QString label = pathForMessages.isEmpty() ? root.str(0) : pathForMessages;
    Parser parser(fp, label);
    if (!parser.run(root)) {
        fp.ok = false;
        return fp;
    }
    fp.ok = true;
    return fp;
}

bool looksLikeKicadMod(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QString head = QString::fromUtf8(f.read(256));
    if (!head.isEmpty() && head.at(0) == QChar(0xFEFF))
        head.remove(0, 1);
    head = head.trimmed();
    return head.startsWith(QLatin1String("(footprint")) || head.startsWith(QLatin1String("(module"));
}

KicadModFootprint readKicadMod(const QString& path)
{
    KicadModFootprint fp;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        fp.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return fp;
    }
    const QByteArray raw = f.readAll();
    f.close();
    QString text = QString::fromUtf8(raw);
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    return readKicadModText(text, path);
}

} // namespace viki
