#pragma once

#include <QColor>
#include <QFont>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>

namespace mypin {

enum class AnnotationType {
    Arrow,
    Line,
    Pen,
    Highlighter,
    Rectangle,
    Ellipse,
    Text,
    Number,
    Mosaic
};

// 所有标注的统一抽象：非破坏保存，导出时才渲染进图像。
struct Annotation
{
    AnnotationType type = AnnotationType::Pen;
    QVector<QPointF> points;
    QRectF rect;
    QColor color = QColor(0xFF, 0x4D, 0x4F);
    qreal width = 3.0;
    qreal opacity = 1.0;
    QString text;
    QFont font;
    bool filled = false;
    int number = 0;
    qreal fontSize = 18.0;
};

} // namespace mypin
