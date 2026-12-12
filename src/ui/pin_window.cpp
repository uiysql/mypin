#include "ui/pin_window.h"

#include "infra/logger.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QCursor>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>
#include <functional>

#include <algorithm>

#include <windows.h>

namespace mypin {

namespace {

constexpr int kShadowPadding = 14;   // 阴影占用的窗口内边距（图像外侧）
constexpr int kCornerRadius = 0;
constexpr int kShadowRadius = 4;     // 阴影层的小圆角，柔化四角

// 在 rect 外围画阴影，color 控制色调（灰色=不选中，蓝色=选中）。
void drawShadow(QPainter& painter, const QRectF& rect, int padding, const QColor& color)
{
    // 多层从外到内 alpha 递增，制造柔和边缘
    const int layers = qMax(6, padding);
    for (int i = layers; i >= 1; --i) {
        const qreal ratio = i / (qreal)layers;   // 外层 1.0 → 内层 0.0
        const qreal spread = padding * ratio;
        // alpha 从外层 0 渐变到内层 ~maxAlpha（柔和）
        const int alpha = qBound(0, (int)(color.alpha() * (1 - ratio) * (1 - ratio)), color.alpha());
        if (alpha <= 0)
            continue;

        QColor layerColor = color;
        layerColor.setAlpha(alpha);

        // 用圆角矩形叠加，避免 fillRect 直角叠加导致四角锋利
        const QRectF layerRect = rect.adjusted(-spread, -spread, spread, spread);
        const qreal radius = kShadowRadius + spread * 0.4;  // 外层圆角稍大，渐变更自然
        QPainterPath path;
        path.addRoundedRect(layerRect, radius, radius);
        painter.fillPath(path, layerColor);
    }
}

// 根据选中态返回阴影颜色：灰色（未选中）/ 蓝色（选中）
QColor shadowColor(bool selected)
{
    if (selected)
        return QColor(47, 111, 235, 55);   // 柔和蓝
    return QColor(0, 0, 0, 38);            // 柔和灰
}

QImage grayscaleImage(const QImage& image)
{
    QImage result = image.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < result.height(); ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            const QRgb pixel = line[x];
            const int gray = qGray(pixel);
            line[x] = qRgba(gray, gray, gray, qAlpha(pixel));
        }
    }
    result.setDevicePixelRatio(image.devicePixelRatio());
    return result;
}

QImage invertedImage(const QImage& image)
{
    QImage result = image.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < result.height(); ++y) {
        QRgb* line = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            const QRgb pixel = line[x];
            line[x] = qRgba(255 - qRed(pixel), 255 - qGreen(pixel), 255 - qBlue(pixel), qAlpha(pixel));
        }
    }
    result.setDevicePixelRatio(image.devicePixelRatio());
    return result;
}

QSize logicalImageSize(const QImage& image)
{
    const qreal dpr = image.devicePixelRatio() > 0 ? image.devicePixelRatio() : 1.0;
    return QSize(qRound(image.width() / dpr), qRound(image.height() / dpr));
}

// 中日韩字符（含全角标点）：中文之间不补空格。
bool isCjk(QChar ch)
{
    const ushort u = ch.unicode();
    return (u >= 0x2E80 && u <= 0x9FFF)      // CJK 部首 / 汉字
        || (u >= 0xF900 && u <= 0xFAFF)      // 兼容汉字
        || (u >= 0xFF00 && u <= 0xFFEF);     // 全角字符
}

// 字符宽度估计（以行高为单位），用于把词块 bbox 按字符比例切分。
qreal charWeight(QChar ch)
{
    if (ch.isSpace())
        return 0.35;
    if (isCjk(ch))
        return 1.0;
    if (ch.isUpper() || ch.isDigit())
        return 0.62;
    if (ch.isLower())
        return 0.52;
    return 0.45;
}

bool cellContains(const QRectF& rect, const QPoint& pos)
{
    return rect.adjusted(-1.0, -1.0, 1.0, 1.0).contains(pos);
}
// 把 text[from, from+count) 按字符宽度比例铺满 rect。
void layoutChars(const QString& text, int from, int count, const QRectF& rect,
                 int wordIndex, QVector<TextCell>& out)
{
    if (count <= 0 || rect.width() <= 0.0)
        return;
    qreal total = 0.0;
    for (int i = 0; i < count; ++i)
        total += charWeight(text.at(from + i));
    if (total <= 0.0)
        total = count;

    qreal x = rect.left();
    for (int i = 0; i < count; ++i) {
        const QChar ch = text.at(from + i);
        qreal w = rect.width() * charWeight(ch) / total;
        if (w < 1.0)
            w = 1.0;
        TextCell cell;
        cell.rect = QRectF(x, rect.top(), w, rect.height());
        cell.ch = ch;
        cell.wordIndex = wordIndex;
        out.append(cell);
        x += w;
    }
}

} // namespace

