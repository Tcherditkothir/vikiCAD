#include "query/Query.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

#include <QJsonArray>
#include <QJsonValue>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "pcb/NetClass.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"

namespace viki {
namespace query {

// ------------------------------------------------------------------ catalogue
//
// One table, three consumers: the parser (arity + domain), the error messages
// (a wrong-context predicate names its own family), and QUERY PREDICATES — the
// headless twin of Altium's Query Helper list. Aliases resolve to the canonical
// entry so a query written either way hashes and reports identically.
namespace {

struct Alias {
    const char* alias;
    const char* canonical;
};

const Alias kAliases[] = {
    {"IsPolygon", "IsRegion"},
    {"IsCopper", "IsTrack"}, // tracks and arcs are copper; named apart here
    {"IsText", "IsBoardText"},
    {"HasNet", "InNet"},
    {"Like", "Like"},
};

const std::vector<PredicateInfo>& catalogueStorage()
{
    static const std::vector<PredicateInfo> table = {
        // ---- board objects (S5: every one of these is a pcb.role tag)
        {QStringLiteral("IsPad"), 0, QStringLiteral("pcb"),
         QStringLiteral("a board pad (pcb.role=pad)")},
        {QStringLiteral("IsTrack"), 0, QStringLiteral("pcb"),
         QStringLiteral("a straight copper track")},
        {QStringLiteral("IsArc"), 0, QStringLiteral("pcb"), QStringLiteral("an arc copper segment")},
        {QStringLiteral("IsVia"), 0, QStringLiteral("pcb"), QStringLiteral("a via")},
        {QStringLiteral("IsFill"), 0, QStringLiteral("pcb"), QStringLiteral("a fill (polygon pour fill)")},
        {QStringLiteral("IsRegion"), 0, QStringLiteral("pcb"),
         QStringLiteral("a region / polygon pour (alias IsPolygon)")},
        {QStringLiteral("IsBoardText"), 0, QStringLiteral("pcb"),
         QStringLiteral("a board text — designator, comment or free text (alias IsText)")},
        // ---- schematic objects (S1/S2: every one of these is a sch.role tag)
        {QStringLiteral("IsWire"), 0, QStringLiteral("sch"), QStringLiteral("a wire")},
        {QStringLiteral("IsBus"), 0, QStringLiteral("sch"), QStringLiteral("a bus")},
        {QStringLiteral("IsBusEntry"), 0, QStringLiteral("sch"), QStringLiteral("a bus entry")},
        {QStringLiteral("IsJunction"), 0, QStringLiteral("sch"), QStringLiteral("a junction dot")},
        {QStringLiteral("IsNetLabel"), 0, QStringLiteral("sch"), QStringLiteral("a net label")},
        {QStringLiteral("IsPowerPort"), 0, QStringLiteral("sch"), QStringLiteral("a power port")},
        {QStringLiteral("IsPort"), 0, QStringLiteral("sch"), QStringLiteral("a hierarchical port")},
        {QStringLiteral("IsPin"), 0, QStringLiteral("sch"), QStringLiteral("a pin drawn on the sheet")},
        {QStringLiteral("IsSymbol"), 0, QStringLiteral("sch"),
         QStringLiteral("a symbol instance (a block reference with typed pins)")},
        {QStringLiteral("IsSheetSymbol"), 0, QStringLiteral("sch"), QStringLiteral("a sheet symbol")},
        {QStringLiteral("IsSheetEntry"), 0, QStringLiteral("sch"), QStringLiteral("a sheet entry")},
        {QStringLiteral("IsSchText"), 0, QStringLiteral("sch"), QStringLiteral("a text note")},
        // ---- membership + geometry, valid in both contexts
        {QStringLiteral("InNet"), 1, QStringLiteral("any"),
         QStringLiteral("objects carrying net 'X' (board: the pcb.net tag; schematic: "
                        "the netlist's wires and pins)")},
        {QStringLiteral("InNetClass"), 1, QStringLiteral("pcb"),
         QStringLiteral("objects whose net is a member of net class 'X' (S6)")},
        {QStringLiteral("BelongsToComponent"), 1, QStringLiteral("any"),
         QStringLiteral("objects of component 'U1' (pads, pins, the symbol itself)")},
        {QStringLiteral("OnLayer"), 1, QStringLiteral("any"),
         QStringLiteral("objects on layer 'X' (by NAME, case-insensitive, or by the "
                        "board's own layer number)")},
        {QStringLiteral("WithinRect"), 4, QStringLiteral("any"),
         QStringLiteral("objects wholly inside the rectangle x1,y1,x2,y2 (mm)")},
        {QStringLiteral("Like"), 2, QStringLiteral("any"),
         QStringLiteral("property 'field' matches wildcard 'pattern' (* and ?); fields: "
                        "type, role, layer, net, component, pad, name, or any extra() key")},
    };
    return table;
}

} // namespace

const std::vector<PredicateInfo>& predicateCatalogue() { return catalogueStorage(); }

const PredicateInfo* predicateInfo(const QString& name)
{
    const std::vector<PredicateInfo>& table = catalogueStorage();
    for (const PredicateInfo& p : table)
        if (p.name.compare(name, Qt::CaseInsensitive) == 0)
            return &p;
    for (const Alias& a : kAliases)
        if (QLatin1String(a.alias).compare(name, Qt::CaseInsensitive) == 0) {
            for (const PredicateInfo& p : table)
                if (p.name == QLatin1String(a.canonical))
                    return &p;
        }
    return nullptr;
}

QString Diag::toString() const
{
    if (!isError())
        return {};
    if (!syntax)
        return message;
    const QString what = token.isEmpty() || token == QLatin1String("<end of query>")
                             ? QStringLiteral("<end of query>")
                             : QStringLiteral("'%1'").arg(token);
    return QStringLiteral("syntax error at %1: %2 (token: %3)").arg(pos).arg(message, what);
}

QString domainName(Domain d)
{
    switch (d) {
    case Domain::Pcb: return QStringLiteral("pcb");
    case Domain::Sch: return QStringLiteral("sch");
    case Domain::Generic: return QStringLiteral("generic");
    case Domain::Auto: break;
    }
    return QStringLiteral("auto");
}

// ---------------------------------------------------------------------- lexer

namespace {

enum class Tok { End, Ident, String, Number, LParen, RParen, Comma, And, Or, Not };

struct Token {
    Tok kind = Tok::End;
    QString text;   // original spelling (identifiers keep their case)
    QString value;  // decoded string literal, or the number's spelling
    double num = 0.0;
    int pos = 0;
};

struct LexResult {
    std::vector<Token> tokens;
    Diag error;
    bool ok() const { return !error.isError(); }
};

bool isIdentStart(QChar c) { return c.isLetter() || c == QLatin1Char('_'); }
bool isIdentChar(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('.'); }

LexResult lex(const QString& s)
{
    LexResult r;
    int i = 0;
    const int n = int(s.size());
    while (i < n) {
        const QChar c = s.at(i);
        if (c.isSpace()) { ++i; continue; }
        if (c == QLatin1Char('(')) { r.tokens.push_back({Tok::LParen, QStringLiteral("("), {}, 0, i}); ++i; continue; }
        if (c == QLatin1Char(')')) { r.tokens.push_back({Tok::RParen, QStringLiteral(")"), {}, 0, i}); ++i; continue; }
        if (c == QLatin1Char(',')) { r.tokens.push_back({Tok::Comma, QStringLiteral(","), {}, 0, i}); ++i; continue; }
        if (c == QLatin1Char('&')) {
            const int at = i;
            ++i;
            if (i < n && s.at(i) == QLatin1Char('&'))
                ++i;
            r.tokens.push_back({Tok::And, QStringLiteral("&&"), {}, 0, at});
            continue;
        }
        if (c == QLatin1Char('|')) {
            const int at = i;
            ++i;
            if (i < n && s.at(i) == QLatin1Char('|'))
                ++i;
            r.tokens.push_back({Tok::Or, QStringLiteral("||"), {}, 0, at});
            continue;
        }
        if (c == QLatin1Char('!') ) {
            r.tokens.push_back({Tok::Not, QStringLiteral("!"), {}, 0, i});
            ++i;
            continue;
        }
        if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            const QChar quote = c;
            const int at = i;
            ++i;
            QString value;
            bool closed = false;
            while (i < n) {
                const QChar d = s.at(i);
                if (d == QLatin1Char('\\') && i + 1 < n) {
                    value += s.at(i + 1);
                    i += 2;
                    continue;
                }
                if (d == quote) { ++i; closed = true; break; }
                value += d;
                ++i;
            }
            if (!closed) {
                r.error = {at, QString(s.at(at)),
                           QStringLiteral("unterminated string — the %1 quote opened here is "
                                          "never closed")
                               .arg(quote)};
                return r;
            }
            r.tokens.push_back({Tok::String, s.mid(at, i - at), value, 0, at});
            continue;
        }
        if (c.isDigit() || c == QLatin1Char('-') || c == QLatin1Char('+') || c == QLatin1Char('.')) {
            const int at = i;
            int j = i;
            if (s.at(j) == QLatin1Char('-') || s.at(j) == QLatin1Char('+'))
                ++j;
            bool digits = false, dot = false;
            while (j < n) {
                const QChar d = s.at(j);
                if (d.isDigit()) { digits = true; ++j; continue; }
                if (d == QLatin1Char('.') && !dot) { dot = true; ++j; continue; }
                break;
            }
            if (!digits) {
                r.error = {at, QString(s.at(at)),
                           QStringLiteral("a bare '%1' is not a number — write it as a number "
                                          "or quote it as a string")
                               .arg(s.at(at))};
                return r;
            }
            const QString spelling = s.mid(at, j - at);
            r.tokens.push_back({Tok::Number, spelling, spelling, spelling.toDouble(), at});
            i = j;
            continue;
        }
        if (isIdentStart(c)) {
            const int at = i;
            int j = i;
            while (j < n && isIdentChar(s.at(j)))
                ++j;
            const QString word = s.mid(at, j - at);
            Tok kind = Tok::Ident;
            if (word.compare(QLatin1String("And"), Qt::CaseInsensitive) == 0)
                kind = Tok::And;
            else if (word.compare(QLatin1String("Or"), Qt::CaseInsensitive) == 0)
                kind = Tok::Or;
            else if (word.compare(QLatin1String("Not"), Qt::CaseInsensitive) == 0)
                kind = Tok::Not;
            r.tokens.push_back({kind, word, word, 0, at});
            i = j;
            continue;
        }
        r.error = {i, QString(c),
                   QStringLiteral("unexpected character '%1' — a query is made of "
                                  "predicates, '(' ')' ',' quotes, And/Or/Not")
                       .arg(c)};
        return r;
    }
    r.tokens.push_back({Tok::End, QStringLiteral("<end of query>"), {}, 0, n});
    return r;
}

// --------------------------------------------------------------------- parser

QString describeToken(const Token& t)
{
    if (t.kind == Tok::End)
        return QStringLiteral("<end of query>");
    if (t.kind == Tok::String)
        return QStringLiteral("the string %1").arg(t.text);
    return QStringLiteral("'%1'").arg(t.text);
}

struct Parser {
    const std::vector<Token>& t;
    size_t i = 0;
    Diag error;

