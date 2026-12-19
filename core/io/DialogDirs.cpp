#include "io/DialogDirs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>

#include <algorithm>

namespace viki {

namespace {

QString folderOf(const QString& path)
{
    const QFileInfo info(path);
    if (info.isDir())
        return QDir::cleanPath(info.absoluteFilePath());
    const QString dir = info.absolutePath();
    return dir.isEmpty() ? QString() : QDir::cleanPath(dir);
}

QString cleanDir(const QString& path)
{
    if (path.isEmpty())
        return QString();
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

// A short, readable tail for non-volume places: the last two path components
// ("03_logiciel/vikicad"). Deep document / visited folders would otherwise
// elide the whole label in the sidebar; the full path stays in the tooltip
// and in the IPC `places[].path`.
QString tailLabel(const QString& path)
{
    const QString clean = QDir::cleanPath(path);
    const QStringList parts = clean.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() <= 2)
        return clean;
    return parts.at(parts.size() - 2) + QLatin1Char('/') + parts.last();
}

} // namespace

QString fileDialogKindKey(FileDialogKind kind)
{
    switch (kind) {
    case FileDialogKind::Open: return QStringLiteral("open");
    case FileDialogKind::ImportDxf: return QStringLiteral("import_dxf");
    case FileDialogKind::ImportEagle: return QStringLiteral("import_eagle");
    case FileDialogKind::GerberKit: return QStringLiteral("gerber_kit");
    case FileDialogKind::SaveAs: return QStringLiteral("save_as");
    case FileDialogKind::Export: return QStringLiteral("export");
    case FileDialogKind::InsertStep: return QStringLiteral("insert_step");
    case FileDialogKind::Companion: return QStringLiteral("companion");
    case FileDialogKind::TimelinePose: return QStringLiteral("timeline_pose");
    case FileDialogKind::TimelineAvatar: return QStringLiteral("timeline_avatar");
    case FileDialogKind::TimelineExport: return QStringLiteral("timeline_export");
    }
    return QStringLiteral("open");
}

bool fileDialogKindFromKey(const QString& key, FileDialogKind& out)
{
    static const FileDialogKind kAll[] = {
        FileDialogKind::Open, FileDialogKind::ImportDxf, FileDialogKind::ImportEagle,
        FileDialogKind::GerberKit, FileDialogKind::SaveAs, FileDialogKind::Export,
        FileDialogKind::InsertStep, FileDialogKind::Companion,
        FileDialogKind::TimelinePose, FileDialogKind::TimelineAvatar,
        FileDialogKind::TimelineExport};
    for (FileDialogKind k : kAll) {
        if (fileDialogKindKey(k) == key) {
            out = k;
            return true;
        }
    }
    return false;
}

QVector<DialogPlace> mountedDataVolumes()
{
    QVector<DialogPlace> out;
    const auto volumes = QStorageInfo::mountedVolumes();
    for (const QStorageInfo& v : volumes) {
        if (!v.isValid())
            continue;
        const QString path = QDir::cleanPath(v.rootPath());
        if (path != QLatin1String("/mnt") && !path.startsWith(QLatin1String("/mnt/")))
            continue;
        // QStorageInfo has no label() in Qt 6: displayName() returns the
        // filesystem label on Linux (measured: "LSB", "MODELS",
        // "Media_and_Games_SSD") and the mount path itself when the volume has
        // no label (ssd240-data) — fall back to the leaf name then.
        QString label = v.displayName().trimmed();
        if (label.isEmpty() || label == path || label.startsWith(QLatin1Char('/')))
            label = QFileInfo(path).fileName();
        DialogPlace place;
        place.path = path;
        place.label = QStringLiteral("%1 — %2").arg(label, path);
        place.role = QStringLiteral("volume");
        out.push_back(place);
    }
    std::sort(out.begin(), out.end(), [](const DialogPlace& a, const DialogPlace& b) {
        return a.path < b.path;
    });
    return out;
}

QVector<DialogPlace> buildDialogPlaces(const QVector<DialogPlace>& volumes,
                                       const QString& home,
                                       const QString& docDir,
                                       const QStringList& recentDirs)
{
    QVector<DialogPlace> out;
    QSet<QString> seen;
    auto add = [&](const QString& label, const QString& rawPath, const QString& role) {
        if (rawPath.isEmpty())
            return;
        const QString path = QDir::cleanPath(rawPath);
        if (!QFileInfo(path).isDir() || seen.contains(path))
            return;
        seen.insert(path);
        out.push_back(DialogPlace{label, path, role});
    };

    for (const DialogPlace& v : volumes) {
        const QString role = v.role.isEmpty() ? QStringLiteral("volume") : v.role;
        add(v.label.isEmpty() ? QStringLiteral("%1 — %2").arg(QFileInfo(v.path).fileName(), v.path)
                              : v.label,
            v.path, role);
    }
    const QString homeDir = home.isEmpty() ? QDir::homePath() : home;
    add(QStringLiteral("Accueil — %1").arg(QDir::cleanPath(homeDir)),
        homeDir, QStringLiteral("home"));
    if (!docDir.isEmpty()) {
        const QString cleanDoc = QDir::cleanPath(docDir);
        add(QStringLiteral("Document — %1").arg(tailLabel(cleanDoc)), cleanDoc,
            QStringLiteral("document"));
    }
    for (const QString& r : recentDirs) {
        const QString clean = QDir::cleanPath(r);
        add(QStringLiteral("Dernier dossier — %1").arg(tailLabel(clean)), clean,
            QStringLiteral("recent"));
    }
    return out;
}

DialogDirStore::DialogDirStore(const QString& path) : m_path(path) {}

QString DialogDirStore::defaultPath()
{
    const QByteArray env = qgetenv("VIKICAD_DIALOG_DIRS");
    if (!env.isEmpty())
        return QString::fromUtf8(env);
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/VikiCAD/dialogdirs.json");
}

bool DialogDirStore::load(QString* error)
{
    m_lastByKind.clear();
    m_recent.clear();
    const QString path = m_path.isEmpty() ? defaultPath() : m_path;
    QFile file(path);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (doc.isNull() || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("%1 is not a dialog-dirs JSON object").arg(path);
        return false;
    }
    const QJsonObject root = doc.object();
    const QJsonObject lastDirs = root.value(QStringLiteral("lastDirs")).toObject();
    for (auto it = lastDirs.begin(); it != lastDirs.end(); ++it) {
        const QString dir = it.value().toString().trimmed();
        if (!dir.isEmpty())
            m_lastByKind.insert(it.key(), QDir::cleanPath(dir));
    }
    const QJsonArray recent = root.value(QStringLiteral("recentDirs")).toArray();
    for (const QJsonValue& v : recent) {
        const QString dir = v.toString().trimmed();
        if (dir.isEmpty())
            continue;
        const QString clean = QDir::cleanPath(dir);
        if (!m_recent.contains(clean))
            m_recent.append(clean);
        if (m_recent.size() >= kMaxRecentDirs)
            break;
    }
    return true;
}

bool DialogDirStore::save(QString* error) const
{
    const QString path = m_path.isEmpty() ? defaultPath() : m_path;
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error)
            *error = QStringLiteral("cannot create %1").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("cannot write %1").arg(path);
        return false;
    }
    file.write(QJsonDocument(toJson()).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("cannot commit %1").arg(path);
        return false;
    }
    return true;
}