PinWindow::PinWindow(const QImage& image, const PinState& state, QWidget* parent)
    : QWidget(parent)
    , m_original(image)
    , m_image(image)
    , m_state(state)
{
    const QPoint requestedPosition = state.position;
    setWindowTitle(QStringLiteral("贴图"));
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);

    m_badge = new QLabel(this);
    m_badge->setStyleSheet(QStringLiteral(
        "background: rgba(15,17,21,190); color: #F2F6FC; border-radius: 4px; padding: 2px 6px; font-size: 11px;"));
    m_badge->hide();

    m_badgeTimer = new QTimer(this);
    m_badgeTimer->setSingleShot(true);
    m_badgeTimer->setInterval(900);
    connect(m_badgeTimer, &QTimer::timeout, m_badge, &QLabel::hide);

    m_state.scale = qBound(0.1, m_state.scale, 8.0);
    m_state.opacity = qBound(0.15, m_state.opacity, 1.0);

    applyFlags();
    applyShadow();
    setWindowOpacity(m_state.opacity);
    rebuildSize(QPoint());

    QPoint position = requestedPosition;
    if (position.isNull())
        position = QCursor::pos() - QPoint(width() / 2, height() / 2);

    // state.position 语义：**图像**左上角在屏幕上的位置。
    // 窗口有 padding（阴影），需要补偿让图像对齐到 state.position。
    const int pad = m_state.shadow ? kShadowPadding : 0;
    const QPoint windowTopLeft(position.x() - pad, position.y() - pad);
    const QRect target = clampToDesktop(QRect(windowTopLeft, size()));
    // clampToDesktop 可能调整了窗口位置，同步算回图像左上角
    m_state.position = QPoint(target.topLeft().x() + pad, target.topLeft().y() + pad);
    move(target.topLeft());
}

void PinWindow::applyFlags()
{
    Qt::WindowFlags flags = Qt::Tool | Qt::FramelessWindowHint;
    if (m_state.alwaysOnTop)
        flags |= Qt::WindowStaysOnTopHint;
    if (m_state.clickThrough)
        flags |= Qt::WindowTransparentForInput;
    setWindowFlags(flags);
}

void PinWindow::applyShadow()
{
    // 阴影通过 paintEvent 手工绘制，无需 QGraphicsEffect 或 DWM 调用。
    update();
}

void PinWindow::setShadowEnabled(bool enabled)
{
    if (m_state.shadow == enabled)
        return;
    m_state.shadow = enabled;
    rebuildSize(QPoint());  // 阴影开关改变窗口 padding → 重算 size
    update();
    emit changed(this);
}

void PinWindow::rebuildSize(const QPoint& anchorGlobal)
{
    Q_UNUSED(anchorGlobal)
    if (m_image.isNull())
        return;

    const int pad = m_state.shadow ? kShadowPadding : 0;

    // 图像尺寸 = scale 后
    const QSize base = logicalImageSize(m_image);
    const QSize imageSize(qMax(24, qRound(base.width() * m_state.scale)),
                          qMax(24, qRound(base.height() * m_state.scale)));

    // 窗口 size = 图像 + 两侧 padding（阴影区域）
    const QSize windowSize(m_state.shadow ? imageSize.width() + 2 * kShadowPadding : imageSize.width(),
                           m_state.shadow ? imageSize.height() + 2 * kShadowPadding : imageSize.height());

    // 窗口左上角 = 图像左上角（state.position） - pad
    const QPoint windowTopLeft = QPoint(m_state.position.x() - pad, m_state.position.y() - pad);
    const QRect fixed = clampToDesktop(QRect(windowTopLeft, windowSize));
    setFixedSize(windowSize);
    setGeometry(fixed);
    // 同步：图像左上角 = 窗口左上角 + pad
    m_state.position = QPoint(fixed.topLeft().x() + pad, fixed.topLeft().y() + pad);
}

void PinWindow::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QElapsedTimer paintClock; // 临时诊断：绘制耗时
    paintClock.start();
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform, true);

    // 不要 adjusted(0.5) —— 0.5px 空洞在 Windows DWM 分层窗口上会渲染成黑色 1px 边框
    const QRectF windowRect = QRectF(rect());

    // 图像区域（窗口中间 padding 位置）
    const int pad = m_state.shadow ? kShadowPadding : 0;
    const QRectF imageRect = windowRect.adjusted(pad, pad, -pad, -pad);

    if (m_state.shadow) {
        // ★ 阴影向外：围绕图像区域（imageRect）向外延伸 padding
        const bool selected = hasFocus() || isActiveWindow();
        drawShadow(painter, imageRect, kShadowPadding, shadowColor(selected));
    }

    // 图像填充 + 绘制
    QPainterPath path;
    path.addRoundedRect(imageRect, kCornerRadius, kCornerRadius);
    painter.setClipPath(path);
    painter.fillPath(path, QColor(20, 22, 26));
    // 原图按 1:1 绘制并关闭平滑缩放，避免贴图文字被重采样发虚。
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(imageRect.toRect(), m_image);
    painter.setClipping(false);

    // 线性文本选择高亮：逐字符覆盖半透明蓝色
    if (m_selectingText && m_selAnchor >= 0 && m_selEnd >= 0 && m_selAnchor != m_selEnd) {
        painter.save();
        painter.setClipRect(imageRect.toRect());
        painter.setPen(Qt::NoPen);
        const QColor hi(47, 111, 235, 95);
        for (const QRectF& r : selectedCharRects(m_selAnchor, m_selEnd))
            painter.fillRect(r, hi);
        painter.restore();
    }

    painter.end(); // 临时诊断：含最终合成提交，统计整帧耗时
    const qint64 paintMs = paintClock.elapsed();
    if (paintMs > 30) {
        Logger::info(QStringLiteral("pin-paint-slow: %1ms %2x%3")
                         .arg(paintMs).arg(width()).arg(height()));
    }
}

