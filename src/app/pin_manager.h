#pragma once

#include "ui/pin_window.h"

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

class QTimer;

namespace mypin {

class Config;

// 贴图工作区：管理贴图窗口的生命周期、批量操作与启动恢复。
class PinManager : public QObject
{
    Q_OBJECT
public:
    explicit PinManager(Config* config, QObject* parent = nullptr);
    ~PinManager() override;

    PinWindow* createPin(const QImage& image, const QPoint& topLeft = QPoint());
    int count() const;
    bool isEmpty() const { return count() == 0; }

    void hideAll();
    void showAll();
    void toggleVisibility();
    void setAllClickThrough(bool enabled);
    bool allClickThrough() const;
    void closeAll();

    void saveState();
    void saveStateNow();
    void restoreState();

signals:
    void countChanged(int count);
    void saveRequested(const QImage& image);
    void ocrRequested(const QImage& image);
    void pinCreated(PinWindow* pin);
    void message(const QString& text);

private:
    void attach(PinWindow* pin, bool showNow);
    void scheduleSave();
    void persist();
    QString statePath() const;
    QString newImagePath() const;

    Config* m_config = nullptr;
    QVector<QPointer<PinWindow>> m_pins;
    QTimer* m_saveTimer = nullptr;
};

} // namespace mypin
