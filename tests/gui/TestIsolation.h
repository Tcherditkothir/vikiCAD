#pragma once

// OUVRIR-FICHIER (t_a27ebb22) — every GUI test binary that opens a document
// must keep its writes OUT of the user's ~/.config/VikiCAD:
//   * VIKICAD_RECENT      -> private recent.json
//   * VIKICAD_DIALOG_DIRS -> private dialogdirs.json
//   * VIKICAD_SOCKET      -> private socket (if the test has not set one)
// Values already set by the harness win (a test that needs a specific path
// sets it before calling this).

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>

namespace vikitest {

inline void isolateConfigStores(const QString& tag)
{
    static QTemporaryDir dir;
    const QString root = dir.isValid() ? dir.path()
                                       : QDir::tempPath() + QLatin1Char('/') + tag;
    QDir().mkpath(root);
    if (qEnvironmentVariableIsEmpty("VIKICAD_RECENT"))
        qputenv("VIKICAD_RECENT", (root + QStringLiteral("/recent.json")).toLocal8Bit());
    if (qEnvironmentVariableIsEmpty("VIKICAD_DIALOG_DIRS"))
        qputenv("VIKICAD_DIALOG_DIRS",
                (root + QStringLiteral("/dialogdirs.json")).toLocal8Bit());
    if (qEnvironmentVariableIsEmpty("VIKICAD_SOCKET"))
        qputenv("VIKICAD_SOCKET",
                (tag + QLatin1Char('-') + QString::number(QCoreApplication::applicationPid()))
                    .toLocal8Bit());
}

} // namespace vikitest
