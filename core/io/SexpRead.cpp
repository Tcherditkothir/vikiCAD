#include "SexpRead.h"

namespace viki {
namespace sexp {
namespace {

// A tiny reader, not a grammar: KiCad's format is a tree of lists of atoms.
// Quoted strings are unescaped on the way in, because every consumer wants the
// text, not its spelling. Comments (`;` to end of line) are skipped, as KiCad's
// own parser does.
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

} // namespace

bool parse(const QString& text, Node& out, QString* error, int* byte)
{
    Reader reader(text);
    if (!reader.parse(out)) {
        if (error)
            *error = reader.error();
        if (byte)
            *byte = reader.position();
        return false;
    }
    if (error)
        error->clear();
    if (byte)
        *byte = 0;
    return true;
}

} // namespace sexp
} // namespace viki