    explicit Parser(const std::vector<Token>& tokens) : t(tokens) {}

    const Token& peek() const { return t[i]; }
    bool failed() const { return error.isError(); }
    void fail(const Token& at, const QString& msg)
    {
        if (!error.isError())
            error = {at.pos, at.text, msg};
    }

    // A binary operator whose right-hand side is missing is the classic typo
    // (`InNet('VBAT' And`): name the operator's own position AND the place the
    // operand was expected, so the message points at the real mistake.
    bool missingOperand(const Token& op)
    {
        const Token& next = peek();
        fail(next, QStringLiteral("%1 at %2 has no query on its right (found %3)")
                      .arg(op.text)
                      .arg(op.pos)
                      .arg(describeToken(next)));
        return true;
    }

    NodePtr parseOr()
    {
        NodePtr left = parseAnd();
        if (!left)
            return nullptr;
        while (peek().kind == Tok::Or) {
            const Token op = peek();
            ++i;
            if (peek().kind == Tok::End || peek().kind == Tok::RParen || peek().kind == Tok::Comma) {
                missingOperand(op);
                return nullptr;
            }
            NodePtr right = parseAnd();
            if (!right)
                return nullptr;
            auto node = std::make_shared<Node>();
            node->kind = Node::Kind::Or;
            node->kids = {left, right};
            left = node;
        }
        return left;
    }

