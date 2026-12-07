#pragma once

#include <QDateTime>
#include <QImage>
#include <QString>

namespace mypin {

// 存储导出：命名规则、同名策略、原子写入。能力层不弹界面。
class ImageIoService
{
public:
    static bool saveAtomic(const QImage& image, const QString& path, const QString& format,
                           int quality, QString* error);

    // policy: overwrite / number / ask（ask 由界面先确认，服务按覆盖处理）
    static QString resolveConflict(const QString& path, const QString& policy);

    static QString sanitizeFileName(const QString& name);
    static QString expandPattern(const QString& pattern, const QDateTime& when, const QImage& image,
                                 const QString& windowTitle = QString());
    static QString ensureExtension(const QString& path, const QString& format);
    static QString formatFromPath(const QString& path);
    static QString fileFilter();
    static QString formatList();
};

} // namespace mypin
