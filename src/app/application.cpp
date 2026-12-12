#include "app/application.h"

#include "app/action_registry.h"
#include "app/long_capture_controller.h"
#include "app/pin_manager.h"
#include "domain/capture_document.h"
#include "infra/config.h"
#include "infra/logger.h"
#include "infra/paths.h"
#include "infra/task_scheduler.h"
#include "platform/screen_mapper.h"
#include "platform/hotkey_manager.h"
#include "platform/win_window_query.h"
#include "services/image_io_service.h"
#include "services/ocr_service.h"
#include "services/ocr_rapid_provider.h"
#include "services/ocr_windows_provider.h"
#include "services/render_service.h"
#include "services/screen_capture_service.h"
#include "ui/overlay_window.h"
#include "ui/preview_dialogs.h"
#include "ui/settings_dialog.h"
#include "ui/theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QIcon>
#include <QLinearGradient>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <functional>
#include <stdexcept>

namespace mypin {

namespace {

QImage textToImage(const QString& text)
{
    QFont font(QStringLiteral("Microsoft YaHei UI"));
    font.setPixelSize(16);
    QFontMetrics metrics(font);

    const int maxWidth = 520;
    const QRect bounds = metrics.boundingRect(QRect(0, 0, maxWidth, 9000), Qt::TextWordWrap, text);
    const int margin = 16;

    QImage image(qMax(180, bounds.width() + margin * 2),
                 qMax(56, bounds.height() + margin * 2),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(250, 251, 253));

    QPainter painter(&image);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setFont(font);
    painter.setPen(QColor(30, 34, 40));
    painter.drawText(QRect(margin, margin, bounds.width(), bounds.height()), Qt::TextWordWrap, text);
    painter.end();
    return image;
}

} // namespace

Application::Application(QObject* parent)
    : QObject(parent)
{
    m_config = new Config(this);
    m_capture = new ScreenCaptureService();
    m_ocr = new OcrService();
    m_ocr->addProvider(std::make_unique<RapidOcrProvider>());
    m_ocr->addProvider(std::make_unique<WindowsOcrProvider>());
    m_tasks = new TaskScheduler(this);
    m_hotkeys = new HotkeyManager(this);
    m_actions = new ActionRegistry(this);
    m_pins = new PinManager(m_config, this);

    connect(m_hotkeys, &HotkeyManager::hotkeyPressed, this, [this](int id) {
        switch (id) {
        case 1: requestCapture(); break;
        case 2: pinFromClipboard(); break;
        case 3: m_pins->toggleVisibility(); break;
        case 4: m_pins->setAllClickThrough(!m_pins->allClickThrough()); break;
        default: break;
        }
    });

    connect(m_pins, &PinManager::saveRequested, this,
            [this](const QImage& image) { saveImage(image, false, nullptr); });
    connect(m_pins, &PinManager::ocrRequested, this,
            [this](const QImage& image) { handleOcr(image); });
    connect(m_pins, &PinManager::pinCreated, this,
            [this](PinWindow* pin) { handlePinOcr(pin); });
    connect(m_pins, &PinManager::message, this, [this](const QString& text) { notify(text); });
}

Application::~Application()
{
    delete m_capture;
    m_capture = nullptr;
    delete m_ocr;
    m_ocr = nullptr;
    delete m_trayMenu;
    m_trayMenu = nullptr;
}

void Application::start()
{
    // 临时诊断：UI 线程卡顿监控（间隔 >60ms 时记录），用于定位拖动掉帧
    {
        auto* stallClock = new QElapsedTimer;
        stallClock->start();
        auto* watchdog = new QTimer(this);
        watchdog->setTimerType(Qt::PreciseTimer);
        watchdog->setInterval(10);
        connect(watchdog, &QTimer::timeout, this, [stallClock]() {
            const qint64 elapsed = stallClock->elapsed();
            stallClock->restart();
            if (elapsed > 60)
                Logger::info(QStringLiteral("ui-stall: %1ms").arg(elapsed));
        });
        watchdog->start();
    }

    m_config->load();
    {
        const QString engine = m_config->getString(cfg::kOcrProvider, QStringLiteral("rapidocr"));
        m_ocr->setActiveProvider(engine);
        if (!m_ocr->isAvailable()) {
            const QString fallback = m_ocr->firstAvailableProviderId();
            if (!fallback.isEmpty()) {
                Logger::warn(QStringLiteral("OCR 引擎 '%1' 不可用（%2），自动回退到 '%3'")
                                 .arg(engine, m_ocr->providerUnavailableReason(engine),
                                      m_ocr->providerName(fallback)));
                m_ocr->setActiveProvider(fallback);
                m_config->set(cfg::kOcrProvider, fallback);
            } else {
                Logger::warn(QStringLiteral("没有可用的 OCR 引擎：%1")
                                 .arg(m_ocr->providerUnavailableReason(engine)));
            }
        }
    }
    theme::apply(qApp, m_config->getString(cfg::kTheme, QStringLiteral("system")));

    connect(m_tasks, &TaskScheduler::finished, this,
            [this](quint64 id, bool success, const QString& error) {
                if (id == m_saveTask) {
                    const QString path = m_savePath;
                    m_saveTask = 0;
                    m_savePath.clear();
                    if (m_progress) {
                        m_progress->close();
                        m_progress->deleteLater();
                        m_progress = nullptr;
                    }
                    if (success) {
                        notify(QStringLiteral("已保存：%1").arg(path));
                    } else if (error != QStringLiteral("任务已取消")) {
                        QMessageBox::warning(
                            nullptr, QStringLiteral("保存失败"),
                            QStringLiteral("%1\n\n请检查目标目录是否存在、权限是否足够或磁盘空间是否充足。")
                                .arg(error));
                    }
                    return;
                }

                if (id == m_ocrTask) {
                    m_ocrTask = 0;
                    const QString provider = m_ocr->activeProviderName();
                    if (!m_ocrResult) {
                        auto* dialog = new OcrResultDialog(QString(), provider, error, nullptr);
                        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
                        dialog->show();
                        return;
                    }
                    const OcrResult result = *m_ocrResult;
                    m_ocrResult.reset();
                    auto* dialog = new OcrResultDialog(result.text, provider,
                                                       result.success ? QString() : result.error, nullptr);
                    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
                    dialog->show();
                    dialog->raise();
                    return;
                }

                // 贴图自动 OCR：把识别到的文字层回传给对应 PinWindow
                auto it = m_pinOcrResults.find(id);
                if (it != m_pinOcrResults.end()) {
                    const std::shared_ptr<OcrResult> result = it.value();
                    m_pinOcrResults.remove(id);
                    QPointer<PinWindow> pin = m_pinOcrPins.value(id);
                    m_pinOcrPins.remove(id);
                    if (pin && result) {
                        pin->setOcrWords(result->words);
                        if (!result->success && !result->error.isEmpty())
                            Logger::info(QStringLiteral("pin OCR: %1").arg(result->error));
                    }
                }
            });

    connect(m_tasks, &TaskScheduler::progress, this,
            [this](quint64 id, int percent, const QString& text) {
                if (id == m_saveTask && m_progress && !text.isEmpty())
                    m_progress->setLabelText(QStringLiteral("%1（%2%）").arg(text).arg(percent));
            });

    setupActions();
    setupTray();
    registerHotkeys();

    if (m_config->getBool(cfg::kPinRestore, true))
        m_pins->restoreState();

    connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        m_config->save();
        m_pins->saveStateNow();
    });

    notify(QStringLiteral("MyPin 已就绪：F1 截图，F3 剪贴板贴图，托盘菜单可打开设置。"));
    Logger::info(QStringLiteral("application started"));
}

