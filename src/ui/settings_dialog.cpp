#include "ui/settings_dialog.h"

#include "infra/config.h"
#include "services/ocr_service.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace mypin {

namespace {

void applyAutoStart(bool enabled)
{
    QSettings settings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"),
                       QSettings::NativeFormat);
    if (enabled) {
        const QString path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        settings.setValue(QStringLiteral("MyPin"), QStringLiteral("\"%1\"").arg(path));
    } else {
        settings.remove(QStringLiteral("MyPin"));
    }
    settings.sync();
}

QWidget* wrapForm(QWidget* content)
{
    auto* container = new QWidget();
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->addWidget(content);
    layout->addStretch(1);
    return container;
}

} // namespace

SettingsDialog::SettingsDialog(Config* config, OcrService* ocr, QWidget* parent)
    : QDialog(parent)
    , m_config(config)
    , m_ocr(ocr)
{
    setWindowTitle(QStringLiteral("设置"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(660, 560);
    buildUi();
    loadValues();
}

void SettingsDialog::buildUi()
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);

    m_tabs = new QTabWidget(this);

    // 常规
    auto* generalForm = new QFormLayout();
    m_theme = new QComboBox(this);
    m_theme->addItem(QStringLiteral("跟随系统"), QStringLiteral("system"));
    m_theme->addItem(QStringLiteral("浅色"), QStringLiteral("light"));
    m_theme->addItem(QStringLiteral("深色"), QStringLiteral("dark"));
    generalForm->addRow(QStringLiteral("外观主题"), m_theme);

    m_startWithSystem = new QCheckBox(QStringLiteral("开机自动启动"), this);
    generalForm->addRow(QString(), m_startWithSystem);

    m_restorePins = new QCheckBox(QStringLiteral("启动时恢复上次未关闭的贴图"), this);
    generalForm->addRow(QString(), m_restorePins);

    auto* singleInstance = new QLabel(QStringLiteral("单实例运行：重复启动会直接退出，仅保留当前实例。"), this);
    singleInstance->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    generalForm->addRow(QStringLiteral("实例"), singleInstance);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(generalForm);
        generalForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("常规"));

    // 捕捉
    auto* captureForm = new QFormLayout();
    m_smartSelection = new QCheckBox(QStringLiteral("自动识别光标下的窗口/控件"), this);
    captureForm->addRow(QString(), m_smartSelection);
    m_magnifier = new QCheckBox(QStringLiteral("显示放大镜、颜色值与网格"), this);
    captureForm->addRow(QString(), m_magnifier);
    m_handles = new QComboBox(this);
    m_handles->addItem(QStringLiteral("八个方向"), 8);
    m_handles->addItem(QStringLiteral("四个方向"), 4);
    captureForm->addRow(QStringLiteral("控制点"), m_handles);
    m_copyAndClose = new QCheckBox(QStringLiteral("复制成功后关闭截图界面"), this);
    captureForm->addRow(QString(), m_copyAndClose);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(captureForm);
        captureForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("捕捉"));

    // 保存
    auto* saveForm = new QFormLayout();
    auto* dirRow = new QWidget(this);
    auto* dirLayout = new QHBoxLayout(dirRow);
    dirLayout->setContentsMargins(0, 0, 0, 0);
    m_saveDir = new QLineEdit(dirRow);
    auto* browse = new QPushButton(QStringLiteral("浏览…"), dirRow);
    dirLayout->addWidget(m_saveDir, 1);
    dirLayout->addWidget(browse);
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("选择保存目录"),
                                                              m_saveDir->text());
        if (!dir.isEmpty())
            m_saveDir->setText(QDir::toNativeSeparators(dir));
    });
    saveForm->addRow(QStringLiteral("保存目录"), dirRow);

    m_format = new QComboBox(this);
    m_format->addItem(QStringLiteral("PNG（无损）"), QStringLiteral("png"));
    m_format->addItem(QStringLiteral("JPEG（有损）"), QStringLiteral("jpg"));
    m_format->addItem(QStringLiteral("BMP"), QStringLiteral("bmp"));
    saveForm->addRow(QStringLiteral("默认格式"), m_format);

    m_quality = new QSpinBox(this);
    m_quality->setRange(1, 100);
    saveForm->addRow(QStringLiteral("JPEG 质量"), m_quality);

    m_namePattern = new QLineEdit(this);
    m_namePattern->setPlaceholderText(QStringLiteral("MyPin_{yyyyMMdd}_{HHmmss}"));
    saveForm->addRow(QStringLiteral("文件名规则"), m_namePattern);
    auto* tokenHint = new QLabel(QStringLiteral("可用变量：{date} {time} {datetime} {width} {height} {size} {title} {user}"), this);
    tokenHint->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    tokenHint->setWordWrap(true);
    saveForm->addRow(QString(), tokenHint);

    m_conflict = new QComboBox(this);
    m_conflict->addItem(QStringLiteral("自动编号"), QStringLiteral("number"));
    m_conflict->addItem(QStringLiteral("覆盖同名文件"), QStringLiteral("overwrite"));
    m_conflict->addItem(QStringLiteral("每次询问"), QStringLiteral("ask"));
    saveForm->addRow(QStringLiteral("同名策略"), m_conflict);

    m_quickSave = new QCheckBox(QStringLiteral("Ctrl+S 直接保存到默认目录（不弹保存对话框）"), this);
    saveForm->addRow(QString(), m_quickSave);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(saveForm);
        saveForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("保存"));

    // 快捷键
    auto* hotkeyForm = new QFormLayout();
    m_hotkeyCapture = new QKeySequenceEdit(this);
    m_hotkeyPin = new QKeySequenceEdit(this);
    m_hotkeyTogglePins = new QKeySequenceEdit(this);
    m_hotkeyToggleThrough = new QKeySequenceEdit(this);
    hotkeyForm->addRow(QStringLiteral("开始截图"), m_hotkeyCapture);
    hotkeyForm->addRow(QStringLiteral("剪贴板贴图"), m_hotkeyPin);
    hotkeyForm->addRow(QStringLiteral("显示/隐藏全部贴图"), m_hotkeyTogglePins);
    hotkeyForm->addRow(QStringLiteral("切换贴图鼠标穿透"), m_hotkeyToggleThrough);
    auto* hotkeyHint = new QLabel(QStringLiteral("留空表示不注册；若被系统或其他程序占用，会在应用后提示具体冲突。"), this);
    hotkeyHint->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    hotkeyHint->setWordWrap(true);
    hotkeyForm->addRow(QString(), hotkeyHint);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(hotkeyForm);
        hotkeyForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("快捷键"));

    // 贴图
    auto* pinForm = new QFormLayout();
    auto* opacityRow = new QWidget(this);
    auto* opacityLayout = new QHBoxLayout(opacityRow);
    opacityLayout->setContentsMargins(0, 0, 0, 0);
    m_pinOpacity = new QSlider(Qt::Horizontal, opacityRow);
    m_pinOpacity->setRange(15, 100);
    m_pinOpacityLabel = new QLabel(QStringLiteral("100%"), opacityRow);
    m_pinOpacityLabel->setMinimumWidth(42);
    opacityLayout->addWidget(m_pinOpacity, 1);
    opacityLayout->addWidget(m_pinOpacityLabel);
    connect(m_pinOpacity, &QSlider::valueChanged, this,
            [this](int value) { m_pinOpacityLabel->setText(QStringLiteral("%1%").arg(value)); });
    pinForm->addRow(QStringLiteral("默认透明度"), opacityRow);

    m_pinOnTop = new QCheckBox(QStringLiteral("新贴图默认置顶"), this);
    pinForm->addRow(QString(), m_pinOnTop);
    m_pinClickThrough = new QCheckBox(QStringLiteral("新贴图默认鼠标穿透（可用快捷键或托盘取消）"), this);
    pinForm->addRow(QString(), m_pinClickThrough);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(pinForm);
        pinForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("贴图"));

    // 长截图
    auto* longForm = new QFormLayout();
    m_longInterval = new QSpinBox(this);
    m_longInterval->setRange(100, 2000);
    m_longInterval->setSingleStep(50);
    m_longInterval->setSuffix(QStringLiteral(" ms"));
    longForm->addRow(QStringLiteral("采集间隔"), m_longInterval);
    m_longMaxHeight = new QSpinBox(this);
    m_longMaxHeight->setRange(2000, 60000);
    m_longMaxHeight->setSingleStep(1000);
    m_longMaxHeight->setSuffix(QStringLiteral(" 像素"));
    longForm->addRow(QStringLiteral("最大拼接高度"), m_longMaxHeight);
    auto* longHint = new QLabel(QStringLiteral("采集期间请在选区内向下滚动；达到最大高度会自动停止并保留结果。"), this);
    longHint->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    longHint->setWordWrap(true);
    longForm->addRow(QString(), longHint);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(longForm);
        longForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("长截图"));

    // 识别
    auto* ocrForm = new QFormLayout();
    m_ocrProvider = new QComboBox(this);
    if (m_ocr) {
        for (const QString& id : m_ocr->providerIds()) {
            const QString name = (id == QStringLiteral("none"))
                                     ? QStringLiteral("不启用")
                                     : m_ocr->providerName(id);
            m_ocrProvider->addItem(name, id);
        }
    }
    ocrForm->addRow(QStringLiteral("识别引擎"), m_ocrProvider);

    m_ocrLanguage = new QComboBox(this);
    m_ocrLanguage->addItem(QStringLiteral("自动（跟随系统）"), QString());
    m_ocrLanguage->addItem(QStringLiteral("简体中文"), QStringLiteral("zh"));
    m_ocrLanguage->addItem(QStringLiteral("英语"), QStringLiteral("en"));
    m_ocrLanguage->addItem(QStringLiteral("俄语"), QStringLiteral("ru"));
    ocrForm->addRow(QStringLiteral("识别语言"), m_ocrLanguage);

    QString available = QStringLiteral("—");
    QString state = QStringLiteral("未配置识别服务");
    if (m_ocr) {
        state = m_ocr->statusText();
        const QStringList languages = m_ocr->activeLanguages();
        if (!languages.isEmpty())
            available = languages.join(QStringLiteral("、"));
    }
    auto* ocrState = new QLabel(QStringLiteral("引擎状态：%1\n已安装语言：%2").arg(state, available), this);
    ocrState->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    ocrState->setWordWrap(true);
    ocrForm->addRow(QString(), ocrState);

    auto* ocrHint = new QLabel(
        QStringLiteral("默认使用 ONNX Runtime 推理 PP-OCRv4 中英文模型（约 16MB），识别完全在本机完成，不上传截图、不联网。"
                       "若运行时缺少 DLL 或模型，将自动回退到 Windows 内置 OCR；"
                       "如缺少所需语言，可在“Windows 设置 → 时间和语言 → 语言”中添加对应语言的 OCR 组件。"),
        this);
    ocrHint->setStyleSheet(QStringLiteral("color: #8C96A5;"));
    ocrHint->setWordWrap(true);
    ocrForm->addRow(QString(), ocrHint);
    m_tabs->addTab(wrapForm([&]() {
        auto* widget = new QWidget();
        widget->setLayout(ocrForm);
        ocrForm->setContentsMargins(0, 0, 0, 0);
        return widget;
    }()), QStringLiteral("识别"));

    // 帮助
    auto* browser = new QTextBrowser(this);
    browser->setOpenExternalLinks(true);
    browser->setHtml(QStringLiteral(R"(
<h3>快速上手</h3>
<ol>
<li>按 F1（可修改）进入截图，拖动框选，或单击自动识别窗口/控件。</li>
<li>释放鼠标后出现工具栏，可直接标注、复制、保存或贴图。</li>
<li>贴图支持滚轮缩放、Ctrl+滚轮调透明度、右键菜单更多操作。</li>
<li>长截图：框选区域后点击工具栏的“长截图”，在选区内滚动鼠标，完成后预览保存。</li>
</ol>
<h3>默认快捷键</h3>
<table cellpadding="4">
<tr><td>F1</td><td>开始截图</td></tr>
<tr><td>F3</td><td>剪贴板内容贴图</td></tr>
<tr><td>F4</td><td>显示/隐藏全部贴图</td></tr>
<tr><td>F6</td><td>切换全部贴图鼠标穿透</td></tr>
<tr><td>Ctrl+C / Ctrl+S</td><td>截图界面内复制 / 保存</td></tr>
<tr><td>Ctrl+Z / Ctrl+Y</td><td>撤销 / 重做标注</td></tr>
<tr><td>方向键</td><td>微调选区（Shift 加速）</td></tr>
<tr><td>Esc</td><td>取消当前操作</td></tr>
</table>
<h3>本版本范围</h3>
<p>已实现：截图与智能选区、标注工具、保存导出、贴图与贴图持久化、长截图、文字识别、托盘、全局快捷键、设置与多屏缩放基础适配。</p>
<p>文字识别默认使用 ONNX Runtime · PP-OCRv4 本地推理，缺少依赖时自动回退 Windows 内置 OCR，全程离线运行；翻译与屏幕录制属于后续阶段。</p>
<h3>隐私</h3>
<p>核心功能完全本地完成，不需要账号、不上传截图或识别内容；应用本身不发起任何网络请求。</p>
<h3>识别服务状态</h3>
<p>%1</p>
)").arg((m_ocr ? m_ocr->statusText() : QStringLiteral("未配置识别服务")).toHtmlEscaped()));
    m_tabs->addTab(browser, QStringLiteral("帮助 / 关于"));

    layout->addWidget(m_tabs, 1);

    auto* buttons = new QHBoxLayout();
    auto* defaults = new QPushButton(QStringLiteral("恢复默认…"), this);
    connect(defaults, &QPushButton::clicked, this, &SettingsDialog::restoreDefaults);
    buttons->addWidget(defaults);
    buttons->addStretch(1);

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    buttons->addWidget(cancel);

    auto* ok = new QPushButton(QStringLiteral("确定"), this);
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, &SettingsDialog::applyValues);
    buttons->addWidget(ok);
    layout->addLayout(buttons);
}