void PinWindow::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MidButton) {
        // 中键：恢复原始尺寸（100%）与不透明度（100%）
        setOpacityValue(1.0);
        setScale(1.0, QCursor::pos());
        showBadge(QStringLiteral("已恢复原始尺寸与透明度"));
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    // 命中窗口边缘 → 拖拽缩放（优先于文字选择与移动）
    const Qt::Edges edges = resizeEdgeAt(event->pos());
    if (edges != Qt::Edges()) {
        m_resizing = true;
        m_resizeEdges = edges;
        m_resizeStartPos = event->globalPos();
        m_resizeStartGeom = geometry();
        m_resizeStartScale = m_state.scale;
        event->accept();
        return;
    }

    // 有 OCR 文字层且点击落在文字行上 → 进入文字选择
    if (!m_ocrWords.isEmpty() && isOverText(event->pos())) {
        m_selectingText = true;
        m_selAnchor = cellIndexAt(event->pos());
        m_selEnd = m_selAnchor;
        m_pressPos = event->pos();
        // 此时还没有可见高亮（anchor == end），无需整窗重绘
        event->accept();
        return;
    }

    // 默认：左键按住 → 拖动窗口。
    // 逐帧自己 move() 时，半透明置顶窗口每一帧都要重新提交给 DWM 合成，
    // 拖动开头会明显掉帧；改为交给系统原生拖动（WM_NCLBUTTONDOWN + HTCAPTION），
    // 由系统直接搬移窗口，始终跟手。
    if (HWND hwnd = reinterpret_cast<HWND>(winId())) {
        QElapsedTimer moveClock; // 临时诊断：原生拖动总耗时
        moveClock.start();
        setCursor(Qt::ClosedHandCursor);
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, static_cast<WPARAM>(HTCAPTION), 0);
        setCursor(Qt::ArrowCursor);

        // 拖动结束：收回到桌面范围内并同步 state.position（系统拖动不会再发 mouseRelease）
        const QRect fixed = clampToDesktop(geometry());
        if (fixed != geometry())
            setGeometry(fixed);
        const int pad = m_state.shadow ? kShadowPadding : 0;
        m_state.position = QPoint(fixed.topLeft().x() + pad, fixed.topLeft().y() + pad);
        Logger::info(QStringLiteral("pin-native-move: %1ms %2x%3 -> %4,%5")
                         .arg(moveClock.elapsed()).arg(width()).arg(height())
                         .arg(fixed.x()).arg(fixed.y()));
        emit changed(this);
        event->accept();
        return;
    }

    // 兜底：拿不到原生窗口句柄时退回手动拖动
    m_dragging = true;
    m_dragOffset = event->globalPos() - frameGeometry().topLeft();
    setCursor(Qt::ClosedHandCursor);
    event->accept();
}

