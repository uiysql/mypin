#include "infra/paths.h"

#include <QDir>
#include <QStandardPaths>

namespace mypin {

QString ensureDir(const QString& path)
{
    if (path.isEmpty())
        return path;
    QDir dir(path);
    if (!dir.exists())
        dir.mkpath(QStringLiteral("."));
    return path;
}

QString dataDir()
{
    static QString path;
    if (path.isEmpty()) {
        QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (base.isEmpty())
            base = QDir::homePath() + QStringLiteral("/.mypin");
        path = ensureDir(base + QStringLiteral("/MyPin"));
    }
    return path;
}

QString cacheDir()
{
    static QString path;
    if (path.isEmpty()) {
        QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
        if (base.isEmpty())
            base = QDir::homePath() + QStringLiteral("/.cache");
        path = ensureDir(base + QStringLiteral("/MyPin"));
    }
    return path;
}

QString logDir()
{
    static QString path;
    if (path.isEmpty())
        path = ensureDir(dataDir() + QStringLiteral("/logs"));
    return path;
}

QString pinImageDir()
{
    static QString path;
    if (path.isEmpty())
        path = ensureDir(cacheDir() + QStringLiteral("/pins"));
    return path;
}

QString tempDir()
{
    static QString path;
    if (path.isEmpty())
        path = ensureDir(cacheDir() + QStringLiteral("/tmp"));
    return path;
}

} // namespace mypin
