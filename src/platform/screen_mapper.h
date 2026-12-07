#pragma once

#include <QRect>
#include <QVector>

namespace mypin {

// 物理像素与 Qt 逻辑坐标的映射。多屏、混合缩放时以显示器为边界换算。
class ScreenMapper
{
public:
    static ScreenMapper& instance();

    void refresh();

    QPoint toPhysical(const QPoint& logical) const;
    QRect toLogical(const QRect& physical) const;
    QRect virtualLogicalGeometry() const { return m_virtualLogical; }
    bool isValid() const { return !m_monitors.isEmpty(); }

private:
    struct Monitor {
        QString deviceName;
        QRect logical;
        QRect physical;
    };

    const Monitor* monitorForLogical(const QPoint& point) const;
    const Monitor* monitorForPhysical(const QRect& rect) const;

    QVector<Monitor> m_monitors;
    QRect m_virtualLogical;
};

} // namespace mypin