QString DialogDirStore::lastDir(FileDialogKind kind) const
{
    return lastDir(fileDialogKindKey(kind));
}

QString DialogDirStore::lastDir(const QString& kindKey) const
{
    return m_lastByKind.value(kindKey);
}

void DialogDirStore::remember(FileDialogKind kind, const QString& dir)
{
    remember(fileDialogKindKey(kind), dir);
}

void DialogDirStore::remember(const QString& kindKey, const QString& dir)
{
    const QString clean = cleanDir(dir);
    if (clean.isEmpty())
        return;
    if (!kindKey.isEmpty())
        m_lastByKind.insert(kindKey, clean);
    m_recent.removeAll(clean);
    m_recent.prepend(clean);
    while (m_recent.size() > kMaxRecentDirs)
        m_recent.removeLast();
}

QJsonObject DialogDirStore::toJson() const
{
    QJsonObject lastDirs;
    for (auto it = m_lastByKind.begin(); it != m_lastByKind.end(); ++it)
        lastDirs.insert(it.key(), it.value());
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("lastDirs"), lastDirs);
    root.insert(QStringLiteral("recentDirs"), QJsonArray::fromStringList(m_recent));
    return root;
}

QString resolveDialogStartDir(FileDialogKind kind,
                              const QString& docPath,
                              const RecentFiles& recent,
                              const DialogDirStore& store,
                              const QString& home)
{
    // (a) active document's folder
    if (!docPath.isEmpty()) {
        const QString dir = folderOf(docPath);
        if (!dir.isEmpty())
            return dir;
    }
    // (b) most recent EXISTING entry of recent.json
    for (const RecentEntry& e : recent.entries()) {
        if (!RecentFiles::pathExists(e.path))
            continue;
        const QString dir = folderOf(e.path);
        if (!dir.isEmpty())
            return dir;
    }
    // (c) remembered folder for this dialog kind, when it still exists
    const QString last = store.lastDir(kind);
    if (!last.isEmpty() && QFileInfo(last).isDir())
        return QDir::cleanPath(QFileInfo(last).absoluteFilePath());
    // (d) home — never the process cwd
    const QString homeDir = home.isEmpty() ? QDir::homePath() : home;
    return QDir::cleanPath(QFileInfo(homeDir).absoluteFilePath());
}

