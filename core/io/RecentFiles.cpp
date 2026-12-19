#include "io/RecentFiles.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace viki {

namespace {

QString isoFromMs(qint64 ms)
{
    return QDateTime::fromMSecsSinceEpoch(ms, Qt::UTC)
        .toString(Qt::ISODate);
}

qint64 msFromIso(const QString& s)
{
    return QDateTime::fromString(s, Qt::ISODate).toMSecsSinceEpoch();
}

// A store written by a future version may keep extra keys; ignore them. Missing
// or ill-typed values degrade to empty/0, never to a fabricated path.
RecentEntry entryFromJson(const QJsonValue& v)
{
    RecentEntry e;
    const QJsonObject o = v.toObject();
    e.path = o.value(QStringLiteral("path")).toString();
    e.count = o.value(QStringLiteral("count")).toInt(0);
    e.lastUsedMs = msFromIso(o.value(QStringLiteral("lastUsed")).toString());
    return e;
}

QJsonObject entryToJson(const RecentEntry& e)
{
    return QJsonObject{
        {QStringLiteral("path"), e.path},
        {QStringLiteral("count"), e.count},
        {QStringLiteral("lastUsed"), isoFromMs(e.lastUsedMs)},
        {QStringLiteral("exists"), RecentFiles::pathExists(e.path)},
    };
}

} // namespace

RecentFiles::RecentFiles(const QString& path) : m_path(path) {}

QString RecentFiles::defaultPath()
{
    const QByteArray env = qgetenv("VIKICAD_RECENT");
    if (!env.isEmpty())
        return QString::fromUtf8(env);
    // GenericConfigLocation (NOT AppConfigLocation): the CLI's application name
    // is "vikicad-cli" while the GUI's is "VikiCAD", so AppConfigLocation would
    // give the two front ends two different recent.json files. Keymap.cpp:840
    // documents the same trap — share one config directory, like keymap.json.
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/VikiCAD/recent.json");
}

bool RecentFiles::load(QString* error)
{
    m_entries.clear();
    const QString path = m_path.isEmpty() ? defaultPath() : m_path;
    QFile file(path);
    if (!file.exists())
        return true; // nothing written yet = empty store, not an error
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (doc.isNull() || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("%1 is not a recent-files JSON object").arg(path);
        return false;
    }
    const QJsonArray arr = doc.object().value(QStringLiteral("entries")).toArray();
    for (const QJsonValue& v : arr) {
        RecentEntry e = entryFromJson(v);
        if (e.path.isEmpty())
            continue;
        // A corrupted negative / absurd count would poison the "frequent" sort;
        // clamp to a sane non-negative value.
        if (e.count < 0)
            e.count = 0;
        // A dead path is KEPT (never silently removed) — Lex sees what vanished.
        m_entries.push_back(e);
    }
    // The file is nominally ordered, but a hand-edited one may not be: restore
    // the contract (lastUsed DESC) so `entries()` is deterministic.
    std::stable_sort(m_entries.begin(), m_entries.end(),
                     [](const RecentEntry& a, const RecentEntry& b) {
                         return a.lastUsedMs > b.lastUsedMs;
                     });
    // Bound on load too: a hand-grown file must not survive as an unbounded
    // list (card: "reste bornée (15)").
    if (int(m_entries.size()) > kMaxEntries)
        m_entries.resize(kMaxEntries);
    return true;
}

bool RecentFiles::save(QString* error) const
{
    const QString path = m_path.isEmpty() ? defaultPath() : m_path;
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error)
            *error = QStringLiteral("cannot create %1").arg(info.absolutePath());
        return false;
    }
    QJsonArray arr;
    for (const RecentEntry& e : m_entries)
        arr.append(entryToJson(e));
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("entries"), arr);
    // QSaveFile writes to a sibling temp and renames atomically: a crash
    // mid-write never leaves a half file that `load()` would call corrupt.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("cannot write %1").arg(path);
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("cannot commit %1").arg(path);
        return false;
    }
    return true;
}

void RecentFiles::touch(const QString& path)
{
    if (path.isEmpty())
        return;
    const QString abs = QFileInfo(path).absoluteFilePath();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // Monotonic stamp: two opens inside the same millisecond must still be
    // ORDERED, otherwise the "most recent first" contract is a coin flip. Keep
    // lastUsed strictly greater than the current front.
    qint64 stamp = now;
    if (!m_entries.empty() && stamp <= m_entries.front().lastUsedMs)
        stamp = m_entries.front().lastUsedMs + 1;

    auto it = std::find_if(m_entries.begin(), m_entries.end(),
                           [&abs](const RecentEntry& e) { return e.path == abs; });
    if (it == m_entries.end()) {
        RecentEntry e;
        e.path = abs;
        e.count = 1;
        e.lastUsedMs = stamp;
        m_entries.insert(m_entries.begin(), e);
    } else {
        RecentEntry e = *it;
        e.count += 1;
        e.lastUsedMs = stamp;
        m_entries.erase(it);
        m_entries.insert(m_entries.begin(), e);
    }
    if (int(m_entries.size()) > kMaxEntries)
        m_entries.resize(kMaxEntries);
}

void RecentFiles::clear()
{
    m_entries.clear();
}

int RecentFiles::forgetMatching(const QString& substring)
{
    if (substring.isEmpty())
        return 0;
    const std::size_t before = m_entries.size();
    m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(),
                                   [&substring](const RecentEntry& e) {
                                       return e.path.contains(substring);
                                   }),
                    m_entries.end());
    return int(before - m_entries.size());
}

std::vector<RecentEntry> RecentFiles::frequent(int limit) const
{
    std::vector<RecentEntry> out = m_entries;
    std::stable_sort(out.begin(), out.end(),
                     [](const RecentEntry& a, const RecentEntry& b) {
                         if (a.count != b.count)
                             return a.count > b.count;
                         return a.lastUsedMs > b.lastUsedMs;
                     });
    if (limit > 0 && int(out.size()) > limit)
        out.resize(limit);
    return out;
}

bool RecentFiles::pathExists(const QString& path)
{
    if (path.isEmpty())
        return false;
    // A Gerber kit is a DIRECTORY opened as one document; a dead directory is
    // just as "introuvable" as a dead file.
    const QFileInfo info(path);
    return info.exists() && (info.isFile() || info.isDir());
}

QJsonObject RecentFiles::toJson() const
{
    QJsonArray arr;
    for (const RecentEntry& e : m_entries)
        arr.append(entryToJson(e));
    QJsonObject o;
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("count"), int(m_entries.size()));
    o.insert(QStringLiteral("max"), kMaxEntries);
    o.insert(QStringLiteral("entries"), arr);
    return o;
}

} // namespace viki
