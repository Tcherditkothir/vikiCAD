#include "FileDialog.h"

#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHash>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPushButton>
#include <QShortcut>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTreeView>
#include <QUrl>
#include <QVariant>
#include <QHeaderView>

namespace viki {

namespace {

// QUrlModel's UrlRole in Qt's QFileDialog sidebar (qsidebar_p.h) is
// Qt::UserRole + 1 — measured on Qt 6.10: role 257 carries the QUrl and role
// 258 the "bookmark enabled" flag; DisplayRole is just the folder's basename.
constexpr int kSidebarUrlRole = Qt::UserRole + 1;

QString folderOfPath(const QString& path)
{
    if (path.isEmpty())
        return QString();
    const QFileInfo info(path);
    if (info.isDir())
        return QDir::cleanPath(info.absoluteFilePath());
    const QString dir = info.absolutePath();
    return dir.isEmpty() ? QString() : QDir::cleanPath(dir);
}

// Paints each sidebar row with the readable place label ("LSB — /mnt/ssd120")
// while leaving Qt's own QUrlModel, selection model and click plumbing intact
// (replacing the model broke navigation: QSidebar keeps its own selection
// connection — measured).
class PlaceItemDelegate : public QStyledItemDelegate {
public:
    explicit PlaceItemDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

    QHash<QString, QString> labels; // folder path -> readable label
    QHash<QString, QString> roles;  // folder path -> volume|home|document|recent

    static QIcon iconForRole(QStyle* style, const QString& role, const QIcon& fallback)
    {
        if (!style)
            return fallback;
        QStyle::StandardPixmap sp = QStyle::SP_DirIcon;
        if (role == QLatin1String("volume"))
            sp = QStyle::SP_DriveHDIcon;
        else if (role == QLatin1String("home"))
            sp = QStyle::SP_DirHomeIcon;
        else if (role == QLatin1String("recent"))
            sp = QStyle::SP_DirOpenIcon;
        else if (role == QLatin1String("document"))
            sp = QStyle::SP_DirLinkIcon;
        const QIcon icon = style->standardIcon(sp);
        if (!icon.isNull() && !icon.pixmap(16, 16).isNull())
            return icon;
        return fallback;
    }

    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        const QString path =
            index.data(kSidebarUrlRole).toUrl().toLocalFile();
        const auto it = labels.constFind(path);
        if (it != labels.constEnd())
            option->text = it.value();
        option->icon = iconForRole(QApplication::style(),
                                   roles.value(path), option->icon);
        option->decorationSize = QSize(16, 16);
    }

    QSize sizeHint(const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const QFontMetrics fm(opt.font);
        int width = fm.horizontalAdvance(opt.text) + 16 /*icon*/ + 6 + 26 /*margins*/;
        QSize size = QStyledItemDelegate::sizeHint(opt, index);
        size.setWidth(qMax(size.width(), width));
        size.setHeight(qMax(size.height(), 26));
        return size;
    }
};

} // namespace

void focusFileDialogPathEntry(QFileDialog& dialog)
{
    auto* edit = dialog.findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
    if (!edit)
        return;
    edit->setText(dialog.directory().absolutePath() + QLatin1Char('/'));
    edit->setFocus(Qt::ShortcutFocusReason);
    edit->selectAll();
}

