#include "ui/theme.h"

#include <QApplication>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QSettings>
#include <QStyle>

namespace mypin {
namespace theme {

QIcon appIcon()
{
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform, true);

    QPainterPath path;
    path.addRoundedRect(QRectF(2, 2, 60, 60), 14, 14);
    QLinearGradient gradient(0, 0, 64, 64);
    gradient.setColorAt(0.0, QColor(59, 130, 246));
    gradient.setColorAt(1.0, QColor(29, 78, 216));
    painter.fillPath(path, gradient);

    painter.setPen(QPen(Qt::white, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(18, 27, 18, 18);
    painter.drawLine(18, 18, 27, 18);
    painter.drawLine(46, 18, 37, 18);
    painter.drawLine(46, 18, 46, 27);
    painter.drawLine(18, 37, 18, 46);
    painter.drawLine(18, 46, 27, 46);
    painter.drawLine(37, 46, 46, 46);
    painter.drawLine(46, 46, 46, 37);

    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.drawEllipse(QPointF(32, 32), 5, 5);
    painter.end();
    return QIcon(pixmap);
}

bool isSystemDark()
{
    QSettings settings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
                       QSettings::NativeFormat);
    const QVariant value = settings.value(QStringLiteral("AppsUseLightTheme"));
    if (value.isValid())
        return value.toInt() == 0;
    return false;
}

QString normalizeMode(const QString& mode)
{
    if (mode == QStringLiteral("light") || mode == QStringLiteral("dark"))
        return mode;
    return QStringLiteral("system");
}

void apply(QApplication* app, const QString& mode)
{
    if (!app)
        return;

    const bool dark = (mode == QStringLiteral("dark"))
        || (mode == QStringLiteral("system") && isSystemDark());

    app->setStyle(QStringLiteral("Fusion"));

    if (dark) {
        QPalette palette;
        palette.setColor(QPalette::Window, QColor(27, 30, 36));
        palette.setColor(QPalette::WindowText, QColor(230, 237, 247));
        palette.setColor(QPalette::Base, QColor(20, 23, 28));
        palette.setColor(QPalette::AlternateBase, QColor(30, 34, 41));
        palette.setColor(QPalette::ToolTipBase, QColor(35, 39, 47));
        palette.setColor(QPalette::ToolTipText, QColor(230, 237, 247));
        palette.setColor(QPalette::Text, QColor(230, 237, 247));
        palette.setColor(QPalette::Button, QColor(42, 47, 56));
        palette.setColor(QPalette::ButtonText, QColor(230, 237, 247));
        palette.setColor(QPalette::BrightText, Qt::white);
        palette.setColor(QPalette::Link, QColor(96, 165, 250));
        palette.setColor(QPalette::Highlight, QColor(47, 111, 235));
        palette.setColor(QPalette::HighlightedText, Qt::white);
        palette.setColor(QPalette::PlaceholderText, QColor(140, 150, 165));
        palette.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 128, 140));
        palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 128, 140));
        palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(120, 128, 140));
        app->setPalette(palette);

        app->setStyleSheet(QStringLiteral(R"(
QToolTip { background: #23272F; color: #E6EDF7; border: 1px solid #3A424F; padding: 4px 6px; }
QMenu { background: #23272F; color: #E6EDF7; border: 1px solid #3A424F; padding: 4px; }
QMenu::item { padding: 6px 26px 6px 22px; border-radius: 4px; }
QMenu::item:selected { background: #2F6FEB; color: #FFFFFF; }
QMenu::separator { height: 1px; background: #3A424F; margin: 4px 8px; }
QDialog, QMessageBox { background: #1B1E24; color: #E6EDF7; }
QPushButton { background: #2A2F38; border: 1px solid #3A424F; border-radius: 6px; padding: 5px 14px; color: #E6EDF7; }
QPushButton:hover { background: #343B47; }
QPushButton:pressed { background: #2F6FEB; }
QPushButton:default { border-color: #2F6FEB; }
QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit, QTextEdit, QKeySequenceEdit {
    background: #14171C; border: 1px solid #343B47; border-radius: 5px; padding: 4px 6px; color: #E6EDF7;
    selection-background-color: #2F6FEB;
}
QComboBox QAbstractItemView { background: #1B1E24; color: #E6EDF7; selection-background-color: #2F6FEB; }
QTabWidget::pane { border: 1px solid #343B47; border-radius: 6px; top: -1px; }
QTabBar::tab { background: #23272F; color: #B7C0CE; padding: 7px 14px; border: 1px solid #343B47; border-bottom: none;
               border-top-left-radius: 6px; border-top-right-radius: 6px; margin-right: 2px; }
QTabBar::tab:selected { background: #2F6FEB; color: #FFFFFF; }
QGroupBox { border: 1px solid #343B47; border-radius: 6px; margin-top: 10px; padding-top: 6px; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: #9FB0C6; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: #3A424F; border-radius: 5px; min-height: 24px; }
QScrollBar::handle:vertical:hover { background: #4A5464; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle:horizontal { background: #3A424F; border-radius: 5px; min-width: 24px; }
QCheckBox { spacing: 6px; }
QSlider::groove:horizontal { height: 4px; background: #343B47; border-radius: 2px; }
QSlider::handle:horizontal { background: #2F6FEB; width: 14px; margin: -5px 0; border-radius: 7px; }
)"));
    } else {
        QPalette palette = app->style()->standardPalette();
        palette.setColor(QPalette::Window, QColor(246, 248, 251));
        palette.setColor(QPalette::Base, QColor(255, 255, 255));
        palette.setColor(QPalette::Highlight, QColor(47, 111, 235));
        palette.setColor(QPalette::HighlightedText, Qt::white);
        app->setPalette(palette);

        app->setStyleSheet(QStringLiteral(R"(
QToolTip { background: #FFFFFF; color: #1F2937; border: 1px solid #D6DEE8; padding: 4px 6px; }
QMenu { background: #FFFFFF; color: #1F2937; border: 1px solid #D6DEE8; padding: 4px; }
QMenu::item { padding: 6px 26px 6px 22px; border-radius: 4px; }
QMenu::item:selected { background: #E8F0FE; color: #1F2937; }
QPushButton { background: #FFFFFF; border: 1px solid #D6DEE8; border-radius: 6px; padding: 5px 14px; }
QPushButton:hover { background: #F1F5FA; }
QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit, QTextEdit, QKeySequenceEdit {
    background: #FFFFFF; border: 1px solid #D6DEE8; border-radius: 5px; padding: 4px 6px;
}
QTabBar::tab { background: #EDF1F7; padding: 7px 14px; border: 1px solid #D6DEE8; border-bottom: none;
               border-top-left-radius: 6px; border-top-right-radius: 6px; margin-right: 2px; }
QTabBar::tab:selected { background: #2F6FEB; color: #FFFFFF; }
QGroupBox { border: 1px solid #D6DEE8; border-radius: 6px; margin-top: 10px; padding-top: 6px; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: #52627A; }
)"));
    }
}

} // namespace theme
} // namespace mypin
