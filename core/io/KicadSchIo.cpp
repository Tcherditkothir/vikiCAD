#include "KicadSchIo.h"

#include <cmath>
#include <map>

#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "doc/Layer.h"

namespace viki {
namespace {

// ---------------------------------------------------------------- s-expression
// A tiny reader, not a grammar: KiCad's format is a tree of lists of atoms.
// Quoted strings are unescaped on the way in, because every consumer below
// wants the text, not its spelling.
struct Node {
    QString tok;            // atom text, or the head keyword of a list
    std::vector<Node> kids; // list members, head excluded
    bool atom() const { return kids.empty() && !m_list; }
    bool m_list = false;

    const Node* child(const char* key) const
    {
        for (const Node& k : kids)
            if (k.m_list && k.tok == QLatin1String(key))
                return &k;
        return nullptr;
    }
    std::vector<const Node*> all(const char* key) const
    {
        std::vector<const Node*> out;
        for (const Node& k : kids)
            if (k.m_list && k.tok == QLatin1String(key))
                out.push_back(&k);
        return out;
    }
    QString str(int i) const
    {
        return (i >= 0 && i < int(kids.size())) ? kids[size_t(i)].tok : QString();
    }
    double num(int i, double dflt = 0.0) const
    {
        if (i < 0 || i >= int(kids.size()))
            return dflt;
        bool ok = false;
        const double v = kids[size_t(i)].tok.toDouble(&ok);
        return ok ? v : dflt;
    }
    bool has(int i) const { return i >= 0 && i < int(kids.size()); }
};

class Reader {
public:
    explicit Reader(const QString& text) : m_s(text) {}

    bool parse(Node& out)
    {
        skip();
        if (!read(out))
            return false;
        return true;
    }
    QString error() const { return m_error; }
    int position() const { return m_pos; }

private:
    void skip()
    {
        while (m_pos < m_s.size()) {
            const QChar c = m_s.at(m_pos);
            if (c.isSpace())
                ++m_pos;
            else if (c == QLatin1Char(';')) { // comment to end of line
                while (m_pos < m_s.size() && m_s.at(m_pos) != QLatin1Char('\n'))
                    ++m_pos;
            } else
                break;
        }
    }

    bool read(Node& out)
    {
        skip();
        if (m_pos >= m_s.size()) {
            m_error = QStringLiteral("unexpected end of file");
            return false;
        }
        if (m_s.at(m_pos) == QLatin1Char('(')) {
            ++m_pos;
            std::vector<Node> items;
            for (;;) {
                skip();
                if (m_pos >= m_s.size()) {
                    m_error = QStringLiteral("unbalanced '(' at byte %1").arg(m_pos);
                    return false;
                }
                if (m_s.at(m_pos) == QLatin1Char(')')) {
                    ++m_pos;
                    break;
                }
                Node kid;
                if (!read(kid))
                    return false;
                items.push_back(std::move(kid));
            }
            if (items.empty()) {
                m_error = QStringLiteral("empty list '()' at byte %1").arg(m_pos);
                return false;
            }
            out.m_list = true;
            out.tok = items.front().tok;
            out.kids.assign(items.begin() + 1, items.end());
            return true;
        }
        if (m_s.at(m_pos) == QLatin1Char('"')) {
            ++m_pos;
            QString text;
            while (m_pos < m_s.size()) {
                const QChar c = m_s.at(m_pos++);
                if (c == QLatin1Char('\\')) {
                    if (m_pos >= m_s.size())
                        break;
                    const QChar e = m_s.at(m_pos++);
                    switch (e.unicode()) {
                    case 'n': text += QLatin1Char('\n'); break;
                    case 't': text += QLatin1Char('\t'); break;
                    default: text += e; break;
                    }
                    continue;
                }
                if (c == QLatin1Char('"'))
                    break;
                text += c;
            }
            out.m_list = false;
            out.tok = text;
            return true;
        }
        QString tok;
        while (m_pos < m_s.size()) {
            const QChar c = m_s.at(m_pos);
            if (c.isSpace() || c == QLatin1Char('(') || c == QLatin1Char(')')
                || c == QLatin1Char('"'))
                break;
            tok += c;
            ++m_pos;
        }
        if (tok.isEmpty()) {
            m_error = QStringLiteral("unexpected character '%1' at byte %2")
                          .arg(m_s.at(m_pos))
                          .arg(m_pos);
            return false;
        }
        out.m_list = false;
        out.tok = tok;
        return true;
    }

