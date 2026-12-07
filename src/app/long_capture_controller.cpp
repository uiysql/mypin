#include "app/long_capture_controller.h"

#include "infra/config.h"
#include "infra/logger.h"
#include "services/screen_capture_service.h"

#include <QApplication>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace mypin {

namespace {

QVector<quint8> rowSignature(const QImage& image)
{
    QVector<quint8> signature;
    if (image.isNull())
        return signature;

    const QImage small = image.scaled(64, image.height(), Qt::IgnoreAspectRatio,
                                      Qt::FastTransformation)
                             .convertToFormat(QImage::Format_Grayscale8);
    signature.resize(small.height());
    for (int y = 0; y < small.height(); ++y) {
        const uchar* line = small.constScanLine(y);
        int sum = 0;
        int count = 0;
        for (int x = 0; x < small.width(); x += 2) {
            sum += line[x];
            ++count;
        }
        signature[y] = count > 0 ? static_cast<quint8>(sum / count) : 0;
    }
    return signature;
}

} // namespace

LongCaptureController::LongCaptureController(ScreenCaptureService* capture, Config* config, QObject* parent)
    : QObject(parent)
    , m_capture(capture)
    , m_config(config)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &LongCaptureController::onTick);
}

LongCaptureController::~LongCaptureController()
{
    if (m_timer)
        m_timer->stop();
    if (m_panel) {
        m_panel->hide();
        m_panel->deleteLater();
        m_panel = nullptr;
    }
}

