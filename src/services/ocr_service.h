#pragma once

#include <QImage>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <vector>

namespace mypin {

// 单个识别文字块：text + 在输入图像中的位置（物理像素坐标，未除 dpr）。
struct OcrWord
{
    QString text;
    QRect boundingBox;   // 基于识别输入图像的物理像素坐标
    // 可选的文字分段：一段连续文字（词）的矩形。用于贴图高亮时跳过字段中间的空白，
    // 为空表示整块 boundingBox 都是文字。
    QVector<QRect> segments;
};

struct OcrResult
{
    bool success = false;
    QString text;
    QString error;
    QString provider;
    QVector<OcrWord> words;   // 结构化文字块（提供方支持时填充）
};

// 识别扩展点：文字/表格/公式/二维码提供方可替换或新增。
class OcrProvider
{
public:
    virtual ~OcrProvider() = default;
    virtual QString id() const = 0;
    virtual QString displayName() const = 0;
    virtual bool isAvailable() const = 0;
    virtual QString unavailableReason() const { return QString(); }
    // 提供方已安装的语言标签，用于设置界面展示。
    virtual QStringList languages() const { return QStringList(); }
    virtual OcrResult recognize(const QImage& image, const QString& language) = 0;
};

// 识别服务：管理提供方，核心流程只依赖该接口。
class OcrService
{
public:
    OcrService();

    void addProvider(std::unique_ptr<OcrProvider> provider);
    void setActiveProvider(const QString& id);
    QString activeProviderId() const { return m_activeId; }
    QStringList providerIds() const;
    QString providerName(const QString& id) const;
    QString activeProviderName() const;
    bool isAvailable() const;
    QString statusText() const;
    QString firstAvailableProviderId() const;
    QString providerUnavailableReason(const QString& id) const;
    QStringList activeLanguages() const;

    OcrResult recognize(const QImage& image, const QString& language);

private:
    std::vector<std::unique_ptr<OcrProvider>> m_providers;
    QString m_activeId;
};

} // namespace mypin