void SettingsDialog::loadValues()
{
    m_theme->setCurrentIndex(qMax(0, m_theme->findData(m_config->getString(cfg::kTheme, QStringLiteral("system")))));
    m_startWithSystem->setChecked(m_config->getBool(cfg::kStartWithSystem, false));
    m_restorePins->setChecked(m_config->getBool(cfg::kPinRestore, true));

    m_smartSelection->setChecked(m_config->getBool(cfg::kSmartSelection, true));
    m_magnifier->setChecked(m_config->getBool(cfg::kMagnifier, true));
    m_handles->setCurrentIndex(qMax(0, m_handles->findData(m_config->getInt(cfg::kHandles, 8))));
    m_copyAndClose->setChecked(m_config->getBool(cfg::kCopyAndClose, true));

    m_saveDir->setText(QDir::toNativeSeparators(m_config->getString(cfg::kSaveDir)));
    m_format->setCurrentIndex(qMax(0, m_format->findData(m_config->getString(cfg::kSaveFormat, QStringLiteral("png")))));
    m_quality->setValue(m_config->getInt(cfg::kJpegQuality, 92));
    m_namePattern->setText(m_config->getString(cfg::kNamePattern));
    m_conflict->setCurrentIndex(qMax(0, m_conflict->findData(m_config->getString(cfg::kConflict, QStringLiteral("number")))));
    m_quickSave->setChecked(m_config->getBool(cfg::kQuickSave, false));

    m_hotkeyCapture->setKeySequence(QKeySequence(m_config->getString(cfg::kHotkeyCapture, QStringLiteral("F1"))));
    m_hotkeyPin->setKeySequence(QKeySequence(m_config->getString(cfg::kHotkeyPinClipboard, QStringLiteral("F3"))));
    m_hotkeyTogglePins->setKeySequence(QKeySequence(m_config->getString(cfg::kHotkeyTogglePins, QStringLiteral("F4"))));
    m_hotkeyToggleThrough->setKeySequence(QKeySequence(m_config->getString(cfg::kHotkeyToggleClickThrough, QStringLiteral("F6"))));

    const int opacity = qRound(m_config->getDouble(cfg::kPinOpacity, 1.0) * 100);
    m_pinOpacity->setValue(qBound(15, opacity, 100));
    m_pinOpacityLabel->setText(QStringLiteral("%1%").arg(m_pinOpacity->value()));
    m_pinOnTop->setChecked(m_config->getBool(cfg::kPinOnTop, true));
    m_pinClickThrough->setChecked(m_config->getBool(cfg::kPinClickThrough, false));

    m_longInterval->setValue(m_config->getInt(cfg::kLongInterval, 220));
    m_longMaxHeight->setValue(m_config->getInt(cfg::kLongMaxHeight, 20000));

    m_ocrProvider->setCurrentIndex(qMax(0, m_ocrProvider->findData(
        m_config->getString(cfg::kOcrProvider, QStringLiteral("rapidocr")))));
    m_ocrLanguage->setCurrentIndex(qMax(0, m_ocrLanguage->findData(
        m_config->getString(cfg::kOcrLanguage, QStringLiteral("zh")))));
}

