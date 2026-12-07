#pragma once

#include <QAbstractNativeEventFilter>
#include <QHash>
#include <QKeySequence>
#include <QObject>

namespace mypin {

// 平台适配：系统级快捷键（RegisterHotKey），失败时返回具体原因。
class HotkeyManager : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT
public:
    explicit HotkeyManager(QObject* parent = nullptr);
    ~HotkeyManager() override;

    bool registerHotkey(int id, const QKeySequence& sequence, QString* error = nullptr);
    void unregisterHotkey(int id);
    void unregisterAll();

    bool nativeEventFilter(const QByteArray& eventType, void* message, long* result) override;

signals:
    void hotkeyPressed(int id);

private:
    QHash<int, QKeySequence> m_registered;
};

} // namespace mypin
