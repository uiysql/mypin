#include "services/render_service.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QPolygonF>

#include <cmath>

namespace mypin {

namespace {

QColor withAlpha(const QColor& color, int alpha)
{
    QColor result = color;
    result.setAlpha(alpha);
    return result;
}

void drawArrowHead(QPainter& painter, const QPointF& from, const QPointF& to, qreal width, const QColor& color)
{
    const qreal angle = std::atan2(to.y() - from.y(), to.x() - from.x());
    const qreal headLength = qMax<qreal>(width * 4.0, 10.0);
    const qreal headAngle = M_PI / 7.0;

    QPolygonF head;
    head << to
         << QPointF(to.x() - headLength * std::cos(angle - headAngle),
                    to.y() - headLength * std::sin(angle - headAngle))
         << QPointF(to.x() - headLength * std::cos(angle + headAngle),
                    to.y() - headLength * std::sin(angle + headAngle));

    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawPolygon(head);
}

QPainterPath smoothPath(const QVector<QPointF>& points)
{
    QPainterPath path;
    if (points.isEmpty())
        return path;
    path.moveTo(points.first());
    if (points.size() == 1) {
        path.lineTo(points.first() + QPointF(0.1, 0.1));
        return path;
    }
    for (int i = 1; i < points.size() - 1; ++i) {
        const QPointF mid = (points.at(i) + points.at(i + 1)) / 2.0;
        path.quadTo(points.at(i), mid);
    }
    path.lineTo(points.last());
    return path;
}

void drawMosaic(QPainter& painter, const Annotation& annotation, const QImage& pixelated)
{
    QPainterPath path;
    if (annotation.points.size() == 1) {
        const qreal radius = qMax<qreal>(annotation.width * 1.5, 6.0);
        path.addEllipse(annotation.points.first(), radius, radius);
    } else if (!annotation.points.isEmpty()) {
        QPainterPath stroke;
        stroke.moveTo(annotation.points.first());
        for (int i = 1; i < annotation.points.size(); ++i)
            stroke.lineTo(annotation.points.at(i));
        QPainterPathStroker stroker;
        stroker.setWidth(qMax<qreal>(annotation.width * 3.0, 12.0));
        stroker.setCapStyle(Qt::RoundCap);
        stroker.setJoinStyle(Qt::RoundJoin);
        path = stroker.createStroke(stroke);
    }
    if (path.isEmpty())
        return;

    painter.save();
    painter.setClipPath(path);
    painter.drawImage(QPointF(0, 0), pixelated);
    painter.restore();
}

void drawAnnotation(QPainter& painter, const Annotation& annotation, const QImage& source, QImage* pixelated)
{
    Q_UNUSED(source)
    painter.save();
    painter.setOpacity(annotation.opacity);

    QPen pen(annotation.color, annotation.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    switch (annotation.type) {
    case AnnotationType::Arrow: {
        if (annotation.points.size() < 2)
            break;
        const QPointF from = annotation.points.first();
        const QPointF to = annotation.points.last();
        painter.drawLine(from, to);
        drawArrowHead(painter, from, to, annotation.width, annotation.color);
        break;
    }
    case AnnotationType::Line: {
        if (annotation.points.size() < 2)
            break;
        painter.drawLine(annotation.points.first(), annotation.points.last());
        break;
    }
    case AnnotationType::Pen:
        painter.drawPath(smoothPath(annotation.points));
        break;
    case AnnotationType::Highlighter: {
        QPen highlighter(withAlpha(annotation.color, 110), annotation.width * 3.0, Qt::SolidLine,
                         Qt::FlatCap, Qt::RoundJoin);
        painter.setPen(highlighter);
        painter.drawPath(smoothPath(annotation.points));
        break;
    }
    case AnnotationType::Rectangle: {
        if (annotation.filled)
            painter.setBrush(withAlpha(annotation.color, 60));
        painter.drawRect(annotation.rect.normalized());
        break;
    }
    case AnnotationType::Ellipse: {
        if (annotation.filled)
            painter.setBrush(withAlpha(annotation.color, 60));
        painter.drawEllipse(annotation.rect.normalized());
        break;
    }
    case AnnotationType::Text: {
        QFont font = annotation.font;
        font.setPixelSize(qMax(8, static_cast<int>(std::lround(annotation.fontSize))));
        painter.setFont(font);
        painter.setPen(withAlpha(Qt::black, 150));
        painter.drawText(annotation.rect.translated(1, 1), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         annotation.text);
        painter.setPen(annotation.color);
        painter.drawText(annotation.rect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, annotation.text);
        break;
    }
    case AnnotationType::Number: {
        QFont font = annotation.font;
        font.setBold(true);
        font.setPixelSize(qMax(9, static_cast<int>(std::lround(annotation.fontSize * 0.7))));
        painter.setFont(font);
        painter.setPen(Qt::NoPen);
        painter.setBrush(annotation.color);
        painter.drawEllipse(annotation.rect);
        painter.setPen(Qt::white);
        painter.drawText(annotation.rect, Qt::AlignCenter, QString::number(annotation.number));
        break;
    }
    case AnnotationType::Mosaic: {
        if (!pixelated || pixelated->isNull())
            break;
        drawMosaic(painter, annotation, *pixelated);
        break;
    }
    }

    painter.restore();
}

} // namespace

QImage RenderService::pixelated(const QImage& source, int block)
{
    if (source.isNull())
        return source;
    block = qMax(4, block);
    const int smallWidth = qMax(1, source.width() / block);
    const int smallHeight = qMax(1, source.height() / block);
    const QImage small = source.scaled(smallWidth, smallHeight, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage result = small.scaled(source.size(), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    result.setDevicePixelRatio(source.devicePixelRatio());
    return result;
}

QImage RenderService::compose(const QImage& source, const QRect& crop, const QVector<Annotation>& annotations) const
{
    if (source.isNull())
        return QImage();

    const qreal dpr = source.devicePixelRatio() > 0 ? source.devicePixelRatio() : 1.0;
    const QRect logicalBounds(QPoint(0, 0),
                              QSize(qRound(source.width() / dpr), qRound(source.height() / dpr)));

    // 裁剪区为逻辑坐标，换算到源图物理像素，导出保持全分辨率。
    QRect logical = crop.normalized().intersected(logicalBounds);
    if (logical.isEmpty())
        logical = logicalBounds;

    QRect pixelArea(qRound(logical.x() * dpr), qRound(logical.y() * dpr),
                    qRound(logical.width() * dpr), qRound(logical.height() * dpr));
    pixelArea = pixelArea.intersected(source.rect());
    if (pixelArea.isEmpty())
        return QImage();

    QImage output(pixelArea.size(), QImage::Format_ARGB32_Premultiplied);
    output.fill(Qt::transparent);

    QImage plainSource = source;
    plainSource.setDevicePixelRatio(1.0);

    QPainter painter(&output);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(QPoint(0, 0), plainSource, pixelArea);
    painter.scale(dpr, dpr);
    painter.translate(-logical.left(), -logical.top());
    drawAnnotations(painter, source, annotations);
    painter.end();

    output.setDevicePixelRatio(dpr);
    return output;
}

void RenderService::drawAnnotations(QPainter& painter, const QImage& source,
                                    const QVector<Annotation>& annotations) const
{
    bool needsMosaic = false;
    for (const Annotation& annotation : annotations) {
        if (annotation.type == AnnotationType::Mosaic) {
            needsMosaic = true;
            break;
        }
    }
    if (!needsMosaic)
        return;

    if (m_mosaicCacheKey != source.cacheKey() || m_mosaicCache.isNull()) {
        // 马赛克块按逻辑像素换算，高 DPI 下观感一致。
        const qreal dpr = source.devicePixelRatio() > 0 ? source.devicePixelRatio() : 1.0;
        m_mosaicCache = pixelated(source, qMax(4, qRound(12 * dpr)));
        m_mosaicCacheKey = source.cacheKey();
    }

    for (const Annotation& annotation : annotations)
        drawAnnotation(painter, annotation, source, &m_mosaicCache);
}

} // namespace mypin