void Application::setupActions()
{
    auto add = [this](const QString& id, const QString& name, const QString& group,
                      const QString& shortcut, std::function<void()> handler) {
        Action action;
        action.id = id;
        action.name = name;
        action.group = group;
        action.defaultShortcut = QKeySequence(shortcut);
        action.handler = std::move(handler);
        m_actions->add(action);
    };

    add(action_ids::kCapture, QStringLiteral("截图"), QStringLiteral("捕捉"),
        m_config->getString(cfg::kHotkeyCapture, QStringLiteral("F1")), [this]() { requestCapture(); });
    add(action_ids::kCaptureWindow, QStringLiteral("活动窗口截图"), QStringLiteral("捕捉"), QString(),
        [this]() { requestWindowCapture(); });
    add(action_ids::kPinClipboard, QStringLiteral("剪贴板贴图"), QStringLiteral("贴图"),
        m_config->getString(cfg::kHotkeyPinClipboard, QStringLiteral("F3")),
        [this]() { pinFromClipboard(); });
    add(action_ids::kTogglePins, QStringLiteral("显示/隐藏全部贴图"), QStringLiteral("贴图"),
        m_config->getString(cfg::kHotkeyTogglePins, QStringLiteral("F4")),
        [this]() { m_pins->toggleVisibility(); });
    add(action_ids::kToggleClickThrough, QStringLiteral("切换贴图鼠标穿透"), QStringLiteral("贴图"),
        m_config->getString(cfg::kHotkeyToggleClickThrough, QStringLiteral("F6")),
        [this]() { m_pins->setAllClickThrough(!m_pins->allClickThrough()); });
    add(action_ids::kCloseAllPins, QStringLiteral("关闭全部贴图"), QStringLiteral("贴图"), QString(),
        [this]() { m_pins->closeAll(); });
    add(action_ids::kSettings, QStringLiteral("设置"), QStringLiteral("系统"), QString(),
        [this]() { showSettings(false); });
    add(action_ids::kHelp, QStringLiteral("帮助"), QStringLiteral("系统"), QString(),
        [this]() { showSettings(true); });
    add(action_ids::kQuit, QStringLiteral("退出"), QStringLiteral("系统"), QString(),
        [this]() { quit(); });
}