void PinWindow::mouseMoveEvent(QMouseEvent* event)
{
    if (m_resizing) {
        resizeFromDrag(event->globalPos());
        event->accept();
        return;
    }

    if (m_selectingText) {
        const int cell = cellIndexAt(event->pos());
        if (cell >= 0 && cell != m_selEnd) {
            // 只重绘旧/新选区包围盒：全屏贴图整窗重绘一帧要几十毫秒，逐帧重绘会积压事件
            const QRect before = selectionBounds(m_selAnchor, m_selEnd);
            m_selEnd = cell;
            const QRect after = selectionBounds(m_selAnchor, m_selEnd);
            update(before.united(after).adjusted(-2, -2, 2, 2));
        }
        event->accept();
        return;
    }

    if (m_dragging) {
        QPoint target = event->globalPos() - m_dragOffset;
        move(target);
        event->accept();
        return;
    }

    // 无按键悬停：边缘 → 缩放光标；命中文字 → 工字形；否则箭头（可拖拽窗口）
    const Qt::Edges edges = resizeEdgeAt(event->pos());
    if (edges != Qt::Edges()) {
        const bool l = edges & Qt::LeftEdge, r = edges & Qt::RightEdge;
        const bool t = edges & Qt::TopEdge, b = edges & Qt::BottomEdge;
        if ((l || r) && (t || b))
            // 左上/右下沿 "\" 对角线缩放 → SizeFDiagCursor(IDC_SIZENWSE)；
            // 右上/左下沿 "/" 对角线缩放 → SizeBDiagCursor(IDC_SIZENESW)。
            setCursor((l && t) || (r && b) ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
        else if (l || r)
            setCursor(Qt::SizeHorCursor);
        else
            setCursor(Qt::SizeVerCursor);
    } else if (!m_ocrWords.isEmpty() && isOverText(event->pos())) {
        setCursor(Qt::IBeamCursor);
    } else {
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseMoveEvent(event);
}

void PinWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseReleaseEvent(event);
        return;
    }

    if (m_resizing) {
        m_resizing = false;
        setCursor(Qt::ArrowCursor);
        showBadge(QStringLiteral("缩放 %1%").arg(qRound(m_state.scale * 100)));
        emit changed(this);
        event->accept();
        return;
    }

    if (m_selectingText) {
        const QRect dirty = selectionBounds(m_selAnchor, m_selEnd);
        m_selectingText = false;
        QString text;
        const bool dragged = (event->pos() - m_pressPos).manhattanLength() >= 3;
        if (dragged && m_selAnchor != m_selEnd)
            text = collectLinearSelection(m_selAnchor, m_selEnd);
        else
            text = wordTextAtCaret(m_selAnchor);
        if (!text.isEmpty()) {
            QApplication::clipboard()->setText(text);
            showBadge(QStringLiteral("已复制 %1 个字符").arg(text.length()));
        }
        m_selAnchor = -1;
        m_selEnd = -1;
        update(dirty.adjusted(-2, -2, 2, 2));
        event->accept();
        return;
    }

    if (m_dragging) {
        m_dragging = false;
        setCursor(Qt::ArrowCursor);
        const QRect fixed = clampToDesktop(geometry());
        setGeometry(fixed);
        // state.position = 图像左上角 = 窗口左上角 + pad
        const int pad = m_state.shadow ? kShadowPadding : 0;
        m_state.position = QPoint(fixed.topLeft().x() + pad, fixed.topLeft().y() + pad);
        emit changed(this);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void PinWindow::wheelEvent(QWheelEvent* event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        event->ignore();
        return;
    }

    if (event->modifiers() & Qt::ControlModifier) {
        const qreal step = (delta > 0 ? 0.05 : -0.05);
        setOpacityValue(m_state.opacity + step);
    } else {
        const qreal factor = delta > 0 ? 1.1 : 1.0 / 1.1;
        setScale(m_state.scale * factor, event->globalPos());
    }
    event->accept();
}

void PinWindow::contextMenuEvent(QContextMenuEvent* event)
{
    QMenu menu(this);
    auto addAction = [&menu](const QString& text, std::function<void()> handler) {
        QAction* action = menu.addAction(text);
        QObject::connect(action, &QAction::triggered, &menu, handler);
        return action;
    };

    addAction(QStringLiteral("复制图片"), [this]() { QApplication::clipboard()->setImage(m_image); });
    addAction(QStringLiteral("另存为…"), [this]() { emit saveRequested(this); });
    menu.addSeparator();
    addAction(QStringLiteral("识别文字"), [this]() { emit requestOcr(m_image); });
    menu.addSeparator();

    QMenu* scaleMenu = menu.addMenu(QStringLiteral("缩放"));
    auto addScale = [scaleMenu](const QString& text, std::function<void()> handler) {
        QAction* action = scaleMenu->addAction(text);
        QObject::connect(action, &QAction::triggered, scaleMenu, handler);
    };
    addScale(QStringLiteral("100%"), [this]() { setScale(1.0, QCursor::pos()); });
    addScale(QStringLiteral("放大"), [this]() { setScale(m_state.scale * 1.1, QCursor::pos()); });
    addScale(QStringLiteral("缩小"), [this]() { setScale(m_state.scale / 1.1, QCursor::pos()); });

    QMenu* opacityMenu = menu.addMenu(QStringLiteral("透明度"));
    const QList<int> levels = { 100, 75, 50, 25 };
    for (int percent : levels) {
        QAction* action = opacityMenu->addAction(QStringLiteral("%1%").arg(percent));
        connect(action, &QAction::triggered, opacityMenu,
                [this, percent]() { setOpacityValue(percent / 100.0); });
    }

    QMenu* transformMenu = menu.addMenu(QStringLiteral("图像处理"));
    auto addTransform = [transformMenu](const QString& text, std::function<void()> handler) {
        QAction* action = transformMenu->addAction(text);
        QObject::connect(action, &QAction::triggered, transformMenu, handler);
    };
    addTransform(QStringLiteral("向左旋转"), [this]() { transformImage(-90, false, false, false, false); });
    addTransform(QStringLiteral("向右旋转"), [this]() { transformImage(90, false, false, false, false); });
    addTransform(QStringLiteral("水平翻转"), [this]() { transformImage(0, true, false, false, false); });
    addTransform(QStringLiteral("垂直翻转"), [this]() { transformImage(0, false, true, false, false); });
    addTransform(QStringLiteral("灰度"), [this]() { transformImage(0, false, false, true, false); });
    addTransform(QStringLiteral("反色"), [this]() { transformImage(0, false, false, false, true); });
    transformMenu->addSeparator();
    addTransform(QStringLiteral("恢复原图"), [this]() { resetImage(); });

    menu.addSeparator();
    QAction* onTop = menu.addAction(QStringLiteral("置顶"));
    onTop->setCheckable(true);
    onTop->setChecked(m_state.alwaysOnTop);
    connect(onTop, &QAction::triggered, this, [this](bool checked) { setAlwaysOnTop(checked); });

    QAction* shadowAction = menu.addAction(QStringLiteral("阴影"));
    shadowAction->setCheckable(true);
    shadowAction->setChecked(m_state.shadow);
    connect(shadowAction, &QAction::triggered, this, [this](bool checked) { setShadowEnabled(checked); });

    QAction* through = menu.addAction(QStringLiteral("鼠标穿透"));
    through->setCheckable(true);
    through->setChecked(m_state.clickThrough);
    connect(through, &QAction::triggered, this, [this](bool checked) { setClickThrough(checked); });

    addAction(QStringLiteral("隐藏"), [this]() { hidePin(); });
    menu.addSeparator();
    addAction(QStringLiteral("关闭"), [this]() { close(); });

    menu.exec(event->globalPos());
}

void PinWindow::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        // 正在选择文字时 Esc 取消选择，否则关闭窗口
        if (m_selectingText) {
            m_selectingText = false;
            m_selAnchor = -1;
            m_selEnd = -1;
            update();
            event->accept();
            return;
        }
        close();
        return;
    }
    if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
        setScale(m_state.scale * 1.1, QCursor::pos());
        return;
    }
    if (event->key() == Qt::Key_Minus) {
        setScale(m_state.scale / 1.1, QCursor::pos());
        return;
    }
    QWidget::keyPressEvent(event);
}

