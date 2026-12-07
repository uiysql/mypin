#include "platform/win_window_query.h"

#include "platform/screen_mapper.h"

#include <QVector>

#include <windows.h>
#include <dwmapi.h>

#include <climits>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

namespace mypin {

namespace {

QRect nativeWindowRect(HWND hwnd, bool extended)
{
    RECT rect;
    if (extended) {
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, static_cast<DWORD>(DWMWA_EXTENDED_FRAME_BOUNDS),
                                            &rect, sizeof(rect)))) {
            return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
        }
    }
    if (GetWindowRect(hwnd, &rect))
        return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    return QRect();
}

bool isCloaked(HWND hwnd)
{
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, static_cast<DWORD>(DWMWA_CLOAKED), &cloaked, sizeof(cloaked))))
        return cloaked != 0;
    return false;
}

QString windowClassName(HWND hwnd)
{
    wchar_t buffer[256] = { 0 };
    GetClassNameW(hwnd, buffer, 256);
    return QString::fromWCharArray(buffer);
}

QString windowTitle(HWND hwnd)
{
    wchar_t buffer[512] = { 0 };
    GetWindowTextW(hwnd, buffer, 512);
    return QString::fromWCharArray(buffer).trimmed();
}

bool isExcludedClass(const QString& className)
{
    return className == QStringLiteral("Progman")
        || className == QStringLiteral("WorkerW")
        || className == QStringLiteral("Shell_SecondaryTrayWnd")
        || className == QStringLiteral("tooltips_class32");
}

struct TopLevelSearch
{
    QPoint physical;
    DWORD ownProcess = 0;
    HWND result = nullptr;
};

BOOL CALLBACK topLevelProc(HWND hwnd, LPARAM data)
{
    auto* search = reinterpret_cast<TopLevelSearch*>(data);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd))
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == search->ownProcess)
        return TRUE;

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    // WS_EX_TRANSPARENT 不直接跳过 —— 很多带 DWM 效果（Mica/Acrylic）的窗口也有这个 flag，
    // 但它们仍然是用户可见的。真正透明的 hit-test 会在 child 层自然过滤掉。
    if (exStyle & WS_EX_NOACTIVATE && windowClassName(hwnd) == QStringLiteral("tooltips_class32"))
        return TRUE;

    const QString className = windowClassName(hwnd);
    if (isExcludedClass(className))
        return TRUE;

    // cloaked（被虚拟桌面隐藏的窗口）：跳过顶层，但是 cloaked 子窗口可能仍在可见
    if (isCloaked(hwnd))
        return TRUE;

    const QRect rect = nativeWindowRect(hwnd, true);
    if (rect.width() < 8 || rect.height() < 8)
        return TRUE;
    if (!rect.contains(search->physical))
        return TRUE;

    search->result = hwnd;
    return FALSE;
}

// 收集所有包含指定物理坐标的子窗口，按 Z 序遍历后返回列表
struct ChildCollector
{
    QPoint physical;
    HWND root = nullptr;
    QVector<HWND> hits;
};

BOOL CALLBACK collectChildrenProc(HWND hwnd, LPARAM data)
{
    auto* collector = reinterpret_cast<ChildCollector*>(data);
    if (hwnd == collector->root || !IsWindowVisible(hwnd))
        return TRUE;

    const QRect rect = nativeWindowRect(hwnd, false);
    if (rect.width() < 16 || rect.height() < 16)
        return TRUE;
    if (!rect.contains(collector->physical))
        return TRUE;

    collector->hits.append(hwnd);
    return TRUE; // 继续枚举，收集所有层级
}

} // namespace

