#include "ui/overlay_window.h"

#include "domain/capture_document.h"
#include "infra/config.h"
#include "platform/win_window_query.h"
#include "services/render_service.h"

#include <QButtonGroup>
#include <QCloseEvent>
#include <QColorDialog>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QWheelEvent>

#include <cmath>
#include <functional>

namespace mypin {

namespace {

// 停稳补查：鼠标静默超过该时长视为已停住
constexpr int kSettleRestMs = 40;
// 停稳补查的时间预算（移动中保持较小预算，避免阻塞放大镜）
constexpr int kSettleQueryBudgetMs = 150;
constexpr int kSettleMoveBudgetMs = 50;

QPointF clampPoint(const QRect& area, const QPointF& point)
{
    return QPointF(qBound(area.left(), qRound(point.x()), area.right()),
                   qBound(area.top(), qRound(point.y()), area.bottom()));
}

} // namespace

OverlayWindow::OverlayWindow(const CaptureSnapshot& snapshot, Config* config, QWidget* parent)
    : QWidget(parent)
    , m_snapshot(snapshot)
    , m_config(config)
{
    setWindowTitle(QStringLiteral("MyPin 截图"));
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::NoDropShadowWindowHint);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::CrossCursor);
    setGeometry(snapshot.virtualGeometry);

    m_document = new CaptureDocument(this);
    m_document->reset(snapshot.canvas);
    m_render = new RenderService();

    setupToolbar();

    connect(m_document, &CaptureDocument::changed, this, [this]() {
        updateToolbarState();
        update();
    });

    m_candidateClock.start();
    m_moveClock.start();

    m_candidateTimer = new QTimer(this);
    m_candidateTimer->setSingleShot(true);
    connect(m_candidateTimer, &QTimer::timeout, this, [this]() {
        if (m_dragMode != DragMode::None) // 拖动选区期间不做耗时查询
            return;
        // 鼠标还在移动时保持小预算，避免阻塞放大镜；停稳后才放宽预算补查。
        const bool atRest = m_moveClock.elapsed() >= kSettleRestMs;
        const int budget = atRest ? kSettleQueryBudgetMs : kSettleMoveBudgetMs;
        const QPoint settled = m_mousePos;
        const bool queried = updateCandidate(settled, false, budget);
        // 预算被截断（只钻到容器/窗口层）且鼠标没动：再补查一次，
        // 等价于点击时“按下 + 抬起”的第二次强制查询，利用已预热的 UIA/MSAA 缓存钻到小控件。
        if (atRest && queried && m_settleRetryLeft > 0 && m_state == State::Selecting
            && m_mousePos == settled && m_lastQueryTruncated) {
            --m_settleRetryLeft;
            updateCandidate(settled, true, kSettleQueryBudgetMs);
        }
    });
}

OverlayWindow::~OverlayWindow()
{
    delete m_render;
    m_render = nullptr;
}

void OverlayWindow::preselect(const QRect& globalRect)
{
    if (globalRect.isEmpty())
        return;
    const QRect local = globalRect.translated(-m_snapshot.virtualGeometry.topLeft()).intersected(canvasRect());
    if (local.width() < 4 || local.height() < 4)
        return;
    m_selection = local;
    enterEditing();
}

