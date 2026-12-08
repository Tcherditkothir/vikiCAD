#include "CommandProcessor.h"

namespace viki {

CommandProcessor::CommandProcessor(CommandContext& ctx)
    : m_ctx(ctx)
{
}

void CommandProcessor::registerCommand(CommandFactory factory, const QStringList& aliases)
{
    const auto probe = factory();
    const QString canonical = QString::fromLatin1(probe->name()).toUpper();
    m_registry[canonical] = factory;
    m_canonical[canonical] = canonical;
    for (const QString& alias : aliases) {
        m_registry[alias.toUpper()] = factory;
        m_canonical[alias.toUpper()] = canonical;
    }
}

QString CommandProcessor::resolveName(const QString& typed, QString* errorOut) const
{
    const QString name = typed.toUpper();
    if (m_registry.count(name))
        return m_canonical.at(name);
    // Unique-prefix resolution: gather every key the text prefixes, deduped
    // by CANONICAL name (RECT + RECTANGLE + REC are one command, so "RE C T"
    // prefixes of any of them never conflict with each other).
    QStringList candidates;
    for (const auto& [key, canonical] : m_canonical) {
        if (!key.startsWith(name))
            continue;
        if (!candidates.contains(canonical))
            candidates.push_back(canonical);
    }
    if (candidates.size() == 1)
        return candidates.front();
    if (errorOut) {
        if (candidates.isEmpty()) {
            *errorOut = QStringLiteral("unknown command: %1").arg(name);
        } else {
            candidates.sort();
            *errorOut = QStringLiteral(
                            "ambiguous command %1 — matches %2 (type more letters)")
                            .arg(name, candidates.join(QStringLiteral(", ")));
        }
    }
    return {};
}

CommandProcessor::Result CommandProcessor::submit(const QString& line, bool strict)
{
    m_strict = strict;
    QStringList tokens = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);

    if (!m_active) {
        if (tokens.isEmpty())
            return {};
        QString resolveError;
        const QString name = resolveName(tokens.takeFirst(), &resolveError);
        if (name.isEmpty())
            return {false, resolveError, false, {}};
        const auto it = m_registry.find(name);
        // A fresh command replaces any transient result overlay (MINDIST...).
        m_ctx.clearOverlay();
        m_active = it->second();
        m_pendingTokens = tokens;
        m_cancelPrompt.clear();
        m_cancelCommand.clear();
        const size_t messagesBefore = m_ctx.messages().size();
        Result r = drive(m_active->start(m_ctx));
        if (!r.ok || !r.pending)
            return guardSilentCancellation(r, messagesBefore);
        r = feedPendingTokens();
        if (r.ok && r.pending && strict) {
            // Implicit Finishes let repeating/optional stages terminate
            // (LINE points, LEADER text, MIRROR's Y/N default...).
            for (int i = 0; i < 3 && r.ok && r.pending; ++i)
                r = provideInput(InputValue::makeFinish());
            if (r.ok && r.pending) {
                cancelActive();
                return {false, QStringLiteral("incomplete input for command %1").arg(name),
                        false, {}};
            }
        }
        return guardSilentCancellation(r, messagesBefore);
    }

    // A command is active: the line is input for it.
    const size_t messagesBefore = m_ctx.messages().size();
    if (tokens.isEmpty()) {
        Result r = provideInput(InputValue::makeFinish());
        return guardSilentCancellation(r, messagesBefore);
    }
    m_pendingTokens << tokens;
    Result r = feedPendingTokens();
    return guardSilentCancellation(r, messagesBefore);
}

// A command that CANCELLED itself while leaving not one message is the silent
// trap of issue #12: `SWEEP 1 2` (one line, two selection stages) replied
// {"ok":true,...} with nothing built and nothing said, and the caller could
// not tell it from success. Only STRICT mode is guarded — an interactive
// Escape must stay silent — and a command that explained itself (ctx.info)
// is left alone, since its cancellation was its own verdict.
CommandProcessor::Result
CommandProcessor::guardSilentCancellation(const Result& r, size_t messagesBefore)
{
    if (!m_strict || m_cancelCommand.isEmpty())
        return r;
    if (m_ctx.messages().size() != messagesBefore)
        return r;
    const QString where = m_cancelPrompt.isEmpty()
                              ? QStringLiteral("no prompt")
                              : QStringLiteral("waiting at \"%1\"").arg(m_cancelPrompt);
    return {false,
            QStringLiteral(
                "%1 cancelled itself with nothing done and no explanation (%2). "
                "If one line fed it two selection stages at once, give each "
                "stage its own line — a .vks script (AGENT.md §2 rule 5).")
                .arg(m_cancelCommand, where),
            false,
            {}};
}