void Application::setupTray()
{
    m_tray = new QSystemTrayIcon(theme::appIcon(), this);
    m_tray->setToolTip(QStringLiteral("MyPin · 截图与贴图"));

    m_trayMenu = new QMenu();
    auto hint = [this](const QString& key) {
        const QString value = m_config->getString(key);
        return value.isEmpty() ? QString() : QStringLiteral("    %1").arg(value);
    };
    auto add = [this](const QString& text, std::function<void()> handler) {
        QAction* action = m_trayMenu->addAction(text);
        connect(action, &QAction::triggered, this, [handler]() { handler(); });
    };

    add(QStringLiteral("截图") + hint(cfg::kHotkeyCapture), [this]() { requestCapture(); });
    add(QStringLiteral("活动窗口截图"), [this]() { requestWindowCapture(); });
    m_trayMenu->addSeparator();
    add(QStringLiteral("剪贴板贴图") + hint(cfg::kHotkeyPinClipboard), [this]() { pinFromClipboard(); });
    add(QStringLiteral("显示/隐藏全部贴图") + hint(cfg::kHotkeyTogglePins),
        [this]() { m_pins->toggleVisibility(); });
    add(QStringLiteral("切换贴图鼠标穿透") + hint(cfg::kHotkeyToggleClickThrough),
        [this]() { m_pins->setAllClickThrough(!m_pins->allClickThrough()); });
    add(QStringLiteral("关闭全部贴图"), [this]() { m_pins->closeAll(); });
    m_trayMenu->addSeparator();
    add(QStringLiteral("设置…"), [this]() { showSettings(false); });
    add(QStringLiteral("帮助 / 关于"), [this]() { showSettings(true); });
    m_trayMenu->addSeparator();
    add(QStringLiteral("退出"), [this]() { quit(); });

    m_tray->setContextMenu(m_trayMenu);
    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        // 左键单击托盘图标直接开始截图；双击的第一下也会触发 Trigger，故忽略 DoubleClick。
        if (reason == QSystemTrayIcon::Trigger)
            requestCapture();
    });
    m_tray->show();
}