void OverlayWindow::setupToolbar()
{
    m_toolbar = new QWidget(this);
    m_toolbar->setObjectName(QStringLiteral("overlayToolbar"));
    m_toolbar->setStyleSheet(QStringLiteral(R"(
QWidget#overlayToolbar {
    background: rgba(22,25,31,242);
    border: 1px solid rgba(255,255,255,0.10);
    border-radius: 6px;
}
QToolButton {
    border: none;
    border-radius: 4px;
    padding: 3px;
    color: #E6EDF7;
}
QToolButton:hover { background: rgba(255,255,255,0.12); }
QToolButton:checked { background: #2F6FEB; }
QToolButton:pressed { background: #2559C4; }
QToolButton:disabled { color: #6E7887; }
QSpinBox {
    background: #14171C; color: #E6EDF7; border: 1px solid #343B47;
    border-radius: 4px; padding: 1px 2px;
}
QFrame#overlaySeparator { background: rgba(255,255,255,0.14); max-width: 1px; }
)"));
    auto* layout = new QHBoxLayout(m_toolbar);
    layout->setContentsMargins(4, 3, 4, 3);
    layout->setSpacing(1);

    m_toolGroup = new QButtonGroup(this);
    m_toolGroup->setExclusive(true);

    auto* moveButton = new QToolButton(m_toolbar);
    moveButton->setText(QStringLiteral("移动"));
    moveButton->setCheckable(true);
    moveButton->setChecked(true);
    moveButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    moveButton->setToolTip(QStringLiteral("移动/调整选区（不绘制标注）"));
    m_toolGroup->addButton(moveButton, static_cast<int>(Tool::None));
    layout->addWidget(moveButton);

    auto addTool = [&](const QString& icon, const QString& tip, Tool tool) {
        auto* button = new QToolButton(m_toolbar);
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setIcon(QIcon(icon));
        button->setIconSize(QSize(16, 16));
        button->setToolTip(tip);
        m_toolGroup->addButton(button, static_cast<int>(tool));
        layout->addWidget(button);
        return button;
    };

    addTool(QStringLiteral(":/icons/arrow.svg"), QStringLiteral("箭头"), Tool::Arrow);
    addTool(QStringLiteral(":/icons/pen.svg"), QStringLiteral("画笔"), Tool::Pen);
    addTool(QStringLiteral(":/icons/highlight.svg"), QStringLiteral("荧光笔"), Tool::Highlighter);
    addTool(QStringLiteral(":/icons/rect.svg"), QStringLiteral("矩形"), Tool::Rectangle);
    addTool(QStringLiteral(":/icons/ellipse.svg"), QStringLiteral("椭圆"), Tool::Ellipse);
    addTool(QStringLiteral(":/icons/text.svg"), QStringLiteral("文字"), Tool::Text);
    addTool(QStringLiteral(":/icons/number.svg"), QStringLiteral("序号"), Tool::Number);
    addTool(QStringLiteral(":/icons/mosaic.svg"), QStringLiteral("马赛克（拖动涂抹）"), Tool::Mosaic);
    addTool(QStringLiteral(":/icons/eraser.svg"), QStringLiteral("橡皮擦（点击删除标注）"), Tool::Eraser);

    auto addSeparator = [&]() {
        auto* line = new QFrame(m_toolbar);
        line->setObjectName(QStringLiteral("overlaySeparator"));
        line->setFrameShape(QFrame::VLine);
        line->setFixedWidth(1);
        layout->addSpacing(3);
        layout->addWidget(line);
        layout->addSpacing(3);
    };
    addSeparator();

    m_colorButton = new QToolButton(m_toolbar);
    m_colorButton->setFixedSize(22, 22);
    m_colorButton->setToolTip(QStringLiteral("颜色"));
    layout->addWidget(m_colorButton);

    auto updateColorButton = [this]() {
        if (!m_colorButton)
            return;
        m_colorButton->setStyleSheet(QStringLiteral(
            "QToolButton { background: %1; border: 1px solid rgba(255,255,255,0.75); border-radius: 5px; }"
            "QToolButton:hover { border: 1px solid #FFFFFF; }").arg(m_color.name()));
    };
    updateColorButton();
    connect(m_colorButton, &QToolButton::clicked, this, [this, updateColorButton]() {
        const QColor color = QColorDialog::getColor(m_color, this, QStringLiteral("选择颜色"));
        if (color.isValid()) {
            m_color = color;
            updateColorButton();
        }
    });

    m_widthSpin = new QSpinBox(m_toolbar);
    m_widthSpin->setRange(1, 40);
    m_widthSpin->setValue(m_strokeWidth);
    m_widthSpin->setFixedWidth(46);
    m_widthSpin->setToolTip(QStringLiteral("线条宽度（编辑时可滚轮调整）"));
    connect(m_widthSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
        m_strokeWidth = value;
        update();
    });
    layout->addWidget(m_widthSpin);

    m_fillButton = new QToolButton(m_toolbar);
    m_fillButton->setCheckable(true);
    m_fillButton->setIcon(QIcon(QStringLiteral(":/icons/fill.svg")));
    m_fillButton->setIconSize(QSize(16, 16));
    m_fillButton->setToolTip(QStringLiteral("填充图形"));
    m_fillButton->setEnabled(false);
    connect(m_fillButton, &QToolButton::toggled, this, [this](bool checked) { m_filled = checked; });
    layout->addWidget(m_fillButton);

    addSeparator();

    m_undoButton = new QToolButton(m_toolbar);
    m_undoButton->setIcon(QIcon(QStringLiteral(":/icons/undo.svg")));
    m_undoButton->setIconSize(QSize(16, 16));
    m_undoButton->setToolTip(QStringLiteral("撤销 (Ctrl+Z)"));
    connect(m_undoButton, &QToolButton::clicked, this, [this]() {
        m_document->undo();
        update();
    });
    layout->addWidget(m_undoButton);

    m_redoButton = new QToolButton(m_toolbar);
    m_redoButton->setIcon(QIcon(QStringLiteral(":/icons/redo.svg")));
    m_redoButton->setIconSize(QSize(16, 16));
    m_redoButton->setToolTip(QStringLiteral("重做 (Ctrl+Y)"));
    connect(m_redoButton, &QToolButton::clicked, this, [this]() {
        m_document->redo();
        update();
    });
    layout->addWidget(m_redoButton);

    auto* clearButton = new QToolButton(m_toolbar);
    clearButton->setText(QStringLiteral("清空"));
    clearButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    clearButton->setToolTip(QStringLiteral("清除全部标注"));
    connect(clearButton, &QToolButton::clicked, this, [this]() {
        if (m_document->annotationCount() == 0)
            return;
        const auto answer = QMessageBox::question(this, QStringLiteral("清空标注"),
                                                  QStringLiteral("清除全部标注？可以撤销。"),
                                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer == QMessageBox::Yes)
            m_document->clearAnnotations();
    });
    layout->addWidget(clearButton);

    addSeparator();

    auto addActionButton = [&](const QString& icon, const QString& tip, std::function<void()> handler) {
        auto* button = new QToolButton(m_toolbar);
        button->setIcon(QIcon(icon));
        button->setIconSize(QSize(16, 16));
        button->setToolTip(tip);
        connect(button, &QToolButton::clicked, this, [handler]() { handler(); });
        layout->addWidget(button);
        return button;
    };

    addActionButton(QStringLiteral(":/icons/ocr.svg"), QStringLiteral("识别文字"), [this]() { doOcr(); });
    addActionButton(QStringLiteral(":/icons/longshot.svg"), QStringLiteral("滚动长截图"), [this]() { doLongCapture(); });
    addActionButton(QStringLiteral(":/icons/pin.svg"), QStringLiteral("贴图 (Ctrl+T)"), [this]() { doPin(); });
    addActionButton(QStringLiteral(":/icons/save.svg"), QStringLiteral("保存 (Ctrl+S)"), [this]() { doSave(); });
    addActionButton(QStringLiteral(":/icons/copy.svg"), QStringLiteral("复制 (Ctrl+C)"), [this]() { doCopy(); });

    auto* closeButton = addActionButton(QStringLiteral(":/icons/close.svg"),
                                        QStringLiteral("关闭 (Esc)"), [this]() { closeOverlay(); });
    closeButton->setStyleSheet(QStringLiteral("QToolButton:hover { background: rgba(255,77,79,0.75); }"));

    connect(m_toolGroup, QOverload<int>::of(&QButtonGroup::buttonClicked), this,
            [this](int id) {
                setTool(static_cast<Tool>(id));
                setFocus();
            });

    for (QToolButton* button : m_toolbar->findChildren<QToolButton*>())
        button->setFocusPolicy(Qt::NoFocus);

    m_toolbar->adjustSize();
    m_toolbar->hide();
    updateToolbarState();
}

void OverlayWindow::updateToolbarState()
{
    if (!m_undoButton || !m_redoButton)
        return;
    m_undoButton->setEnabled(m_document->canUndo());
    m_redoButton->setEnabled(m_document->canRedo());
    if (m_fillButton)
        m_fillButton->setEnabled(m_tool == Tool::Rectangle || m_tool == Tool::Ellipse);
}

void OverlayWindow::updateToolbarPosition()
{
    if (!m_toolbar || !m_toolbar->isVisible())
        return;
    const QSize hint = m_toolbar->sizeHint();
    const int w = hint.width();
    const int h = hint.height();
    int x = m_selection.left();
    int y = m_selection.bottom() + 10;
    if (y + h > height() - 8)
        y = m_selection.top() - h - 10;
    if (y < 8)
        y = 8;
    x = qBound(8, x, qMax(8, width() - w - 8));
    m_toolbar->setGeometry(x, y, w, h);
}

void OverlayWindow::enterEditing()
{
    if (m_selection.width() < 4 || m_selection.height() < 4)
        return;

    m_state = State::Editing;
    m_hasCandidate = false;
    m_selection = m_selection.intersected(canvasRect());
    m_document->setSelection(m_selection);

    m_toolbar->adjustSize();
    m_toolbar->show();
    m_toolbar->raise();
    updateToolbarPosition();
    updateToolbarState();
    setFocus();
    update();
}

void OverlayWindow::resetSelection()
{
    m_state = State::Selecting;
    m_selection = QRect();
    m_candidate = QRect();
    m_hasCandidate = false;
    m_document->clearAnnotations();
    if (m_toolbar)
        m_toolbar->hide();
    update();
}

QRect OverlayWindow::canvasRect() const
{
    // 画布按物理像素存储，交互坐标始终使用逻辑尺寸。
    return QRect(QPoint(0, 0), m_snapshot.virtualGeometry.size());
}

QRect OverlayWindow::canvasPixels(const QRect& logical) const
{
    // canvas 存储物理像素，devicePixelRatio 标记逻辑尺寸换算倍率。
    const qreal dpr = m_snapshot.canvas.devicePixelRatio() > 0
                          ? m_snapshot.canvas.devicePixelRatio()
                          : 1.0;
    return QRect(qRound(logical.x() * dpr), qRound(logical.y() * dpr),
                 qRound(logical.width() * dpr), qRound(logical.height() * dpr));
}

QPoint OverlayWindow::globalTopLeft() const
{
    return m_snapshot.virtualGeometry.topLeft() + m_selection.topLeft();
}

QRect OverlayWindow::globalSelection() const
{
    return QRect(globalTopLeft(), m_selection.size());
}

QVector<QPair<QRect, OverlayWindow::DragMode>> OverlayWindow::handleRects() const
{
    QVector<QPair<QRect, DragMode>> handles;
    if (m_selection.width() < 8 || m_selection.height() < 8)
        return handles;

    const int size = 9;
    auto add = [&handles, size](int x, int y, DragMode mode) {
        handles.append({ QRect(x - size / 2, y - size / 2, size, size), mode });
    };

    const QRect r = m_selection;
    add(r.left(), r.top(), DragMode::ResizeTopLeft);
    add(r.right(), r.top(), DragMode::ResizeTopRight);
    add(r.left(), r.bottom(), DragMode::ResizeBottomLeft);
    add(r.right(), r.bottom(), DragMode::ResizeBottomRight);

    if (m_config->getInt(cfg::kHandles, 8) == 8) {
        add(r.center().x(), r.top(), DragMode::ResizeTop);
        add(r.right(), r.center().y(), DragMode::ResizeRight);
        add(r.center().x(), r.bottom(), DragMode::ResizeBottom);
        add(r.left(), r.center().y(), DragMode::ResizeLeft);
    }
    return handles;
}

OverlayWindow::DragMode OverlayWindow::handleAt(const QPoint& position) const
{
    for (const auto& handle : handleRects()) {
        if (handle.first.adjusted(-3, -3, 3, 3).contains(position))
            return handle.second;
    }
    return DragMode::None;
}

void OverlayWindow::applyResize(const QPoint& position)
{
    QRect rect = m_dragStartRect;
    const int minSize = 6;
    const QPoint p = clampPoint(canvasRect(), position).toPoint();

    switch (m_dragMode) {
    case DragMode::ResizeLeft:
        rect.setLeft(qMin(p.x(), rect.right() - minSize));
        break;
    case DragMode::ResizeRight:
        rect.setRight(qMax(p.x(), rect.left() + minSize));
        break;
    case DragMode::ResizeTop:
        rect.setTop(qMin(p.y(), rect.bottom() - minSize));
        break;
    case DragMode::ResizeBottom:
        rect.setBottom(qMax(p.y(), rect.top() + minSize));
        break;
    case DragMode::ResizeTopLeft:
        rect.setTopLeft(QPoint(qMin(p.x(), rect.right() - minSize), qMin(p.y(), rect.bottom() - minSize)));
        break;
    case DragMode::ResizeTopRight:
        rect.setTopRight(QPoint(qMax(p.x(), rect.left() + minSize), qMin(p.y(), rect.bottom() - minSize)));
        break;
    case DragMode::ResizeBottomLeft:
        rect.setBottomLeft(QPoint(qMin(p.x(), rect.right() - minSize), qMax(p.y(), rect.top() + minSize)));
        break;
    case DragMode::ResizeBottomRight:
        rect.setBottomRight(QPoint(qMax(p.x(), rect.left() + minSize), qMax(p.y(), rect.top() + minSize)));
        break;
    default:
        break;
    }

    m_selection = rect.normalized().intersected(canvasRect());
}

void OverlayWindow::clampSelection()
{
    if (m_selection.isEmpty())
        return;
    int dx = 0;
    int dy = 0;
    if (m_selection.left() < 0)
        dx = -m_selection.left();
    if (m_selection.top() < 0)
        dy = -m_selection.top();
    if (m_selection.right() > canvasRect().right())
        dx = canvasRect().right() - m_selection.right();
    if (m_selection.bottom() > canvasRect().bottom())
        dy = canvasRect().bottom() - m_selection.bottom();
    m_selection.translate(dx, dy);
}

void OverlayWindow::updateCursor(const QPoint& position)
{
    if (m_state == State::Selecting) {
        setCursor(Qt::CrossCursor);
        return;
    }

    const DragMode handle = handleAt(position);
    switch (handle) {
    case DragMode::ResizeTopLeft:
    case DragMode::ResizeBottomRight:
        setCursor(Qt::SizeFDiagCursor);
        return;
    case DragMode::ResizeTopRight:
    case DragMode::ResizeBottomLeft:
        setCursor(Qt::SizeBDiagCursor);
        return;
    case DragMode::ResizeLeft:
    case DragMode::ResizeRight:
        setCursor(Qt::SizeHorCursor);
        return;
    case DragMode::ResizeTop:
    case DragMode::ResizeBottom:
        setCursor(Qt::SizeVerCursor);
        return;
    default:
        break;
    }

    if (m_selection.contains(position)) {
        setCursor(m_tool == Tool::None ? Qt::SizeAllCursor : Qt::CrossCursor);
    } else {
        setCursor(Qt::CrossCursor);
    }
}

bool OverlayWindow::updateCandidate(const QPoint& position, bool force, int budgetMs)
{
    if (m_state != State::Selecting)
        return false;
    if (!m_config->getBool(cfg::kSmartSelection, true)) {
        if (m_hasCandidate) {
            m_hasCandidate = false;
            m_candidates.clear();
            update();
        }
        return false;
    }

    // 自适应节流：上次查询越慢，下次间隔越大，避免 UIA 调用在事件队列中堆积。
    // 被跳过时安排一次延迟补查，保证鼠标停在小控件上后能采样到。
    const qint64 delay = qBound<qint64>(30, m_lastCandidateQueryMs * 2, 150);
    if (!force && m_candidateClock.elapsed() < delay) {
        scheduleCandidateQuery();
        return false;
    }
    m_candidateClock.restart();

    const QPoint global = mapToGlobal(position);

    QElapsedTimer queryClock;
    queryClock.start();
    bool truncated = false;
    const auto candidates = WinWindowQuery::windowCandidates(
        global, budgetMs, static_cast<quintptr>(winId()), &truncated);
    m_lastCandidateQueryMs = queryClock.elapsed();
    m_lastQueryTruncated = truncated;

    if (candidates.isEmpty()) {
        if (m_hasCandidate || !m_candidates.isEmpty()) {
            m_hasCandidate = false;
            m_candidates.clear();
            update();
        }
        return true;
    }

    // 默认候选 = 包含鼠标位置、面积最小的候选
    int smallestIndex = 0;
    int smallestArea = -1;
    for (int i = 0; i < candidates.size(); ++i) {
        const QRect& rect = candidates.at(i).rect;
        if (!rect.contains(global))
            continue;
        const int area = rect.width() * rect.height();
        if (smallestArea < 0 || area < smallestArea) {
            smallestArea = area;
            smallestIndex = i;
        }
    }

    // 防回退：查询异常只返回更大的候选（例如浮层挡住 UIA，只剩整窗）时，
    // 只要鼠标仍在之前选中的小候选内，就保持当前候选；一旦出现更小的候选立即切换。
    if (m_candidateIndex < m_candidates.size()) {
        const QRect previous = m_candidates.at(m_candidateIndex).rect;
        if (!previous.isEmpty() && previous.contains(global)) {
            const int previousArea = previous.width() * previous.height();
            if (smallestArea < 0 || previousArea < smallestArea) {
                m_lastCandidateGlobal = global;
                return true;
            }
        }
    }

    const bool moved = global != m_lastCandidateGlobal;
    const bool chainChanged = candidates != m_candidates;
    m_lastCandidateGlobal = global;
    m_candidates = candidates;

    // 鼠标移动或候选链变化时回到最小候选；否则保留 Tab / 滚轮的手动选择
    if (moved || chainChanged || m_candidateIndex >= m_candidates.size())
        m_candidateIndex = (smallestArea >= 0) ? smallestIndex : 0;

    const WindowHit& hit = m_candidates.at(m_candidateIndex);
    const QRect rect = hit.rect.translated(-m_snapshot.virtualGeometry.topLeft());
    const QString title = hit.title.isEmpty() ? hit.className : hit.title;

    // 如果 rect 没变且标题没变，就不重绘
    if (rect == m_candidate && m_hasCandidate && m_candidateTitle == title)
        return true;

    m_candidate = rect.intersected(canvasRect());
    m_hasCandidate = m_candidate.isValid();
    m_candidateTitle = title;
    update();
    return true;
}

void OverlayWindow::scheduleCandidateQuery()
{
    if (m_state != State::Selecting || !m_candidateTimer)
        return;
    if (m_candidateTimer->isActive())
        return;
    const qint64 delay = qBound<qint64>(30, m_lastCandidateQueryMs * 2, 150);
    m_candidateTimer->start(static_cast<int>(delay));
}

void OverlayWindow::cycleCandidate(int direction)
{
    if (m_candidates.isEmpty())
        return;
    m_candidateIndex = (m_candidateIndex + direction + m_candidates.size()) % m_candidates.size();
    const WindowHit& hit = m_candidates.at(m_candidateIndex);
    const QRect rect = hit.rect.translated(-m_snapshot.virtualGeometry.topLeft());
    m_candidate = rect.intersected(canvasRect());
    m_candidateTitle = hit.title.isEmpty() ? hit.className : hit.title;
    m_hasCandidate = m_candidate.isValid();
    update();
}

void OverlayWindow::setTool(Tool tool)
{
    m_tool = tool;
    updateToolbarState();
    if (m_state == State::Editing)
        updateCursor(m_mousePos);
    update();
}

void OverlayWindow::startDraft(const QPointF& position)
{
    m_drawing = true;
    m_drawStart = position;

    Annotation annotation;
    switch (m_tool) {
    case Tool::Arrow: annotation.type = AnnotationType::Arrow; break;
    case Tool::Line: annotation.type = AnnotationType::Line; break;
    case Tool::Highlighter: annotation.type = AnnotationType::Highlighter; break;
    case Tool::Rectangle: annotation.type = AnnotationType::Rectangle; break;
    case Tool::Ellipse: annotation.type = AnnotationType::Ellipse; break;
    case Tool::Mosaic: annotation.type = AnnotationType::Mosaic; break;
    default: annotation.type = AnnotationType::Pen; break;
    }

    annotation.color = m_color;
    annotation.width = m_strokeWidth;
    annotation.filled = m_filled;
    annotation.font = font();
    annotation.fontSize = 18;
    annotation.points = { position, position };
    annotation.rect = QRectF(position, QSizeF(1, 1));
    m_draft = annotation;
}

void OverlayWindow::updateDraft(const QPointF& position)
{
    if (!m_drawing)
        return;
    const QPointF point = clampPoint(m_selection, position);
    switch (m_draft.type) {
    case AnnotationType::Pen:
    case AnnotationType::Highlighter:
    case AnnotationType::Mosaic: {
        if (m_draft.points.isEmpty()) {
            m_draft.points.append(point);
        } else {
            const QPointF last = m_draft.points.last();
            if (QLineF(last, point).length() >= 1.5)
                m_draft.points.append(point);
        }
        break;
    }
    case AnnotationType::Arrow:
    case AnnotationType::Line:
        if (m_draft.points.isEmpty())
            m_draft.points.append(m_drawStart);
        if (m_draft.points.size() == 1)
            m_draft.points.append(point);
        else
            m_draft.points[1] = point;
        break;
    case AnnotationType::Rectangle:
    case AnnotationType::Ellipse:
        m_draft.rect = QRectF(m_drawStart, point).normalized();
        break;
    default:
        break;
    }
    update();
}

void OverlayWindow::commitDraft()
{
    m_drawing = false;
    bool valid = false;

    switch (m_draft.type) {
    case AnnotationType::Pen:
    case AnnotationType::Highlighter:
        valid = m_draft.points.size() >= 2;
        break;
    case AnnotationType::Mosaic:
        valid = m_draft.points.size() >= 2;
        break;
    case AnnotationType::Arrow:
    case AnnotationType::Line:
        valid = m_draft.points.size() >= 2
            && QLineF(m_draft.points.first(), m_draft.points.last()).length() >= 3;
        break;
    case AnnotationType::Rectangle:
    case AnnotationType::Ellipse:
        valid = m_draft.rect.width() >= 3 && m_draft.rect.height() >= 3;
        break;
    default:
        break;
    }

    if (valid)
        m_document->addAnnotation(m_draft);
    m_draft = Annotation();
    update();
}

void OverlayWindow::insertTextAnnotation(const QPoint& position)
{
    bool ok = false;
    const QString text = QInputDialog::getMultiLineText(this, QStringLiteral("输入文字"), QString(), QString(), &ok);
    if (!ok || text.trimmed().isEmpty())
        return;

    Annotation annotation;
    annotation.type = AnnotationType::Text;
    annotation.color = m_color;
    annotation.width = m_strokeWidth;
    annotation.font = font();
    annotation.fontSize = 18;
    annotation.text = text;

    QFont textFont = font();
    textFont.setPixelSize(18);
    QFontMetricsF metrics(textFont);
    const QRectF bounds = metrics.boundingRect(QRectF(0, 0, 420, 2000), Qt::TextWordWrap, text);
    annotation.rect = QRectF(clampPoint(m_selection, position),
                             QSizeF(qMax(100.0, bounds.width() + 10), bounds.height() + 8));
    m_document->addAnnotation(annotation);
}

void OverlayWindow::insertNumberAnnotation(const QPoint& position)
{
    Annotation annotation;
    annotation.type = AnnotationType::Number;
    annotation.color = m_color;
    annotation.width = m_strokeWidth;
    annotation.fontSize = 18;
    annotation.font = font();
    annotation.number = m_document->nextNumber();
    annotation.rect = QRectF(clampPoint(m_selection, position) - QPointF(12, 12), QSizeF(24, 24));
    m_document->addAnnotation(annotation);
}

void OverlayWindow::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // 关闭平滑缩放：保证 canvas 物理像素 1:1 画到窗口上，不因 DPR 细微差异而模糊。
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(0, 0, m_snapshot.canvas);

    QRect highlight;
    if (m_state == State::Editing)
        highlight = m_selection;
    else if (m_dragMode == DragMode::NewSelection && !m_selection.isEmpty())
        highlight = m_selection;
    else if (m_hasCandidate)
        highlight = m_candidate;

    // 遮罩只压暗到 35%，过重的遮罩会让整屏对比度骤降、看起来发灰发糊。
    painter.fillRect(canvasRect(), QColor(0, 0, 0, 90));
    if (!highlight.isEmpty()) {
        painter.save();
        painter.setClipRect(highlight);
        painter.drawImage(0, 0, m_snapshot.canvas);
        painter.restore();
    }

    if (m_state == State::Editing) {
        painter.save();
        painter.setClipRect(m_selection);
        m_render->drawAnnotations(painter, m_snapshot.canvas, m_document->annotations());
        if (m_drawing) {
            QVector<Annotation> draft;
            draft.append(m_draft);
            m_render->drawAnnotations(painter, m_snapshot.canvas, draft);
        }
        painter.restore();

        drawSelectionChrome(painter);
        drawInfoBar(painter);
        return;
    }

    // 选区阶段：候选窗口高亮 + 辅助线 + 放大镜。
    if (m_hasCandidate && m_candidate == highlight) {
        painter.setPen(QPen(QColor(47, 111, 235), 2));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(m_candidate.adjusted(1, 1, -1, -1));

        if (!m_candidateTitle.isEmpty()) {
            QFont font = painter.font();
            font.setPixelSize(11);
            painter.setFont(font);
            QString title = m_candidateTitle;
            if (m_candidates.size() > 1) {
                title += QStringLiteral(" [%1/%2]").arg(m_candidateIndex + 1).arg(m_candidates.size());
            }
            title = painter.fontMetrics().elidedText(title, Qt::ElideRight, 460);
            const QRect textRect = painter.fontMetrics().boundingRect(title).adjusted(-6, -3, 6, 3);
            QRect tag(m_candidate.left(), m_candidate.top() - textRect.height() - 4,
                      textRect.width(), textRect.height());
            if (tag.top() < 0)
                tag.moveTop(m_candidate.top() + 4);
            tag = tag.intersected(rect().adjusted(2, 2, -2, -2));
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(20, 23, 28, 220));
            painter.drawRoundedRect(tag, 4, 4);
            painter.setPen(QColor(230, 237, 247));
            painter.drawText(tag, Qt::AlignCenter, title);
        }
    }

    if (m_dragMode == DragMode::NewSelection && !m_selection.isEmpty()) {
        painter.setPen(QPen(QColor(47, 111, 235), 2));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(m_selection.adjusted(1, 1, -1, -1));
        drawInfoBar(painter);
    }

    if (m_mouseInside) {
        painter.setPen(QPen(QColor(255, 255, 255, 70), 1));
        painter.drawLine(0, m_mousePos.y(), width(), m_mousePos.y());
        painter.drawLine(m_mousePos.x(), 0, m_mousePos.x(), height());
    }

    drawMagnifier(painter);
    drawHint(painter);
}

