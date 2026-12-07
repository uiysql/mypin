#pragma once

#include <QImage>
#include <QRect>
#include <QString>
#include <QVector>

class QScreen;

namespace mypin {

struct ScreenInfo
{
    QString name;
    QRect geometry; // Qt 逻辑坐标
    qreal dpr = 1.0;
};

struct CaptureSnapshot
{
    QImage canvas;          // 虚拟桌面合成图（逻辑坐标尺寸）
    QRect virtualGeometry;  // 虚拟桌面逻辑坐标
    QVector<ScreenInfo> screens;

    bool isValid() const { return !canvas.isNull() && !virtualGeometry.isEmpty(); }
};

// 能力服务：抓取全部屏幕 / 指定区域，支持多屏与混合缩放。
class ScreenCaptureService
{
public:
    CaptureSnapshot captureAll() const;
    QImage captureRect(const QRect& globalRect) const;

private:
    static QImage grabScreenImage(QScreen* screen);
};

} // namespace mypin