void Application::registerHotkeys()
{
    m_hotkeys->unregisterAll();

    struct Entry
    {
        int id;
        QString key;
        QString name;
    };

    const QVector<Entry> entries = {
        { 1, cfg::kHotkeyCapture, QStringLiteral("截图") },
        { 2, cfg::kHotkeyPinClipboard, QStringLiteral("剪贴板贴图") },
        { 3, cfg::kHotkeyTogglePins, QStringLiteral("显示/隐藏全部贴图") },
        { 4, cfg::kHotkeyToggleClickThrough, QStringLiteral("切换贴图鼠标穿透") },
    };

    QStringList errors;
    for (const Entry& entry : entries) {
        const QString sequenceText = m_config->getString(entry.key);
        if (sequenceText.isEmpty())
            continue;
        QString error;
        if (!m_hotkeys->registerHotkey(entry.id, QKeySequence(sequenceText), &error))
            errors.append(QStringLiteral("%1：%2").arg(entry.name, error));
    }

    if (!errors.isEmpty()) {
        const QString message = QStringLiteral("部分全局快捷键未能注册：\n%1\n\n可在设置中修改为其他组合。")
                                    .arg(errors.join(QLatin1Char('\n')));
        notify(message);
        Logger::warn(message);
    }
}

void Application::requestCapture()
{
    if (m_long) {
        notify(QStringLiteral("长截图进行中，请先完成或取消。"));
        return;
    }
    if (m_overlay) {
        m_overlay->raise();
        m_overlay->activateWindow();
        m_overlay->setFocus();
        return;
    }

    const CaptureSnapshot snapshot = m_capture->captureAll();
    if (!snapshot.isValid()) {
        notify(QStringLiteral("抓屏失败：无法获取屏幕画面，请稍后重试。"));
        return;
    }

    auto* overlay = new OverlayWindow(snapshot, m_config);
    m_overlay = overlay;

    connect(overlay, &OverlayWindow::finished, this, [this]() { m_overlay = nullptr; });
    connect(overlay, &OverlayWindow::requestCopy, this,
            [this](const QImage& image) { handleCopy(image); });
    connect(overlay, &OverlayWindow::requestSave, this,
            [this](const QImage& image, bool quick) { saveImage(image, quick, nullptr); });
    connect(overlay, &OverlayWindow::requestPin, this,
            [this](const QImage& image, const QPoint& topLeft) { m_pins->createPin(image, topLeft); });
    connect(overlay, &OverlayWindow::requestOcr, this,
            [this](const QImage& image) { handleOcr(image); });
    connect(overlay, &OverlayWindow::requestLongCapture, this,
            [this](const QImage& image, const QRect& rect) { handleLongCapture(image, rect); });

    overlay->show();
    overlay->raise();
    overlay->activateWindow();
    overlay->setFocus();
}

void Application::requestWindowCapture()
{
    const QRect rect = WinWindowQuery::activeWindowRect();
    if (rect.isEmpty()) {
        notify(QStringLiteral("未找到可截图的活动窗口。"));
        return;
    }
    requestCapture();
    if (m_overlay)
        m_overlay->preselect(rect);
}

void Application::handleCopy(const QImage& image)
{
    if (image.isNull())
        return;
    QApplication::clipboard()->setImage(image);
    notify(QStringLiteral("已复制 %1 × %2 截图，可直接粘贴。").arg(image.width()).arg(image.height()));
}