void OverlayWindow::drawSelectionChrome(QPainter& painter)
{
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 110), 3));
    painter.drawRect(m_selection.adjusted(-1, -1, 1, 1));
    painter.setPen(QPen(QColor(47, 111, 235), 2));
    painter.drawRect(m_selection.adjusted(-1, -1, 1, 1));

    for (const auto& handle : handleRects()) {
        const QRect r = handle.first;
        painter.setPen(QPen(QColor(20, 23, 28), 1));
        painter.setBrush(QColor(255, 255, 255, 240));
        painter.drawRect(r);
    }
}

void OverlayWindow::drawInfoBar(QPainter& painter)
{
    if (m_selection.isEmpty())
        return;

    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    const QPoint origin = globalTopLeft();
    const QString text = QStringLiteral("%1 × %2    (%3, %4)")
                             .arg(m_selection.width())
                             .arg(m_selection.height())
                             .arg(origin.x())
                             .arg(origin.y());
    const QRect textRect = painter.fontMetrics().boundingRect(text).adjusted(-8, -4, 8, 4);

    QRect bar(m_selection.left(), m_selection.top() - textRect.height() - 6,
              textRect.width(), textRect.height());
    if (bar.top() < 4)
        bar.moveTop(m_selection.top() + 6);
    bar = bar.intersected(rect().adjusted(2, 2, -2, -2));
    if (bar.isEmpty())
        return;

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(20, 23, 28, 210));
    painter.drawRoundedRect(bar, 4, 4);
    painter.setPen(QColor(230, 237, 247));
    painter.drawText(bar, Qt::AlignCenter, text);
}

