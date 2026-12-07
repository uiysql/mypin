#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>

#include <memory>

class QMenu;
class QProgressDialog;
class QSystemTrayIcon;

namespace mypin {

struct OcrResult;
class ActionRegistry;
class Config;
class HotkeyManager;
class LongCaptureController;
class OcrService;
class OverlayWindow;
class PinManager;
class PinWindow;
class ScreenCaptureService;
class SettingsDialog;
class TaskScheduler;

// 应用编排层：会话、动作、快捷键、托盘、任务与设置的总装。
class Application : public QObject
{
    Q_OBJECT
public:
    explicit Application(QObject* parent = nullptr);
    ~Application() override;

    void start();

    // 无界面自检：抓屏、合成、原子保存、撤销重做与识别接口。
    static int runSelfTest();

private:
    void setupActions();
    void setupTray();
    void registerHotkeys();

    void requestCapture();
    void requestWindowCapture();
    void pinFromClipboard();

    void showSettings(bool helpTab = false);
    void saveImage(const QImage& image, bool quick, QWidget* parent = nullptr);
    QString defaultSavePath(const QImage& image) const;
    bool resolveTargetPath(QString* path, QWidget* parent, bool interactive);

    void handleCopy(const QImage& image);
    void handleOcr(const QImage& image);
    void handlePinOcr(PinWindow* pin);
    void handleLongCapture(const QImage& regionImage, const QRect& globalRect);
    void showPreview(const QImage& image, const QString& title);
    void notify(const QString& message);
    void quit();

    Config* m_config = nullptr;
    ScreenCaptureService* m_capture = nullptr;
    OcrService* m_ocr = nullptr;
    TaskScheduler* m_tasks = nullptr;
    HotkeyManager* m_hotkeys = nullptr;
    ActionRegistry* m_actions = nullptr;
    PinManager* m_pins = nullptr;
    QSystemTrayIcon* m_tray = nullptr;
    QMenu* m_trayMenu = nullptr;
    QPointer<OverlayWindow> m_overlay;
    LongCaptureController* m_long = nullptr;
    SettingsDialog* m_settingsDialog = nullptr;
    QProgressDialog* m_progress = nullptr;

    quint64 m_saveTask = 0;
    QString m_savePath;
    quint64 m_ocrTask = 0;
    std::shared_ptr<OcrResult> m_ocrResult;

    // 贴图自动 OCR：每个贴图一个独立任务，结果回传给对应 PinWindow。
    QHash<quint64, std::shared_ptr<OcrResult>> m_pinOcrResults;
    QHash<quint64, QPointer<PinWindow>> m_pinOcrPins;
};

} // namespace mypin
