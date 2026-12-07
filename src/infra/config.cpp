#include "infra/config.h"

#include "infra/logger.h"
#include "infra/paths.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>

#include <functional>

namespace mypin {

namespace {

using DefaultList = QList<QPair<QString, QVariant>>;

const DefaultList& defaultEntries()
{
    static const DefaultList entries = {
        {cfg::kVersion, 1},
        {cfg::kTheme, QStringLiteral("system")},
        {cfg::kStartWithSystem, false},
        {cfg::kSingleInstance, true},
        {cfg::kSmartSelection, true},
        {cfg::kMagnifier, true},
        {cfg::kHandles, 8},
        {cfg::kCopyAndClose, true},
        {cfg::kSaveDir, QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + QStringLiteral("/MyPin")},
        {cfg::kSaveFormat, QStringLiteral("png")},
        {cfg::kJpegQuality, 92},
        {cfg::kNamePattern, QStringLiteral("MyPin_{yyyyMMdd}_{HHmmss}")},
        {cfg::kConflict, QStringLiteral("number")}, // overwrite / number / ask
        {cfg::kQuickSave, false},
        {cfg::kAutoSave, false},
        {cfg::kPinOpacity, 1.0},
        {cfg::kPinOnTop, true},
        {cfg::kPinClickThrough, false},
        {cfg::kPinRestore, true},
        {cfg::kPinShowTitle, true},
        {cfg::kHotkeyCapture, QStringLiteral("F1")},
        {cfg::kHotkeyPinClipboard, QStringLiteral("F3")},
        {cfg::kHotkeyTogglePins, QStringLiteral("F4")},
        {cfg::kHotkeyToggleClickThrough, QStringLiteral("F6")},
        {cfg::kLongInterval, 220},
        {cfg::kLongMaxHeight, 20000},
        {cfg::kOcrProvider, QStringLiteral("rapidocr")},
        {cfg::kOcrLanguage, QStringLiteral("zh")},
    };
    return entries;
}

QStringList splitKey(const QString& key)
{
    return key.split(QLatin1Char('.'), Qt::SkipEmptyParts);
}

} // namespace

Config::Config(QObject* parent)
    : QObject(parent)
    , m_path(dataDir() + QStringLiteral("/config.json"))
{
    m_saveTimer = new QTimer(this);
    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(400);
    connect(m_saveTimer, &QTimer::timeout, this, &Config::save);
}

void Config::load()
{
    const bool existed = QFile::exists(m_path);
    QFile file(m_path);
    if (existed && file.open(QIODevice::ReadOnly)) {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error == QJsonParseError::NoError && doc.isObject())
            m_root = doc.object();
        else
            Logger::warn(QStringLiteral("config parse failed: %1").arg(error.errorString()));
    }

    applyMigrations();
    ensureDefaults();
    m_loaded = true;
    if (!existed)
        save();
}

void Config::applyMigrations()
{
    int version = m_root.value(QStringLiteral("version")).toInt(0);
    if (version <= 0) {
        // 旧版本配置没有 version 字段，视为第 1 版，缺失字段由默认值补齐。
        version = 1;
        m_root[QStringLiteral("version")] = version;
    }
    if (version < 2) {
        // v1→v2：默认 OCR 引擎从 windows 切换到 rapidocr。仅迁移旧默认值
        // windows / 空值，且只执行一次；用户之后手动改回 windows 不再被覆盖。
        const QString current = m_root.value(cfg::kOcrProvider).toString();
        if (current.isEmpty() || current == QStringLiteral("windows"))
            m_root[cfg::kOcrProvider] = QStringLiteral("rapidocr");
        version = 2;
        m_root[QStringLiteral("version")] = version;
    }

    // 空值兜底为 rapidocr。
    if (m_root.value(cfg::kOcrProvider).toString().isEmpty())
        m_root[cfg::kOcrProvider] = QStringLiteral("rapidocr");
}

void Config::ensureDefaults()
{
    for (const auto& entry : defaultEntries()) {
        if (!containsKey(entry.first))
            setAt(entry.first, QJsonValue::fromVariant(entry.second));
    }
}

void Config::save()
{
    if (!m_loaded)
        return;

    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        Logger::error(QStringLiteral("cannot open config for writing: %1").arg(file.errorString()));
        return;
    }
    file.write(QJsonDocument(m_root).toJson(QJsonDocument::Indented));
    if (!file.commit())
        Logger::error(QStringLiteral("config commit failed: %1").arg(file.errorString()));
}

QVariant Config::get(const QString& key, const QVariant& defaultValue) const
{
    const QJsonValue value = valueAt(key);
    if (value.isUndefined() || value.isNull())
        return defaultValue;
    return value.toVariant();
}

QString Config::getString(const QString& key, const QString& defaultValue) const
{
    return get(key, defaultValue).toString();
}

int Config::getInt(const QString& key, int defaultValue) const
{
    return get(key, defaultValue).toInt();
}

bool Config::getBool(const QString& key, bool defaultValue) const
{
    return get(key, defaultValue).toBool();
}

double Config::getDouble(const QString& key, double defaultValue) const
{
    return get(key, defaultValue).toDouble();
}

void Config::set(const QString& key, const QVariant& value)
{
    const QVariant old = get(key);
    setAt(key, QJsonValue::fromVariant(value));
    if (old != get(key))
        emit changed(key);
    if (m_saveTimer)
        m_saveTimer->start();
}

void Config::resetGroup(const QString& prefix)
{
    if (prefix.isEmpty())
        return;

    const QStringList parts = splitKey(prefix);
    std::function<void(QJsonObject&, int)> removeAt = [&](QJsonObject& object, int index) {
        if (index >= parts.size())
            return;
        if (index == parts.size() - 1) {
            object.remove(parts.at(index));
            return;
        }
        if (!object.contains(parts.at(index)))
            return;
        QJsonObject child = object.value(parts.at(index)).toObject();
        removeAt(child, index + 1);
        object.insert(parts.at(index), child);
    };
    removeAt(m_root, 0);

    for (const auto& entry : defaultEntries()) {
        if (entry.first.startsWith(prefix + QLatin1Char('/')))
            setAt(entry.first, QJsonValue::fromVariant(entry.second));
    }

    emit changed(prefix);
    if (m_saveTimer)
        m_saveTimer->start();
}

bool Config::containsKey(const QString& key) const
{
    const QStringList parts = splitKey(key);
    QJsonValue current = m_root;
    for (const QString& part : parts) {
        if (!current.isObject())
            return false;
        const QJsonObject object = current.toObject();
        if (!object.contains(part))
            return false;
        current = object.value(part);
    }
    return true;
}

QJsonValue Config::valueAt(const QString& key) const
{
    const QStringList parts = splitKey(key);
    QJsonValue current = m_root;
    for (const QString& part : parts) {
        if (!current.isObject())
            return QJsonValue(QJsonValue::Undefined);
        const QJsonObject object = current.toObject();
        if (!object.contains(part))
            return QJsonValue(QJsonValue::Undefined);
        current = object.value(part);
    }
    return current;
}

void Config::setAt(const QString& key, const QJsonValue& value)
{
    const QStringList parts = splitKey(key);
    if (parts.isEmpty())
        return;

    std::function<void(QJsonObject&, int)> insert = [&](QJsonObject& object, int index) {
        if (index == parts.size() - 1) {
            object.insert(parts.at(index), value);
            return;
        }
        QJsonObject child = object.value(parts.at(index)).toObject();
        insert(child, index + 1);
        object.insert(parts.at(index), child);
    };
    insert(m_root, 0);
}

} // namespace mypin