void LongCaptureController::start(const QRect& globalRect, const QImage& initialFrame)
{
    if (initialFrame.isNull() || globalRect.isEmpty()) {
        emit cancelled();
        return;
    }

    m_region = globalRect.normalized();
    m_interval = qBound(100, m_config->getInt(cfg::kLongInterval, 220), 2000);
    m_maxHeight = qBound(2000, m_config->getInt(cfg::kLongMaxHeight, 20000), 60000);

    // 首帧与后续 captureRect 一样保持原生像素分辨率，不再按逻辑尺寸降采样。
    QImage frame = initialFrame;
    frame.setDevicePixelRatio(1.0);
    m_frameSize = frame.size();

    m_parts.clear();
    m_parts.append(frame);
    m_totalHeight = frame.height();
    m_failures = 0;

    m_tail = frame;
    m_tailSignature = rowSignature(m_tail);

    m_previewCanvas = frame.scaled(160, qMax(1, frame.height() * 160 / qMax(1, frame.width())),
                                   Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    m_running = true;
    m_finishing = false;
    buildPanel();
    updatePreview();

    m_timer->setInterval(m_interval);
    m_timer->start();

    Logger::info(QStringLiteral("long capture started: %1x%2 region %3,%4")
                     .arg(m_region.width())
                     .arg(m_region.height())
                     .arg(m_region.x())
                     .arg(m_region.y()));
}

void LongCaptureController::buildPanel()
{
    if (m_panel)
        return;

    m_panel = new QWidget();
    m_panel->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                            | Qt::NoDropShadowWindowHint);
    m_panel->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m_panel->setObjectName(QStringLiteral("longCapturePanel"));
    m_panel->setStyleSheet(QStringLiteral(R"(
QWidget#longCapturePanel {
    background: rgba(22,25,31,245);
    border: 1px solid rgba(255,255,255,0.12);
    border-radius: 10px;
}
QLabel { color: #E6EDF7; }
QLabel#longTitle { font-size: 14px; font-weight: bold; }
QLabel#longHint { color: #9AA6B8; }
QLabel#longStatus { color: #7FB2FF; font-family: Consolas, monospace; }
QLabel#longPreview { background: #14171C; border: 1px solid #343B47; border-radius: 6px; }
QPushButton { background: #2A2F38; border: 1px solid #3A424F; border-radius: 6px; padding: 5px 14px; color: #E6EDF7; }
QPushButton:hover { background: #343B47; }
QPushButton#longFinish { background: #2F6FEB; border-color: #2F6FEB; }
QPushButton#longFinish:hover { background: #3B7BF5; }
)"));

    auto* layout = new QVBoxLayout(m_panel);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    auto* title = new QLabel(QStringLiteral("滚动长截图"), m_panel);
    title->setObjectName(QStringLiteral("longTitle"));
    layout->addWidget(title);

    auto* hint = new QLabel(QStringLiteral("请在选区内向下滚动鼠标滚轮，内容会自动拼接。"), m_panel);
    hint->setObjectName(QStringLiteral("longHint"));
    hint->setWordWrap(true);
    hint->setMaximumWidth(230);
    layout->addWidget(hint);

    m_status = new QLabel(m_panel);
    m_status->setObjectName(QStringLiteral("longStatus"));
    m_status->setText(QStringLiteral("已拼接 %1 px").arg(m_totalHeight));
    layout->addWidget(m_status);

    m_preview = new QLabel(m_panel);
    m_preview->setObjectName(QStringLiteral("longPreview"));
    m_preview->setFixedSize(200, 120);
    m_preview->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_preview);

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);

    m_cancelButton = new QPushButton(QStringLiteral("取消"), m_panel);
    connect(m_cancelButton, &QPushButton::clicked, this, [this]() { finish(true); });
    buttons->addWidget(m_cancelButton);

    m_finishButton = new QPushButton(QStringLiteral("完成"), m_panel);
    m_finishButton->setObjectName(QStringLiteral("longFinish"));
    connect(m_finishButton, &QPushButton::clicked, this, [this]() { finish(false); });
    buttons->addWidget(m_finishButton);

    layout->addLayout(buttons);

    m_panel->adjustSize();
    const QSize panelSize = m_panel->size();

    QRect desktop;
    for (QScreen* screen : QGuiApplication::screens())
        desktop = desktop.united(screen->geometry());

    int x = m_region.right() - panelSize.width();
    int y = m_region.bottom() + 12;
    if (y + panelSize.height() > desktop.bottom() - 8)
        y = m_region.top() - panelSize.height() - 12;
    x = qBound(desktop.left() + 8, x, qMax(desktop.left() + 8, desktop.right() - panelSize.width() - 8));
    y = qBound(desktop.top() + 8, y, qMax(desktop.top() + 8, desktop.bottom() - panelSize.height() - 8));

    m_panel->move(x, y);
    m_panel->show();
    m_panel->raise();
}

int LongCaptureController::findOverlap(const QImage& frame) const
{
    if (m_tail.isNull() || m_tailSignature.isEmpty())
        return -1;

    const QVector<quint8> frameSignature = rowSignature(frame);
    if (frameSignature.isEmpty())
        return -1;

    const int frameHeight = frame.height();
    const int tailHeight = m_tail.height();
    const int maxOverlap = qMin(tailHeight, frameHeight - 8);
    if (maxOverlap < 8)
        return -1;

    for (int overlap = maxOverlap; overlap >= 8; --overlap) {
        const int samples = qBound(4, overlap / 10, 24);
        int error = 0;
        for (int i = 0; i < samples; ++i) {
            const int row = (i * (overlap - 1)) / qMax(1, samples - 1);
            const int tailIndex = tailHeight - overlap + row;
            if (tailIndex < 0 || tailIndex >= m_tailSignature.size() || row >= frameSignature.size())
                break;
            error += qAbs(static_cast<int>(m_tailSignature.at(tailIndex))
                          - static_cast<int>(frameSignature.at(row)));
        }
        if (error / samples <= 9)
            return overlap;
    }
    return -1;
}

void LongCaptureController::updateTail(const QImage& appendedPart)
{
    const int maxRows = m_frameSize.height();
    const int totalRows = m_tail.height() + appendedPart.height();

    QImage combined(m_frameSize.width(), totalRows, QImage::Format_ARGB32_Premultiplied);
    combined.fill(Qt::transparent);
    QPainter painter(&combined);
    painter.drawImage(0, 0, m_tail);
    painter.drawImage(0, m_tail.height(), appendedPart);
    painter.end();

    if (totalRows > maxRows)
        m_tail = combined.copy(0, totalRows - maxRows, combined.width(), maxRows);
    else
        m_tail = combined;

    m_tailSignature = rowSignature(m_tail);
}

bool LongCaptureController::appendFrame(const QImage& frame, int overlap)
{
    const int newHeight = frame.height() - overlap;
    if (newHeight <= 0)
        return false;

    const QImage part = frame.copy(0, overlap, frame.width(), newHeight);
    m_parts.append(part);
    m_totalHeight += newHeight;
    updateTail(part);

    // 预览画布按比例缩放增量追加，避免重复合成大图。
    const int previewWidth = 160;
    const int previewHeight = qMax(1, part.height() * previewWidth / qMax(1, part.width()));
    const QImage scaledPart = part.scaled(previewWidth, previewHeight, Qt::IgnoreAspectRatio,
                                          Qt::SmoothTransformation);
    QImage preview(m_previewCanvas.width(),
                   m_previewCanvas.height() + scaledPart.height(),
                   QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&preview);
    painter.drawImage(0, 0, m_previewCanvas);
    painter.drawImage(0, m_previewCanvas.height(), scaledPart);
    painter.end();
    m_previewCanvas = preview;
    return true;
}

void LongCaptureController::updatePreview()
{
    if (!m_preview || m_previewCanvas.isNull())
        return;
    const QPixmap pixmap = QPixmap::fromImage(
        m_previewCanvas.scaled(m_preview->size() - QSize(6, 6), Qt::KeepAspectRatio,
                               Qt::SmoothTransformation));
    m_preview->setPixmap(pixmap);
}

void LongCaptureController::onTick()
{
    if (!m_running || m_finishing)
        return;

    QImage frame = m_capture->captureRect(m_region);
    if (frame.isNull()) {
        ++m_failures;
        if (m_status)
            m_status->setText(QStringLiteral("抓屏失败，正在重试…"));
        return;
    }

    if (frame.size() != m_frameSize)
        frame = frame.scaled(m_frameSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const int overlap = findOverlap(frame);
    if (overlap < 8) {
        ++m_failures;
        if (m_status) {
            m_status->setText(m_failures >= 4
                                  ? QStringLiteral("未匹配到重叠，请慢一些滚动")
                                  : QStringLiteral("已拼接 %1 px").arg(m_totalHeight));
        }
        return;
    }

    if (overlap >= frame.height() - 2) {
        m_failures = 0;
        return;
    }

    m_failures = 0;

    const int newHeight = frame.height() - overlap;
    if (m_totalHeight + newHeight > m_maxHeight) {
        m_timer->stop();
        m_running = false;
        QMessageBox::information(m_panel, QStringLiteral("长截图"),
                                 QStringLiteral("已达到最大拼接高度 %1 像素，已停止采集并保留当前结果。")
                                     .arg(m_maxHeight));
        finish(false);
        return;
    }

    if (!appendFrame(frame, overlap))
        return;

    if (m_status)
        m_status->setText(QStringLiteral("已拼接 %1 px").arg(m_totalHeight));
    updatePreview();
}

void LongCaptureController::finish(bool userCancelled)
{
    if (m_finishing)
        return;
    m_finishing = true;
    m_running = false;
    m_timer->stop();

    if (m_panel) {
        m_panel->hide();
        m_panel->deleteLater();
        m_panel = nullptr;
    }

    if (userCancelled) {
        Logger::info(QStringLiteral("long capture cancelled at %1 px").arg(m_totalHeight));
        emit cancelled();
        return;
    }

    if (m_parts.isEmpty() || m_totalHeight <= 0) {
        emit cancelled();
        return;
    }

    QImage result(m_frameSize.width(), m_totalHeight, QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    int y = 0;
    for (const QImage& part : m_parts) {
        painter.drawImage(0, y, part);
        y += part.height();
    }
    painter.end();

    Logger::info(QStringLiteral("long capture finished: %1x%2").arg(result.width()).arg(result.height()));
    emit finished(result);
}

} // namespace mypin