CommandProcessor::Result CommandProcessor::provideInput(const InputValue& value)
{
    if (!m_active)
        return {false, QStringLiteral("no active command"), false, {}};
    return drive(m_active->onInput(m_ctx, value));
}

CommandProcessor::Result CommandProcessor::drive(Step step)
{
    m_repushPending = false;
    switch (step.state) {
    case Step::State::Done:
        m_repushPending = step.repush;
        m_cancelPrompt.clear();
        m_cancelCommand.clear();
        finishCommand(false);
        return {};
    case Step::State::Cancelled:
        // A named refusal is an ERROR, not a silent cancellation: keep the
        // command's own reason for the caller (CLI error, IPC error, GUI
        // "! ..." line). Ordinary cancellation still feeds issue #12's guard.
        m_cancelPrompt = m_currentRequest.prompt;
        m_cancelCommand = m_active ? QLatin1String(m_active->name()) : QString();
        finishCommand(true);
        if (!step.refusal.isEmpty()) {
            // The command explained itself: its reason IS the result. Do not
            // let guardSilentCancellation replace it with the generic wording.
            m_cancelPrompt.clear();
            m_cancelCommand.clear();
            return {false, step.refusal, false, {}};
        }
        return {true, {}, false, {}};
    case Step::State::Continue:
        m_cancelPrompt.clear();
        m_cancelCommand.clear();
        m_currentRequest = step.request;
        return {true, {}, true, step.request.prompt};
    }
    return {};
}

CommandProcessor::Result CommandProcessor::feedPendingTokens()
{
    Result r{true, {}, true, m_currentRequest.prompt};
    while (m_active && !m_pendingTokens.isEmpty()) {
        QString error;
        // Text consumes the whole remaining line.
        if (m_currentRequest.kind == InputKind::Text) {
            const QString joined = m_pendingTokens.join(QLatin1Char(' '));
            m_pendingTokens.clear();
            r = provideInput(InputValue::makeText(joined));
            continue;
        }
        // EntitySet consumes every remaining numeric token in one gulp.
        if (m_currentRequest.kind == InputKind::EntitySet) {
            std::vector<EntityId> ids;
            while (!m_pendingTokens.isEmpty()) {
                bool ok = false;
                const qlonglong id = m_pendingTokens.first().toLongLong(&ok);
                if (!ok)
                    break;
                ids.push_back(id);
                m_pendingTokens.removeFirst();
            }
            if (ids.empty()) {
                // Name the pending command and its prompt: the gulp found a
                // non-id token, which almost always means the PREVIOUS
                // command is still waiting and swallowed this line's verb
                // (issue #2: a bare "expected entity ids" gave no context).
                return {false,
                        QStringLiteral(
                            "expected entity ids for command %1 (waiting at "
                            "\"%2\") — put the ids on their own line, or a "
                            "blank line before the next command")
                            .arg(m_active ? QLatin1String(m_active->name())
                                          : QStringLiteral("?"),
                                 m_currentRequest.prompt),
                        false,
                        {}};
            }
            r = provideInput(InputValue::makeEntitySet(std::move(ids)));
            continue;
        }
        const QString token = m_pendingTokens.takeFirst();
        const auto value = parseToken(token, error);
        if (!value) {
            cancelActive();
            return {false, error, false, {}};
        }
        // Snapshot BEFORE feeding: finishCommand clears m_pendingTokens.
        const QStringList rest = m_pendingTokens;
        r = provideInput(*value);
        if (m_repushPending) {
            // The command finished WITHOUT consuming `token` (an optional
            // stage ended on a foreign keyword): the token plus everything
            // after it form a new command line — .scr semantics. This is
            // what makes 'WORKPLANE XZ' + 'RECT ...' run the RECT instead
            // of silently dropping it.
            m_repushPending = false;
            QStringList line;
            line << token << rest;
            return submit(line.join(QLatin1Char(' ')), m_strict);
        }
        if (!r.ok || !r.pending)
            break;
    }
    return r;
}

