#pragma once

#include "domain/annotation.h"

#include <QImage>
#include <QRect>
#include <QVector>

class QPainter;

namespace mypin {

// 渲染合成：把源图、裁剪区和标注层合成为导出图像。
// 标注始终非破坏保存，只有在复制/保存/贴图时才合成。
class RenderService
{
public:
    QImage compose(const QImage& source, const QRect& crop, const QVector<Annotation>& annotations) const;

    // 供编辑界面实时绘制标注（painter 需已平移到源图坐标系）。
    void drawAnnotations(QPainter& painter, const QImage& source,
                         const QVector<Annotation>& annotations) const;

    static QImage pixelated(const QImage& source, int block = 12);

private:
    mutable QImage m_mosaicCache;
    mutable qint64 m_mosaicCacheKey = -1;
};

} // namespace mypin