void OverlayWindow::drawMagnifier(QPainter& painter)
{
    if (m_state != State::Selecting || !m_mouseInside)
        return;
    if (!m_config->getBool(cfg::kMagnifier, true))
        return;

    const int zoom = 6;
    const int cols = 19;
    const int rows = 13;
    const QRect sourceRect = canvasPixels(
        QRect(m_mousePos.x() - cols / 2, m_mousePos.y() - rows / 2, cols, rows));
    const QRect imageRect(0, 0, cols * zoom, rows * zoom);
    const int textHeight = 24;
    const QSize boxSize(imageRect.width() + 8, imageRect.height() + textHeight + 8);

    QPoint topLeft = m_mousePos + QPoint(20, 20);
    if (topLeft.x() + boxSize.width() > width() - 8)
        topLeft.setX(m_mousePos.x() - boxSize.width() - 20);
    if (topLeft.y() + boxSize.height() > height() - 8)
        topLeft.setY(m_mousePos.y() - boxSize.height() - 20);
    topLeft.setX(qMax(8, topLeft.x()));
    topLeft.setY(qMax(8, topLeft.y()));

    const QRect box(topLeft, boxSize);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(20, 23, 28, 235));
    painter.drawRoundedRect(box, 6, 6);

    const QRect zoomRect(box.left() + 4, box.top() + 4, imageRect.width(), imageRect.height());
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(zoomRect, m_snapshot.canvas, sourceRect);
    painter.restore();

    painter.setPen(QPen(QColor(255, 255, 255, 40), 1));
    for (int i = 1; i < cols; ++i)
        painter.drawLine(zoomRect.left() + i * zoom, zoomRect.top(),
                         zoomRect.left() + i * zoom, zoomRect.bottom());
    for (int j = 1; j < rows; ++j)
        painter.drawLine(zoomRect.left(), zoomRect.top() + j * zoom,
                         zoomRect.right(), zoomRect.top() + j * zoom);

    const QPoint center(zoomRect.left() + (cols / 2) * zoom, zoomRect.top() + (rows / 2) * zoom);
    painter.setPen(QPen(QColor(255, 77, 79), 1));
    painter.drawRect(QRect(center.x(), center.y(), zoom, zoom));

    QColor color(0, 0, 0);
    if (canvasRect().contains(m_mousePos))
        color = m_snapshot.canvas.pixelColor(canvasPixels(QRect(m_mousePos, QSize(1, 1))).topLeft());

    QFont mono(QStringLiteral("Consolas"));
    mono.setPixelSize(10);
    painter.setFont(mono);
    painter.setPen(QColor(230, 237, 247));
    const QRect textRect(box.left() + 6, zoomRect.bottom() + 4, box.width() - 12, textHeight - 4);
    const QString info = QStringLiteral("#%1  (%2, %3)")
                             .arg(color.name(QColor::HexRgb).mid(1).toUpper())
                             .arg(m_mousePos.x())
                             .arg(m_mousePos.y());
    painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, info);

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 60), 1));
    painter.drawRoundedRect(box.adjusted(0, 0, -1, -1), 6, 6);
}