void Application::saveImage(const QImage& image, bool quick, QWidget* parent)
{
    if (image.isNull())
        return;
    if (m_saveTask != 0) {
        notify(QStringLiteral("正在保存上一张图片，请稍候。"));
        return;
    }

    QString format = m_config->getString(cfg::kSaveFormat, QStringLiteral("png")).toLower();
    QString path;

    if (quick) {
        path = defaultSavePath(image);
        format = ImageIoService::formatFromPath(path);
        if (!resolveTargetPath(&path, parent, false))
            return;
    } else {
        const QString suggested = defaultSavePath(image);
        path = QFileDialog::getSaveFileName(parent, QStringLiteral("保存截图"), suggested,
                                            ImageIoService::fileFilter());
        if (path.isEmpty())
            return;
        format = QFileInfo(path).suffix().isEmpty()
            ? format
            : ImageIoService::formatFromPath(path);
        path = ImageIoService::ensureExtension(path, format);
        if (!resolveTargetPath(&path, parent, true))
            return;
    }

    if (format == QStringLiteral("jpeg"))
        format = QStringLiteral("jpg");
    const int quality = (format == QStringLiteral("jpg"))
        ? m_config->getInt(cfg::kJpegQuality, 92)
        : 100;

    const QString targetPath = path;
    m_savePath = path;

    m_saveTask = m_tasks->submit(QStringLiteral("保存图片"), [image, targetPath, format, quality](TaskContext& context) {
        context.setProgress(5, QStringLiteral("编码中"));
        QString error;
        if (!ImageIoService::saveAtomic(image, targetPath, format, quality, &error))
            throw std::runtime_error(error.toStdString());
        context.setProgress(100, QStringLiteral("完成"));
    });

    m_progress = new QProgressDialog(
        QStringLiteral("正在保存 %1…").arg(QFileInfo(path).fileName()),
        QStringLiteral("取消"), 0, 0, nullptr);
    m_progress->setWindowTitle(QStringLiteral("保存"));
    m_progress->setWindowModality(Qt::ApplicationModal);
    m_progress->setMinimumDuration(0);
    m_progress->setAutoClose(false);
    m_progress->setAutoReset(false);
    m_progress->setValue(0);
    m_progress->show();

    connect(m_progress, &QProgressDialog::canceled, this, [this]() {
        if (m_saveTask != 0)
            m_tasks->cancel(m_saveTask);
    });
}

QString Application::defaultSavePath(const QImage& image) const
{
    QString dir = m_config->getString(cfg::kSaveDir);
    if (dir.isEmpty())
        dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + QStringLiteral("/MyPin");
    QDir().mkpath(dir);

    const QString format = m_config->getString(cfg::kSaveFormat, QStringLiteral("png"));
    const QString name = ImageIoService::expandPattern(m_config->getString(cfg::kNamePattern),
                                                       QDateTime::currentDateTime(), image);
    return ImageIoService::ensureExtension(dir + QLatin1Char('/') + name, format);
}

