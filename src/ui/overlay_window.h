#pragma once

#include "domain/annotation.h"
#include "services/screen_capture_service.h"

#include <QColor>
#include <QElapsedTimer>
#include <QPair>
#include <QString>
#include <QVector>
#include <QWidget>

class QButtonGroup;
class QFrame;
class QSpinBox;
class QTimer;
class QToolButton;

namespace mypin {

struct WindowHit;

class CaptureDocument;
class Config;
class RenderService;

// 截图覆盖层：选区、智能候选、放大镜、信息栏，以及选区确认后的标注编辑。
// 只发出动作意图，复制/保存/贴图/识别由应用编排层处理。
class OverlayWindow : public QWidget
{
    Q_OBJECT
public:
    explicit OverlayWindow(const CaptureSnapshot& snapshot, Config* config, QWidget* parent = nullptr);
    ~OverlayWindow() override;

    // 直接以外部区域进入编辑态（活动窗口截图）。
    void preselect(const QRect& globalRect);

signals:
    void requestCopy(const QImage& image);
    void requestSave(const QImage& image, bool quick);
    void requestPin(const QImage& image, const QPoint& topLeftGlobal);
    void requestOcr(const QImage& image);
    void requestLongCapture(const QImage& regionImage, const QRect& globalRect);
    void finished();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    enum class State { Selecting, Editing };
    enum class Tool {
        None = 0,
        Arrow,
        Line,
        Pen,
        Highlighter,
        Rectangle,
        Ellipse,
        Text,
        Number,
        Mosaic,
        Eraser
    };
    enum class DragMode {
        None,
        NewSelection,
        MoveSelection,
        ResizeTopLeft,
        ResizeTop,
        ResizeTopRight,
        ResizeRight,
        ResizeBottomRight,
        ResizeBottom,
        ResizeBottomLeft,
        ResizeLeft
    };

    void setupToolbar();
    void updateToolbarPosition();
    void updateToolbarState();
    void enterEditing();
    void resetSelection();

    QRect canvasRect() const;
    QRect canvasPixels(const QRect& logical) const;
    QRect globalSelection() const;
    QPoint globalTopLeft() const;

    QVector<QPair<QRect, DragMode>> handleRects() const;
    DragMode handleAt(const QPoint& position) const;
    void applyResize(const QPoint& position);
    void clampSelection();
    void updateCursor(const QPoint& position);

    // 执行一次候选查询；返回 false 表示被节流跳过或当前不在选区状态。
    bool updateCandidate(const QPoint& position, bool force = false, int budgetMs = 30);
    void scheduleCandidateQuery();
    void cycleCandidate(int direction);
    void drawMagnifier(QPainter& painter);
    void drawSelectionChrome(QPainter& painter);
    void drawInfoBar(QPainter& painter);
    void drawHint(QPainter& painter);

    void setTool(Tool tool);
    void startDraft(const QPointF& position);
    void updateDraft(const QPointF& position);
    void commitDraft();
    void insertTextAnnotation(const QPoint& position);
    void insertNumberAnnotation(const QPoint& position);

    QImage composeImage() const;
    void doCopy();
    void doSave();
    void doPin();
    void doOcr();
    void doLongCapture();
    void closeOverlay();

    CaptureSnapshot m_snapshot;
    Config* m_config = nullptr;
    CaptureDocument* m_document = nullptr;
    RenderService* m_render = nullptr;

    State m_state = State::Selecting;
    Tool m_tool = Tool::None;
    bool m_filled = false;
    QColor m_color = QColor(255, 77, 79);
    int m_strokeWidth = 3;

    QRect m_selection;
    QRect m_candidate;
    QString m_candidateTitle;
    bool m_hasCandidate = false;
    QPoint m_mousePos;
    bool m_mouseInside = false;
    QElapsedTimer m_candidateClock;
    qint64 m_lastCandidateQueryMs = 0; // 上次查询耗时，用于自适应节流
    QTimer* m_candidateTimer = nullptr; // 鼠标停止后补查（单次触发）
    QElapsedTimer m_moveClock;          // 最近一次鼠标移动时间，用于判断是否已停稳
    bool m_lastQueryTruncated = false;  // 上次查询是否被时间预算截断
    int m_settleRetryLeft = 1;          // 停稳补查仍被截断时，允许再补查的次数

    // 智能候选链：从最小 UIA 控件/子窗口到顶层窗口，Tab/滚轮/方向键循环切换
    QVector<WindowHit> m_candidates;
    int m_candidateIndex = 0;
    QPoint m_lastCandidateGlobal; // 上次评估候选的鼠标全局位置（移动时重置回最小候选）

    DragMode m_dragMode = DragMode::None;
    QPoint m_dragStart;
    QRect m_dragStartRect;
    QPointF m_drawStart;
    bool m_drawing = false;
    Annotation m_draft;

    QWidget* m_toolbar = nullptr;
    QButtonGroup* m_toolGroup = nullptr;
    QToolButton* m_colorButton = nullptr;
    QToolButton* m_fillButton = nullptr;
    QToolButton* m_undoButton = nullptr;
    QToolButton* m_redoButton = nullptr;
    QSpinBox* m_widthSpin = nullptr;
    bool m_closed = false;
};

} // namespace mypin
