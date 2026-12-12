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
    // budgetMs：整次查询的时间预算；excludeWindow：截图浮层窗口，
    // 查询期间会临时设置为点击穿透，避免遮挡 UIA 命中测试。
    // truncated：可选输出，true 表示查询被时间预算截断（可能没钻到真正的控件）。
    static QVector<WindowHit> windowCandidates(const QPoint& globalLogical, int budgetMs = 30,
                                               quintptr excludeWindow = 0,
                                               bool* truncated = nullptr);

    static QRect activeWindowRect();
};

} // namespace mypin
