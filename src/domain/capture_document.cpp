#include "domain/capture_document.h"

#include <QLineF>

#include <algorithm>
#include <cmath>

namespace mypin {

namespace {

// 点到线段的最短距离，用于橡皮擦命中判断。
qreal distanceToSegment(const QPointF& point, const QPointF& a, const QPointF& b)
{
    const QPointF ab = b - a;
    const qreal lengthSquared = ab.x() * ab.x() + ab.y() * ab.y();
    if (lengthSquared <= 0.0001)
        return QLineF(point, a).length();

    qreal t = ((point.x() - a.x()) * ab.x() + (point.y() - a.y()) * ab.y()) / lengthSquared;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF projection(a.x() + t * ab.x(), a.y() + t * ab.y());
    return QLineF(point, projection).length();
}

bool annotationHit(const Annotation& annotation, const QPointF& position, qreal tolerance)
{
    const qreal extra = qMax<qreal>(tolerance, annotation.width + 4.0);

    switch (annotation.type) {
    case AnnotationType::Arrow:
    case AnnotationType::Line:
        if (annotation.points.size() >= 2)
            return distanceToSegment(position, annotation.points.first(), annotation.points.last()) <= extra;
        break;
    case AnnotationType::Pen:
    case AnnotationType::Highlighter:
        for (int i = 1; i < annotation.points.size(); ++i) {
            if (distanceToSegment(position, annotation.points.at(i - 1), annotation.points.at(i)) <= extra)
                return true;
        }
        return annotation.points.size() == 1
            && QLineF(position, annotation.points.first()).length() <= extra;
    case AnnotationType::Rectangle:
    case AnnotationType::Ellipse:
        return annotation.rect.adjusted(-extra, -extra, extra, extra).contains(position);
    case AnnotationType::Text:
        return annotation.rect.adjusted(-4, -4, 4, 4).contains(position);
    case AnnotationType::Number: {
        const QRectF circle = annotation.rect.adjusted(-4, -4, 4, 4);
        return circle.contains(position);
    }
    case AnnotationType::Mosaic:
        for (int i = 1; i < annotation.points.size(); ++i) {
            if (distanceToSegment(position, annotation.points.at(i - 1), annotation.points.at(i))
                <= annotation.width + extra)
                return true;
        }
        return false;
    }
    return false;
}

} // namespace

CaptureDocument::CaptureDocument(QObject* parent)
    : QObject(parent)
{
}

void CaptureDocument::reset(const QImage& image)
{
    m_source = image;
    m_selection = image.rect();
    m_annotations.clear();
    m_undo.clear();
    m_redo.clear();
    emit changed();
}

void CaptureDocument::setSelection(const QRect& rect)
{
    QRect bounded = rect.normalized().intersected(m_source.rect());
    if (bounded.width() < 1 || bounded.height() < 1)
        return;
    if (bounded == m_selection)
        return;
    m_selection = bounded;
    emit changed();
}

int CaptureDocument::nextNumber() const
{
    int maximum = 0;
    for (const Annotation& annotation : m_annotations) {
        if (annotation.type == AnnotationType::Number)
            maximum = qMax(maximum, annotation.number);
    }
    return maximum + 1;
}

bool CaptureDocument::undo()
{
    if (m_undo.isEmpty())
        return false;
    m_redo.append(m_annotations);
    m_annotations = m_undo.takeLast();
    emit changed();
    return true;
}

bool CaptureDocument::redo()
{
    if (m_redo.isEmpty())
        return false;
    m_undo.append(m_annotations);
    m_annotations = m_redo.takeLast();
    emit changed();
    return true;
}

void CaptureDocument::addAnnotation(const Annotation& annotation)
{
    pushUndo();
    m_annotations.append(annotation);
    emit changed();
}

bool CaptureDocument::eraseAt(const QPointF& position, qreal tolerance)
{
    for (int i = m_annotations.size() - 1; i >= 0; --i) {
        if (annotationHit(m_annotations.at(i), position, tolerance)) {
            pushUndo();
            m_annotations.removeAt(i);
            emit changed();
            return true;
        }
    }
    return false;
}

void CaptureDocument::clearAnnotations()
{
    if (m_annotations.isEmpty())
        return;
    pushUndo();
    m_annotations.clear();
    emit changed();
}

void CaptureDocument::pushUndo()
{
    m_undo.append(m_annotations);
    if (m_undo.size() > 100)
        m_undo.removeFirst();
    m_redo.clear();
}

} // namespace mypin
