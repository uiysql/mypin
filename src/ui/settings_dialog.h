#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QSlider;
class QSpinBox;
class QTabWidget;

namespace mypin {

class Config;
class OcrService;

// 设置界面：分组呈现，全部配置集中写回 Config。
class SettingsDialog : public QDialog
{
    Q_OBJECT
public:
    SettingsDialog(Config* config, OcrService* ocr, QWidget* parent = nullptr);

    void showHelpTab();

signals:
    void settingsChanged();

private:
    void buildUi();
    void loadValues();
    void applyValues();
    void restoreDefaults();
    bool validateHotkeys();

    Config* m_config = nullptr;
    OcrService* m_ocr = nullptr;
    QTabWidget* m_tabs = nullptr;

    QComboBox* m_theme = nullptr;
    QCheckBox* m_startWithSystem = nullptr;
    QCheckBox* m_restorePins = nullptr;

    QCheckBox* m_smartSelection = nullptr;
    QCheckBox* m_magnifier = nullptr;
    QComboBox* m_handles = nullptr;
    QCheckBox* m_copyAndClose = nullptr;

    QLineEdit* m_saveDir = nullptr;
    QComboBox* m_format = nullptr;
    QSpinBox* m_quality = nullptr;
    QLineEdit* m_namePattern = nullptr;
    QComboBox* m_conflict = nullptr;
    QCheckBox* m_quickSave = nullptr;

    QKeySequenceEdit* m_hotkeyCapture = nullptr;
    QKeySequenceEdit* m_hotkeyPin = nullptr;
    QKeySequenceEdit* m_hotkeyTogglePins = nullptr;
    QKeySequenceEdit* m_hotkeyToggleThrough = nullptr;

    QSlider* m_pinOpacity = nullptr;
    QLabel* m_pinOpacityLabel = nullptr;
    QCheckBox* m_pinOnTop = nullptr;
    QCheckBox* m_pinClickThrough = nullptr;

    QSpinBox* m_longInterval = nullptr;
    QSpinBox* m_longMaxHeight = nullptr;

    QComboBox* m_ocrProvider = nullptr;
    QComboBox* m_ocrLanguage = nullptr;
};

} // namespace mypin