void PinWindow::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    update();  // 焦点变化 → 阴影颜色变蓝
}

void PinWindow::focusOutEvent(QFocusEvent* event)
{
    QWidget::focusOutEvent(event);
    update();  // 失焦 → 阴影颜色变灰
}

void PinWindow::closeEvent(QCloseEvent* event)
{
    m_state.visible = false;
    const int pad = m_state.shadow ? kShadowPadding : 0;
    m_state.position = QPoint(pos().x() + pad, pos().y() + pad);
    emit closed(this);
    event->accept();
}

void PinWindow::setClickThrough(bool enabled)
{
    if (m_state.clickThrough == enabled)
        return;
    m_state.clickThrough = enabled;
    applyFlags();
    show();
    emit changed(this);
}

void PinWindow::setAlwaysOnTop(bool enabled)
{
    if (m_state.alwaysOnTop == enabled)
        return;
    m_state.alwaysOnTop = enabled;
    applyFlags();
    show();
    emit changed(this);
}

void PinWindow::setOpacityValue(qreal opacity)
{
    const qreal next = qBound(0.15, opacity, 1.0);
    if (qFuzzyCompare(next, m_state.opacity))
        return;
    m_state.opacity = next;
    setWindowOpacity(next);
    showBadge(QStringLiteral("透明度 %1%").arg(qRound(next * 100)));
    emit changed(this);
}

void PinWindow::setScale(qreal scale, const QPoint& anchorGlobal)
{
    const qreal next = qBound(0.1, scale, 8.0);
    if (qAbs(next - m_state.scale) < 0.0001)
        return;

    const QPoint oldTopLeft = geometry().topLeft();
    const QPoint anchor = anchorGlobal.isNull() ? geometry().center() : anchorGlobal;
    const QPoint offset = anchor - oldTopLeft;
    const qreal ratio = next / m_state.scale;

    const QSize base = logicalImageSize(m_image);
    const QSize imageSize(qMax(24, qRound(base.width() * next)),
                          qMax(24, qRound(base.height() * next)));
    m_state.scale = next;
    m_rowsDirty = true;
    const QSize windowSize(m_state.shadow ? imageSize.width() + 2 * kShadowPadding : imageSize.width(),
                           m_state.shadow ? imageSize.height() + 2 * kShadowPadding : imageSize.height());
    setFixedSize(windowSize);

    QPoint newTopLeft(anchor.x() - qRound(offset.x() * ratio),
                      anchor.y() - qRound(offset.y() * ratio));
    const QRect targetRect = clampToDesktop(QRect(newTopLeft, windowSize));
    setGeometry(targetRect);
    // state.position = 图像左上角 = 窗口左上角 + pad
    const int pad = m_state.shadow ? kShadowPadding : 0;
    m_state.position = QPoint(targetRect.topLeft().x() + pad, targetRect.topLeft().y() + pad);

    showBadge(QStringLiteral("缩放 %1%").arg(qRound(next * 100)));
    emit changed(this);
}

void PinWindow::hidePin()
{
    m_state.visible = false;
    hide();
    emit changed(this);
}

void PinWindow::showPin()
{
    m_state.visible = true;
    show();
    emit changed(this);
}

void PinWindow::showBadge(const QString& text)
{
    m_badge->setText(text);
    m_badge->adjustSize();
    m_badge->move(8, 8);
    m_badge->show();
    m_badge->raise();
    m_badgeTimer->start();
}

void PinWindow::transformImage(int rotation, bool flipH, bool flipV, bool grayscale, bool invert)
{
    QImage image = m_image;
    if (rotation != 0)
        image = image.transformed(QTransform().rotate(rotation), Qt::SmoothTransformation);
    if (flipH)
        image = image.mirrored(true, false);
    if (flipV)
        image = image.mirrored(false, true);
    if (grayscale)
        image = grayscaleImage(image);
    if (invert)
        image = invertedImage(image);

    m_image = image;
    m_image.setDevicePixelRatio(m_original.devicePixelRatio());
    m_cacheDirty = true;
    rebuildSize(QPoint());  // 内部已正确处理 state.position = 图像左上角
    update();
    emit changed(this);
}

void PinWindow::resetImage()
{
    m_image = m_original;
    m_cacheDirty = true;
    rebuildSize(QPoint());
    update();
    emit changed(this);
}

QRect PinWindow::clampToDesktop(const QRect& rect) const
{
    const auto screens = QGuiApplication::screens();
    QRect desktop;
    for (QScreen* screen : screens)
        desktop = desktop.united(screen->geometry());
    if (desktop.isEmpty())
        return rect;

    QRect result = rect;
    const int margin = 48;
    if (result.right() < desktop.left() + margin)
        result.moveLeft(desktop.left() + margin - result.width());
    if (result.left() > desktop.right() - margin)
        result.moveLeft(desktop.right() - margin);
    if (result.bottom() < desktop.top() + margin)
        result.moveTop(desktop.top() + margin - result.height());
    if (result.top() > desktop.bottom() - margin)
        result.moveTop(desktop.bottom() - margin);
    return result;
}