QString setupFileDialog(QFileDialog& dialog, const FileDialogRequest& request,
                        const RecentFiles& recent, const DialogDirStore& store,
                        const QString& docPath, const QString& home)
{
    // Never the native KDE/KIO dialog: coredump 3246119 (job KIO killed under a
    // modal raised from the picker's loop). The app attribute is already set;
    // this is the per-dialog guarantee.
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);

    switch (request.mode) {
    case FileDialogRequest::Mode::OpenFile:
        dialog.setAcceptMode(QFileDialog::AcceptOpen);
        dialog.setFileMode(QFileDialog::ExistingFile);
        break;
    case FileDialogRequest::Mode::OpenFiles:
        dialog.setAcceptMode(QFileDialog::AcceptOpen);
        dialog.setFileMode(QFileDialog::ExistingFiles);
        break;
    case FileDialogRequest::Mode::SaveFile:
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setFileMode(QFileDialog::AnyFile);
        break;
    case FileDialogRequest::Mode::Directory:
        dialog.setAcceptMode(QFileDialog::AcceptOpen);
        dialog.setFileMode(QFileDialog::Directory);
        dialog.setOption(QFileDialog::ShowDirsOnly, true);
        break;
    }
    if (!request.title.isEmpty())
        dialog.setWindowTitle(request.title);
    if (!request.filters.isEmpty())
        dialog.setNameFilters(request.filters.split(QStringLiteral(";;")));
    if (!request.selectedFilter.isEmpty())
        dialog.selectNameFilter(request.selectedFilter);

    // The start folder: doc > most recent existing recent.json entry > last
    // accepted folder for this kind > $HOME. Never the cwd.
    const QString startDir =
        resolveDialogStartDir(request.kind, docPath, recent, store, home);

    // Sidebar PLACES, readable labels: volumes under /mnt, home, the active
    // document folder and the last visited folders.
    const QString docDir = folderOfPath(docPath);
    const QVector<DialogPlace> places =
        buildDialogPlaces(mountedDataVolumes(), home.isEmpty() ? QDir::homePath() : home,
                          docDir, store.recentDirs());
    QList<QUrl> urls;
    QHash<QString, QString> labels;
    QHash<QString, QString> roles;
    for (const DialogPlace& p : places) {
        if (p.path.isEmpty())
            continue;
        if (!QFileInfo(p.path).isDir())
            continue;
        const QUrl url = QUrl::fromLocalFile(p.path);
        if (urls.contains(url))
            continue;
        urls.append(url);
        labels.insert(p.path, p.label);
        roles.insert(p.path, p.role);
    }
    if (!urls.isEmpty())
        dialog.setSidebarUrls(urls);

    if (auto* sidebar = dialog.findChild<QListView*>(QStringLiteral("sidebar"))) {
        auto* delegate = new PlaceItemDelegate(sidebar);
        delegate->labels = labels;
        delegate->roles = roles;
        sidebar->setItemDelegate(delegate);
        sidebar->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // QSidebar::sizeHint() only measures row 0; size the pane to the widest
        // readable place so "Media_and_Games_SSD — /mnt/models489" is not cut.
        const QFontMetrics fm(sidebar->font());
        int width = 0;
        for (const DialogPlace& p : places)
            width = qMax(width, fm.horizontalAdvance(p.label) + 16 + 6 + 26);
        sidebar->setMinimumWidth(qBound(170, width, 360));
    }

    dialog.setDirectory(startDir);
    if (!request.initialFileName.isEmpty())
        dialog.selectFile(request.initialFileName);

    // Readable file list: give the Name column room and let the last column
    // (Date Modified) stretch to the remaining width instead of clipping its
    // header and its dates.
    if (auto* tree = dialog.findChild<QTreeView*>(QStringLiteral("treeView"))) {
        tree->setColumnWidth(0, 300);
        tree->setColumnWidth(1, 90);
        tree->setColumnWidth(2, 120);
        if (tree->header())
            tree->header()->setStretchLastSection(true);
    }

    // "Aller au chemin… (Ctrl+L)" — visible affordance + chord, both focusing
    // the path entry pre-filled with the current folder.
    auto* grid = dialog.findChild<QGridLayout*>(QStringLiteral("gridLayout"));
    if (grid && dialog.findChild<QPushButton*>(QStringLiteral("gotoPathButton")) == nullptr) {
        auto* go = new QPushButton(QStringLiteral("Aller au chemin… (Ctrl+L)"), &dialog);
        go->setObjectName(QStringLiteral("gotoPathButton"));
        go->setToolTip(QStringLiteral(
            "Saisir un dossier ou un fichier au clavier (Ctrl+L)"));
        // QGridLayout has no insertRow in Qt 6: append the row after the
        // "Files of type" row (same column span as the path entry).
        grid->addWidget(go, grid->rowCount(), 0, 1, 2);
        QObject::connect(go, &QPushButton::clicked, &dialog,
                         [&dialog] { focusFileDialogPathEntry(dialog); });
    }
    if (dialog.findChild<QShortcut*>(QStringLiteral("gotoPathShortcut")) == nullptr) {
        auto* sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+L")), &dialog);
        sc->setObjectName(QStringLiteral("gotoPathShortcut"));
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(sc, &QShortcut::activated, &dialog,
                         [&dialog] { focusFileDialogPathEntry(dialog); });
    }
    if (dialog.width() < 1020 || dialog.height() < 640)
        dialog.resize(qMax(dialog.width(), 1020), qMax(dialog.height(), 640));
    return startDir;
}

QStringList runFileDialog(QWidget* parent, FileDialogRequest& request,
                          const RecentFiles& recent, DialogDirStore& store,
                          const QString& docPath, const QString& home)
{
    QFileDialog dialog(parent);
    setupFileDialog(dialog, request, recent, store, docPath, home);
    if (dialog.exec() != QDialog::Accepted)
        return {};
    if (!dialog.selectedNameFilter().isEmpty())
        request.selectedFilter = dialog.selectedNameFilter();
    const QStringList selected = dialog.selectedFiles();
    QString folder;
    if (request.mode == FileDialogRequest::Mode::Directory) {
        if (!selected.isEmpty())
            folder = selected.first();
    } else if (!selected.isEmpty() && !selected.first().isEmpty()) {
        folder = folderOfPath(selected.first());
    }
    if (folder.isEmpty())
        folder = dialog.directory().absolutePath();
    QString error;
    store.remember(request.kind, folder);
    store.save(&error); // best effort: a failed preference write never cancels the pick
    return selected;
}

QStringList fileDialogSidebarLabels(QFileDialog& dialog)
{
    QStringList out;
    auto* sidebar = dialog.findChild<QListView*>(QStringLiteral("sidebar"));
    if (!sidebar || !sidebar->model())
        return out;
    auto* placeDelegate = dynamic_cast<PlaceItemDelegate*>(sidebar->itemDelegate());
    auto* model = sidebar->model();
    for (int row = 0; row < model->rowCount(); ++row) {
        const QModelIndex index = model->index(row, 0);
        const QString path = index.data(kSidebarUrlRole).toUrl().toLocalFile();
        QString label = placeDelegate ? placeDelegate->labels.value(path) : QString();
        if (label.isEmpty())
            label = index.data(Qt::DisplayRole).toString();
        out.append(label);
    }
    return out;
}

} // namespace viki
