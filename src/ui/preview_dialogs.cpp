#include "ui/preview_dialogs.h"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

namespace mypin {

ImagePreviewDialog::ImagePreviewDialog(const QImage& image, const QString& title, QWidget* parent)
    : QDialog(parent)
    , m_image(image)
{
    setWindowTitle(title);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(false);
    scroll->setAlignment(Qt::AlignCenter);

    auto* view = new QLabel(scroll);
    view->setPixmap(QPixmap::fromImage(image));
    view->setStyleSheet(QStringLiteral("background: #14171C;"));
    scroll->setWidget(view);
    layout->addWidget(scroll, 1);

    m_info = new QLabel(this);
    m_info->setText(QStringLiteral("%1 × %2 像素").arg(image.width()).arg(image.height()));
    m_info->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    layout->addWidget(m_info);

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);

    auto* copyButton = new QPushButton(QStringLiteral("复制"), this);
    connect(copyButton, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setImage(m_image);
        m_info->setText(QStringLiteral("已复制到剪贴板"));
        emit copyRequested(m_image);
    });
    buttons->addWidget(copyButton);

    auto* saveButton = new QPushButton(QStringLiteral("保存…"), this);
    saveButton->setDefault(true);
    connect(saveButton, &QPushButton::clicked, this, [this]() { emit saveRequested(m_image); });
    buttons->addWidget(saveButton);

    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(closeButton);

    layout->addLayout(buttons);

    const QSize available = parent ? parent->window()->screen()->availableGeometry().size()
                                   : QGuiApplication::primaryScreen()->availableGeometry().size();
    resize(qMin(available.width() * 4 / 5, qMax(640, image.width() + 80)),
           qMin(available.height() * 4 / 5, qMax(480, image.height() + 120)));
}

OcrResultDialog::OcrResultDialog(const QString& text, const QString& provider, const QString& error,
                                 QWidget* parent)
    : QDialog(parent)
    , m_text(text)
{
    setWindowTitle(QStringLiteral("识别结果"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(560, 420);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    auto* header = new QLabel(QStringLiteral("提供方：%1").arg(provider), this);
    header->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    layout->addWidget(header);

    if (!error.isEmpty()) {
        auto* errorLabel = new QLabel(error, this);
        errorLabel->setWordWrap(true);
        errorLabel->setStyleSheet(QStringLiteral(
            "background: rgba(255,77,79,0.12); border: 1px solid rgba(255,77,79,0.5);"
            "border-radius: 6px; padding: 8px; color: #FFB4B6;"));
        layout->addWidget(errorLabel);
    }

    m_edit = new QPlainTextEdit(this);
    m_edit->setPlainText(text);
    m_edit->setReadOnly(text.isEmpty());
    m_edit->setPlaceholderText(QStringLiteral("识别结果将显示在这里"));
    layout->addWidget(m_edit, 1);

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);

    auto* copyButton = new QPushButton(QStringLiteral("复制全部"), this);
    copyButton->setEnabled(!text.isEmpty());
    connect(copyButton, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(m_edit->toPlainText());
        m_edit->setFocus();
        m_edit->selectAll();
    });
    buttons->addWidget(copyButton);

    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    closeButton->setDefault(true);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(closeButton);

    layout->addLayout(buttons);
}

} // namespace mypin
