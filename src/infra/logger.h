#pragma once

#include <QMutex>
#include <QString>

namespace mypin {

// 只记录诊断信息：时间、级别、模块、描述，禁止写入截图/剪贴板等内容。
class Logger
{
public:
    static Logger& instance();

    void init(const QString& directory);
    void write(const QString& level, const QString& message);

    static void info(const QString& message);
    static void warn(const QString& message);
    static void error(const QString& message);

private:
    Logger() = default;
    void rotateIfNeeded();

    QMutex m_mutex;
    QString m_filePath;
    bool m_ready = false;
};

} // namespace mypin