void OverlayWindow::drawHint(QPainter& painter)
{
    if (m_state != State::Selecting)
        return;

    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    QString text;
    if (m_candidates.size() > 1) {
        text = QStringLiteral("拖动框选区域 · Tab/Shift+Tab 切换候选 · Ctrl+滚轮 微调 · Esc 取消");
    } else {
        text = QStringLiteral("拖动框选区域 · 单击识别窗口/控件 · Esc 取消");
    }
    const QRect textRect = painter.fontMetrics().boundingRect(text).adjusted(-12, -6, 12, 6);
    const QRect bar((width() - textRect.width()) / 2, height() - textRect.height() - 36,
                    textRect.width(), textRect.height());

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(20, 23, 28, 210));
    painter.drawRoundedRect(bar, 6, 6);
    painter.setPen(QColor(230, 237, 247));
    painter.drawText(bar, Qt::AlignCenter, text);
}

void OverlayWindow::mousePressEvent(QMouseEvent* event)
{
    m_mousePos = event->pos();
    m_mouseInside = true;

    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    if (m_state == State::Selecting) {
        // 单击也要能选中光标下的窗口：按下时立即探测，避免依赖此前的悬停。
        updateCandidate(event->pos(), true);
        m_dragMode = DragMode::NewSelection;
        m_dragStart = event->pos();
        m_dragStartRect = m_selection;
        m_selection = QRect();
        update();
        return;
    }

    const DragMode handle = handleAt(event->pos());
    if (handle != DragMode::None) {
        m_dragMode = handle;
        m_dragStart = event->pos();
        m_dragStartRect = m_selection;
        return;
    }

    if (m_selection.contains(event->pos())) {
        switch (m_tool) {
        case Tool::None:
            m_dragMode = DragMode::MoveSelection;
            m_dragStart = event->pos();
            m_dragStartRect = m_selection;
            setCursor(Qt::ClosedHandCursor);
            return;
        case Tool::Eraser:
            m_document->eraseAt(event->pos());
            return;
        case Tool::Text:
            insertTextAnnotation(event->pos());
            return;
        case Tool::Number:
            insertNumberAnnotation(event->pos());
            return;
        default:
            startDraft(event->pos());
            return;
        }
    }

    if (m_tool == Tool::None) {
        // 点击选区外部：重新开始框选
        m_state = State::Selecting;
        m_selection = QRect();
        m_dragMode = DragMode::NewSelection;
        m_dragStart = event->pos();
        m_dragStartRect = QRect();
        m_hasCandidate = false;
        if (m_toolbar)
            m_toolbar->hide();
        update();
    }
}

