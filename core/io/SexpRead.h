#pragma once

#include <QString>

#include <vector>

// THE KI-CAD S-EXPRESSION READER — one parser, two readers.
//
// KiCad's project formats (`.kicad_sch`, `.kicad_mod`, `.kicad_sym`) are the
// same grammar: a tree of lists whose head is a keyword, with atoms and quoted
// strings as the leaves. This file is that grammar and nothing else — it has no
// opinion about schematics or footprints, so io/KicadSchIo.cpp and
// io/kicad/KicadModIo.cpp cannot drift into two slightly different readers of
// the same syntax (which is exactly how one of them starts accepting a file the
// other refuses).
//
// It was extracted from io/KicadSchIo.cpp when the footprint reader was written
// (card LIB-4): the code is the same code, moved, and the schematic reader now
// calls it instead of keeping a private copy.
namespace viki {
namespace sexp {

struct Node {
    QString tok;            // atom text, or the head keyword of a list
    std::vector<Node> kids; // list members, head excluded
    bool m_list = false;

    bool atom() const { return !m_list; }
    int count() const { return int(kids.size()); }

    // The first child list whose head is `key`.
    const Node* child(const char* key) const
    {
        for (const Node& k : kids)
            if (k.m_list && k.tok == QLatin1String(key))
                return &k;
        return nullptr;
    }
    // Every child list whose head is `key`, in file order.
    std::vector<const Node*> all(const char* key) const
    {
        std::vector<const Node*> out;
        for (const Node& k : kids)
            if (k.m_list && k.tok == QLatin1String(key))
                out.push_back(&k);
        return out;
    }
    // The positional members, by index — KiCad writes many facts as bare
    // atoms (`(at 1.5 -2 90)`, `(layer F.Cu)`), not as named children.
    const Node* at(int i) const
    {
        return (i >= 0 && i < int(kids.size())) ? &kids[size_t(i)] : nullptr;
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

// Parses ONE top-level list. On failure `error` states what broke and `byte`
// (optional) where, so a caller can name the byte offset of a malformed file
// instead of saying "cannot read".
bool parse(const QString& text, Node& out, QString* error, int* byte = nullptr);

} // namespace sexp
} // namespace viki
