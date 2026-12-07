#pragma once

#include "services/ocr_service.h"

#include <QMutex>
#include <QStringList>

namespace mypin {

// 基于 Windows 10/11 内置 OCR（Windows.Media.Ocr）的本地识别提供方。
// 通过 PowerShell 桥接调用 WinRT 接口，无需联网、无需额外模型文件。
class WindowsOcrProvider : public OcrProvider
{
public:
    WindowsOcrProvider() = default;

    QString id() const override { return QStringLiteral("windows"); }
    QString displayName() const override { return QStringLiteral("Windows 内置 OCR（中英文增强）"); }
    bool isAvailable() const override;
    QString unavailableReason() const override;
    QStringList languages() const override;
    OcrResult recognize(const QImage& image, const QString& language) override;

private:
    void ensureProbe() const;
    QString resolveLanguage(const QString& requested) const;

    mutable QMutex m_mutex;
    mutable bool m_probed = false;
    mutable bool m_available = false;
    mutable QString m_reason;
    mutable QStringList m_languages;
    mutable int m_maxDimension = 10000;
};

} // namespace mypin