void OverlayWindow::mouseMoveEvent(QMouseEvent* event)
{
    m_mousePos = event->pos();
    m_mouseInside = true;

    if (m_dragMode == DragMode::NewSelection) {
        m_selection = QRect(m_dragStart, event->pos()).normalized().intersected(canvasRect());
        update();
        return;
    }

    if (m_dragMode == DragMode::MoveSelection) {
        const QPoint delta = event->pos() - m_dragStart;
        m_selection = m_dragStartRect.translated(delta);
        clampSelection();
        m_document->setSelection(m_selection);
        updateToolbarPosition();
        update();
        return;
    }

    if (m_dragMode != DragMode::None) {
        applyResize(event->pos());
        m_document->setSelection(m_selection);
        updateToolbarPosition();
        update();
        return;
    }

    if (m_drawing) {
        updateDraft(event->pos());
        return;
    }

    if (m_state == State::Selecting) {
        m_moveClock.restart();
        m_settleRetryLeft = 1;
        update();                 // 先让放大镜/准星跟随鼠标
        scheduleCandidateQuery(); // 推迟耗时的 UIA 查询
        return;
    }

    if (m_tool == Tool::Eraser && (event->buttons() & Qt::LeftButton)) {
        m_document->eraseAt(event->pos());
        return;
    }

    updateCursor(event->pos());
    update();
}

void OverlayWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(event);
        return;
    }

    if (m_drawing) {
        updateDraft(event->pos());
        m_dragMode = DragMode::None;
        commitDraft();
        return;
    }

    if (m_dragMode == DragMode::NewSelection) {
        m_selection = m_selection.normalized();
        if (m_selection.width() < 4 || m_selection.height() < 4) {
            // 未产生有效拖动时按单击处理：重新探测当前位置的窗口/控件。
            updateCandidate(event->pos(), true);
            if (m_hasCandidate && m_candidate.isValid())
                m_selection = m_candidate;
            else if (m_dragStartRect.isValid())
                m_selection = m_dragStartRect;
            else
                m_selection = QRect();
        }

        m_dragMode = DragMode::None;
        if (m_selection.width() >= 4 && m_selection.height() >= 4)
            enterEditing();
        else {
            m_state = State::Selecting;
            update();
        }
        return;
    }

    if (m_dragMode != DragMode::None) {
        m_dragMode = DragMode::None;
        if (m_state == State::Editing) {
            m_document->setSelection(m_selection);
            updateToolbarPosition();
            updateToolbarState();
            updateCursor(event->pos());
        }
        update();
    }
}

void OverlayWindow::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_state == State::Editing) {
        doCopy();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void OverlayWindow::wheelEvent(QWheelEvent* event)
{
    if (m_state == State::Selecting) {
        // Selecting 状态：Ctrl+滚轮循环切换候选窗口，普通滚轮忽略
        if ((event->modifiers() & Qt::ControlModifier) && !m_candidates.isEmpty()) {
            const int delta = event->angleDelta().y();
            cycleCandidate(delta > 0 ? 1 : -1);
            event->accept();
            return;
        }
        event->ignore();
        return;
    }
    if (m_state != State::Editing) {
        event->ignore();
        return;
    }
    const int delta = event->angleDelta().y();
    if (delta == 0)
        return;
    m_strokeWidth = qBound(1, m_strokeWidth + (delta > 0 ? 1 : -1), 40);
    if (m_widthSpin) {
        QSignalBlocker blocker(m_widthSpin);
        m_widthSpin->setValue(m_strokeWidth);
    }
    update();
    event->accept();
}

void OverlayWindow::keyPressEvent(QKeyEvent* event)
{
    const bool control = event->modifiers() & Qt::ControlModifier;

    if (event->key() == Qt::Key_Escape) {
        closeOverlay();
        return;
    }

    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (m_state == State::Selecting) {
            if (m_hasCandidate && m_candidate.isValid()) {
                m_selection = m_candidate;
                enterEditing();
            }
        } else {
            doCopy();
        }
        return;
    }

    if (m_state == State::Selecting && !m_candidates.isEmpty()) {
        if (event->key() == Qt::Key_Tab) {
            cycleCandidate(event->modifiers() & Qt::ShiftModifier ? -1 : 1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Greater || event->key() == Qt::Key_BracketRight) {
            cycleCandidate(1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Less || event->key() == Qt::Key_BracketLeft) {
            cycleCandidate(-1);
            event->accept();
            return;
        }
    }

    if (control) {
        switch (event->key()) {
        case Qt::Key_C:
            doCopy();
            return;
        case Qt::Key_S:
            doSave();
            return;
        case Qt::Key_T:
            doPin();
            return;
        case Qt::Key_Z:
            if (m_state == State::Editing) {
                if (event->modifiers() & Qt::ShiftModifier)
                    m_document->redo();
                else
                    m_document->undo();
            }
            return;
        case Qt::Key_Y:
            if (m_state == State::Editing)
                m_document->redo();
            return;
        default:
            break;
        }
    }

    if (m_state == State::Editing && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)) {
        m_document->eraseAt(m_mousePos);
        return;
    }

    if (m_state == State::Editing) {
        const int step = (event->modifiers() & Qt::ShiftModifier) ? 10 : 1;
        int dx = 0;
        int dy = 0;
        switch (event->key()) {
        case Qt::Key_Left: dx = -step; break;
        case Qt::Key_Right: dx = step; break;
        case Qt::Key_Up: dy = -step; break;
        case Qt::Key_Down: dy = step; break;
        default: break;
        }
        if (dx != 0 || dy != 0) {
            m_selection.translate(dx, dy);
            clampSelection();
            m_document->setSelection(m_selection);
            updateToolbarPosition();
            update();
            return;
        }
    }

    if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal
        || event->key() == Qt::Key_Minus) {
        m_strokeWidth = qBound(1, m_strokeWidth + ((event->key() == Qt::Key_Minus) ? -1 : 1), 40);
        if (m_widthSpin) {
            QSignalBlocker blocker(m_widthSpin);
            m_widthSpin->setValue(m_strokeWidth);
        }
        update();
        return;
    }

    QWidget::keyPressEvent(event);
}

