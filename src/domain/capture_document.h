#pragma once

#include "domain/annotation.h"

#include <QImage>
#include <QObject>
#include <QRect>
#include <QVector>

namespace mypin {

// 捕捉文档：源图、选区、标注层与编辑历史。截图与图片编辑共享。
// 领域层不依赖界面，仅使用 QtGui 的图像类型。
class CaptureDocument : public QObject
{
    Q_OBJECT
public:
    explicit CaptureDocument(QObject* parent = nullptr);

    void reset(const QImage& image);
    bool isNull() const { return m_source.isNull(); }

    QImage sourceImage() const { return m_source; }
    QRect selection() const { return m_selection; }
    void setSelection(const QRect& rect);

    QVector<Annotation> annotations() const { return m_annotations; }
    int annotationCount() const { return m_annotations.size(); }
    int nextNumber() const;

    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool undo();
    bool redo();

    void addAnnotation(const Annotation& annotation);
    bool eraseAt(const QPointF& position, qreal tolerance = 8.0);
    void clearAnnotations();

signals:
    void changed();

private:
    void pushUndo();

    QImage m_source;
    QRect m_selection;
    QVector<Annotation> m_annotations;
    QVector<QVector<Annotation>> m_undo;
    QVector<QVector<Annotation>> m_redo;
};

} // namespace mypin
