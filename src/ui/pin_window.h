#pragma once

#include "services/ocr_service.h"

#include <QChar>
#include <QImage>
#include <QPoint>
#include <QRect>
#include <QVector>
#include <QWidget>

class QLabel;
class QTimer;

namespace mypin {

// 线性文本选择的最小单元：单个字符（词间大空隙用空格单元占位）。
struct TextCell
{
    QRectF rect;       // 窗口坐标
    QChar ch;          // 字符内容
    int wordIndex = -1;
};

struct PinState
{
    QPoint position;
    qreal scale = 1.0;
    qreal opacity = 1.0;
    bool alwaysOnTop = true;
    bool clickThrough = false;
    bool shadow = true;
    bool visible = true;
};

// 贴图窗口只负责呈现与交互，内容处理在能力层完成。
class PinWindow : public QWidget
{
    Q_OBJECT
public:
    explicit PinWindow(const QImage& image, const PinState& state, QWidget* parent = nullptr);

    QString cachePath() const { return m_cachePath; }
    void setCachePath(const QString& path) { m_cachePath = path; }
    // 图像内容是否与缓存文件不一致（旋转/翻转/灰度后需要重写缓存）
    bool cacheDirty() const { return m_cacheDirty; }
    void markCacheSaved() { m_cacheDirty = false; }

    PinState state() const { return m_state; }
    QImage image() const { return m_image; }

    void setClickThrough(bool enabled);
    bool isClickThrough() const { return m_state.clickThrough; }
    void setAlwaysOnTop(bool enabled);
    bool isAlwaysOnTop() const { return m_state.alwaysOnTop; }
    void setShadowEnabled(bool enabled);
    bool isShadowEnabled() const { return m_state.shadow; }
    void setOpacityValue(qreal opacity);
    qreal opacityValue() const { return m_state.opacity; }
    void setScale(qreal scale, const QPoint& anchorGlobal = QPoint());
    qreal scale() const { return m_state.scale; }

    void hidePin();
    void showPin();

    // OCR 文字层：words 的 bbox 为图像物理像素坐标。设置后即可悬停选中复制。
    void setOcrWords(const QVector<OcrWord>& words);
    bool hasOcrWords() const { return !m_ocrWords.isEmpty(); }

signals:
    void changed(PinWindow* pin);
    void closed(PinWindow* pin);
    void saveRequested(PinWindow* pin);
    void requestOcr(const QImage& image);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void applyFlags();
    void applyShadow();
    void rebuildSize(const QPoint& anchorGlobal);
    void showBadge(const QString& text);
    void transformImage(int rotation, bool flipH, bool flipV, bool grayscale, bool invert);
    void resetImage();
    QRect clampToDesktop(const QRect& rect) const;

    // 边缘拖拽缩放
    Qt::Edges resizeEdgeAt(const QPoint& pos) const;   // 命中测试：返回命中的边（可为空）
    void resizeFromDrag(const QPoint& globalPos);      // 拖拽中：按全局坐标更新尺寸

    // 坐标映射：图像物理像素 ↔ 窗口物理像素
    QRect imageWidgetRect() const;                          // 图像在窗口内的矩形
    QRectF mapImageRect(const QRect& box) const;            // 图像像素矩形 → 窗口坐标
    QRectF wordWidgetRect(const OcrWord& word) const;       // word bbox → 窗口坐标

    // 线性文本选择：按字符单元布局，caret 为单元流中的插入位置
    void ensureRows() const;
    int rowNear(qreal widgetY) const;                       // 带容差的行命中，-1 表示空白
    int cellIndexAt(const QPoint& widgetPos) const;         // 字符单元索引，-1 表示空白
    bool isOverText(const QPoint& widgetPos) const;         // 是否悬停在文字行上
    QString collectLinearSelection(int anchor, int end) const;
    QVector<QRectF> selectedCharRects(int anchor, int end) const;
    QRect selectionBounds(int anchor, int end) const;      // 选区包围盒（用于局部重绘）
    int rowForCell(int index) const;                       // 扁平单元索引 → 行号
    QString wordTextAtCaret(int caret) const;               // 单击复制所在词块

    QImage m_original;
    QImage m_image;
    PinState m_state;
    QString m_cachePath;
    bool m_cacheDirty = true;
    QPoint m_dragOffset;
    bool m_dragging = false;
    // 边缘拖拽缩放状态
    bool m_resizing = false;
    Qt::Edges m_resizeEdges = Qt::Edges();
    QPoint m_resizeStartPos;    // 按下时的全局坐标
    QRect m_resizeStartGeom;    // 按下时的窗口几何
    qreal m_resizeStartScale;   // 按下时的缩放倍率（缩放计算基准）
    QLabel* m_badge = nullptr;
    QTimer* m_badgeTimer = nullptr;

    // OCR 文字层与文字选择状态
    QVector<OcrWord> m_ocrWords;
    bool m_selectingText = false;
    int m_selAnchor = -1;   // caret 索引，-1 表示无选择
    int m_selEnd = -1;
    QPoint m_pressPos;      // 按下位置，用于区分单击与拖动
    mutable QVector<QVector<TextCell>> m_rows;
    mutable QVector<int> m_rowOffsets;   // 每行在扁平单元流中的起始索引
    mutable int m_totalCells = 0;
    mutable bool m_rowsDirty = true;
};

} // namespace mypin