void OverlayWindow::contextMenuEvent(QContextMenuEvent* event)
{
    // 右键直接退出截图，不再弹出菜单。
    event->accept();
    closeOverlay();
}

void OverlayWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // 打开时立即高亮光标下的窗口，无需先移动鼠标。
    m_mousePos = mapFromGlobal(QCursor::pos());
    m_hasCandidate = false;
    updateCandidate(m_mousePos, true);
}

void OverlayWindow::closeEvent(QCloseEvent* event)
{
    event->ignore();
    closeOverlay();
}

QImage OverlayWindow::composeImage() const
{
    if (m_selection.isEmpty())
        return QImage();
    return m_render->compose(m_snapshot.canvas, m_selection, m_document->annotations());
}

void OverlayWindow::doCopy()
{
    const QImage image = composeImage();
    if (image.isNull())
        return;
    emit requestCopy(image);
    if (m_config->getBool(cfg::kCopyAndClose, true)) {
        closeOverlay();
    } else {
        QToolTip::showText(mapToGlobal(m_selection.center()), QStringLiteral("已复制到剪贴板"),
                           this, QRect(), 1200);
    }
}

void OverlayWindow::doSave()
{
    const QImage image = composeImage();
    if (image.isNull())
        return;
    const bool quick = m_config->getBool(cfg::kQuickSave, false);
    // 先关闭置顶覆盖层，再打开保存对话框/进度窗口，避免被覆盖层挡住。
    closeOverlay();
    emit requestSave(image, quick);
}

void OverlayWindow::doPin()
{
    const QImage image = composeImage();
    if (image.isNull())
        return;
    const QPoint topLeft = globalTopLeft();
    closeOverlay();
    emit requestPin(image, topLeft);
}

void OverlayWindow::doOcr()
{
    const QImage image = composeImage();
    if (image.isNull())
        return;
    closeOverlay();
    emit requestOcr(image);
}

void OverlayWindow::doLongCapture()
{
    if (m_selection.isEmpty())
        return;
    QImage raw = m_snapshot.canvas.copy(canvasPixels(m_selection));
    raw.setDevicePixelRatio(1.0);
    const QRect region = globalSelection();
    closeOverlay();
    emit requestLongCapture(raw, region);
}

void OverlayWindow::closeOverlay()
{
    if (m_closed)
        return;
    m_closed = true;
    hide();
    if (m_toolbar)
        m_toolbar->hide();
    emit finished();
    deleteLater();
}

} // namespace mypin
