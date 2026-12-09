#include "platform/win_window_query.h"

#include "platform/screen_mapper.h"

#include <QVector>

#include <windows.h>
#include <dwmapi.h>
#include <UIAutomationClient.h>

#include <climits>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

// MinGW 工具链没有 UIA 导入库，GUID 值取自 SDK 的 UIAutomationClient.idl
EXTERN_C const CLSID CLSID_CUIAutomation = {0xff48dba4, 0x60ef, 0x4201,
    {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
EXTERN_C const IID IID_IUIAutomation = {0x30cbe57d, 0xd9d0, 0x452a,
    {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};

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

// ---- UI Automation：识别窗口内部控件（按钮/图标等），比子窗口更细粒度 ----
// 缓存 IUIAutomation 实例；首次调用时初始化 COM（进程生命周期内不反初始化）
IUIAutomation* uiaAutomation()
{
    static IUIAutomation* instance = []() -> IUIAutomation* {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); // 重复初始化安全，忽略结果
        IUIAutomation* automation = nullptr;
        if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IUIAutomation, reinterpret_cast<void**>(&automation))))
            return nullptr;
        return automation;
    }();
    return instance;
}

bool rectApproxEqual(const QRect& a, const QRect& b, int tolerance)
{
    return qAbs(a.left() - b.left()) <= tolerance && qAbs(a.top() - b.top()) <= tolerance
        && qAbs(a.right() - b.right()) <= tolerance && qAbs(a.bottom() - b.bottom()) <= tolerance;
}

// "小控件"面积阈值（物理像素）：不超过它且有一定尺寸，才算窗口内可选的小控件
constexpr int kUiaSmallArea = 320 * 320;
constexpr int kUiaChainMax = 3;   // 鼠标下元素祖先链候选上限
constexpr int kUiaNearbyMax = 3;  // 同容器内其他小控件候选上限
constexpr int kUiaVisitedMax = 80; // 子树搜索的访问节点预算（控制耗时）

QRect uiaRectOf(IUIAutomationElement* element)
{
    RECT rc{};
    if (FAILED(element->get_CurrentBoundingRectangle(&rc)))
        return QRect();
    const QRect rect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
    return rect.isValid() ? rect : QRect();
}

// 由 UIA 元素构造候选：标题=控件名，className=本地化控件类型名
WindowHit uiaHitOf(IUIAutomationElement* element, const QRect& physicalRect, const QRect& windowLogical)
{
    WindowHit hit;
    hit.rect = ScreenMapper::instance().toLogical(physicalRect);
    hit.windowRect = windowLogical;
    hit.isChild = true;
    BSTR name = nullptr;
    if (SUCCEEDED(element->get_CurrentName(&name)) && name) {
        hit.title = QString::fromWCharArray(name).trimmed();
        SysFreeString(name);
    }
    BSTR controlType = nullptr;
    if (SUCCEEDED(element->get_CurrentLocalizedControlType(&controlType)) && controlType) {
        hit.className = QString::fromWCharArray(controlType).trimmed();
        SysFreeString(controlType);
    }
    if (hit.className.isEmpty())
        hit.className = QStringLiteral("控件");
    return hit;
}

bool uiaRectSeen(const QVector<QRect>& seen, const QRect& rect)
{
    for (const QRect& existing : seen) {
        if (existing == rect)
            return true;
    }
    return false;
}

// 递归收集节点子树内的"小控件"（小节点不再向下展开）。
// 深度/访问数/收集数都有上限，避免在大型页面上耗时。
void uiaCollectSmallControls(IUIAutomationTreeWalker* walker, IUIAutomationElement* node, int depth,
                             int& visitedLeft, int& collected, QVector<QRect>& seen,
                             const QRect& windowLogical, QVector<WindowHit>& out)
{
    if (!node || depth > 6 || visitedLeft <= 0 || collected >= kUiaNearbyMax)
        return;
    --visitedLeft;

    const QRect physicalRect = uiaRectOf(node);
    if (physicalRect.isEmpty())
        return;

    const bool small = physicalRect.width() >= 8 && physicalRect.height() >= 8
        && physicalRect.width() * physicalRect.height() <= kUiaSmallArea;
    if (small) {
        const QRect logicalRect = ScreenMapper::instance().toLogical(physicalRect);
        if (!rectApproxEqual(logicalRect, windowLogical, 8) && !uiaRectSeen(seen, logicalRect)) {
            seen.append(logicalRect);
            out.append(uiaHitOf(node, physicalRect, windowLogical));
            ++collected;
        }
        return; // 小控件本身就是目标，不再展开
    }

    // 较大的节点：继续向子节点里找小控件
    IUIAutomationElement* sibling = nullptr;
    if (FAILED(walker->GetFirstChildElement(node, &sibling)) || !sibling)
        return;
    while (sibling && depth + 1 <= 6 && visitedLeft > 0 && collected < kUiaNearbyMax) {
        uiaCollectSmallControls(walker, sibling, depth + 1, visitedLeft, collected,
                                seen, windowLogical, out);
        IUIAutomationElement* next = nullptr;
        const HRESULT hr = walker->GetNextSiblingElement(sibling, &next);
        sibling->Release();
        sibling = SUCCEEDED(hr) ? next : nullptr;
    }
    if (sibling) // 预算用尽提前退出：释放剩余的兄弟节点
        sibling->Release();
}

