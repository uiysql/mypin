#include "services/screen_capture_service.h"

#include "infra/logger.h"
#include "platform/screen_mapper.h"

#include <QGuiApplication>
#include <QPainter>
#include <QPixmap>
#include <QScreen>

namespace mypin {

QImage ScreenCaptureService::grabScreenImage(QScreen* screen)
{
    if (!screen)
        return QImage();

    const QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull())
        return QImage();

    // 保留原生像素分辨率；复位 devicePixelRatio，坐标换算由调用方处理。
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(1.0);
    return image;
}

CaptureSnapshot ScreenCaptureService::captureAll() const
{
    CaptureSnapshot snapshot;
    ScreenMapper::instance().refresh();

    const auto screens = QGuiApplication::screens();
    qreal maxDpr = 1.0;
    for (QScreen* screen : screens) {
        ScreenInfo info;
        info.name = screen->name();
        info.geometry = screen->geometry();
        info.dpr = screen->devicePixelRatio();
        maxDpr = qMax(maxDpr, info.dpr);
        snapshot.virtualGeometry = snapshot.virtualGeometry.united(info.geometry);
        snapshot.screens.append(info);
    }

    if (snapshot.virtualGeometry.isEmpty()) {
        Logger::error(QStringLiteral("capture failed: no screens"));
        return snapshot;
    }

    // ---- 第一阶段：抓各屏原生物理像素图 ----
    QVector<QImage> shots;
    QRect pixelBounds;
    for (QScreen* screen : screens) {
        const QImage image = grabScreenImage(screen);
        shots.append(image);
        if (image.isNull()) {
            Logger::warn(QStringLiteral("capture failed for screen %1").arg(screen->name()));
            continue;
        }
        // 用该屏自己的 DPR 把逻辑坐标换算成物理像素偏移，
        // 混合 DPI 下不能用统一 max DPR 偏移，否则副屏位置会错。
        const qreal screenDpr = screen->devicePixelRatio() > 0 ? screen->devicePixelRatio() : 1.0;
        const QPoint devicePos(
            qRound((screen->geometry().x() - snapshot.virtualGeometry.x()) * screenDpr),
            qRound((screen->geometry().y() - snapshot.virtualGeometry.y()) * screenDpr));
        pixelBounds = pixelBounds.united(QRect(devicePos, image.size()));
    }

    // ---- 第二阶段：合成 canvas（DPR = max DPR） ----
    QSize pixelSize = pixelBounds.size();
    if (pixelSize.isEmpty()) {
        pixelSize = QSize(qRound(snapshot.virtualGeometry.width() * maxDpr),
                          qRound(snapshot.virtualGeometry.height() * maxDpr));
    }
    snapshot.canvas = QImage(pixelSize, QImage::Format_ARGB32_Premultiplied);
    snapshot.canvas.setDevicePixelRatio(maxDpr);
    snapshot.canvas.fill(QColor(24, 26, 30));

    QPainter painter(&snapshot.canvas);
    // 画布已通过 devicePixelRatio 标记逻辑尺寸，QPainter 会自动按 dpr 换算。
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);

    // pixelBounds 左上角可能非零（副屏在主屏左侧/上方），
    // 把物理像素偏移换算为 canvas 的 logical 坐标平移。
    if (!pixelBounds.topLeft().isNull()) {
        painter.translate(-pixelBounds.left() / maxDpr, -pixelBounds.top() / maxDpr);
    }

    for (int i = 0; i < screens.size() && i < shots.size(); ++i) {
        QImage image = shots.at(i);
        if (image.isNull())
            continue;

        // ★ 核心修复：恢复每屏图像的正确 DPR
        // grabScreenImage 强制把 DPR 设为 1.0，但 drawImage 时 Qt 会按 image.dpr
        // 把物理像素换算成 logical 尺寸来匹配 destination。如果 image.dpr=1.0
        // 而 canvas.dpr=maxDpr，image 的 logical 尺寸会比 destination 大 maxDpr 倍，
        // Qt 就会隐式缩小 → 丢失精度导致模糊。
        // 设置为该屏自己的 DPR 后：image.logical_size = physical / screenDpr = logical_screen_size，
        // 与 destination 完美匹配 → 1:1 像素复制，无缩放。
        const qreal screenDpr = screens.at(i)->devicePixelRatio();
        image.setDevicePixelRatio(screenDpr > 0 ? screenDpr : 1.0);

        const QRect destination(
            screens.at(i)->geometry().topLeft() - snapshot.virtualGeometry.topLeft(),
            screens.at(i)->geometry().size());
        painter.drawImage(destination, image);
    }
    painter.end();

    Logger::info(QStringLiteral("captured %1 screens into %2x%3 canvas (dpr %4, virtual %5x%6)")
                     .arg(snapshot.screens.size())
                     .arg(snapshot.canvas.width())
                     .arg(snapshot.canvas.height())
                     .arg(maxDpr)
                     .arg(snapshot.virtualGeometry.width())
                     .arg(snapshot.virtualGeometry.height()));
    return snapshot;
}

QImage ScreenCaptureService::captureRect(const QRect& globalRect) const
{
    const QRect area = globalRect.normalized();
    if (area.isEmpty())
        return QImage();

    const auto screens = QGuiApplication::screens();
    qreal dpr = 1.0;
    for (QScreen* screen : screens)
        dpr = qMax(dpr, screen->devicePixelRatio());

    QImage output(QSize(qRound(area.width() * dpr), qRound(area.height() * dpr)),
                  QImage::Format_ARGB32_Premultiplied);
    output.fill(Qt::transparent);
    QPainter painter(&output);

    for (QScreen* screen : screens) {
        const QRect intersection = screen->geometry().intersected(area);
        if (intersection.isEmpty())
            continue;

        const QImage image = grabScreenImage(screen);
        if (image.isNull())
            continue;

        const qreal screenDpr = screen->devicePixelRatio() > 0 ? screen->devicePixelRatio() : 1.0;
        const QRect sourceLogical = intersection.translated(-screen->geometry().topLeft());
        const QRect sourcePixels(qRound(sourceLogical.x() * screenDpr),
                                 qRound(sourceLogical.y() * screenDpr),
                                 qRound(sourceLogical.width() * screenDpr),
                                 qRound(sourceLogical.height() * screenDpr));
        const QPoint destinationPixels(qRound((intersection.left() - area.left()) * dpr),
                                       qRound((intersection.top() - area.top()) * dpr));
        painter.drawImage(QRect(destinationPixels,
                                QSize(qRound(intersection.width() * dpr),
                                      qRound(intersection.height() * dpr))),
                          image, sourcePixels);
    }
    painter.end();
    return output;
}

} // namespace mypin