QRect PinWindow::imageWidgetRect() const
{
    const int pad = m_state.shadow ? kShadowPadding : 0;
    return QRect(rect().x() + pad, rect().y() + pad,
                 rect().width() - 2 * pad, rect().height() - 2 * pad);
}

Qt::Edges PinWindow::resizeEdgeAt(const QPoint& pos) const
{
    // 命中带：图像矩形四边向内 8px（含阴影 padding 区域，方便抓取）
    constexpr int kBand = 8;
    const QRect ir = imageWidgetRect();
    Qt::Edges edges;
    if (pos.x() <= ir.left() + kBand)
        edges |= Qt::LeftEdge;
    if (pos.x() >= ir.right() - kBand)
        edges |= Qt::RightEdge;
    if (pos.y() <= ir.top() + kBand)
        edges |= Qt::TopEdge;
    if (pos.y() >= ir.bottom() - kBand)
        edges |= Qt::BottomEdge;
    return edges;
}

void PinWindow::resizeFromDrag(const QPoint& globalPos)
{
    const QPoint delta = globalPos - m_resizeStartPos;
    const QSize base = logicalImageSize(m_image);
    const QRect start = m_resizeStartGeom;
    const qreal startScale = m_resizeStartScale;   // 以按下时的倍率为基准，避免历史位移被重复累加

    // 等比缩放：把鼠标位移投影到被拖边/角的运动方向上，求最接近鼠标的倍率
    // （最小二乘）。单边拖拽时即 t = ±dx / W（1:1 跟随）；拖角时为
    // t = (sx·W·dx + sy·H·dy) / (W²+H²)，角点始终贴着鼠标。
    // 此前按“变化更大的轴”取倍率，横幅图片拖角时会按 W/H 倍速跑，不跟手。
    const bool horiz = m_resizeEdges & (Qt::LeftEdge | Qt::RightEdge);
    const bool vert = m_resizeEdges & (Qt::TopEdge | Qt::BottomEdge);
    const qreal w = qMax(1, base.width());
    const qreal h = qMax(1, base.height());
    const int sx = (m_resizeEdges & Qt::RightEdge) ? 1 : -1;  // 拖右边为正、左边为负
    const int sy = (m_resizeEdges & Qt::TopEdge) ? -1 : 1;    // 拖下边为正、上边为负
    qreal t = 0.0, denom = 0.0;
    if (horiz) {
        t += sx * w * delta.x();
        denom += w * w;
    }
    if (vert) {
        t += sy * h * delta.y();
        denom += h * h;
    }
    qreal next = startScale;
    if (denom > 0.0)
        next = startScale + t / denom;
    next = qBound(0.1, next, 8.0);

    // 固定点 = 拖拽边的对边（窗口坐标），保证拖动时对边不动
    QPoint anchor = start.topLeft();
    if (m_resizeEdges & Qt::LeftEdge)
        anchor.setX(start.right());
    else if (m_resizeEdges & Qt::RightEdge)
        anchor.setX(start.left());
    if (m_resizeEdges & Qt::TopEdge)
        anchor.setY(start.bottom());
    else if (m_resizeEdges & Qt::BottomEdge)
        anchor.setY(start.top());

    const qreal ratio = next / startScale;
    const QSize imageSize(qMax(24, qRound(base.width() * next)),
                          qMax(24, qRound(base.height() * next)));
    const int padSize = m_state.shadow ? 2 * kShadowPadding : 0;
    const QSize windowSize(imageSize.width() + padSize, imageSize.height() + padSize);
    const QPoint offset = anchor - start.topLeft();
    QPoint newTopLeft(anchor.x() - qRound(offset.x() * ratio),
                      anchor.y() - qRound(offset.y() * ratio));

    m_state.scale = next;
    m_rowsDirty = true;
    setFixedSize(windowSize);
    const QRect target = clampToDesktop(QRect(newTopLeft, windowSize));
    setGeometry(target);
    const int pad = m_state.shadow ? kShadowPadding : 0;
    m_state.position = QPoint(target.topLeft().x() + pad, target.topLeft().y() + pad);
    update();
}

void PinWindow::setOcrWords(const QVector<OcrWord>& words)
{
    QElapsedTimer clock; // 临时诊断：OCR 文字层写入耗时
    clock.start();
    m_ocrWords = words;
    m_rowsDirty = true;
    m_selAnchor = -1;
    m_selEnd = -1;
    update();
    Logger::info(QStringLiteral("pin-ocr-words: %1 words, %2ms")
                     .arg(words.size()).arg(clock.elapsed()));
}

QRectF PinWindow::mapImageRect(const QRect& box) const
{
    const qreal dpr = m_image.devicePixelRatio() > 0 ? m_image.devicePixelRatio() : 1.0;
    const qreal scale = m_state.scale;
    const int pad = m_state.shadow ? kShadowPadding : 0;
    // word bbox 是图像物理像素坐标 → 映射到窗口物理像素坐标
    return QRectF(
        pad + box.x() / dpr * scale,
        pad + box.y() / dpr * scale,
        box.width() / dpr * scale,
        box.height() / dpr * scale);
}

QRectF PinWindow::wordWidgetRect(const OcrWord& word) const
{
    return mapImageRect(word.boundingBox);
}

