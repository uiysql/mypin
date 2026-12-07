#pragma once

#include <QJsonObject>
#include <QObject>
#include <QVariant>

class QTimer;

namespace mypin {

// 配置模型：集中默认值、版本号与迁移逻辑，业务模块只通过键访问。
class Config : public QObject
{
    Q_OBJECT
public:
    explicit Config(QObject* parent = nullptr);

    void load();
    void save();

    QString filePath() const { return m_path; }

    QVariant get(const QString& key, const QVariant& defaultValue = QVariant()) const;
    QString getString(const QString& key, const QString& defaultValue = QString()) const;
    int getInt(const QString& key, int defaultValue = 0) const;
    bool getBool(const QString& key, bool defaultValue = false) const;
    double getDouble(const QString& key, double defaultValue = 0.0) const;

    void set(const QString& key, const QVariant& value);
    void resetGroup(const QString& prefix);

signals:
    void changed(const QString& key);

private:
    void ensureDefaults();
    void applyMigrations();
    bool containsKey(const QString& key) const;
    QJsonValue valueAt(const QString& key) const;
    void setAt(const QString& key, const QJsonValue& value);

    QJsonObject m_root;
    QString m_path;
    QTimer* m_saveTimer = nullptr;
    bool m_loaded = false;
};

namespace cfg {
inline const QString kVersion = QStringLiteral("version");
inline const QString kTheme = QStringLiteral("general/theme");
inline const QString kStartWithSystem = QStringLiteral("general/startWithSystem");
inline const QString kSingleInstance = QStringLiteral("general/singleInstance");
inline const QString kSmartSelection = QStringLiteral("capture/smartSelection");
inline const QString kMagnifier = QStringLiteral("capture/magnifier");
inline const QString kHandles = QStringLiteral("capture/handles");
inline const QString kCopyAndClose = QStringLiteral("capture/copyAndClose");
inline const QString kSaveDir = QStringLiteral("save/directory");
inline const QString kSaveFormat = QStringLiteral("save/format");
inline const QString kJpegQuality = QStringLiteral("save/jpegQuality");
inline const QString kNamePattern = QStringLiteral("save/namePattern");
inline const QString kConflict = QStringLiteral("save/conflict");
inline const QString kQuickSave = QStringLiteral("save/quickSave");
inline const QString kAutoSave = QStringLiteral("save/autoSave");
inline const QString kPinOpacity = QStringLiteral("pins/defaultOpacity");
inline const QString kPinOnTop = QStringLiteral("pins/alwaysOnTop");
inline const QString kPinClickThrough = QStringLiteral("pins/clickThrough");
inline const QString kPinShadow = QStringLiteral("pins/shadow");
inline const QString kPinRestore = QStringLiteral("pins/restoreOnStartup");
inline const QString kPinShowTitle = QStringLiteral("pins/showTitle");
inline const QString kHotkeyCapture = QStringLiteral("hotkey/capture");
inline const QString kHotkeyPinClipboard = QStringLiteral("hotkey/pinClipboard");
inline const QString kHotkeyTogglePins = QStringLiteral("hotkey/togglePins");
inline const QString kHotkeyToggleClickThrough = QStringLiteral("hotkey/toggleClickThrough");
inline const QString kLongInterval = QStringLiteral("longCapture/interval");
inline const QString kLongMaxHeight = QStringLiteral("longCapture/maxHeight");
inline const QString kOcrProvider = QStringLiteral("ocr/provider");
inline const QString kOcrLanguage = QStringLiteral("ocr/language");
} // namespace cfg

} // namespace mypin
