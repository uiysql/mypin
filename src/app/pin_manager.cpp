#include "app/pin_manager.h"

#include "infra/config.h"
#include "infra/logger.h"
#include "infra/paths.h"

#include <QCursor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScreen>
#include <QTimer>

namespace mypin {

PinManager::PinManager(Config* config, QObject* parent)
    : QObject(parent)
    , m_config(config)
{
    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(350);
    connect(m_saveTimer, &QTimer::timeout, this, &PinManager::persist);
}

PinManager::~PinManager()
{
    for (const auto& pin : m_pins) {
        if (pin) {
            pin->blockSignals(true);
        }
    }
}

QString PinManager::statePath() const
{
    return dataDir() + QStringLiteral("/pins.json");
}

QString PinManager::newImagePath() const
{
    const QString name = QStringLiteral("pin_%1_%2.png")
                             .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")))
                             .arg(m_pins.size());
    return pinImageDir() + QLatin1Char('/') + name;
}

PinWindow* PinManager::createPin(const QImage& image, const QPoint& topLeft)
{
    if (image.isNull())
        return nullptr;

    PinState state;
    state.opacity = m_config ? m_config->getDouble(cfg::kPinOpacity, 1.0) : 1.0;
    state.alwaysOnTop = m_config ? m_config->getBool(cfg::kPinOnTop, true) : true;
    state.clickThrough = m_config ? m_config->getBool(cfg::kPinClickThrough, false) : false;
    state.shadow = m_config ? m_config->getBool(cfg::kPinShadow, true) : true;

    // 超过屏幕时自动缩小，避免贴图一出现就超出可视范围。
    const qreal imageDpr = image.devicePixelRatio() > 0 ? image.devicePixelRatio() : 1.0;
    const QSize logicalSize(qRound(image.width() / imageDpr), qRound(image.height() / imageDpr));
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (screen) {
        const QRect available = screen->availableGeometry();
        const qreal fitScale = qMin(available.width() * 0.9 / qMax(1, logicalSize.width()),
                                    available.height() * 0.9 / qMax(1, logicalSize.height()));
        if (fitScale < 1.0)
            state.scale = qMax(0.1, fitScale);
    }

    const QSize targetSize(qMax(24, qRound(logicalSize.width() * state.scale)),
                           qMax(24, qRound(logicalSize.height() * state.scale)));
    QPoint position = topLeft;
    if (position.isNull()) {
        if (screen)
            position = screen->geometry().center() - QPoint(targetSize.width() / 2, targetSize.height() / 2);
        else
            position = QCursor::pos() - QPoint(targetSize.width() / 2, targetSize.height() / 2);
    }
    state.position = position;

    auto* pin = new PinWindow(image, state);
    const QString path = newImagePath();
    if (image.save(path, "PNG")) {
        pin->setCachePath(path);
        pin->markCacheSaved();  // 缓存已与图像一致，避免 persist 时重复整图编码
    }

    attach(pin, true);
    scheduleSave();
    emit countChanged(count());
    emit pinCreated(pin);
    Logger::info(QStringLiteral("pin created at %1,%2 scale %3").arg(position.x()).arg(position.y()).arg(state.scale));
    return pin;
}

void PinManager::attach(PinWindow* pin, bool showNow)
{
    if (!pin)
        return;
    m_pins.append(pin);

    connect(pin, &PinWindow::closed, this, [this, pin](PinWindow*) {
        for (int i = m_pins.size() - 1; i >= 0; --i) {
            if (m_pins.at(i).isNull() || m_pins.at(i).data() == pin)
                m_pins.removeAt(i);
        }
        pin->deleteLater();
        emit countChanged(count());
        scheduleSave();
    });
    connect(pin, &PinWindow::changed, this, [this](PinWindow*) { scheduleSave(); });
    connect(pin, &PinWindow::saveRequested, this, [this](PinWindow* item) {
        if (item)
            emit saveRequested(item->image());
    });
    connect(pin, &PinWindow::requestOcr, this, [this](const QImage& image) {
        if (!image.isNull())
            emit ocrRequested(image);
    });

    if (showNow)
        pin->show();
}

int PinManager::count() const
{
    int total = 0;
    for (const auto& pin : m_pins) {
        if (!pin.isNull())
            ++total;
    }
    return total;
}

void PinManager::hideAll()
{
    for (const auto& pin : m_pins) {
        if (pin)
            pin->hidePin();
    }
    scheduleSave();
}

void PinManager::showAll()
{
    for (const auto& pin : m_pins) {
        if (pin)
            pin->showPin();
    }
    scheduleSave();
}

void PinManager::toggleVisibility()
{
    bool anyVisible = false;
    for (const auto& pin : m_pins) {
        if (pin && pin->isVisible()) {
            anyVisible = true;
            break;
        }
    }
    if (anyVisible)
        hideAll();
    else
        showAll();
}

void PinManager::setAllClickThrough(bool enabled)
{
    for (const auto& pin : m_pins) {
        if (pin)
            pin->setClickThrough(enabled);
    }
    scheduleSave();
}

bool PinManager::allClickThrough() const
{
    if (count() == 0)
        return false;
    for (const auto& pin : m_pins) {
        if (pin && !pin->isClickThrough())
            return false;
    }
    return true;
}

void PinManager::closeAll()
{
    const QVector<QPointer<PinWindow>> pins = m_pins;
    for (const auto& pin : pins) {
        if (pin)
            pin->close();
    }
    scheduleSave();
}

void PinManager::saveState()
{
    scheduleSave();
}

void PinManager::saveStateNow()
{
    if (m_saveTimer)
        m_saveTimer->stop();
    persist();
}

void PinManager::scheduleSave()
{
    if (m_saveTimer)
        m_saveTimer->start();
}

void PinManager::persist()
{
    QJsonArray array;
    for (const auto& pin : m_pins) {
        if (pin.isNull())
            continue;

        QString path = pin->cachePath();
        if (path.isEmpty()) {
            path = newImagePath();
            pin->setCachePath(path);
        }
        // 只有图像内容真的变了（旋转/翻转/灰度）才重新编码缓存：
        // 整图 PNG 编码在主线程要做 100ms+，每次拖动都做会直接卡住界面。
        if (pin->cacheDirty() && !pin->image().isNull()) {
            if (pin->image().save(path, "PNG"))
                pin->markCacheSaved();
        }

        QJsonObject item;
        item.insert(QStringLiteral("image"), QFileInfo(path).fileName());
        const PinState state = pin->state();
        item.insert(QStringLiteral("x"), state.position.x());
        item.insert(QStringLiteral("y"), state.position.y());
        item.insert(QStringLiteral("scale"), state.scale);
        item.insert(QStringLiteral("opacity"), state.opacity);
        item.insert(QStringLiteral("alwaysOnTop"), state.alwaysOnTop);
        item.insert(QStringLiteral("clickThrough"), state.clickThrough);
        item.insert(QStringLiteral("shadow"), state.shadow);
        item.insert(QStringLiteral("visible"), pin->isVisible());
        array.append(item);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("pins"), array);

    QSaveFile file(statePath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        Logger::warn(QStringLiteral("cannot write pin state: %1").arg(file.errorString()));
        return;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit())
        Logger::warn(QStringLiteral("pin state commit failed: %1").arg(file.errorString()));
}

void PinManager::restoreState()
{
    QFile file(statePath());
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return;

    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        Logger::warn(QStringLiteral("pin state parse failed: %1").arg(error.errorString()));
        return;
    }