bool SettingsDialog::validateHotkeys()
{
    QVector<QPair<QString, QKeySequenceEdit*>> items = {
        { QStringLiteral("开始截图"), m_hotkeyCapture },
        { QStringLiteral("剪贴板贴图"), m_hotkeyPin },
        { QStringLiteral("显示/隐藏全部贴图"), m_hotkeyTogglePins },
        { QStringLiteral("切换鼠标穿透"), m_hotkeyToggleThrough },
    };

    QStringList seen;
    for (const auto& item : items) {
        const QKeySequence sequence = item.second->keySequence();
        if (sequence.isEmpty())
            continue;
        const QString text = sequence.toString(QKeySequence::PortableText);
        if (seen.contains(text)) {
            QMessageBox::warning(this, QStringLiteral("快捷键冲突"),
                                 QStringLiteral("“%1”与另一个功能使用了相同的快捷键：%2，请修改后再试。")
                                     .arg(item.first, text));
            return false;
        }
        seen.append(text);
    }
    return true;
}

void SettingsDialog::applyValues()
{
    if (!validateHotkeys())
        return;

    const QString dir = QDir::fromNativeSeparators(m_saveDir->text()).trimmed();
    if (dir.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("保存目录"), QStringLiteral("保存目录不能为空。"));
        return;
    }
    QDir().mkpath(dir);

    const bool autoStart = m_startWithSystem->isChecked();
    if (m_config->getBool(cfg::kStartWithSystem, false) != autoStart)
        applyAutoStart(autoStart);

    m_config->set(cfg::kTheme, m_theme->currentData().toString());
    m_config->set(cfg::kStartWithSystem, autoStart);
    m_config->set(cfg::kPinRestore, m_restorePins->isChecked());

    m_config->set(cfg::kSmartSelection, m_smartSelection->isChecked());
    m_config->set(cfg::kMagnifier, m_magnifier->isChecked());
    m_config->set(cfg::kHandles, m_handles->currentData().toInt());
    m_config->set(cfg::kCopyAndClose, m_copyAndClose->isChecked());

    m_config->set(cfg::kSaveDir, dir);
    m_config->set(cfg::kSaveFormat, m_format->currentData().toString());
    m_config->set(cfg::kJpegQuality, m_quality->value());
    m_config->set(cfg::kNamePattern, m_namePattern->text().trimmed());
    m_config->set(cfg::kConflict, m_conflict->currentData().toString());
    m_config->set(cfg::kQuickSave, m_quickSave->isChecked());

    m_config->set(cfg::kHotkeyCapture, m_hotkeyCapture->keySequence().toString(QKeySequence::PortableText));
    m_config->set(cfg::kHotkeyPinClipboard, m_hotkeyPin->keySequence().toString(QKeySequence::PortableText));
    m_config->set(cfg::kHotkeyTogglePins, m_hotkeyTogglePins->keySequence().toString(QKeySequence::PortableText));
    m_config->set(cfg::kHotkeyToggleClickThrough,
                  m_hotkeyToggleThrough->keySequence().toString(QKeySequence::PortableText));

    m_config->set(cfg::kPinOpacity, m_pinOpacity->value() / 100.0);
    m_config->set(cfg::kPinOnTop, m_pinOnTop->isChecked());
    m_config->set(cfg::kPinClickThrough, m_pinClickThrough->isChecked());

    m_config->set(cfg::kLongInterval, m_longInterval->value());
    m_config->set(cfg::kLongMaxHeight, m_longMaxHeight->value());

    m_config->set(cfg::kOcrProvider, m_ocrProvider->currentData().toString());
    m_config->set(cfg::kOcrLanguage, m_ocrLanguage->currentData().toString());

    m_config->save();
    emit settingsChanged();
    accept();
}

void SettingsDialog::restoreDefaults()
{
    const auto answer = QMessageBox::question(this, QStringLiteral("恢复默认"),
                                              QStringLiteral("将所有设置恢复为默认值？此操作会立即写入配置。"),
                                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    for (const QString& group : { QStringLiteral("general"), QStringLiteral("capture"), QStringLiteral("save"),
                                  QStringLiteral("hotkey"), QStringLiteral("pins"), QStringLiteral("longCapture"),
                                  QStringLiteral("ocr") }) {
        m_config->resetGroup(group);
    }
    applyAutoStart(false);
    m_config->save();
    loadValues();
    emit settingsChanged();
}

void SettingsDialog::showHelpTab()
{
    if (m_tabs)
        m_tabs->setCurrentIndex(m_tabs->count() - 1);
}

} // namespace mypin
