#include "platform/screen_mapper.h"

#include "infra/logger.h"

#include <QGuiApplication>
#include <QLineF>
#include <QScreen>

#include <windows.h>

#include <cmath>

namespace mypin {

namespace {

struct NativeMonitor
{
    QString name;
    QRect rect;
};

BOOL CALLBACK monitorProc(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    auto* list = reinterpret_cast<QVector<NativeMonitor>*>(data);
    MONITORINFOEXW info;
    info.cbSize = sizeof(MONITORINFOEXW);
    if (GetMonitorInfoW(monitor, &info)) {
        NativeMonitor item;
        item.name = QString::fromWCharArray(info.szDevice);
        const RECT& rect = info.rcMonitor;
        item.rect = QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
        list->append(item);
    }
    return TRUE;
}

QVector<NativeMonitor> nativeMonitors()
{
    QVector<NativeMonitor> monitors;
    EnumDisplayMonitors(nullptr, nullptr, monitorProc, reinterpret_cast<LPARAM>(&monitors));
    return monitors;
}

} // namespace

ScreenMapper& ScreenMapper::instance()
{
    static ScreenMapper mapper;
    return mapper;
}

void ScreenMapper::refresh()
{
    m_monitors.clear();
    m_virtualLogical = QRect();

    const QVector<NativeMonitor> native = nativeMonitors();
    const auto screens = QGuiApplication::screens();
    QVector<bool> used(native.size(), false);

    for (QScreen* screen : screens) {
        const QRect logical = screen->geometry();
        m_virtualLogical = m_virtualLogical.united(logical);

        int matched = -1;
        // 优先按显示器设备名匹配，保证多屏混合缩放时映射正确。
        for (int i = 0; i < native.size(); ++i) {
            if (used.at(i))
                continue;
            if (native.at(i).name.compare(screen->name(), Qt::CaseInsensitive) == 0) {
                matched = i;
                break;
            }
        }
        if (matched < 0) {
            const qreal scale = screen->devicePixelRatio();
            for (int i = 0; i < native.size(); ++i) {
                if (used.at(i))
                    continue;
                if (native.at(i).rect.size() == logical.size() * scale) {
                    matched = i;
                    break;
                }
            }
        }
        if (matched < 0) {
            for (int i = 0; i < native.size(); ++i) {
                if (!used.at(i)) {
                    matched = i;
                    break;
                }
            }
        }

        QRect physical;
        if (matched >= 0) {
            physical = native.at(matched).rect;
            used[matched] = true;
        } else {
            const qreal scale = screen->devicePixelRatio();
            physical = QRect(qRound(logical.x() * scale), qRound(logical.y() * scale),
                             qRound(logical.width() * scale), qRound(logical.height() * scale));
        }

        Monitor monitor;
        monitor.deviceName = screen->name();
        monitor.logical = logical;
        monitor.physical = physical;
        m_monitors.append(monitor);
    }

    Logger::info(QStringLiteral("screen mapper: %1 monitors, virtual %2x%3")
                     .arg(m_monitors.size())
                     .arg(m_virtualLogical.width())
                     .arg(m_virtualLogical.height()));
}

const ScreenMapper::Monitor* ScreenMapper::monitorForLogical(const QPoint& point) const
{
    const Monitor* nearest = nullptr;
    qreal nearestDistance = 1e18;
    for (const Monitor& monitor : m_monitors) {
        if (monitor.logical.contains(point))
            return &monitor;
        const qreal distance = QLineF(point, monitor.logical.center()).length();
        if (distance < nearestDistance) {
            nearestDistance = distance;
            nearest = &monitor;
        }
    }
    return nearest;
}

const ScreenMapper::Monitor* ScreenMapper::monitorForPhysical(const QRect& rect) const
{
    const Monitor* best = nullptr;
    int bestArea = 0;
    for (const Monitor& monitor : m_monitors) {
        const QRect intersection = monitor.physical.intersected(rect);
        const int area = intersection.width() * intersection.height();
        if (area > bestArea) {
            bestArea = area;
            best = &monitor;
        }
    }
    if (best)
        return best;
    const QPoint center = rect.center();
    for (const Monitor& monitor : m_monitors) {
        if (monitor.physical.contains(center))
            return &monitor;
    }
    return m_monitors.isEmpty() ? nullptr : &m_monitors.first();
}

QPoint ScreenMapper::toPhysical(const QPoint& logical) const
{
    const Monitor* monitor = monitorForLogical(logical);
    if (!monitor || monitor->logical.width() <= 0)
        return logical;
    const qreal scale = static_cast<qreal>(monitor->physical.width()) / monitor->logical.width();
    return QPoint(qRound(monitor->physical.x() + (logical.x() - monitor->logical.x()) * scale),
                  qRound(monitor->physical.y() + (logical.y() - monitor->logical.y()) * scale));
}

QRect ScreenMapper::toLogical(const QRect& physical) const
{
    const Monitor* monitor = monitorForPhysical(physical);
    if (!monitor || monitor->physical.width() <= 0)
        return physical;
    const qreal scale = static_cast<qreal>(monitor->logical.width()) / monitor->physical.width();
    const QRect result(qRound(monitor->logical.x() + (physical.x() - monitor->physical.x()) * scale),
                       qRound(monitor->logical.y() + (physical.y() - monitor->physical.y()) * scale),
                       qRound(physical.width() * scale), qRound(physical.height() * scale));
    return result;
}

} // namespace mypin
