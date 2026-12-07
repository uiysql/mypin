#pragma once

#include <QIcon>
#include <QString>

class QApplication;

namespace mypin {
namespace theme {

bool isSystemDark();
QString normalizeMode(const QString& mode);
void apply(QApplication* app, const QString& mode);
QIcon appIcon();

} // namespace theme
} // namespace mypin
