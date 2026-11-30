#pragma once

#include <map>
#include <memory>
#include <vector>

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "geom/BBox2d.h"
#include "query/Mask.h"

// M4 — a real query language over the objects the kernel already models.
//
// Altium's PCB/SCH Filter is F12 + a Query Helper (F1 in 9.x): predicates
// combined with And/Or/Not, parentheses, and the combos Select / Deselect /
// Zoom / Mask. KiCad 9 has a selection filter by object TYPE and a textual
// Find — no query language at all (R1, docs/manques-altium-vs-kicad9-…, M4).
//
// WHAT IS ADDRESSABLE, and why this list is closed.
// The addressable universe is the DOCUMENT'S ENTITY TABLE. That is the only
// object the kernel models: schematic entities carrying `sch.*` tags (S1/S2)
// and board entities carrying `pcb.*` tags (S5), with net classes and design
// rules as one document-level model (S6). Nets, components and net classes are
// therefore NOT turned into invented rows here: they are reachable through the
// membership predicates (InNet / InNetClass / BelongsToComponent), which is
// exactly what Altium's own filters do — `InNet('GND')` selects the pads, the
// tracks and the vias that carry GND, it does not select "the net".
//
// WithinBoard is deliberately absent: the board OUTLINE is not a modelled
// object (the importer never writes a board-outline role), so a predicate with
// that name would be a guess. WithinRect is offered instead.
//
// The parser is a real one: a failure names the POSITION and the offending
// TOKEN, never a bare "syntax error" — a filter you cannot debug is not a
// filter (see the error cases in tests/test_query.cpp).
namespace viki {
namespace query {

// ---------------------------------------------------------------- diagnostics

// A parse or evaluation failure, in the terms a human can act on: where, what.
//   pos    byte offset in the expression (0-based; == text.size() at end)
//   token  the offending token text, or "<end of query>"
struct Diag {
    int pos = -1;
    QString token;
    QString message;
    // false for an EVALUATION failure (an unknown net class, a PCB predicate on
    // a schematic): the expression parses, it just cannot be answered.
    bool syntax = true;

    bool isError() const { return pos >= 0; }
    // "syntax error at 16: … (token: '<end of query>')" or, for an evaluation
    // failure, the message alone.
    QString toString() const;
};

// --------------------------------------------------------------------- domain

// Which object family the query addresses. Auto resolves from the document
// (any pcb.role tag → Pcb; any sch.role tag or a title block → Sch; else
// Generic, where only the shared predicates are allowed).
enum class Domain { Auto, Pcb, Sch, Generic };

QString domainName(Domain d);

// ----------------------------------------------------------------------- AST

struct Node;
using NodePtr = std::shared_ptr<Node>;

struct Node {
    enum class Kind { Predicate, And, Or, Not };
    Kind kind = Kind::Predicate;
    QString name;                // canonical predicate name, as catalogued
    int pos = -1;                // offset of the predicate's name, for messages
    QStringList args;            // string arguments, verbatim
    std::vector<double> numbers; // numeric arguments (WithinRect)
    std::vector<NodePtr> kids;   // And/Or: 2, Not: 1
};

struct Parsed {
    NodePtr root;
    Diag error;
    QString source; // the expression as typed (carried into Result::expression)
    bool ok() const { return !error.isError() && root != nullptr; }
};

// Parses one query. Case-insensitive keywords (And/Or/Not), single or double
// quoted strings with \' \" \\ escapes, numbers with a decimal point.
Parsed parse(const QString& text);

// ------------------------------------------------------------------ predicates

// The Query Helper's data: every predicate the engine understands, its arity
// and the domain it belongs to ("pcb", "sch" or "any").
struct PredicateInfo {
    QString name;
    int arity;       // required argument count (0 = a test, 4 = WithinRect)
    QString domain;  // "pcb" | "sch" | "any"
    QString help;    // one line, shown by QUERY PREDICATES and in errors
};

const std::vector<PredicateInfo>& predicateCatalogue();
const PredicateInfo* predicateInfo(const QString& name); // case-insensitive, aliases resolved

// --------------------------------------------------------------------- result

// One matched object, flattened to what a caller can check: identity, the tags
// the model already carries, and the box. No derived numbers are invented.
struct Match {
    EntityId id = kInvalidEntityId;
    QString type;      // Entity::typeName() — "polyline", "insert", "text", …
    QString role;      // pcb.role / sch.role
    QString net;       // pcb.net
    QString component; // pcb.comp / sch.comp
    QString pad;       // pcb.pad
    QString layer;     // layer NAME (not the number)
    QString name;      // label / designator text when the object carries one
    BBox2d bounds;
};

struct Result {
    bool ok = true;
    Diag error;            // set when ok == false
    Domain domain = Domain::Pcb;
    QString expression;    // as typed
    std::vector<Match> matches;
    // Things a user must be told rather than silently getting 0 hits: an
    // unknown net, an unknown layer, a class that is not a net class.
    QStringList warnings;
};

// Runs a parsed query over `doc`. `scope`, when non-null, restricts the
// universe to those entities — this is what makes queries COMPOSABLE (the
// result of one feeds the next).
Result run(const Document& doc, const Parsed& parsed, Domain domain,
           const std::vector<EntityId>* scope = nullptr);

// {"expression","domain","count","ids":[…],"objects":[{…}],"warnings":[…]}
QJsonObject resultToJson(const Result& r);

// "12 object(s) in pcb" / the failure line. Never says "syntax error" alone.
QString resultToText(const Result& r);

// ---------------------------------------------------------- session (per run)

// Favourites and history are SESSION state (Altium keeps them in the workspace,
// not in the document). The document may additionally carry SAVED queries —
// Document::savedQueries() — written by QUERY SAVE.
struct Session {
    QStringList history;                 // most recent last, capped
    std::map<QString, QString> favourites; // name -> expression
    QString lastExpression;

    void remember(const QString& expression);
};

// Shared with the GUI so the mask and the history survive every command.
struct QueryUiState {
    MaskState mask;
    Session session;
};

} // namespace query
} // namespace viki