    QString m_s;
    int m_pos = 0;
    QString m_error;
};

// ---------------------------------------------------------------- coordinates
// KiCad: millimetres, Y DOWN. vikiCAD: millimetres, Y UP. One flip, applied at
// the single point where a file coordinate becomes a world coordinate.
Vec2d kv(double x, double y)
{
    return Vec2d{x, -y};
}

// A symbol instance's placement. `localToWorld` takes a point in SYMBOL space —
// which KiCad draws Y UP, like a symbol editor, even though the sheet is Y DOWN
// — applies mirror (x = about the X axis, y = about the Y axis), then rotation
// COUNTER-CLOCKWISE ON SCREEN — which, in a Y-down frame, is
// (x cos + y sin, -x sin + y cos) — then translation, and finally the sheet's
// own Y flip. Getting this wrong is silent: the netlist then joins the wrong
// pins of the right components.
struct Place {
    Vec2d at{0.0, 0.0};
    double rotDeg = 0.0;
    int mirror = 0; // 0 none, 1 = (mirror x), 2 = (mirror y)

    Vec2d localToWorld(const Vec2d& sym) const
    {
        Vec2d p = sym;
        if (mirror == 1)
            p.y = -p.y;
        else if (mirror == 2)
            p.x = -p.x;
        p.y = -p.y; // symbol space (Y up) -> page space (Y down)
        const double a = rotDeg * M_PI / 180.0;
        const double c = std::cos(a), s = std::sin(a);
        const Vec2d r{p.x * c + p.y * s, -p.x * s + p.y * c};
        return Vec2d{at.x + r.x, -(at.y + r.y)};
    }
};

constexpr double kDefaultPinLength = 1.27; // KiCad's "100 mil" default
constexpr double kDefaultTextHeight = 1.27;

bool sameAs(const Vec2d& a, const Vec2d& b)
{
    return std::abs(a.x - b.x) < 1e-9 && std::abs(a.y - b.y) < 1e-9;
}

// ---------------------------------------------------------------- builder
class Builder {
public:
    explicit Builder(KicadSchImportResult& res)
    {
        res.document = std::make_unique<Document>();
        m_doc = res.document.get();
        m_res = &res;
    }

    void run(const Node& root);

private:
    Document* m_doc = nullptr;
    KicadSchImportResult* m_res = nullptr;
    LayerId m_sheet = 0, m_parts = 0, m_wire = 0, m_ports = 0, m_labels = 0;
    std::map<QString, const Node*> m_libs;

    void warn(const QString& w) { m_res->warnings.append(w); }
    void skip(const char* kind)
    {
        ++m_res->skipped;
        if (!m_res->skippedTypes.contains(QLatin1String(kind)))
            m_res->skippedTypes.append(QLatin1String(kind));
    }

    EntityId addPoly(const std::vector<Vec2d>& pts, bool closed, LayerId layer,
                     const char* role)
    {
        if (pts.size() < 2)
            return kInvalidEntityId;
        std::vector<PolyVertex> verts;
        verts.reserve(pts.size());
        for (const Vec2d& p : pts)
            verts.push_back(PolyVertex{p});
        auto poly = std::make_unique<PolylineEntity>(std::move(verts), closed);
        poly->setLayerId(layer);
        if (role)
            poly->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
        ++m_res->entities;
        return m_doc->addEntity(std::move(poly));
    }

    EntityId addText(const Vec2d& pos, double height, double rotRad, const QString& text,
                     LayerId layer, const char* role, const Vec2d* anchor = nullptr)
    {
        if (text.isEmpty())
            return kInvalidEntityId;
        auto t = std::make_unique<TextEntity>(pos, height, rotRad, text);
        t->setLayerId(layer);
        if (role)
            t->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
        if (anchor) {
            t->setExtraValue(QStringLiteral("sch.connx"), anchor->x);
            t->setExtraValue(QStringLiteral("sch.conny"), anchor->y);
        }
        ++m_res->entities;
        return m_doc->addEntity(std::move(t));
    }

    double textHeight(const Node* effects) const
    {
        if (!effects)
            return kDefaultTextHeight;
        if (const Node* font = effects->child("font")) {
            if (const Node* size = font->child("size")) {
                const double h = size->num(0, kDefaultTextHeight);
                if (h > 0.0)
                    return h;
            }
        }
        return kDefaultTextHeight;
    }