std::optional<InputValue> CommandProcessor::parseToken(const QString& token, QString& error)
{
    switch (m_currentRequest.kind) {
    case InputKind::Point: {
        const auto p = parsePointToken(token, m_ctx.lastPoint(), m_ctx.unitFactor());
        if (p)
            return InputValue::makePoint(*p);
        // Direct distance entry: a bare number goes that far from lastPoint
        // toward the pointer (GUI supplies the direction hint).
        if (const auto len = parseLengthToken(token, m_ctx.unitFactor())) {
            Vec2d dir;
            if (m_ctx.pointerDirection(dir))
                return InputValue::makePoint(m_ctx.lastPoint() + dir * *len);
        }
        // Keyword tokens at a point prompt (PLINE C, CIRCLE 2P, ARC CE):
        // letters and digits with at least one letter.
        bool keyword = !token.isEmpty();
        bool hasLetter = false;
        for (const QChar c : token) {
            keyword = keyword && c.isLetterOrNumber();
            hasLetter = hasLetter || c.isLetter();
        }
        if (keyword && hasLetter)
            return InputValue::makeKeyword(token.toUpper());
        error = QStringLiteral("invalid point: %1").arg(token);
        return std::nullopt;
    }
    case InputKind::Distance: {
        if (const auto n = parseLengthToken(token, m_ctx.unitFactor()))
            return InputValue::makeNumber(*n);
        const auto p = parsePointToken(token, m_ctx.lastPoint(), m_ctx.unitFactor());
        if (p)
            return InputValue::makeNumber(p->distanceTo(m_ctx.lastPoint()));
        // Option keywords are valid at a distance prompt (CIRCLE ... D).
        bool letters = !token.isEmpty();
        for (const QChar c : token)
            letters = letters && c.isLetter();
        if (letters)
            return InputValue::makeKeyword(token.toUpper());
        error = QStringLiteral("invalid distance: %1").arg(token);
        return std::nullopt;
    }
    case InputKind::Number: {
        bool ok = false;
        const double n = token.toDouble(&ok);
        if (ok)
            return InputValue::makeNumber(n);
        // A point is acceptable where a number is asked (angle/factor by point).
        if (const auto p = parsePointToken(token, m_ctx.lastPoint(), m_ctx.unitFactor()))
            return InputValue::makePoint(*p);
        error = QStringLiteral("invalid number: %1").arg(token);
        return std::nullopt;
    }
    case InputKind::Keyword:
        return InputValue::makeKeyword(token.toUpper());
    case InputKind::Text:
        return InputValue::makeText(token);
    case InputKind::EntitySet:
        // Handled wholesale in feedPendingTokens.
        error = QStringLiteral("internal: EntitySet token");
        return std::nullopt;
    }
    error = QStringLiteral("unhandled input kind");
    return std::nullopt;
}

void CommandProcessor::cancelActive()
{
    if (!m_active)
        return;
    // The command gets a chance to unwind a multi-step gesture (PCB-C2) BEFORE the
    // processor rolls back the open transaction.
    m_active->onCancel(m_ctx);
    finishCommand(true);
}

QStringList CommandProcessor::commandNames() const
{
    QStringList names;
    names.reserve(int(m_registry.size()));
    for (const auto& [name, factory] : m_registry) {
        (void)factory;
        names.push_back(name);
    }
    names.sort();
    return names;
}

QStringList CommandProcessor::completionEntries() const
{
    QStringList entries;
    entries.reserve(int(m_canonical.size()));
    for (const auto& [key, canonical] : m_canonical)
        entries.push_back(key == canonical
                              ? key
                              : QStringLiteral("%1 → %2").arg(key, canonical));
    entries.sort();
    return entries;
}

void CommandProcessor::finishCommand(bool cancelled)
{
    // Safety net: a command must not leak an open transaction.
    if (m_ctx.doc().inTransaction()) {
        if (cancelled)
            m_ctx.doc().rollbackTransaction();
        else
            m_ctx.doc().commitTransaction();
    }
    m_active.reset();
    m_pendingTokens.clear();
    m_currentRequest = {};
}

} // namespace viki