void PinWindow::ensureRows() const
{
    if (!m_rowsDirty)
        return;
    m_rows.clear();
    m_rowOffsets.clear();
    m_totalCells = 0;
    m_rowsDirty = false;
    if (m_ocrWords.isEmpty())
        return;

    // 先按 y/x 排序，再按垂直重叠 >40% 聚成同一行。
    QVector<int> order(m_ocrWords.size());
    for (int i = 0; i < m_ocrWords.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [this](int a, int b) {
        const QRectF ra = wordWidgetRect(m_ocrWords[a]);
        const QRectF rb = wordWidgetRect(m_ocrWords[b]);
        if (qRound(ra.top()) != qRound(rb.top()))
            return ra.top() < rb.top();
        return ra.left() < rb.left();
    });

    // 按「垂直中心」聚类成行：同一行文字中心接近。若沿用“相邻词垂直重叠 >40%”，
    // 字高差异大的词（数字、标点、大小写混排）会被拆到别的行，导致那部分文字
    // 无法从同行起选、选不到。
    struct RowGroup
    {
        qreal top = 1e9;
        qreal bottom = -1e9;
        QVector<int> words;
    };
    QVector<RowGroup> groups;
    for (int idx : order) {
        const QRectF wr = wordWidgetRect(m_ocrWords[idx]);
        const qreal cy = wr.center().y();
        int best = -1;
        qreal bestDist = 1e9;
        for (int g = 0; g < groups.size(); ++g) {
            const qreal gh = groups[g].bottom - groups[g].top;
            const qreal gcy = (groups[g].top + groups[g].bottom) / 2.0;
            const qreal limit = 0.6 * qMax(gh, wr.height());
            const qreal d = qAbs(cy - gcy);
            if (d <= limit && d < bestDist) {
                bestDist = d;
                best = g;
            }
        }
        if (best < 0) {
            RowGroup group;
            group.top = wr.top();
            group.bottom = wr.bottom();
            group.words.append(idx);
            groups.append(group);
        } else {
            groups[best].top = qMin(groups[best].top, wr.top());
            groups[best].bottom = qMax(groups[best].bottom, wr.bottom());
            groups[best].words.append(idx);
        }
    }
    std::sort(groups.begin(), groups.end(), [](const RowGroup& a, const RowGroup& b) {
        return a.top < b.top;
    });

    // 每行按 x 排序，再把每个词块的文字展开成字符单元。
    for (const RowGroup& group : groups) {
        QVector<int> sortedRow = group.words;
        std::sort(sortedRow.begin(), sortedRow.end(), [this](int a, int b) {
            return wordWidgetRect(m_ocrWords[a]).left() < wordWidgetRect(m_ocrWords[b]).left();
        });
        QVector<TextCell> cells;
        for (int idx : sortedRow) {
            const OcrWord& word = m_ocrWords[idx];
            const QString& text = word.text;
            if (text.isEmpty())
                continue;
            const QRectF wr = wordWidgetRect(word);

            // 按墨水分段分配字符：段宽对应真实文字块，段间空白不对应字符，
            // 字符就不会“漂”进空白，中间的文字也能准确命中。
            QVector<QRectF> segRects;
            for (const QRect& seg : word.segments) {
                const QRectF r = mapImageRect(seg);
                if (r.width() > 0.5)
                    segRects.append(r);
            }
            if (segRects.isEmpty())
                segRects.append(wr);

            qreal totalSegW = 0.0;
            for (const QRectF& r : segRects)
                totalSegW += r.width();
            if (totalSegW <= 0.0) {
                segRects = QVector<QRectF>{ wr };
                totalSegW = wr.width();
            }

            QVector<qreal> cum(text.size() + 1, 0.0);
            for (int i = 0; i < text.size(); ++i)
                cum[i + 1] = cum[i] + charWeight(text.at(i));
            const qreal totalW = cum.last();

            int from = 0;
            qreal accW = 0.0;
            for (int s = 0; s < segRects.size(); ++s) {
                accW += segRects.at(s).width();
                int to = text.size();
                if (s + 1 < segRects.size()) {
                    const qreal fracEnd = totalSegW > 0.0 ? accW / totalSegW : 1.0;
                    to = from;
                    while (to < text.size() && cum.at(to + 1) < fracEnd * totalW)
                        ++to;
                }
                if (to > from) {
                    layoutChars(text, from, to - from, segRects.at(s), idx, cells);
                    from = to;
                }
            }
            if (from < text.size())  // 兜底：剩余字符放进最后一段
                layoutChars(text, from, text.size() - from, segRects.last(), idx, cells);
        }
        if (cells.isEmpty())
            continue;
        m_rowOffsets.append(m_totalCells);
        m_totalCells += cells.size();
        m_rows.append(cells);
    }
}

int PinWindow::rowNear(qreal widgetY) const
{
    ensureRows();
    int best = -1;
    qreal bestDist = -1.0;
    for (int r = 0; r < m_rows.size(); ++r) {
        if (m_rows[r].isEmpty())
            continue;
        qreal top = 1e9, bottom = -1e9;
        for (const TextCell& c : m_rows[r]) {
            top = qMin(top, c.rect.top());
            bottom = qMax(bottom, c.rect.bottom());
        }
        const qreal height = bottom - top;
        const qreal tolerance = qMax<qreal>(4.0, height * 0.35);
        qreal dist = 0.0;
        if (widgetY < top)
            dist = top - widgetY;
        else if (widgetY > bottom)
            dist = widgetY - bottom;
        if (dist > tolerance)
            continue;
        if (bestDist < 0.0 || dist < bestDist) {
            bestDist = dist;
            best = r;
        }
    }
    return best;
}

