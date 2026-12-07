#pragma once

#include <QDialog>
#include <QImage>

class QLabel;
class QPlainTextEdit;

namespace mypin {

// 长截图/图片预览：只负责显示与发起保存、复制意图，不直接写文件。
class ImagePreviewDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ImagePreviewDialog(const QImage& image, const QString& title, QWidget* parent = nullptr);

signals:
    void saveRequested(const QImage& image);
    void copyRequested(const QImage& image);

private:
    QImage m_image;
    QLabel* m_info = nullptr;
};

// 识别结果窗口：文本可编辑、复制，失败时给出原因。
class OcrResultDialog : public QDialog
{
    Q_OBJECT
public:
    OcrResultDialog(const QString& text, const QString& provider, const QString& error,
                    QWidget* parent = nullptr);

private:
    QString m_text;
    QPlainTextEdit* m_edit = nullptr;
};

} // namespace mypin
