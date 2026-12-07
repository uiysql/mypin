#pragma once

#include <QKeySequence>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>

namespace mypin {

struct Action
{
    QString id;
    QString name;
    QString group;
    QKeySequence defaultShortcut;
    std::function<void()> handler;
};

// 动作注册表：功能通过动作注册与触发，而不是写死在某个窗口里。
class ActionRegistry : public QObject
{
    Q_OBJECT
public:
    explicit ActionRegistry(QObject* parent = nullptr);

    void add(const Action& action);
    bool contains(const QString& id) const;
    bool trigger(const QString& id);
    Action action(const QString& id) const;
    QVector<Action> actions() const { return m_actions; }

signals:
    void triggered(const QString& id);

private:
    QVector<Action> m_actions;
};

namespace action_ids {
inline const QString kCapture = QStringLiteral("capture");
inline const QString kCaptureWindow = QStringLiteral("captureWindow");
inline const QString kPinClipboard = QStringLiteral("pinClipboard");
inline const QString kTogglePins = QStringLiteral("togglePins");
inline const QString kToggleClickThrough = QStringLiteral("toggleClickThrough");
inline const QString kCloseAllPins = QStringLiteral("closeAllPins");
inline const QString kSettings = QStringLiteral("settings");
inline const QString kHelp = QStringLiteral("help");
inline const QString kQuit = QStringLiteral("quit");
} // namespace action_ids

} // namespace mypin
