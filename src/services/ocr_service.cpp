#include "services/ocr_service.h"

namespace mypin {

namespace {

// 内置占位提供方：接口与流程已就绪，但本版本不捆绑识别模型。
// 通过 OcrService::addProvider 注册真实提供方后即可无缝启用。
class UnavailableProvider : public OcrProvider
{
public:
    QString id() const override { return QStringLiteral("none"); }
    QString displayName() const override { return QStringLiteral("未配置识别服务"); }
    bool isAvailable() const override { return false; }
    QString unavailableReason() const override
    {
        return QStringLiteral("当前版本未捆绑本地识别模型。识别流程、任务队列与结果界面已就绪，"
                              "可通过扩展机制注册 OcrProvider（文字/表格/公式/二维码）后启用。");
    }
    OcrResult recognize(const QImage&, const QString&) override
    {
        OcrResult result;
        result.provider = id();
        result.error = unavailableReason();
        return result;
    }
};

} // namespace

OcrService::OcrService()
{
    addProvider(std::make_unique<UnavailableProvider>());
    m_activeId = QStringLiteral("none");
}

void OcrService::addProvider(std::unique_ptr<OcrProvider> provider)
{
    if (!provider)
        return;
    const QString id = provider->id();
    for (int i = 0; i < m_providers.size(); ++i) {
        if (m_providers.at(i)->id() == id) {
            m_providers[i] = std::move(provider);
            return;
        }
    }
    if (m_activeId.isEmpty())
        m_activeId = id;
    m_providers.push_back(std::move(provider));
}

void OcrService::setActiveProvider(const QString& id)
{
    for (const auto& provider : m_providers) {
        if (provider->id() == id) {
            m_activeId = id;
            return;
        }
    }
}

QStringList OcrService::providerIds() const
{
    QStringList ids;
    for (const auto& provider : m_providers)
        ids.append(provider->id());
    return ids;
}

QString OcrService::providerName(const QString& id) const
{
    for (const auto& provider : m_providers) {
        if (provider->id() == id)
            return provider->displayName();
    }
    return QString();
}

QString OcrService::activeProviderName() const
{
    for (const auto& provider : m_providers) {
        if (provider->id() == m_activeId)
            return provider->displayName();
    }
    return QStringLiteral("未配置识别服务");
}

bool OcrService::isAvailable() const
{
    for (const auto& provider : m_providers) {
        if (provider->id() == m_activeId)
            return provider->isAvailable();
    }
    return false;
}

QString OcrService::statusText() const
{
    for (const auto& provider : m_providers) {
        if (provider->id() == m_activeId)
            return provider->isAvailable() ? provider->displayName() : provider->unavailableReason();
    }
    return QStringLiteral("未配置识别服务");
}

QString OcrService::firstAvailableProviderId() const
{
    for (const auto& provider : m_providers)
        if (provider->isAvailable())
            return provider->id();
    return QString();
}

QString OcrService::providerUnavailableReason(const QString& id) const
{
    for (const auto& provider : m_providers)
        if (provider->id() == id)
            return provider->unavailableReason();
    return QStringLiteral("未注册该识别引擎");
}

QStringList OcrService::activeLanguages() const
{
    for (const auto& provider : m_providers) {
        if (provider->id() == m_activeId)
            return provider->languages();
    }
    return QStringList();
}

OcrResult OcrService::recognize(const QImage& image, const QString& language)
{
    for (const auto& provider : m_providers) {
        if (provider->id() == m_activeId) {
            if (!provider->isAvailable()) {
                OcrResult result;
                result.provider = provider->id();
                result.error = provider->unavailableReason();
                return result;
            }
            return provider->recognize(image, language);
        }
    }
    OcrResult result;
    result.error = QStringLiteral("未找到可用的识别提供方");
    return result;
}

} // namespace mypin