// 采集鼠标位置的 UIA 候选：
// 1) 鼠标下元素的祖先链（由内向外，面积小→大）；
// 2) 同一容器内的其他小控件（大控件里有多个小控件时也能选到）。
// 与 childRects 及顶层窗口 rect 去重；自己进程的窗口不作为候选。
void collectUiaCandidates(const QPoint& physical, const QRect& windowLogical,
                          const QVector<QRect>& childRects, QVector<WindowHit>& out)
{
    IUIAutomation* automation = uiaAutomation();
    if (!automation)
        return;

    IUIAutomationElement* element = nullptr;
    const POINT pt{physical.x(), physical.y()};
    if (FAILED(automation->ElementFromPoint(pt, &element)) || !element)
        return;

    // 跳过自己进程的窗口（截图浮层/贴图本身）
    int pid = 0;
    if (SUCCEEDED(element->get_CurrentProcessId(&pid)) && pid == static_cast<int>(GetCurrentProcessId())) {
        element->Release();
        return;
    }

    IUIAutomationTreeWalker* walker = nullptr;
    automation->get_RawViewWalker(&walker);
    if (!walker) {
        element->Release();
        return;
    }

    QVector<QRect> seen(childRects); // 与子窗口候选去重

    // 祖先链遍历会沿链释放 element 的引用，这里 AddRef 保证
    // 后面"同容器小控件"搜索时 element 仍然有效
    element->AddRef();

    // 1) 祖先链
    IUIAutomationElement* current = element;
    for (int depth = 0; current && depth < 6 && out.size() < kUiaChainMax; ++depth) {
        const QRect physicalRect = uiaRectOf(current);
        if (!physicalRect.isEmpty() && physicalRect.contains(physical)) {
            const QRect logicalRect = ScreenMapper::instance().toLogical(physicalRect);
            if (!rectApproxEqual(logicalRect, windowLogical, 8) && !uiaRectSeen(seen, logicalRect)) {
                seen.append(logicalRect);
                out.append(uiaHitOf(current, physicalRect, windowLogical));
            }
        }

        IUIAutomationElement* parent = nullptr;
        if (FAILED(walker->GetParentElement(current, &parent)) || !parent)
            break;
        current->Release();
        current = parent;
    }
    if (current)
        current->Release();

    // 2) 同容器内的其他小控件：
    //    鼠标下是大控件 → 搜它的子树；是小控件 → 搜它的父节点（兄弟小控件）
    IUIAutomationElement* scope = element;
    const QRect elementRect = uiaRectOf(element);
    if (!elementRect.isEmpty() && elementRect.width() * elementRect.height() <= kUiaSmallArea) {
        IUIAutomationElement* parent = nullptr;
        if (SUCCEEDED(walker->GetParentElement(element, &parent)) && parent) {
            scope = parent;
        } else {
            scope = nullptr;
        }
    }
    if (scope) {
        int visitedLeft = kUiaVisitedMax;
        int collected = 0;
        uiaCollectSmallControls(walker, scope, 0, visitedLeft, collected, seen, windowLogical, out);
    }

    element->Release();
    walker->Release();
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

    // 限制候选数量（避免用户循环太久）：UIA 控件 + 子窗口 + 顶层窗口
    const int maxCandidates = 9;

    // UIA 控件候选：鼠标下元素的祖先链 + 同容器内的其他小控件
    QVector<QRect> childRects;
    for (const ChildEntry& entry : uniqueChildren)
        childRects.append(entry.rect);
    QVector<WindowHit> uiaHits;
    collectUiaCandidates(search.physical, topHit.rect, childRects, uiaHits);
    for (const WindowHit& hit : uiaHits) {
        if (candidates.size() >= maxCandidates - 1)
            break;
        candidates.append(hit);
    }

    // 再加子窗口候选（最精确的先）
    for (int i = 0; i < uniqueChildren.size() && candidates.size() < maxCandidates - 1; ++i) {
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