    void place(const Place& pl, const Node* libdef, const QString& ref, const QString& value,
               const QString& footprint, const QString& libId);

    void graphics(const Place& pl, const Node& def, LayerId layer);
    void pins(const Place& pl, const Node& def, const QString& ref, const QString& value,
              const QString& footprint, const QString& libId);

    void wire(const Node& n, const char* role, LayerId layer);
    void junction(const Node& n);
    void anchor(const Node& n, const char* role, LayerId layer);
    void sheet(const Node& n);
};

void Builder::graphics(const Place& pl, const Node& def, LayerId layer)
{
    for (const Node* g : def.all("rectangle")) {
        const Node* a = g->child("start");
        const Node* b = g->child("end");
        if (!a || !b)
            continue;
        const Vec2d p0 = pl.localToWorld(Vec2d{a->num(0), a->num(1)});
        const Vec2d p1 = pl.localToWorld(Vec2d{b->num(0), b->num(1)});
        addPoly({p0, Vec2d{p1.x, p0.y}, p1, Vec2d{p0.x, p1.y}}, true, layer, nullptr);
    }
    for (const Node* g : def.all("polyline")) {
        const Node* pts = g->child("pts");
        if (!pts)
            continue;
        std::vector<Vec2d> out;
        for (const Node* xy : pts->all("xy"))
            out.push_back(pl.localToWorld(Vec2d{xy->num(0), xy->num(1)}));
        addPoly(out, false, layer, nullptr);
    }
    for (const Node* g : def.all("circle")) {
        const Node* c = g->child("center");
        const Node* r = g->child("radius");
        // A circle survives the flip and the rotation (both are isometries), so
        // its centre and radius can be transformed directly.
        if (!c || !r)
            continue;
        auto circle = std::make_unique<CircleEntity>(
            pl.localToWorld(Vec2d{c->num(0), c->num(1)}), std::abs(r->num(0)));
        circle->setLayerId(layer);
        ++m_res->entities;
        m_doc->addEntity(std::move(circle));
    }
    for (const Node* g : def.all("arc")) {
        const Node* s = g->child("start");
        const Node* m = g->child("mid");
        const Node* e = g->child("end");
        if (!s || !m || !e)
            continue;
        // Three-point arc -> sampled polyline. 24 chords on a symbol arc is
        // below the plotter's own flattening tolerance at drawing scale.
        const Vec2d p0{s->num(0), s->num(1)};
        const Vec2d p1{m->num(0), m->num(1)};
        const Vec2d p2{e->num(0), e->num(1)};
        const Vec2d a = p0, b = p1, c = p2;
        const double d = 2.0 * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
        if (std::abs(d) < 1e-12)
            continue;
        const double a2 = a.x * a.x + a.y * a.y;
        const double b2 = b.x * b.x + b.y * b.y;
        const double c2 = c.x * c.x + c.y * c.y;
        const Vec2d ctr{(a2 * (b.y - c.y) + b2 * (c.y - a.y) + c2 * (a.y - b.y)) / d,
                        (a2 * (c.x - b.x) + b2 * (a.x - c.x) + c2 * (b.x - a.x)) / d};
        const double radius = std::hypot(a.x - ctr.x, a.y - ctr.y);
        double t0 = std::atan2(a.y - ctr.y, a.x - ctr.x);
        double t1 = std::atan2(b.y - ctr.y, b.x - ctr.x);
        double t2 = std::atan2(c.y - ctr.y, c.x - ctr.x);
        // Walk from t0 to t2 the way that passes through t1.
        const auto norm = [](double v) {
            while (v < 0.0) v += 2.0 * M_PI;
            while (v >= 2.0 * M_PI) v -= 2.0 * M_PI;
            return v;
        };
        t0 = norm(t0); t1 = norm(t1); t2 = norm(t2);
        double sweep = norm(t2 - t0);
        if (norm(t1 - t0) > sweep)
            sweep -= 2.0 * M_PI;
        std::vector<Vec2d> pts;
        const int kSteps = 24;
        for (int i = 0; i <= kSteps; ++i) {
            const double t = t0 + sweep * double(i) / kSteps;
            pts.push_back(pl.localToWorld(Vec2d{ctr.x + radius * std::cos(t),
                                                ctr.y + radius * std::sin(t)}));
        }
        addPoly(pts, false, layer, nullptr);
    }
    for (const Node* sub : def.all("symbol")) // unit sub-symbols (NAME_1_1)
        graphics(pl, *sub, layer);
}

void Builder::pins(const Place& pl, const Node& def, const QString& ref, const QString& value,
                   const QString& footprint, const QString& libId)
{
    for (const Node* p : def.all("pin")) {
        const Node* at = p->child("at");
        if (!at)
            continue;
        const double px = at->num(0);
        const double py = at->num(1);
        const double angle = at->num(2, 0.0);
        const Node* lenNode = p->child("length");
        double length = lenNode ? lenNode->num(0, kDefaultPinLength) : kDefaultPinLength;
        if (length <= 0.0)
            length = kDefaultPinLength;
        const QString number = p->child("number") ? p->child("number")->str(0) : QString();
        QString name = p->child("name") ? p->child("name")->str(0) : QString();
        if (name == QLatin1String("~"))
            name.clear();

        // The file's (at) IS the electrical end; the body end is one length
        // away, along the pin's own angle.
        const Vec2d tipLocal{px, py};
        const double a = angle * M_PI / 180.0;
        const Vec2d bodyLocal{px + length * std::cos(a), py + length * std::sin(a)};
        const Vec2d tip = pl.localToWorld(tipLocal);
        const Vec2d body = pl.localToWorld(bodyLocal);
        if (sameAs(tip, body))
            continue;
        const EntityId id = addPoly({body, tip}, false, m_parts, "pin");
        if (id == kInvalidEntityId)
            continue;
        if (Entity* e = m_doc->entity(id)) {
            e->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
            e->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
            e->setExtraValue(QStringLiteral("sch.pinnumber"), number);
            e->setExtraValue(QStringLiteral("sch.pinname"), name);
            e->setExtraValue(QStringLiteral("sch.comp"), ref);
            e->setExtraValue(QStringLiteral("sch.compref"), libId);
            e->setExtraValue(QStringLiteral("sch.compvalue"), value);
            e->setExtraValue(QStringLiteral("sch.compfp"), footprint);
        }
        ++m_res->pins;
    }
    for (const Node* sub : def.all("symbol"))
        pins(pl, *sub, ref, value, footprint, libId);
}

void Builder::place(const Place& pl, const Node* libdef, const QString& ref, const QString& value,
                    const QString& footprint, const QString& libId)
{
    if (libdef) {
        graphics(pl, *libdef, m_parts);
        pins(pl, *libdef, ref, value, footprint, libId);
    } else {
        warn(QStringLiteral("symbol '%1': no lib_symbols definition — its pins are missing "
                            "from the netlist")
                 .arg(libId));
    }
}

void Builder::wire(const Node& n, const char* role, LayerId layer)
{
    const Node* pts = n.child("pts");
    if (!pts)
        return;
    std::vector<Vec2d> out;
    for (const Node* xy : pts->all("xy"))
        out.push_back(kv(xy->num(0), xy->num(1)));
    if (addPoly(out, false, layer, role) != kInvalidEntityId) {
        if (QLatin1String(role) == QLatin1String("wire"))
            ++m_res->wires;
    }
}

void Builder::junction(const Node& n)
{
    const Node* at = n.child("at");
    if (!at)
        return;
    const Vec2d p = kv(at->num(0), at->num(1));
    auto dot = std::make_unique<CircleEntity>(p, 0.45);
    dot->setLayerId(m_wire);
    dot->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("junction"));
    dot->setExtraValue(QStringLiteral("sch.connx"), p.x);
    dot->setExtraValue(QStringLiteral("sch.conny"), p.y);
    ++m_res->entities;
    ++m_res->junctions;
    m_doc->addEntity(std::move(dot));
}

void Builder::anchor(const Node& n, const char* role, LayerId layer)
{
    const Node* at = n.child("at");
    if (!at)
        return;
    const QString name = n.str(0);
    const Vec2d p = kv(at->num(0), at->num(1));
    const double height = textHeight(n.child("effects"));
    const double rot = at->num(2, 0.0) * M_PI / 180.0;
    if (addText(p, height, rot, name, layer, role, &p) != kInvalidEntityId)
        ++m_res->labels;
}

void Builder::sheet(const Node& n)
{
    const Node* at = n.child("at");
    const Node* size = n.child("size");
    if (!at || !size)
        return;
    const Vec2d p = kv(at->num(0), at->num(1));
    const double w = size->num(0);
    const double h = std::abs(size->num(1));
    QString name, file;
    for (const Node* prop : n.all("property")) {
        const QString key = prop->str(0);
        const QString val = prop->str(1);
        if (key == QLatin1String("Sheetname"))
            name = val;
        else if (key == QLatin1String("Sheetfile"))
            file = val;
    }
    // KiCad's sheet `at` is the TOP-LEFT corner in a Y-down frame; the box grows
    // downward and rightward.
    std::vector<Vec2d> box;
    box.push_back(p);
    box.push_back(kv(p.x + w, -p.y));
    box.push_back(kv(p.x + w, -p.y - h));
    box.push_back(kv(p.x, -p.y - h));
    const EntityId id = addPoly(box, true, m_sheet, "sheetsymbol");
    if (Entity* e = m_doc->entity(id)) {
        e->setExtraValue(QStringLiteral("sch.sheetfile"), file);
        e->setExtraValue(QStringLiteral("sch.sheetname"), name);
        e->setExtraValue(QStringLiteral("sch.boxx"), p.x);
        e->setExtraValue(QStringLiteral("sch.boxy"), p.y);
        e->setExtraValue(QStringLiteral("sch.boxw"), w);
        e->setExtraValue(QStringLiteral("sch.boxh"), h);
    }
    const double height = 1.27;
    addText(kv(p.x + 0.5, -(p.y - 1.0)), height, 0.0, name.isEmpty() ? file : name, m_sheet,
            nullptr);
    ++m_res->sheets;

    for (const Node* pin : n.all("pin")) {
        const Node* pat = pin->child("at");
        if (!pat)
            continue;
        const Vec2d ep = kv(pat->num(0), pat->num(1));
        addText(ep, height, 0.0, pin->str(1), m_sheet, "sheetentry", &ep);
    }
}

void Builder::run(const Node& root)
{
    // Layers in the order the plotter and the canvas expect them.
    static const struct LayerSpec {
        const char* name;
        quint32 rgb;
        int rank;
    } kLayers[5] = {{"Feuille", 0xB0B0B0, 2},
                    {"Composants", 0x800000, 10},
                    {"Fils", 0x000080, 20},
                    {"Ports", 0x008000, 30},
                    {"Etiquettes", 0x008080, 40}};
    m_sheet = m_doc->ensureLayer(QString::fromLatin1(kLayers[0].name), kLayers[0].rgb);
    m_doc->setLayerRank(m_sheet, kLayers[0].rank);
    m_parts = m_doc->ensureLayer(QString::fromLatin1(kLayers[1].name), kLayers[1].rgb);
    m_doc->setLayerRank(m_parts, kLayers[1].rank);
    m_wire = m_doc->ensureLayer(QString::fromLatin1(kLayers[2].name), kLayers[2].rgb);
    m_doc->setLayerRank(m_wire, kLayers[2].rank);
    m_ports = m_doc->ensureLayer(QString::fromLatin1(kLayers[3].name), kLayers[3].rgb);
    m_doc->setLayerRank(m_ports, kLayers[3].rank);
    m_labels = m_doc->ensureLayer(QString::fromLatin1(kLayers[4].name), kLayers[4].rgb);
    m_doc->setLayerRank(m_labels, kLayers[4].rank);

    m_doc->beginTransaction(QStringLiteral("Import KicadSch"));

    // lib_symbols first: an instance is only meaningful through its definition.
    if (const Node* libs = root.child("lib_symbols")) {
        for (const Node& sym : libs->kids) {
            if (sym.m_list && sym.tok == QLatin1String("symbol"))
                m_libs.insert({sym.str(0), &sym});
        }
    }
    if (const Node* paper = root.child("paper"))
        m_res->paper = paper->str(0);
    if (const Node* tb = root.child("title_block")) {
        if (const Node* title = tb->child("title"))
            m_res->title = title->str(0);
    }

    for (const Node& n : root.kids) {
        if (!n.m_list)
            continue;
        if (n.tok == QLatin1String("wire")) {
            wire(n, "wire", m_wire);
        } else if (n.tok == QLatin1String("bus")) {
            wire(n, "bus", m_wire);
        } else if (n.tok == QLatin1String("junction")) {
            junction(n);
        } else if (n.tok == QLatin1String("label")) {
            anchor(n, "netlabel", m_labels);
        } else if (n.tok == QLatin1String("global_label")) {
            anchor(n, "powerport", m_ports);
        } else if (n.tok == QLatin1String("hierarchical_label")) {
            anchor(n, "port", m_ports);
        } else if (n.tok == QLatin1String("text")) {
            const Node* at = n.child("at");
            if (at) {
                addText(kv(at->num(0), at->num(1)), textHeight(n.child("effects")),
                        at->num(2, 0.0) * M_PI / 180.0, n.str(0), m_labels, nullptr);
                ++m_res->texts;
            }
        } else if (n.tok == QLatin1String("symbol")) {
            const Node* at = n.child("at");
            const QString libId = n.child("lib_id") ? n.child("lib_id")->str(0) : QString();
            if (!at || libId.isEmpty()) {
                skip("symbol");
                continue;
            }
            Place pl;
            pl.at = Vec2d{at->num(0), at->num(1)};
            pl.rotDeg = at->num(2, 0.0);
            if (const Node* mir = n.child("mirror")) {
                const QString axis = mir->str(0);
                pl.mirror = (axis == QLatin1String("x")) ? 1 : 2;
            }
            QString ref, value, footprint;
            for (const Node* prop : n.all("property")) {
                const QString key = prop->str(0);
                if (key == QLatin1String("Reference"))
                    ref = prop->str(1);
                else if (key == QLatin1String("Value"))
                    value = prop->str(1);
                else if (key == QLatin1String("Footprint"))
                    footprint = prop->str(1);
            }
            // The reference may also live in (instances ...), which is what a
            // hierarchical project uses; the property is the flat case.
            if (ref.isEmpty()) {
                for (const Node* inst : n.all("instances"))
                    for (const Node* proj : inst->all("project"))
                        for (const Node* path : proj->all("path"))
                            if (const Node* r2 = path->child("reference"))
                                ref = r2->str(0);
            }
            if (ref.isEmpty())
                ref = QStringLiteral("?");
            const auto it = m_libs.find(libId);
            place(pl, it == m_libs.end() ? nullptr : it->second, ref, value, footprint, libId);
            ++m_res->symbols;
        } else if (n.tok == QLatin1String("sheet")) {
            sheet(n);
        } else if (n.tok == QLatin1String("polyline") || n.tok == QLatin1String("rectangle")
                   || n.tok == QLatin1String("circle") || n.tok == QLatin1String("arc")) {
            // A drawing on the sheet itself: same primitive set as a symbol's
            // body, with an identity placement. graphics() reads a DEFINITION
            // node, so the node is wrapped in a one-member holder.
            Node holder;
            holder.m_list = true;
            holder.tok = QStringLiteral("drawing");
            holder.kids.push_back(n);
            Place pl;
            graphics(pl, holder, m_sheet);
        } else if (n.tok == QLatin1String("no_connect")) {
            skip("no_connect");
        }
    }

    m_doc->commitTransaction();
    m_res->ok = true;
}

} // namespace

bool looksLikeKicadSch(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QByteArray head = f.read(512);
    if (head.startsWith("\xEF\xBB\xBF"))
        head = head.mid(3);
    return head.trimmed().startsWith("(kicad_sch");
}

KicadSchImportResult importKicadSch(const QString& path)
{
    KicadSchImportResult res;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return res;
    }
    const QByteArray raw = f.readAll();
    f.close();
    QString text = QString::fromUtf8(raw);
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);

    Reader reader(text);
    Node root;
    if (!reader.parse(root)) {
        res.error = QStringLiteral("not a KiCad schematic: %1 (at byte %2)")
                        .arg(reader.error())
                        .arg(reader.position());
        return res;
    }
    if (root.tok != QLatin1String("kicad_sch")) {
        res.error = QStringLiteral("this is a '%1' file, not a KiCad schematic")
                        .arg(root.tok);
        return res;
    }

    Builder builder(res);
    builder.run(root);
    if (res.entities == 0 && res.error.isEmpty())
        res.error = QStringLiteral("the sheet carries nothing to draw");
    res.ok = res.ok && res.error.isEmpty();
    return res;
}

} // namespace viki