int PinWindow::cellIndexAt(const QPoint& widgetPos) const
{
    ensureRows();
    for (int r = 0; r < m_rows.size(); ++r) {
        const QVector<TextCell>& cells = m_rows[r];
        for (int i = 0; i < cells.size(); ++i) {
            if (cellContains(cells[i].rect, widgetPos))
                return m_rowOffsets[r] + i;
        }
    }
    const int row = rowNear(widgetPos.y());
    if (row < 0)
        return -1;
    const QVector<TextCell>& cells = m_rows[row];
    if (cells.isEmpty())
        return -1;
    // 返回鼠标所在（或水平最近）的字符单元：按在哪个字符上就选中哪个字符。
    int best = 0;
    qreal bestDist = -1.0;
    for (int i = 0; i < cells.size(); ++i) {
        const QRectF& r = cells[i].rect;
        qreal d = 0.0;
        if (widgetPos.x() < r.left())
            d = r.left() - widgetPos.x();
        else if (widgetPos.x() > r.right())
            d = widgetPos.x() - r.right();
        if (bestDist < 0.0 || d < bestDist) {
            bestDist = d;
            best = i;
        }
        if (d <= 0.0)
            break;
    }
    return m_rowOffsets[row] + best;
}

bool PinWindow::isOverText(const QPoint& widgetPos) const
{
    ensureRows();
    for (const QVector<TextCell>& cells : m_rows) {
        for (const TextCell& cell : cells){
            if (cellContains(cell.rect, widgetPos))
                return true;
        }
    }
    return false;
}

QString PinWindow::collectLinearSelection(int anchor, int end) const
{
    ensureRows();
    const int lo = qMin(anchor, end);
    const int hi = qMax(anchor, end);
    if (lo < 0 || m_totalCells == 0 || hi >= m_totalCells || lo > hi)
        return QString();

    QString out;
    int prevRow = -1;
    int prevWord = -1;
    const QRectF* prevRect = nullptr;
    for (int i = lo; i <= hi; ++i) {
        const int row = rowForCell(i);
        if (row < 0)
            continue;
        const int local = i - m_rowOffsets[row];
        if (local < 0 || local >= m_rows[row].size())
            continue;
        const TextCell& cell = m_rows[row][local];
        if (row != prevRow) {
            if (prevRow >= 0)
                out += QLatin1Char('\n');
        } else if (cell.wordIndex != prevWord && prevRect) {
            // 同行不同词块之间：仅西文词间距才补空格，中文之间不插空格。
            const qreal gap = cell.rect.left() - prevRect->right();
            const qreal height = qMin(prevRect->height(), cell.rect.height());
            const QChar a = out.isEmpty() ? QChar() : out.at(out.size() - 1);
            const QChar b = cell.ch;
            const bool latin = !a.isNull() && !b.isNull() && !b.isSpace() && !isCjk(a) && !isCjk(b);
            if (latin && gap > qMax<qreal>(2.0, height * 0.25))
                out += QLatin1Char(' ');
        }
        out += cell.ch;
        prevRow = row;
        prevWord = cell.wordIndex;
        prevRect = &cell.rect;
    }
    return out;
}

QVector<QRectF> PinWindow::selectedCharRects(int anchor, int end) const
{
    ensureRows();
    QVector<QRectF> rects;
    const int lo = qMin(anchor, end);
    const int hi = qMax(anchor, end);
    if (lo < 0 || m_totalCells == 0 || hi >= m_totalCells || lo > hi)
        return rects;
    for (int i = lo; i <= hi; ++i) {
        const int row = rowForCell(i);
        if (row < 0)
            continue;
        const int local = i - m_rowOffsets[row];
        if (local >= 0 && local < m_rows[row].size())
            rects.append(m_rows[row][local].rect);
    }
    return rects;
}

QRect PinWindow::selectionBounds(int anchor, int end) const
{
    ensureRows();
    const int lo = qMin(anchor, end);
    const int hi = qMax(anchor, end);
    if (lo < 0 || m_totalCells == 0 || hi >= m_totalCells || lo > hi)
        return QRect();

    QRectF bounds;
    bool first = true;
    for (int i = lo; i <= hi; ++i) {
        const int row = rowForCell(i);
        if (row < 0)
            continue;
        const int local = i - m_rowOffsets[row];
        if (local < 0 || local >= m_rows[row].size())
            continue;
        bounds = first ? m_rows[row][local].rect : bounds.united(m_rows[row][local].rect);
        first = false;
    }
    return first ? QRect() : bounds.toAlignedRect();
}

int PinWindow::rowForCell(int index) const
{
    if (m_rowOffsets.isEmpty())
        return -1;
    const auto it = std::upper_bound(m_rowOffsets.begin(), m_rowOffsets.end(), index);
    const int row = static_cast<int>(it - m_rowOffsets.begin()) - 1;
    return row >= 0 ? row : -1;
}

QString PinWindow::wordTextAtCaret(int caret) const
{
    ensureRows();
    if (caret < 0 || m_totalCells == 0 || caret >= m_totalCells)
        return QString();
    const int row = rowForCell(caret);
    if (row < 0)
        return QString();
    const int local = caret - m_rowOffsets[row];
    if (local < 0 || local >= m_rows[row].size())
        return QString();
    const int wi = m_rows[row][local].wordIndex;
    if (wi < 0 || wi >= m_ocrWords.size())
        return QString();
    return m_ocrWords[wi].text;
}

} // namespace mypin
