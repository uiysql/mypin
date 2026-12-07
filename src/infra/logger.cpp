#include "infra/logger.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

namespace mypin {

Logger& Logger::instance()
{
    static Logger logger;
    return logger;
}

void Logger::init(const QString& directory)
{
    {
        QMutexLocker locker(&m_mutex);
        QDir().mkpath(directory);
        m_filePath = directory + QStringLiteral("/mypin.log");
        m_ready = true;
        rotateIfNeeded();
    }
    write(QStringLiteral("INFO"), QStringLiteral("logger started"));
}

void Logger::rotateIfNeeded()
{
    QFileInfo info(m_filePath);
    if (!info.exists() || info.size() < 2 * 1024 * 1024)
        return;
    const QString old = m_filePath + QStringLiteral(".old");
    QFile::remove(old);
    QFile::rename(m_filePath, old);
}

void Logger::write(const QString& level, const QString& message)
{
    QMutexLocker locker(&m_mutex);
    if (!m_ready)
        return;

    rotateIfNeeded();
    QFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return;

    QTextStream stream(&file);
    stream.setCodec("UTF-8");
    stream << QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
           << QStringLiteral(" [") << level << QStringLiteral("] ") << message << QLatin1Char('\n');
}

void Logger::info(const QString& message)
{
    instance().write(QStringLiteral("INFO"), message);
}

void Logger::warn(const QString& message)
{
    instance().write(QStringLiteral("WARN"), message);
}

void Logger::error(const QString& message)
{
    instance().write(QStringLiteral("ERROR"), message);
}

} // namespace mypin
