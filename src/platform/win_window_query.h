#pragma once

#include <QRect>
#include <QString>
#include <QVector>

namespace mypin {

struct WindowHit
{
    QRect rect;       // 最终候选（逻辑坐标，可能是子控件）
    QRect windowRect; // 所属窗口（逻辑坐标）
    QString title;
    QString className;
    bool isChild = false;

    bool valid() const { return !rect.isEmpty(); }

    bool operator==(const WindowHit& other) const
    {
        return rect == other.rect && windowRect == other.windowRect
            && title == other.title && className == other.className
            && isChild == other.isChild;
    }
    bool operator!=(const WindowHit& other) const { return !(*this == other); }
};

// Windows 平台适配：按 Z 序枚举窗口，命中光标位置，并尽量下钻到子控件。
class WinWindowQuery
{
public:
    static WindowHit windowAt(const QPoint& globalLogical, bool preferChild = true);

    // 返回候选链：从最精确的 UIA 控件/子窗口开始，逐步扩大到顶层窗口。
    // 上层可循环切换找到最想要的选区范围。
    static QVector<WindowHit> windowCandidates(const QPoint& globalLogical);

    static QRect activeWindowRect();
};

} // namespace mypin