QJsonObject dialogStateJson(FileDialogKind kind,
                            const QString& docPath,
                            const RecentFiles& recent,
                            const DialogDirStore& store,
                            const QString& home)
{
    const QString homeDir = cleanDir(home.isEmpty() ? QDir::homePath() : home);
    QString docDir;
    if (!docPath.isEmpty())
        docDir = folderOf(docPath);
    QString recentDir;
    for (const RecentEntry& e : recent.entries()) {
        if (!RecentFiles::pathExists(e.path))
            continue;
        recentDir = folderOf(e.path);
        if (!recentDir.isEmpty())
            break;
    }
    const QStringList recentDirs = store.recentDirs();
    const QVector<DialogPlace> places =
        buildDialogPlaces(mountedDataVolumes(), homeDir, docDir, recentDirs);
    QJsonArray placesArray;
    for (const DialogPlace& p : places)
        placesArray.append(QJsonObject{{QStringLiteral("label"), p.label},
                                       {QStringLiteral("path"), p.path},
                                       {QStringLiteral("role"), p.role}});

    QJsonObject lastDirs;
    for (auto it = store.lastDirs().begin(); it != store.lastDirs().end(); ++it)
        lastDirs.insert(it.key(), it.value());

    QJsonObject out;
    out.insert(QStringLiteral("kind"), fileDialogKindKey(kind));
    out.insert(QStringLiteral("startDir"),
               resolveDialogStartDir(kind, docPath, recent, store, homeDir));
    out.insert(QStringLiteral("lastDir"), store.lastDir(kind));
    out.insert(QStringLiteral("docDir"), docDir);
    out.insert(QStringLiteral("recentDir"), recentDir);
    out.insert(QStringLiteral("recentDirs"), QJsonArray::fromStringList(recentDirs));
    out.insert(QStringLiteral("places"), placesArray);
    out.insert(QStringLiteral("lastDirs"), lastDirs);
    return out;
}

} // namespace viki