QVector<WindowHit> WinWindowQuery::windowCandidates(const QPoint& globalLogical)
{
    QVector<WindowHit> candidates;

    if (!ScreenMapper::instance().isValid())
        ScreenMapper::instance().refresh();

    TopLevelSearch search;
    search.physical = ScreenMapper::instance().toPhysical(globalLogical);
    search.ownProcess = GetCurrentProcessId();
    EnumWindows(topLevelProc, reinterpret_cast<LPARAM>(&search));
    if (!search.result)
        return candidates;

    // 顶层窗口命中
    const QRect windowNative = nativeWindowRect(search.result, true);
    WindowHit topHit;
    topHit.rect = ScreenMapper::instance().toLogical(windowNative);
    topHit.windowRect = topHit.rect;
    topHit.title = windowTitle(search.result);
    topHit.className = windowClassName(search.result);
    topHit.isChild = false;

    // 收集所有子窗口候选（按 Z 序，后面的更靠上）
    ChildCollector collector;
    collector.physical = search.physical;
    collector.root = search.result;
    EnumChildWindows(search.result, collectChildrenProc, reinterpret_cast<LPARAM>(&collector));

    // 过滤有效子窗口：必须比顶层窗口小，且面积至少 24×16
    struct ChildEntry {
        HWND hwnd;
        QRect rect;
        QString className;
        QString title;
        bool isChild;
    };
    QVector<ChildEntry> validChildren;
    for (HWND hwnd : collector.hits) {
        const QRect childRect = nativeWindowRect(hwnd, false);
        if (childRect.width() < 24 || childRect.height() < 16)
            continue;
        if (childRect.width() * childRect.height() >= windowNative.width() * windowNative.height())
            continue;

        ChildEntry entry;
        entry.hwnd = hwnd;
        entry.rect = ScreenMapper::instance().toLogical(childRect);
        entry.className = windowClassName(hwnd);
        entry.title = windowTitle(hwnd);
        entry.isChild = true;
        validChildren.append(entry);
    }

    // 按面积从小到大排序（最精确在前）
    std::sort(validChildren.begin(), validChildren.end(),
              [](const ChildEntry& a, const ChildEntry& b) {
                  return a.rect.width() * a.rect.height()
                       < b.rect.width() * b.rect.height();
              });

    // 去重：如果多个子窗口有相同的 rect（嵌套但可见性相同），只保留最顶层（面积小的）
    QVector<ChildEntry> uniqueChildren;
    for (const ChildEntry& entry : validChildren) {
        bool dup = false;
        for (const ChildEntry& existing : uniqueChildren) {
            if (existing.rect == entry.rect) {
                dup = true;
                break;
            }
        }
        if (!dup)
            uniqueChildren.append(entry);
    }

    // 限制候选数量（避免用户循环太久）
    const int maxCandidates = 6;

    // 先加子窗口候选（最精确的先）
    for (int i = 0; i < uniqueChildren.size() && i < maxCandidates - 1; ++i) {
        const ChildEntry& entry = uniqueChildren.at(i);
        WindowHit hit;
        hit.rect = entry.rect;
        hit.windowRect = topHit.windowRect;
        hit.title = entry.title.isEmpty() ? topHit.title : entry.title;
        hit.className = entry.className.isEmpty() ? topHit.className : entry.className;
        hit.isChild = true;
        candidates.append(hit);
    }

    // 最后加顶层窗口候选
    candidates.append(topHit);

    // 裁剪到虚拟桌面范围
    const QRect virtualGeometry = ScreenMapper::instance().virtualLogicalGeometry();
    if (!virtualGeometry.isEmpty()) {
        for (WindowHit& hit : candidates) {
            hit.rect = hit.rect.intersected(virtualGeometry);
            hit.windowRect = hit.windowRect.intersected(virtualGeometry);
        }
    }

    // 过滤掉空 rect
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                    [](const WindowHit& h) { return !h.valid(); }),
                     candidates.end());

    return candidates;
}

WindowHit WinWindowQuery::windowAt(const QPoint& globalLogical, bool preferChild)
{
    const auto candidates = windowCandidates(globalLogical);
    if (candidates.isEmpty()) {
        WindowHit empty;
        return empty;
    }
    // preferChild 时返回最精确的子窗口（第一个），否则返回顶层（最后一个）
    return preferChild ? candidates.first() : candidates.last();
}

QRect WinWindowQuery::activeWindowRect()
{
    HWND hwnd = GetForegroundWindow();
    if (!hwnd)
        return QRect();
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId())
        return QRect();
    if (!ScreenMapper::instance().isValid())
        ScreenMapper::instance().refresh();
    const QRect rect = ScreenMapper::instance().toLogical(nativeWindowRect(hwnd, true));
    return rect.intersected(ScreenMapper::instance().virtualLogicalGeometry());
}

} // namespace mypin
