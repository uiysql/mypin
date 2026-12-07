#pragma once

#include <QImage>
#include <QObject>
#include <QRect>
#include <QVector>

class QLabel;
class QPushButton;
class QTimer;
class QWidget;

namespace mypin {

class Config;
class ScreenCaptureService;

// 长截图引擎：定时采集选区，匹配相邻帧重叠并增量拼接。
// 面向用户的手动滚动模式，避免向其他程序注入输入。
class LongCaptureController : public QObject
{
    Q_OBJECT
public:
    LongCaptureController(ScreenCaptureService* capture, Config* config, QObject* parent = nullptr);
    ~LongCaptureController() override;

    void start(const QRect& globalRect, const QImage& initialFrame);
    bool isRunning() const { return m_running; }

signals:
    void finished(const QImage& image);
    void cancelled();
    void message(const QString& text);

private:
    void onTick();
    int findOverlap(const QImage& frame) const;
    bool appendFrame(const QImage& frame, int overlap);
    void updateTail(const QImage& appendedPart);
    void updatePreview();
    void finish(bool userCancelled);
    void buildPanel();

    ScreenCaptureService* m_capture = nullptr;
    Config* m_config = nullptr;

    QRect m_region;
    QVector<QImage> m_parts;
    QImage m_tail;
    QVector<quint8> m_tailSignature;
    QImage m_previewCanvas;
    int m_totalHeight = 0;
    int m_maxHeight = 20000;
    int m_failures = 0;
    int m_interval = 220;
    QSize m_frameSize;

    QTimer* m_timer = nullptr;
    QWidget* m_panel = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_preview = nullptr;
    QPushButton* m_finishButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
    bool m_running = false;
    bool m_finishing = false;
};

} // namespace mypin