    const QJsonArray array = doc.object().value(QStringLiteral("pins")).toArray();
    for (const QJsonValue& value : array) {
        const QJsonObject item = value.toObject();
        QString filePath = item.value(QStringLiteral("image")).toString();
        if (filePath.isEmpty())
            continue;
        if (QFileInfo(filePath).isRelative())
            filePath = pinImageDir() + QLatin1Char('/') + filePath;

        QImage image(filePath);
        if (image.isNull())
            continue;

        PinState state;
        state.position = QPoint(item.value(QStringLiteral("x")).toInt(),
                                item.value(QStringLiteral("y")).toInt());
        state.scale = item.value(QStringLiteral("scale")).toDouble(1.0);
        state.opacity = item.value(QStringLiteral("opacity")).toDouble(1.0);
        state.alwaysOnTop = item.value(QStringLiteral("alwaysOnTop")).toBool(true);
        state.clickThrough = item.value(QStringLiteral("clickThrough")).toBool(false);
        state.shadow = item.value(QStringLiteral("shadow")).toBool(true);
        state.visible = item.value(QStringLiteral("visible")).toBool(true);

        auto* pin = new PinWindow(image, state);
        pin->setCachePath(filePath);
        attach(pin, state.visible);
    }

    emit countChanged(count());
    if (count() > 0)
        Logger::info(QStringLiteral("restored %1 pins").arg(count()));
}

} // namespace mypin