bool Application::resolveTargetPath(QString* path, QWidget* parent, bool interactive)
{
    if (!QFileInfo::exists(*path))
        return true;

    const QString policy = m_config->getString(cfg::kConflict, QStringLiteral("number"));
    if (policy == QStringLiteral("overwrite"))
        return true;
    if (policy == QStringLiteral("number") || !interactive) {
        *path = ImageIoService::resolveConflict(*path, QStringLiteral("number"));
        return true;
    }

    const auto answer = QMessageBox::question(
        parent, QStringLiteral("文件已存在"),
        QStringLiteral("目标文件已存在，是否覆盖？\n\n%1").arg(*path),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    return answer == QMessageBox::Yes;
}

void Application::handleOcr(const QImage& image)
{
    if (image.isNull())
        return;
    if (m_ocrTask != 0) {
        notify(QStringLiteral("识别任务进行中，请稍候。"));
        return;
    }

    if (!m_ocr->isAvailable()) {
        QMessageBox::information(
            nullptr, QStringLiteral("识别文字"),
            QStringLiteral("%1\n\n可在“设置 → 识别”中重新选择识别引擎；"
                           "Windows 内置 OCR 需要系统已安装对应语言包。")
                .arg(m_ocr->statusText()));
        showPreview(image, QStringLiteral("截图预览"));
        return;
    }

    m_ocrResult = std::make_shared<OcrResult>();
    const QString language = m_config->getString(cfg::kOcrLanguage, QStringLiteral("zh"));
    const std::shared_ptr<OcrResult> result = m_ocrResult;

    m_ocrTask = m_tasks->submit(QStringLiteral("文字识别"), [this, image, language, result](TaskContext& context) {
        context.setProgress(10, QStringLiteral("识别中"));
        *result = m_ocr->recognize(image, language);
        context.setProgress(100, QStringLiteral("完成"));
    });
    notify(QStringLiteral("正在识别文字…"));
}

void Application::handlePinOcr(PinWindow* pin)
{
    if (!pin || !m_ocr || !m_ocr->isAvailable())
        return;
    const QImage image = pin->image();
    if (image.isNull())
        return;

    // 静默后台识别：每个贴图独立任务，完成后把文字层回传给 PinWindow。
    auto result = std::make_shared<OcrResult>();
    const QString language = m_config->getString(cfg::kOcrLanguage, QStringLiteral("zh"));
    const quint64 id = m_tasks->submit(QStringLiteral("贴图识别"), [this, image, language, result](TaskContext& context) {
        context.setProgress(10, QStringLiteral("识别中"));
        *result = m_ocr->recognize(image, language);
        context.setProgress(100, QStringLiteral("完成"));
    });
    m_pinOcrResults.insert(id, result);
    m_pinOcrPins.insert(id, QPointer<PinWindow>(pin));
}

void Application::handleLongCapture(const QImage& regionImage, const QRect& globalRect)
{
    if (m_long) {
        notify(QStringLiteral("长截图已在进行中。"));
        return;
    }

    m_long = new LongCaptureController(m_capture, m_config, this);
    connect(m_long, &LongCaptureController::finished, this, [this](const QImage& image) {
        if (m_long) {
            m_long->deleteLater();
            m_long = nullptr;
        }
        showPreview(image, QStringLiteral("长截图预览"));
    });
    connect(m_long, &LongCaptureController::cancelled, this, [this]() {
        if (m_long) {
            m_long->deleteLater();
            m_long = nullptr;
        }
        notify(QStringLiteral("已取消长截图。"));
    });
    connect(m_long, &LongCaptureController::message, this,
            [this](const QString& text) { notify(text); });

    m_long->start(globalRect, regionImage);
}

void Application::showPreview(const QImage& image, const QString& title)
{
    if (image.isNull())
        return;

    auto* dialog = new ImagePreviewDialog(image, title, nullptr);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    connect(dialog, &ImagePreviewDialog::saveRequested, this,
            [this, dialog](const QImage& item) { saveImage(item, false, dialog); });
    connect(dialog, &ImagePreviewDialog::copyRequested, this,
            [this](const QImage& item) { handleCopy(item); });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void Application::pinFromClipboard()
{
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) {
        notify(QStringLiteral("剪贴板为空。"));
        return;
    }

    if (mime->hasImage()) {
        const QImage image = qvariant_cast<QImage>(mime->imageData());
        if (!image.isNull()) {
            m_pins->createPin(image);
            return;
        }
    }

    if (mime->hasUrls()) {
        int offset = 0;
        bool created = false;
        for (const QUrl& url : mime->urls()) {
            if (!url.isLocalFile())
                continue;
            QImage image(url.toLocalFile());
            if (image.isNull())
                continue;
            m_pins->createPin(image, QCursor::pos() + QPoint(offset, offset));
            offset += 28;
            created = true;
        }
        if (created)
            return;
    }

    if (mime->hasText()) {
        QString text = mime->text();
        if (text.trimmed().isEmpty()) {
            notify(QStringLiteral("剪贴板没有可贴图的内容。"));
            return;
        }
        if (text.size() > 5000) {
            text = text.left(5000) + QStringLiteral("\n…（内容过长已截断）");
            notify(QStringLiteral("文本较长，贴图已截断为前 5000 个字符。"));
        }
        m_pins->createPin(textToImage(text));
        return;
    }

    notify(QStringLiteral("剪贴板没有可贴图的内容。"));
}

void Application::showSettings(bool helpTab)
{
    if (m_settingsDialog) {
        m_settingsDialog->show();
        m_settingsDialog->raise();
        m_settingsDialog->activateWindow();
        if (helpTab)
            m_settingsDialog->showHelpTab();
        return;
    }

    auto* dialog = new SettingsDialog(m_config, m_ocr, nullptr);
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    m_settingsDialog = dialog;

    connect(dialog, &SettingsDialog::settingsChanged, this, [this]() {
        theme::apply(qApp, m_config->getString(cfg::kTheme, QStringLiteral("system")));
        m_ocr->setActiveProvider(m_config->getString(cfg::kOcrProvider, QStringLiteral("windows")));
        registerHotkeys();
    });
    connect(dialog, &QDialog::finished, this, [this]() { m_settingsDialog = nullptr; });

    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    if (helpTab)
        dialog->showHelpTab();
}

void Application::notify(const QString& message)
{
    Logger::info(QStringLiteral("notify: %1").arg(message));
    if (m_tray && QSystemTrayIcon::isSystemTrayAvailable())
        m_tray->showMessage(QStringLiteral("MyPin"), message, QSystemTrayIcon::Information, 2400);
}

void Application::quit()
{
    m_config->save();
    m_pins->saveStateNow();
    if (m_overlay) {
        m_overlay->hide();
        m_overlay->deleteLater();
        m_overlay = nullptr;
    }
    if (m_long) {
        m_long->deleteLater();
        m_long = nullptr;
    }
    if (m_tray)
        m_tray->hide();
    QCoreApplication::quit();
}

int Application::runSelfTest()
{
    QStringList lines;
    bool ok = true;

    QFontDatabase fontDatabase;
    lines.append(QStringLiteral("fonts: %1 families").arg(fontDatabase.families().size()));

    const bool iconsReady = !QIcon(QStringLiteral(":/icons/arrow.svg")).isNull()
                            && !QIcon(QStringLiteral(":/icons/copy.svg")).isNull();
    lines.append(QStringLiteral("icons: %1").arg(iconsReady ? QStringLiteral("ok") : QStringLiteral("missing")));
    if (!iconsReady)
        ok = false;

    ScreenCaptureService capture;
    const CaptureSnapshot snapshot = capture.captureAll();
    lines.append(QStringLiteral("capture: %1x%2, screens=%3")
                     .arg(snapshot.canvas.width())
                     .arg(snapshot.canvas.height())
                     .arg(snapshot.screens.size()));
    if (!snapshot.isValid()) {
        lines.append(QStringLiteral("FAIL: capture returned empty canvas"));
        ok = false;
    }

    CaptureDocument document;
    document.reset(snapshot.canvas);
    const QRect selection(20, 20,
                          qMax(40, qMin(480, snapshot.canvas.width() - 40)),
                          qMax(40, qMin(320, snapshot.canvas.height() - 40)));
    document.setSelection(selection);

    Annotation arrow;
    arrow.type = AnnotationType::Arrow;
    arrow.color = QColor(255, 77, 79);
    arrow.width = 4;
    arrow.points = { QPointF(selection.left() + 20, selection.top() + 20),
                     QPointF(selection.center()) };
    document.addAnnotation(arrow);

    Annotation rectangle;
    rectangle.type = AnnotationType::Rectangle;
    rectangle.color = QColor(47, 111, 235);
    rectangle.width = 3;
    rectangle.rect = QRectF(selection.center(), QSizeF(80, 50));
    document.addAnnotation(rectangle);

    Annotation text;
    text.type = AnnotationType::Text;
    text.color = Qt::white;
    text.fontSize = 18;
    text.text = QStringLiteral("MyPin 自检");
    text.rect = QRectF(selection.left() + 16, selection.bottom() - 48, 220, 32);
    document.addAnnotation(text);

    Annotation number;
    number.type = AnnotationType::Number;
    number.color = QColor(255, 179, 0);
    number.number = document.nextNumber();
    number.fontSize = 18;
    number.rect = QRectF(selection.center().x() - 12, selection.center().y() - 12, 24, 24);
    document.addAnnotation(number);

    Annotation mosaic;
    mosaic.type = AnnotationType::Mosaic;
    mosaic.width = 6;
    mosaic.points = { QPointF(selection.left() + 30, selection.top() + 60),
                      QPointF(selection.left() + 120, selection.top() + 60) };
    document.addAnnotation(mosaic);

    RenderService render;
    const QImage composed = render.compose(document.sourceImage(), selection, document.annotations());
    lines.append(QStringLiteral("compose: %1x%2, annotations=%3")
                     .arg(composed.width())
                     .arg(composed.height())
                     .arg(document.annotationCount()));
    if (composed.isNull()) {
        lines.append(QStringLiteral("FAIL: compose returned null"));
        ok = false;
    }

    const QString target = QDir::tempPath() + QStringLiteral("/mypin_selftest.png");
    QString error;
    const bool saved = ImageIoService::saveAtomic(composed, target, QStringLiteral("PNG"), 100, &error);
    lines.append(QStringLiteral("save: %1 (%2)").arg(saved ? QStringLiteral("ok") : QStringLiteral("fail"), error));
    if (!saved)
        ok = false;
    else if (QImage(target).isNull()) {
        lines.append(QStringLiteral("FAIL: saved image cannot be reloaded"));
        ok = false;
    }

    const bool undo = document.undo();
    const bool redo = document.redo();
    lines.append(QStringLiteral("undo/redo: %1/%2").arg(undo).arg(redo));
    if (!undo || !redo)
        ok = false;

    OcrService ocr;
    ocr.addProvider(std::make_unique<WindowsOcrProvider>());
    ocr.setActiveProvider(QStringLiteral("windows"));
    lines.append(QStringLiteral("ocr provider: %1, available=%2, languages=%3")
                     .arg(ocr.activeProviderName())
                     .arg(ocr.isAvailable())
                     .arg(ocr.activeLanguages().join(QLatin1Char(','))));
    if (!ocr.isAvailable()) {
        lines.append(QStringLiteral("FAIL: Windows OCR unavailable: %1").arg(ocr.statusText()));
        ok = false;
    }

    ScreenMapper::instance().refresh();
    lines.append(QStringLiteral("screen mapper: monitors=%1, virtual=%2x%3")
                     .arg(ScreenMapper::instance().isValid())
                     .arg(ScreenMapper::instance().virtualLogicalGeometry().width())
                     .arg(ScreenMapper::instance().virtualLogicalGeometry().height()));

    lines.append(ok ? QStringLiteral("RESULT: PASS") : QStringLiteral("RESULT: FAIL"));

    const QString report = lines.join(QLatin1Char('\n'));
    for (const QString& dir : { QDir::currentPath(), dataDir() }) {
        QFile file(dir + QStringLiteral("/selftest.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream stream(&file);
            stream.setCodec("UTF-8");
            stream << report << QLatin1Char('\n');
        }
    }
    Logger::info(QStringLiteral("selftest finished: %1").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL")));
    return ok ? 0 : 1;
}

} // namespace mypin
