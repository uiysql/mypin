#include "services/image_io_service.h"

#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QSaveFile>

namespace mypin {

namespace {

QString normalizedFormat(const QString& format)
{
    const QString lower = format.toLower();
    if (lower == QStringLiteral("jpg") || lower == QStringLiteral("jpeg"))
        return QStringLiteral("JPEG");
    if (lower == QStringLiteral("png"))
        return QStringLiteral("PNG");
    if (lower == QStringLiteral("bmp"))
        return QStringLiteral("BMP");
    if (lower == QStringLiteral("webp"))
        return QStringLiteral("WEBP");
    return lower.toUpper();
}

} // namespace

bool ImageIoService::saveAtomic(const QImage& image, const QString& path, const QString& format,
                                int quality, QString* error)
{
    if (image.isNull()) {
        if (error)
            *error = QStringLiteral("图像内容为空");
        return false;
    }
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("保存路径为空");
        return false;
    }

    QDir().mkpath(QFileInfo(path).absolutePath());

    // QSaveFile 先写临时文件再原子替换，避免产生半成品。
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        return false;
    }

    QImageWriter writer(&file, normalizedFormat(format).toLatin1());
    writer.setQuality(qBound(0, quality, 100));
    if (!writer.write(image)) {
        file.cancelWriting();
        if (error)
            *error = QStringLiteral("编码失败：%1").arg(writer.errorString());
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("写入磁盘失败：%1").arg(file.errorString());
        return false;
    }
    return true;
}

QString ImageIoService::resolveConflict(const QString& path, const QString& policy)
{
    if (policy != QStringLiteral("number"))
        return path;
    if (!QFileInfo::exists(path))
        return path;

    const QFileInfo info(path);
    const QString dir = info.absolutePath();
    const QString base = info.completeBaseName();
    const QString suffix = info.suffix();
    for (int index = 1; index < 100000; ++index) {
        const QString candidate = QStringLiteral("%1/%2-%3%4")
                                      .arg(dir, base)
                                      .arg(index)
                                      .arg(suffix.isEmpty() ? QString() : QLatin1Char('.') + suffix);
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
    return path;
}

QString ImageIoService::sanitizeFileName(const QString& name)
{
    QString result = name;
    static const QString invalid = QStringLiteral("\\/:*?\"<>|");
    for (QChar& ch : result) {
        if (invalid.contains(ch) || ch.unicode() < 32)
            ch = QLatin1Char('_');
    }
    result = result.trimmed();
    while (result.endsWith(QLatin1Char('.')))
        result.chop(1);
    if (result.size() > 120)
        result = result.left(120);
    if (result.isEmpty())
        result = QStringLiteral("MyPin");
    return result;
}

QString ImageIoService::expandPattern(const QString& pattern, const QDateTime& when, const QImage& image,
                                      const QString& windowTitle)
{
    QString name = pattern;
    const QDate date = when.date();
    const QTime time = when.time();

    name.replace(QStringLiteral("{date}"), date.toString(QStringLiteral("yyyyMMdd")));
    name.replace(QStringLiteral("{time}"), time.toString(QStringLiteral("HHmmss")));
    name.replace(QStringLiteral("{datetime}"),
                 date.toString(QStringLiteral("yyyyMMdd")) + QLatin1Char('_')
                     + time.toString(QStringLiteral("HHmmss")));
    name.replace(QStringLiteral("{yyyyMMdd}"), date.toString(QStringLiteral("yyyyMMdd")));
    name.replace(QStringLiteral("{HHmmss}"), time.toString(QStringLiteral("HHmmss")));
    name.replace(QStringLiteral("{width}"), QString::number(image.width()));
    name.replace(QStringLiteral("{height}"), QString::number(image.height()));
    name.replace(QStringLiteral("{size}"), QStringLiteral("%1x%2").arg(image.width()).arg(image.height()));
    name.replace(QStringLiteral("{title}"),
                 windowTitle.isEmpty() ? QStringLiteral("capture") : windowTitle);
    name.replace(QStringLiteral("{user}"), qEnvironmentVariable("USERNAME", QStringLiteral("user")));
    return sanitizeFileName(name);
}

QString ImageIoService::ensureExtension(const QString& path, const QString& format)
{
    if (QFileInfo(path).suffix().isEmpty())
        return path + QLatin1Char('.') + format.toLower();
    return path;
}

QString ImageIoService::formatFromPath(const QString& path)
{
    QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QStringLiteral("jpg") || suffix == QStringLiteral("jpeg"))
        return QStringLiteral("jpg");
    if (suffix == QStringLiteral("bmp"))
        return QStringLiteral("bmp");
    if (suffix == QStringLiteral("webp"))
        return QStringLiteral("webp");
    return QStringLiteral("png");
}

QString ImageIoService::fileFilter()
{
    return QStringLiteral("PNG 图片 (*.png);;JPEG 图片 (*.jpg *.jpeg);;BMP 图片 (*.bmp);;WebP 图片 (*.webp)");
}

QString ImageIoService::formatList()
{
    return QStringLiteral("png,jpg,bmp,webp");
}

} // namespace mypin