    NodePtr parseAnd()
    {
        NodePtr left = parseNot();
        if (!left)
            return nullptr;
        while (peek().kind == Tok::And) {
            const Token op = peek();
            ++i;
            if (peek().kind == Tok::End || peek().kind == Tok::RParen || peek().kind == Tok::Comma) {
                missingOperand(op);
                return nullptr;
            }
            NodePtr right = parseNot();
            if (!right)
                return nullptr;
            auto node = std::make_shared<Node>();
            node->kind = Node::Kind::And;
            node->kids = {left, right};
            left = node;
        }
        return left;
    }

    NodePtr parseNot()
    {
        if (peek().kind == Tok::Not) {
            const Token op = peek();
            ++i;
            if (peek().kind == Tok::End || peek().kind == Tok::RParen || peek().kind == Tok::Comma) {
                missingOperand(op);
                return nullptr;
            }
            NodePtr kid = parseNot();
            if (!kid)
                return nullptr;
            auto node = std::make_shared<Node>();
            node->kind = Node::Kind::Not;
            node->kids = {kid};
            return node;
        }
        return parsePrimary();
    }

    NodePtr parsePrimary()
    {
        const Token& tok = peek();
        if (tok.kind == Tok::LParen) {
            const Token open = tok;
            ++i;
            if (peek().kind == Tok::RParen) {
                fail(peek(), QStringLiteral("empty parentheses — there is no query between "
                                            "the '(' at %1 and this ')'")
                                .arg(open.pos));
                return nullptr;
            }
            NodePtr inner = parseOr();
            if (!inner)
                return nullptr;
            if (peek().kind != Tok::RParen) {
                fail(peek(), QStringLiteral("expected ')' to close the '(' at %1, found %2")
                                .arg(open.pos)
                                .arg(describeToken(peek())));
                return nullptr;
            }
            ++i;
            return inner;
        }
        if (tok.kind != Tok::Ident) {
            fail(tok, QStringLiteral("expected a predicate or '(', found %1")
                          .arg(describeToken(tok)));
            return nullptr;
        }

        const Token nameToken = tok;
        const PredicateInfo* info = predicateInfo(tok.text);
        if (!info) {
            QStringList known;
            for (const PredicateInfo& p : predicateCatalogue())
                known << p.name;
            fail(nameToken, QStringLiteral("unknown predicate '%1' — known predicates: %2 "
                                           "(QUERY PREDICATES lists them with their arguments)")
                                .arg(nameToken.text, known.join(QStringLiteral(", "))));
            return nullptr;
        }
        ++i;

        auto node = std::make_shared<Node>();
        node->kind = Node::Kind::Predicate;
        node->name = info->name;
        node->pos = nameToken.pos;

        // Arguments, when the author wrote parentheses. `IsPad` and `IsPad()`
        // are the same test; a predicate that REQUIRES arguments without
        // parentheses is an arity error naming the predicate.
        if (peek().kind == Tok::LParen) {
            const Token open = peek();
            ++i;
            if (peek().kind == Tok::RParen) {
                ++i;
            } else {
                while (true) {
                    const Token arg = peek();
                    if (arg.kind == Tok::String) {
                        node->args << arg.value;
                        node->numbers.push_back(arg.value.toDouble());
                        ++i;
                    } else if (arg.kind == Tok::Number) {
                        node->args << arg.text;
                        node->numbers.push_back(arg.num);
                        ++i;
                    } else if (arg.kind == Tok::Ident) {
                        // A bare word is accepted as a string where one is
                        // expected (InNet(GND)), never where a number is (the
                        // arity/type check below names it).
                        node->args << arg.text;
                        node->numbers.push_back(arg.text.toDouble());
                        ++i;
                    } else {
                        fail(arg, QStringLiteral("expected an argument (a quoted string or a "
                                                 "number) for %1, found %2")
                                     .arg(info->name, describeToken(arg)));
                        return nullptr;
                    }
                    if (peek().kind == Tok::Comma) { ++i; continue; }
                    if (peek().kind == Tok::RParen) { ++i; break; }
                    fail(peek(), QStringLiteral("expected ',' or ')' after the arguments of %1 "
                                                "opened at %2, found %3")
                                    .arg(info->name)
                                    .arg(open.pos)
                                    .arg(describeToken(peek())));
                    return nullptr;
                }
            }
        }

        if (int(node->args.size()) != info->arity) {
            fail(nameToken, QStringLiteral("%1 takes %2 argument(s), got %3")
                                .arg(info->name)
                                .arg(info->arity)
                                .arg(node->args.size()));
            return nullptr;
        }
        return node;
    }
};

} // namespace

Parsed parse(const QString& text)
{
    Parsed out;
    out.source = text;
    const LexResult lexed = lex(text);
    if (!lexed.ok()) {
        out.error = lexed.error;
        return out;
    }
    Parser p(lexed.tokens);
    NodePtr root = p.parseOr();
    if (!root || p.failed()) {
        out.error = p.error;
        if (!out.error.isError()) {
            out.error = {int(text.size()), QStringLiteral("<end of query>"),
                         QStringLiteral("the query stops without a complete test")};
        }
        return out;
    }
    if (p.peek().kind != Tok::End) {
        out.error = {p.peek().pos, p.peek().text,
                     QStringLiteral("trailing input after a complete query — expected the end "
                                    "of the expression, found %1 (missing 'And'/'Or' or a ')')")
                         .arg(describeToken(p.peek()))};
        return out;
    }
    out.root = root;
    return out;
}

// ---------------------------------------------------------------- evaluation

namespace {

// sha-free glob matcher: '*' any run, '?' one character; case-insensitive,
// because Altium's Like is.
bool globMatch(const QString& pattern, const QString& value)
{
    int p = 0, v = 0, star = -1, mark = 0;
    const QString pat = pattern.toLower();
    const QString val = value.toLower();
    while (v < val.size()) {
        if (p < pat.size() && (pat.at(p) == QLatin1Char('?') || pat.at(p) == val.at(v))) {
            ++p;
            ++v;
        } else if (p < pat.size() && pat.at(p) == QLatin1Char('*')) {
            star = p++;
            mark = v;
        } else if (star >= 0) {
            p = star + 1;
            v = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat.at(p) == QLatin1Char('*'))
        ++p;
    return p == pat.size();
}

// One entity's facts, read once per walk: the tags the importer wrote, the
// layer NAME, and the text when the object carries one.
struct Facts {
    EntityId id = kInvalidEntityId;
    const Entity* e = nullptr;
    QString type;
    QString role;
    QString net;
    QString component;
    QString pad;
    QString layer;
    QString name;
    BBox2d bounds;
    int pcbLayer = -1;
    QJsonObject extra;
};

struct EvalCtx {
    EvalCtx(const Document& d, Domain dom) : doc(d), domain(dom) {}

    const Document& doc;
    Domain domain = Domain::Pcb;
    // schematic net membership (net name -> objects), built once
    bool schNetsBuilt = false;
    std::map<EntityId, QStringList> netsByEntity;
    QStringList schNetNames;
    // board net classes
    bool classesBuilt = false;
    pcb::NetClassSet classes;
    // board nets present, for the "no such net" message
    bool pcbNetsBuilt = false;
    QStringList pcbNetNames;
    // warnings, one per distinct problem
    QStringList warnings;
    std::set<QString> warned;

    void warn(const QString& message)
    {
        if (warned.insert(message).second)
            warnings << message;
    }
};

void buildSchNets(EvalCtx& c)
{
    if (c.schNetsBuilt)
        return;
    c.schNetsBuilt = true;
    const sch::Netlist nl = sch::buildNetlist(c.doc);

    // designator -> the symbol INSERT that owns it: the netlist names pins by
    // designator, and "everything on GND" has to reach the symbol itself.
    std::map<QString, EntityId> insertByDesignator;
    // label text -> the label entities carrying that name
    std::map<QString, std::vector<EntityId>> labelsByText;
    for (const EntityId id : c.doc.drawOrder()) {
        const Entity* e = c.doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (QLatin1String(e->typeName()) == QLatin1String("insert")) {
            const auto* ins = static_cast<const InsertEntity*>(e);
            const QString designator =
                ins->attributes.value(QStringLiteral("DESIGNATOR")).toString().trimmed();
            if (!designator.isEmpty())
                insertByDesignator[designator.toUpper()] = id;
            continue;
        }
        const QString role = x.value(QStringLiteral("sch.role")).toString();
        if (role == QLatin1String("netlabel") || role == QLatin1String("powerport")
            || role == QLatin1String("port")) {
            if (const auto* text = dynamic_cast<const TextEntity*>(e); text && !text->text().isEmpty())
                labelsByText[text->text().trimmed().toUpper()].push_back(id);
        }
    }

    for (const sch::NetEntry& net : nl.nets) {
        c.schNetNames << net.name;
        std::set<EntityId> ids;
        for (const EntityId w : net.wires)
            ids.insert(w);
        for (const sch::NetPin& p : net.pins) {
            if (p.entity != kInvalidEntityId && c.doc.entity(p.entity))
                ids.insert(p.entity);
            const auto it = insertByDesignator.find(p.designator.trimmed().toUpper());
            if (it != insertByDesignator.end())
                ids.insert(it->second);
        }
        for (const QString& label : net.labels) {
            const auto it = labelsByText.find(label.trimmed().toUpper());
            if (it != labelsByText.end())
                ids.insert(it->second.begin(), it->second.end());
        }
        for (const EntityId id : ids)
            c.netsByEntity[id] << net.name;
    }
}

void buildPcbNets(EvalCtx& c)
{
    if (c.pcbNetsBuilt)
        return;
    c.pcbNetsBuilt = true;
    for (const EntityId id : c.doc.drawOrder()) {
        const Entity* e = c.doc.entity(id);
        if (!e)
            continue;
        const QString net = e->extra().value(QStringLiteral("pcb.net")).toString();
        if (!net.isEmpty() && !c.pcbNetNames.contains(net))
            c.pcbNetNames << net;
    }
    c.pcbNetNames.sort();
}

void buildClasses(EvalCtx& c)
{
    if (c.classesBuilt)
        return;
    c.classesBuilt = true;
    QJsonObject wrapper;
    wrapper.insert(QStringLiteral("classes"),
                   c.doc.pcbDesign().value(QStringLiteral("classes")));
    c.classes = pcb::netClassesFromJson(wrapper);
}

bool isSymbolInsert(const Document& doc, const Entity* e)
{
    if (QLatin1String(e->typeName()) != QLatin1String("insert"))
        return false;
    const auto* ins = static_cast<const InsertEntity*>(e);
    const BlockDef* def = doc.blockByName(ins->blockName);
    if (!def)
        return false;
    for (const auto& member : def->entities)
        if (member->extra().value(QStringLiteral("sch.role")).toString() == QLatin1String("pin"))
            return true;
    return false;
}

QString fieldValue(const Facts& f, const QString& field)
{
    const QString key = field.trimmed().toLower();
    if (key == QLatin1String("type")) return f.type;
    if (key == QLatin1String("role")) return f.role;
    if (key == QLatin1String("layer")) return f.layer;
    if (key == QLatin1String("net")) return f.net;
    if (key == QLatin1String("component") || key == QLatin1String("comp")) return f.component;
    if (key == QLatin1String("pad")) return f.pad;
    if (key == QLatin1String("name")) return f.name;
    // Any other key is read from the entity's own tag bag, verbatim: that is
    // how a query reaches a property the kernel carries but does not interpret
    // ("pcb.via_layers", "sch.sheetname", …).
    const QJsonValue v = f.extra.value(field);
    if (v.isString())
        return v.toString();
    if (v.isDouble())
        return QString::number(v.toDouble());
    if (v.isBool())
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return {};
}

QString layerName(const Document& doc, const Entity* e)
{
    const Layer* l = doc.layer(e->layerId());
    return l ? l->name : QString();
}

// A layer can be named the document's way ("PCB_Cu_Top") or Altium's way
// ("Cu_Top"); the prefix is the only difference and is not a spelling guess.
QString normalizeLayerName(const QString& name)
{
    return name.startsWith(QLatin1String("PCB_"), Qt::CaseInsensitive) ? name.mid(4) : name;
}

bool layerExists(const Document& doc, const QString& name)
{
    const QString want = normalizeLayerName(name);
    for (const Layer& l : doc.layers())
        if (normalizeLayerName(l.name).compare(want, Qt::CaseInsensitive) == 0)
            return true;
    return false;
}

// The predicate itself. `err` receives a hard error (a query that names an
// object that cannot exist); `ok` false stops the walk.
// Resolves a net class by name, with the board's own list in the failure — an
// unknown class is a broken query, not an empty result.
const pcb::NetClass* findNetClass(EvalCtx& c, const QString& want, QString& hardError)
{
    buildClasses(c);
    const pcb::NetClass* cls = nullptr;
    for (const pcb::NetClass& k : c.classes.classes)
        if (k.name.compare(want, Qt::CaseInsensitive) == 0) {
            cls = &k;
            break;
        }
    if (!cls) {
        QStringList names;
        for (const pcb::NetClass& k : c.classes.classes)
            if (k.kind == pcb::ClassKind::Net)
                names << k.name;
        hardError = QStringLiteral("InNetClass: the board has no net class '%1' (net classes: %2)")
                        .arg(want, names.isEmpty() ? QStringLiteral("none")
                                                   : names.join(QStringLiteral(", ")));
        return nullptr;
    }
    if (cls->kind != pcb::ClassKind::Net) {
        hardError = QStringLiteral("InNetClass: '%1' is a %2 class, not a net class")
                        .arg(want, pcb::classKindName(cls->kind));
        return nullptr;
    }
    return cls;
}

// What carries a net ON A BOARD, as Connectivity (S5) defines it: a pad, a
// track, an arc, a via, a fill, a region. A designator text and a pour's hole
// ring both carry `pcb.net` in the file but are not objects "on" the net —
// counting them would make InNet disagree with NETLIST PCB for no reason. They
// stay reachable through Like('pcb.net','…').
bool isBoardConductor(const QString& role)
{
    return role == QLatin1String("pad") || role == QLatin1String("track")
           || role == QLatin1String("arc") || role == QLatin1String("via")
           || role == QLatin1String("fill") || role == QLatin1String("region");
}

bool evalPredicate(EvalCtx& c, const Node& node, const Facts& f, QString& hardError)
{
    const QString& n = node.name;

    // ---- board object types (the pcb.role tags of S cinco)
    if (n == QLatin1String("IsPad")) return f.role == QLatin1String("pad");
    if (n == QLatin1String("IsTrack")) return f.role == QLatin1String("track");
    if (n == QLatin1String("IsArc")) return f.role == QLatin1String("arc");
    if (n == QLatin1String("IsVia")) return f.role == QLatin1String("via");
    if (n == QLatin1String("IsFill")) return f.role == QLatin1String("fill");
    if (n == QLatin1String("IsRegion")) return f.role == QLatin1String("region");
    if (n == QLatin1String("IsBoardText"))
        return f.role == QLatin1String("designator") || f.role == QLatin1String("comment")
               || f.role == QLatin1String("text");

    // ---- schematic object types (the sch.role tags of S1/S2)
    if (n == QLatin1String("IsWire")) return f.role == QLatin1String("wire");
    if (n == QLatin1String("IsBus")) return f.role == QLatin1String("bus");
    if (n == QLatin1String("IsBusEntry")) return f.role == QLatin1String("busentry");
    if (n == QLatin1String("IsJunction")) return f.role == QLatin1String("junction");
    if (n == QLatin1String("IsNetLabel")) return f.role == QLatin1String("netlabel");
    if (n == QLatin1String("IsPowerPort")) return f.role == QLatin1String("powerport");
    if (n == QLatin1String("IsPort")) return f.role == QLatin1String("port");
    if (n == QLatin1String("IsPin")) return f.role == QLatin1String("pin");
    if (n == QLatin1String("IsSheetSymbol")) return f.role == QLatin1String("sheetsymbol");
    if (n == QLatin1String("IsSheetEntry")) return f.role == QLatin1String("sheetentry");
    if (n == QLatin1String("IsSchText"))
        return f.type == QLatin1String("text") && f.role != QLatin1String("designator")
               && f.role != QLatin1String("titlefield");
    if (n == QLatin1String("IsSymbol")) return isSymbolInsert(c.doc, f.e);

    // ---- membership
    if (n == QLatin1String("InNet")) {
        const QString& want = node.args.value(0);
        if (c.domain == Domain::Pcb)
            return isBoardConductor(f.role) && f.net == want; // names checked by prevalidate()
        if (c.domain == Domain::Sch) {
            const auto it = c.netsByEntity.find(f.id);
            return it != c.netsByEntity.end() && it->second.contains(want);
        }
        return false;
    }
    if (n == QLatin1String("InNetClass")) {
        const pcb::NetClass* cls = findNetClass(c, node.args.value(0), hardError);
        if (!cls || f.net.isEmpty())
            return false;
        // Same universe as InNet: the objects ON the net, not every tag that
        // spells it (a designator text or a pour's hole ring is not copper).
        if (!isBoardConductor(f.role))
            return false;
        // The built-in superclass holds every net by definition (NetClass),
        // so it is not required to LIST its members.
        return cls->superClass ? true : cls->holds(f.net);
    }
    if (n == QLatin1String("BelongsToComponent")) {
        const QString& want = node.args.value(0);
        return f.component.compare(want, Qt::CaseInsensitive) == 0;
    }

    // ---- layer
    if (n == QLatin1String("OnLayer")) {
        const QString& want = node.args.value(0);
        bool numeric = false;
        const int number = want.toInt(&numeric);
        if (numeric && f.pcbLayer == number)
            return true;
        const QString normalized = normalizeLayerName(want);
        return normalizeLayerName(f.layer).compare(normalized, Qt::CaseInsensitive) == 0;
    }

    // ---- geometry
    if (n == QLatin1String("WithinRect")) {
        if (node.numbers.size() < 4)
            return false;
        const double x1 = node.numbers[0], y1 = node.numbers[1];
        const double x2 = node.numbers[2], y2 = node.numbers[3];
        const BBox2d box{Vec2d{std::min(x1, x2), std::min(y1, y2)},
                         Vec2d{std::max(x1, x2), std::max(y1, y2)}};
        return box.contains(f.bounds);
    }

    // ---- property
    if (n == QLatin1String("Like")) {
        const QString value = fieldValue(f, node.args.value(0));
        return globMatch(node.args.value(1), value);
    }

    // Unreachable: the catalogue and this switch are checked against each other
    // by a test, so a predicate can never be silently ignored.
    hardError = QStringLiteral("evaluator has no case for predicate %1").arg(n);
    return false;
}

// Names are checked ONCE, before the walk. Two reasons: And/Or short-circuit
// (a query whose first test is false would never look at InNet and never warn
// about a net that does not exist), and an unknown NET CLASS must stop the
// query rather than answer 0 objects.
bool prevalidate(EvalCtx& c, const Node& node, QString& hardError)
{
    if (node.kind != Node::Kind::Predicate) {
        for (const NodePtr& kid : node.kids)
            if (!prevalidate(c, *kid, hardError))
                return false;
        return true;
    }
    const QString& n = node.name;
    if (n == QLatin1String("InNet")) {
        const QString& want = node.args.value(0);
        QStringList& known = c.domain == Domain::Sch ? c.schNetNames : c.pcbNetNames;
        if (c.domain == Domain::Sch)
            buildSchNets(c);
        else if (c.domain == Domain::Pcb)
            buildPcbNets(c);
        if (!(c.domain == Domain::Sch || c.domain == Domain::Pcb))
            return true;
        if (known.contains(want))
            return true;
        // The near miss is the useful half of the message: S5M0 names a rail
        // "+3V3_reg", and "3V3_reg" finding nothing must SAY so instead of
        // answering 0 as if the rail were empty.
        QStringList near;
        for (const QString& k : known)
            if (k.contains(want, Qt::CaseInsensitive) && near.size() < 3)
                near << k;
        c.warn(QStringLiteral("no net named '%1' in this %2 — %3")
                   .arg(want, c.domain == Domain::Sch ? QStringLiteral("schematic")
                                                      : QStringLiteral("board"),
                        near.isEmpty() ? QStringLiteral("%1 net(s) exist, none close to that name")
                                             .arg(known.size())
                                       : QStringLiteral("did you mean %1?")
                                             .arg(near.join(QStringLiteral(", ")))));
        return true;
    }
    if (n == QLatin1String("InNetClass"))
        return findNetClass(c, node.args.value(0), hardError) != nullptr;
    if (n == QLatin1String("OnLayer")) {
        const QString& want = node.args.value(0);
        bool numeric = false;
        want.toInt(&numeric);
        if (!numeric && !layerExists(c.doc, want)) {
            QStringList layers;
            for (const Layer& l : c.doc.layers()) {
                layers << l.name;
                if (layers.size() >= 6) {
                    layers << QStringLiteral("…");
                    break;
                }
            }
            c.warn(QStringLiteral("no layer named '%1' in this document (layers: %2)")
                       .arg(want, layers.isEmpty() ? QStringLiteral("none")
                                                   : layers.join(QStringLiteral(", "))));
        }
        return true;
    }
    return true;
}

bool evalNode(EvalCtx& c, const Node& node, const Facts& f, QString& hardError)
{
    switch (node.kind) {
    case Node::Kind::Predicate:
        return evalPredicate(c, node, f, hardError);
    case Node::Kind::And:
        for (const NodePtr& kid : node.kids)
            if (!evalNode(c, *kid, f, hardError))
                return false;
        return true;
    case Node::Kind::Or:
        for (const NodePtr& kid : node.kids)
            if (evalNode(c, *kid, f, hardError))
                return true;
        return false;
    case Node::Kind::Not:
        return !evalNode(c, *node.kids.front(), f, hardError);
    }
    return false;
}

// Every predicate in the AST must belong to the document's family. A PCB
// predicate run on a schematic is a mistake, not an empty result — saying so
// is what stops a user from concluding "there are no pads" about a sheet.
// An evaluation failure, not a syntax one: the expression is well formed.
bool checkContext(const Node& node, Domain domain, Diag& error)
{
    if (node.kind == Node::Kind::Predicate) {
        const PredicateInfo* info = predicateInfo(node.name);
        if (!info)
            return true;
        const bool pcbPredicate = info->domain == QLatin1String("pcb");
        const bool schPredicate = info->domain == QLatin1String("sch");
        if ((pcbPredicate && domain == Domain::Sch) || (schPredicate && domain == Domain::Pcb)) {
            error = {node.pos, node.name,
                     QStringLiteral("%1 is a %2 predicate, but this document is %3")
                         .arg(node.name,
                              pcbPredicate ? QStringLiteral("PCB") : QStringLiteral("schematic"),
                              domain == Domain::Sch ? QStringLiteral("a schematic")
                                                    : QStringLiteral("a PCB")),
                     false};
            return false;
        }
        return true;
    }
    for (const NodePtr& kid : node.kids)
        if (!checkContext(*kid, domain, error))
            return false;
    return true;
}

Domain resolveDomain(const Document& doc, Domain want)
{
    if (want != Domain::Auto)
        return want;
    bool pcb = doc.hasPcbDesign();
    bool sch = doc.hasSheetInfo();
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (!x.value(QStringLiteral("pcb.role")).toString().isEmpty())
            pcb = true;
        if (!x.value(QStringLiteral("sch.role")).toString().isEmpty())
            sch = true;
    }
    if (pcb && !sch)
        return Domain::Pcb;
    if (sch && !pcb)
        return Domain::Sch;
    if (pcb && sch)
        return Domain::Pcb; // a board that also carries sheet metadata: the board wins
    return Domain::Generic;
}

Facts factsOf(const Document& doc, const Entity* e)
{
    Facts f;
    f.id = e->id();
    f.e = e;
    f.type = QString::fromLatin1(e->typeName());
    f.extra = e->extra();
    f.role = f.extra.value(QStringLiteral("pcb.role")).toString();
    if (f.role.isEmpty())
        f.role = f.extra.value(QStringLiteral("sch.role")).toString();
    f.net = f.extra.value(QStringLiteral("pcb.net")).toString();
    f.component = f.extra.value(QStringLiteral("pcb.comp")).toString();
    if (f.component.isEmpty())
        f.component = f.extra.value(QStringLiteral("sch.comp")).toString();
    f.pad = f.extra.value(QStringLiteral("pcb.pad")).toString();
    f.layer = layerName(doc, e);
    if (f.extra.contains(QStringLiteral("pcb.layer")))
        f.pcbLayer = f.extra.value(QStringLiteral("pcb.layer")).toInt();
    if (const auto* text = dynamic_cast<const TextEntity*>(e))
        f.name = text->text();
    if (QLatin1String(e->typeName()) == QLatin1String("insert")) {
        const auto* ins = static_cast<const InsertEntity*>(e);
        if (f.component.isEmpty())
            f.component = ins->attributes.value(QStringLiteral("DESIGNATOR")).toString();
        if (f.name.isEmpty())
            f.name = f.component;
    }
    f.bounds = doc.entityBounds(*e);
    return f;
}

} // namespace

Result run(const Document& doc, const Parsed& parsed, Domain domain,
           const std::vector<EntityId>* scope)
{
    Result r;
    r.expression = parsed.source;
    r.domain = resolveDomain(doc, domain);
    if (!parsed.ok()) {
        r.ok = false;
        r.error = parsed.error;
        return r;
    }
    if (!checkContext(*parsed.root, r.domain, r.error)) {
        r.ok = false;
        return r;
    }

    EvalCtx c(doc, r.domain);
    if (r.domain == Domain::Generic)
        c.warn(QStringLiteral("the document carries neither pcb.* nor sch.* tags — only the "
                              "shared predicates (InNet, OnLayer, WithinRect, Like) can match "
                              "anything"));

    std::set<EntityId> scopeSet;
    const bool scoped = scope != nullptr;
    if (scoped)
        scopeSet.insert(scope->begin(), scope->end());

    QString hardError;
    if (!prevalidate(c, *parsed.root, hardError)) {
        r.ok = false;
        r.error = {0, QString(), hardError, false};
        return r;
    }
    for (const EntityId id : doc.drawOrder()) {
        if (scoped && !scopeSet.count(id))
            continue;
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const Facts f = factsOf(doc, e);
        const bool hit = evalNode(c, *parsed.root, f, hardError);
        if (!hardError.isEmpty()) {
            // The expression parses; it names something this document cannot
            // answer (an unknown net class, a non-net class). Never a silent 0.
            r.ok = false;
            r.error = {0, QString(), hardError, false};
            r.matches.clear();
            return r;
        }
        if (!hit)
            continue;
        Match m;
        m.id = id;
        m.type = f.type;
        m.role = f.role;
        m.net = f.net;
        m.component = f.component;
        m.pad = f.pad;
        m.layer = f.layer;
        m.name = f.name;
        m.bounds = f.bounds;
        r.matches.push_back(std::move(m));
    }

    r.warnings = c.warnings;
    return r;
}

QJsonObject resultToJson(const Result& r)
{
    QJsonObject out;
    out.insert(QStringLiteral("expression"), r.expression);
    out.insert(QStringLiteral("domain"), domainName(r.domain));
    out.insert(QStringLiteral("count"), int(r.matches.size()));
    if (!r.ok) {
        QJsonObject e;
        e.insert(QStringLiteral("pos"), r.error.pos);
        e.insert(QStringLiteral("token"), r.error.token);
        e.insert(QStringLiteral("message"), r.error.toString());
        out.insert(QStringLiteral("error"), e);
    }
    QJsonArray ids;
    QJsonArray objects;
    for (const Match& m : r.matches) {
        ids.append(double(m.id));
        QJsonObject o;
        o.insert(QStringLiteral("id"), double(m.id));
        o.insert(QStringLiteral("type"), m.type);
        if (!m.role.isEmpty()) o.insert(QStringLiteral("role"), m.role);
        if (!m.net.isEmpty()) o.insert(QStringLiteral("net"), m.net);
        if (!m.component.isEmpty()) o.insert(QStringLiteral("component"), m.component);
        if (!m.pad.isEmpty()) o.insert(QStringLiteral("pad"), m.pad);
        if (!m.layer.isEmpty()) o.insert(QStringLiteral("layer"), m.layer);
        if (!m.name.isEmpty()) o.insert(QStringLiteral("name"), m.name);
        if (m.bounds.isValid()) {
            o.insert(QStringLiteral("bounds"),
                     QJsonArray{double(m.bounds.min.x), double(m.bounds.min.y),
                                double(m.bounds.max.x), double(m.bounds.max.y)});
        }
        objects.append(o);
    }
    out.insert(QStringLiteral("ids"), ids);
    out.insert(QStringLiteral("objects"), objects);
    QJsonArray warnings;
    for (const QString& w : r.warnings)
        warnings.append(w);
    out.insert(QStringLiteral("warnings"), warnings);
    return out;
}

QString resultToText(const Result& r)
{
    if (!r.ok)
        return r.error.toString();
    QStringList lines;
    lines << QStringLiteral("%1 object(s) in %2").arg(r.matches.size()).arg(domainName(r.domain));
    for (const QString& w : r.warnings)
        lines << QStringLiteral("  warning: %1").arg(w);
    return lines.join(QLatin1Char('\n'));
}

void Session::remember(const QString& expression)
{
    if (expression.isEmpty())
        return;
    lastExpression = expression;
    history.removeAll(expression);
    history.append(expression);
    while (history.size() > 20)
        history.removeFirst();
}

} // namespace query
} // namespace viki
