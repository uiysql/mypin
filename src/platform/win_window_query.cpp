#include "platform/win_window_query.h"

#include "infra/logger.h"
#include "platform/screen_mapper.h"

#include <QElapsedTimer>
#include <QVector>

#include <algorithm>

#include <windows.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <UIAutomationClient.h>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#ifndef CHILDID_SELF
#define CHILDID_SELF 0
#endif

// MinGW 工具链没有 UIA 导入库，GUID 值取自 SDK 的 UIAutomationClient.idl
EXTERN_C const CLSID CLSID_CUIAutomation = {0xff48dba4, 0x60ef, 0x4201,
    {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
EXTERN_C const IID IID_IUIAutomation = {0x30cbe57d, 0xd9d0, 0x452a,
    {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};

namespace mypin {

namespace {

// ---- 预算与上限 ----
constexpr int kUiaSmallArea = 320 * 320;      // "小控件"面积阈值（像素）
constexpr int kUiaChainMax = 3;               // 鼠标下元素祖先链候选上限
constexpr int kUiaNearbyMax = 3;              // 同容器内其他小控件候选上限
constexpr int kUiaVisitedMax = 48;            // 同容器搜索的访问节点预算
constexpr int kUiaSubtreeVisitedMax = 80;     // 兜底子树搜索的访问节点预算
constexpr int kChildHwndProbeMax = 4;         // 鼠标下尝试的子窗口数量上限
constexpr int kMsaaCacheMs = 2000;            // MSAA 根对象缓存时长

// 单次查询的上下文：统一的时间预算与诊断信息
struct QueryContext
{
    QElapsedTimer clock;
    int budgetMs = 30;
    QString debug;

    bool expired() const { return clock.elapsed() > budgetMs; }

    void note(const QString& text)
    {
        if (!debug.isEmpty())
            debug += QStringLiteral(", ");
        debug += text;
    }
};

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

bool rectApproxEqual(const QRect& a, const QRect& b, int tolerance)
{
    return qAbs(a.left() - b.left()) <= tolerance && qAbs(a.top() - b.top()) <= tolerance
        && qAbs(a.right() - b.right()) <= tolerance && qAbs(a.bottom() - b.bottom()) <= tolerance;
}

bool rectContainsWithTolerance(const QRect& outer, const QRect& inner, int tolerance)
{
    return inner.left() >= outer.left() - tolerance && inner.top() >= outer.top() - tolerance
        && inner.right() <= outer.right() + tolerance && inner.bottom() <= outer.bottom() + tolerance;
}

// ---- 顶层窗口枚举 ----

struct TopLevelSearch
{
    QPoint physical;
    DWORD ownProcess = 0;
    HWND excludeWindow = nullptr;
    HWND result = nullptr;
    HWND transparentFallback = nullptr;
};

BOOL CALLBACK topLevelProc(HWND hwnd, LPARAM data)
{
    auto* search = reinterpret_cast<TopLevelSearch*>(data);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd))
        return TRUE;
    if (hwnd == search->excludeWindow)
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == search->ownProcess)
        return TRUE;

    const QString className = windowClassName(hwnd);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_NOACTIVATE) && className == QStringLiteral("tooltips_class32"))
        return TRUE;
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

    // WS_EX_TRANSPARENT 的点击穿透窗口先记录为兜底，继续向下寻找真实窗口。
    if (exStyle & WS_EX_TRANSPARENT) {
        if (!search->transparentFallback)
            search->transparentFallback = hwnd;
        return TRUE;
    }

    search->result = hwnd;
    return FALSE;
}

// 收集所有包含指定物理坐标的子窗口，按 Z 序遍历
struct ChildCollector
{
    QPoint physical;
    HWND root = nullptr;
    QElapsedTimer clock;
    int budgetMs = 30;
    QVector<HWND> hits;
};

BOOL CALLBACK collectChildrenProc(HWND hwnd, LPARAM data)
{
    auto* collector = reinterpret_cast<ChildCollector*>(data);
    if (collector->clock.elapsed() > collector->budgetMs)
        return FALSE; // 预算用尽，提前结束枚举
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

// 鼠标位置下的子窗口里，面积最小的前几个（浏览器内容窗口优先）
QVector<HWND> pointChildWindows(const QVector<HWND>& children, const QPoint& physical,
                               const QRect& windowPhysical)
{
    struct Entry
    {
        HWND hwnd = nullptr;
        int area = 0;
    };
    QVector<Entry> entries;
    for (HWND hwnd : children) {
        const QRect rect = nativeWindowRect(hwnd, false);
        if (rect.width() < 8 || rect.height() < 8)
            continue;
        if (!rect.contains(physical))
            continue;
        if (rect.width() * rect.height() >= windowPhysical.width() * windowPhysical.height())
            continue;
        entries.append(Entry{ hwnd, rect.width() * rect.height() });
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.area < b.area; });

    QVector<HWND> result;
    for (const Entry& entry : entries) {
        if (result.size() >= kChildHwndProbeMax)
            break;
        result.append(entry.hwnd);
    }
    return result;
}

// ---- UI Automation ----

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
    // 有 Name 时不再跨进程查询 LocalizedControlType，减少调用开销
    if (hit.title.isEmpty()) {
        BSTR controlType = nullptr;
        if (SUCCEEDED(element->get_CurrentLocalizedControlType(&controlType)) && controlType) {
            hit.className = QString::fromWCharArray(controlType).trimmed();
            SysFreeString(controlType);
        }
        if (hit.className.isEmpty())
            hit.className = QStringLiteral("控件");
    }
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
// 深度/访问数/时间都有上限，避免在大型页面上耗时。
void uiaCollectSmallControls(IUIAutomationTreeWalker* walker, IUIAutomationElement* node, int depth,
                             int& visitedLeft, int& collected, QVector<QRect>& seen,
                             const QRect& windowLogical, QueryContext& ctx, QVector<WindowHit>& out)
{
    if (!node || depth > 6 || visitedLeft <= 0 || collected >= kUiaNearbyMax)
        return;
    if (ctx.expired())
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
    while (sibling && depth + 1 <= 6 && visitedLeft > 0 && collected < kUiaNearbyMax
           && !ctx.expired()) {
        uiaCollectSmallControls(walker, sibling, depth + 1, visitedLeft, collected,
                                seen, windowLogical, ctx, out);
        IUIAutomationElement* next = nullptr;
        const HRESULT hr = walker->GetNextSiblingElement(sibling, &next);
        sibling->Release();
        sibling = SUCCEEDED(hr) ? next : nullptr;
    }
    if (sibling) // 预算用尽提前退出：释放剩余的兄弟节点
        sibling->Release();
}

// 在直接子元素中选择包含鼠标位置且面积最小者
IUIAutomationElement* childElementAtPoint(IUIAutomationTreeWalker* walker, IUIAutomationElement* parent,
                                          const QPoint& physical)
{
    IUIAutomationElement* child = nullptr;
    if (FAILED(walker->GetFirstChildElement(parent, &child)) || !child)
        return nullptr;

    IUIAutomationElement* best = nullptr;
    int bestArea = -1;
    while (child) {
        const QRect rect = uiaRectOf(child);
        if (!rect.isEmpty() && rect.contains(physical)) {
            const int area = rect.width() * rect.height();
            if (bestArea < 0 || area < bestArea) {
                if (best)
                    best->Release();
                child->AddRef();
                best = child;
                bestArea = area;
            }
        }
        IUIAutomationElement* next = nullptr;
        const HRESULT hr = walker->GetNextSiblingElement(child, &next);
        child->Release();
        child = SUCCEEDED(hr) ? next : nullptr;
    }
    return best;
}

// ElementFromHandle 结果按 HWND 缓存；窗口变化时释放旧缓存
IUIAutomationElement* cachedRootElement(HWND hwnd)
{
    struct Cache
    {
        HWND hwnd = nullptr;
        IUIAutomationElement* element = nullptr;
    };
    static Cache cache;

    if (cache.hwnd == hwnd && cache.element)
        return cache.element;

    if (cache.element) {
        cache.element->Release();
        cache.element = nullptr;
    }
    cache.hwnd = hwnd;

    IUIAutomation* automation = uiaAutomation();
    if (!automation)
        return nullptr;
    if (FAILED(automation->ElementFromHandle(hwnd, &cache.element)))
        cache.element = nullptr;
    return cache.element;
}

// ElementFromHandle 取根元素，RawViewWalker 逐层取包含鼠标位置的最小直接子元素
IUIAutomationElement* elementFromHwndAtPoint(HWND hwnd, const QPoint& physical, QueryContext& ctx)
{
    IUIAutomation* automation = uiaAutomation();
    if (!automation)
        return nullptr;

    IUIAutomationElement* root = cachedRootElement(hwnd);
    if (!root) {
        ctx.note(QStringLiteral("uiaHwnd(rootFail)"));
        return nullptr;
    }

    IUIAutomationTreeWalker* walker = nullptr;
    automation->get_RawViewWalker(&walker);
    if (!walker)
        return nullptr;

    IUIAutomationElement* current = root;
    current->AddRef();
    for (int depth = 0; depth < 8; ++depth) {
        IUIAutomationElement* child = childElementAtPoint(walker, current, physical);
        if (!child)
            break;
        current->Release();
        current = child;
        if (ctx.expired())
            break;
    }
    walker->Release();
    return current;
}

// 从指定起点沿祖先链收集候选（由内向外）
void appendAncestorChain(IUIAutomationTreeWalker* walker, IUIAutomationElement* start,
                         const QPoint& physical, const QRect& windowLogical,
                         QVector<QRect>& seen, QueryContext& ctx, QVector<WindowHit>& out)
{
    IUIAutomationElement* current = start;
    if (current)
        current->AddRef();

    for (int depth = 0; current && depth < 8 && out.size() < kUiaChainMax; ++depth) {
        const QRect physicalRect = uiaRectOf(current);
        if (!physicalRect.isEmpty() && physicalRect.contains(physical)) {
            const QRect logicalRect = ScreenMapper::instance().toLogical(physicalRect);
            if (!rectApproxEqual(logicalRect, windowLogical, 8) && !uiaRectSeen(seen, logicalRect)) {
                seen.append(logicalRect);
                out.append(uiaHitOf(current, physicalRect, windowLogical));
            }
        }
        if (ctx.expired())
            break;

        IUIAutomationElement* parent = nullptr;
        if (FAILED(walker->GetParentElement(current, &parent)) || !parent)
            break;
        current->Release();
        current = parent;
    }
    if (current)
        current->Release();
}

// 带深度、节点数、时间预算的子树最小元素搜索
void uiaSearchSmallestAtPoint(IUIAutomationTreeWalker* walker, IUIAutomationElement* node,
                              const QPoint& physical, const QRect& windowLogical, int depth,
                              int& visitedLeft, QueryContext& ctx, WindowHit* best, int* bestArea)
{
    if (!node || depth > 6 || visitedLeft <= 0 || ctx.expired())
        return;
    --visitedLeft;

    const QRect physicalRect = uiaRectOf(node);
    if (physicalRect.isEmpty() || !physicalRect.contains(physical))
        return;

    const QRect logicalRect = ScreenMapper::instance().toLogical(physicalRect);
    const int area = logicalRect.width() * logicalRect.height();
    const bool small = logicalRect.width() >= 8 && logicalRect.height() >= 8
        && area <= kUiaSmallArea;
    if (small) {
        if (*bestArea < 0 || area < *bestArea) {
            *best = uiaHitOf(node, physicalRect, windowLogical);
            *bestArea = area;
        }
        return;
    }

    IUIAutomationElement* child = nullptr;
    if (FAILED(walker->GetFirstChildElement(node, &child)) || !child)
        return;
    while (child && visitedLeft > 0 && !ctx.expired()) {
        uiaSearchSmallestAtPoint(walker, child, physical, windowLogical, depth + 1,
                                 visitedLeft, ctx, best, bestArea);
        IUIAutomationElement* next = nullptr;
        const HRESULT hr = walker->GetNextSiblingElement(child, &next);
        child->Release();
        child = SUCCEEDED(hr) ? next : nullptr;
    }
    if (child)
        child->Release();
}

void collectUiaFromHwnd(IUIAutomationTreeWalker* walker, HWND hwnd, const QPoint& physical,
                        const QRect& windowLogical, QueryContext& ctx,
                        QVector<QRect>& seen, QVector<WindowHit>& out)
{
    IUIAutomationElement* element = elementFromHwndAtPoint(hwnd, physical, ctx);
    if (!element)
        return;

    appendAncestorChain(walker, element, physical, windowLogical, seen, ctx, out);

    const QRect physicalRect = uiaRectOf(element);
    if (!physicalRect.isEmpty() && physicalRect.width() * physicalRect.height() > kUiaSmallArea
        && !ctx.expired()) {
        // 快速下钻结果仍是大元素：做子树搜索
        int visitedLeft = kUiaSubtreeVisitedMax;
        WindowHit best;
        int bestArea = -1;
        uiaSearchSmallestAtPoint(walker, element, physical, windowLogical, 1, visitedLeft, ctx,
                                 &best, &bestArea);
        if (bestArea >= 0 && best.valid() && !uiaRectSeen(seen, best.rect)) {
            seen.append(best.rect);
            out.append(best);
        }
    }
    element->Release();
}

// 命中测试穿透：仅 WS_EX_TRANSPARENT 对顶层窗口无效（实测 WindowFromPoint / UIA 仍命中自己），
// 必须同时是分层窗口（WS_EX_LAYERED | WS_EX_TRANSPARENT）才会被点击穿透。
// 分层窗口默认 alpha 为 0，需显式设为 255 保持浮层完全不透明，避免查询瞬间闪一下。
void setOverlayPassthrough(HWND hwnd, LONG_PTR savedExStyle, bool enabled)
{
    LONG_PTR exStyle = savedExStyle;
    if (enabled) {
        exStyle |= WS_EX_TRANSPARENT;
        if ((savedExStyle & WS_EX_LAYERED) == 0)
            exStyle |= WS_EX_LAYERED;
    }
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle);
    if (enabled && (savedExStyle & WS_EX_LAYERED) == 0)
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    // 样式变更后需要一次 SWP_FRAMECHANGED 才会刷新命中测试
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE
                     | SWP_NOREDRAW | SWP_FRAMECHANGED);
}

// 调用 ElementFromPoint 前让截图浮层临时点击穿透，直接命中浮层下面的真实控件
HRESULT elementFromPointIgnoringOverlay(IUIAutomation* automation, HWND excludeHwnd,
                                        const POINT& pt, IUIAutomationElement** out)
{
    if (!automation || !out)
        return E_INVALIDARG;
    *out = nullptr;

    LONG_PTR savedExStyle = 0;
    bool changed = false;
    if (excludeHwnd && IsWindow(excludeHwnd)) {
        savedExStyle = GetWindowLongPtrW(excludeHwnd, GWL_EXSTYLE);
        if ((savedExStyle & WS_EX_TRANSPARENT) == 0) {
            setOverlayPassthrough(excludeHwnd, savedExStyle, true);
            changed = true;
        }
    }

    // 查询是同步的，期间不处理消息，不影响用户鼠标输入
    const HRESULT hr = automation->ElementFromPoint(pt, out);

    if (changed)
        setOverlayPassthrough(excludeHwnd, savedExStyle, false);
    return hr;
}

// ElementFromPoint 结果校验：必须位于目标窗口内且属于目标进程
bool validatePointElement(IUIAutomationElement* element, const QPoint& physical,
                          const QRect& windowLogical, DWORD rootPid, QueryContext& ctx)
{
    const QRect physicalRect = uiaRectOf(element);
    if (physicalRect.isEmpty() || !physicalRect.contains(physical)) {
        ctx.note(QStringLiteral("point(rect=invalid)"));
        return false;
    }

    const QRect logicalRect = ScreenMapper::instance().toLogical(physicalRect);
    if (!rectContainsWithTolerance(windowLogical, logicalRect, 8)) {
        ctx.note(QStringLiteral("point(rect=%1,%2 %3x%4)")
                     .arg(logicalRect.x()).arg(logicalRect.y())
                     .arg(logicalRect.width()).arg(logicalRect.height()));
        return false;
    }

    int pid = 0;
    if (FAILED(element->get_CurrentProcessId(&pid)) || pid != static_cast<int>(rootPid)) {
        ctx.note(QStringLiteral("point(pid=%1 rootPid=%2)").arg(pid).arg(rootPid));
        return false;
    }
    return true;
}

// ---- MSAA 回退（主要解决 Chromium / Electron 控件） ----

IAccessible* msaaRoot(HWND hwnd)
{
    struct Cache
    {
        HWND hwnd = nullptr;
        IAccessible* acc = nullptr;
        QElapsedTimer stamp;
    };
    static Cache cache;

    if (cache.hwnd == hwnd && cache.acc && cache.stamp.elapsed() < kMsaaCacheMs)
        return cache.acc;

    if (cache.acc) {
        cache.acc->Release();
        cache.acc = nullptr;
    }
    cache.hwnd = hwnd;

    IAccessible* acc = nullptr;
    if (SUCCEEDED(AccessibleObjectFromWindow(hwnd, static_cast<DWORD>(OBJID_CLIENT),
                                             IID_IAccessible,
                                             reinterpret_cast<void**>(&acc))))
        cache.acc = acc;
    cache.stamp.restart();
    return cache.acc;
}

QRect msaaRectOf(IAccessible* acc, const VARIANT& child)
{
    LONG left = 0;
    LONG top = 0;
    LONG width = 0;
    LONG height = 0;
    VARIANT varChild = child;
    if (FAILED(acc->accLocation(&left, &top, &width, &height, varChild)))
        return QRect();
    if (width <= 0 || height <= 0)
        return QRect();
    return QRect(left, top, width, height);
}

QString msaaNameOf(IAccessible* acc, const VARIANT& child)
{
    VARIANT varChild = child;
    BSTR name = nullptr;
    QString text;
    if (SUCCEEDED(acc->get_accName(varChild, &name)) && name) {
        text = QString::fromWCharArray(name).trimmed();
        SysFreeString(name);
    }
    return text;
}

QString msaaRoleOf(IAccessible* acc, const VARIANT& child)
{
    VARIANT varChild = child;
    VARIANT role;
    VariantInit(&role);
    QString text;
    if (SUCCEEDED(acc->get_accRole(varChild, &role)) && role.vt == VT_I4) {
        wchar_t buffer[64] = { 0 };
        if (GetRoleTextW(static_cast<DWORD>(role.lVal), buffer, 64) > 0)
            text = QString::fromWCharArray(buffer).trimmed();
    }
    VariantClear(&role);
    return text;
}

// 对目标窗口自身做 MSAA 命中测试，不受截图浮层遮挡。
// 返回 true 表示已找到包含鼠标点且面积足够小的候选（可以短路后续更慢的 UIA 钻取）。
bool collectMsaaCandidates(HWND hwnd, const QPoint& physical, const QRect& windowPhysical,
                           const QRect& windowLogical, QueryContext& ctx,
                           QVector<QRect>& seen, QVector<WindowHit>& out)
{
    IAccessible* root = msaaRoot(hwnd);
    if (!root) {
        ctx.note(QStringLiteral("msaa(rootFail)"));
        return false;
    }

    VARIANT child;
    VariantInit(&child);
    if (FAILED(root->accHitTest(physical.x(), physical.y(), &child))) {
        VariantClear(&child);
        ctx.note(QStringLiteral("msaa(hitFail)"));
        return false;
    }

    IAccessible* current = nullptr;
    VARIANT currentChild;
    VariantInit(&currentChild);

    if (child.vt == VT_DISPATCH && child.pdispVal) {
        ctx.note(QStringLiteral("msaaHit(vt=dispatch)"));
        IDispatch* dispatch = child.pdispVal;
        dispatch->QueryInterface(IID_IAccessible, reinterpret_cast<void**>(&current));
        VariantClear(&child);
        if (!current)
            return false;
        currentChild.vt = VT_I4;
        currentChild.lVal = CHILDID_SELF;
    } else if (child.vt == VT_I4) {
        ctx.note(QStringLiteral("msaaHit(vt=i4)"));
        root->AddRef();
        current = root;
        if (child.lVal != CHILDID_SELF) {
            currentChild = child; // 简单 child id：取该子元素本身
        } else {
            currentChild.vt = VT_I4;
            currentChild.lVal = CHILDID_SELF;
        }
    } else {
        VariantClear(&child);
        return false;
    }

    bool good = false;
    const int windowArea = windowPhysical.width() * windowPhysical.height();

    for (int depth = 0; current && depth < 10; ++depth) {
        if (ctx.expired())
            break;

        const QRect rect = msaaRectOf(current, currentChild);
        if (!rect.isEmpty() && rect.contains(physical)
            && rect.width() * rect.height() < windowArea) {
            const QRect logicalRect = ScreenMapper::instance().toLogical(rect);
            if (!rectApproxEqual(logicalRect, windowLogical, 8) && !uiaRectSeen(seen, logicalRect)) {
                seen.append(logicalRect);
                WindowHit hit;
                hit.rect = logicalRect;
                hit.windowRect = windowLogical;
                hit.isChild = true;
                hit.title = msaaNameOf(current, currentChild);
                hit.className = msaaRoleOf(current, currentChild);
                if (hit.className.isEmpty())
                    hit.className = QStringLiteral("控件");
                out.append(hit);
                if (rect.width() * rect.height() <= kUiaSmallArea)
                    good = true;
            }
        }

        IDispatch* parentDispatch = nullptr;
        if (FAILED(current->get_accParent(&parentDispatch)) || !parentDispatch)
            break;
        IAccessible* parent = nullptr;
        parentDispatch->QueryInterface(IID_IAccessible, reinterpret_cast<void**>(&parent));
        parentDispatch->Release();
        current->Release();
        current = parent;
        currentChild.vt = VT_I4;
        currentChild.lVal = CHILDID_SELF;
    }
    if (current)
        current->Release();

    return good;
}

// 采集鼠标位置的候选控件：
// 1) ElementFromPoint（浮层临时点击穿透）；
// 2) 不可用时回退 MSAA（accHitTest，主要覆盖浏览器子窗口）；
// 3) 仍不可用时回退 HWND + RawViewWalker 钻取。
void collectUiaCandidates(const QPoint& physical, const QRect& windowPhysical,
                          const QRect& windowLogical, DWORD rootPid, HWND rootHwnd,
                          HWND excludeHwnd, const QVector<HWND>& probeHwnds,
                          const QVector<QRect>& childRects, QueryContext& ctx,
                          QVector<WindowHit>& out)
{
    IUIAutomation* automation = uiaAutomation();
    if (!automation) {
        ctx.note(QStringLiteral("uia(initFail)"));
        return;
    }

    QVector<QRect> seen(childRects); // 与子窗口候选去重

    IUIAutomationElement* element = nullptr;
    const POINT pt{ physical.x(), physical.y() };
    const HRESULT pointHr = elementFromPointIgnoringOverlay(automation, excludeHwnd, pt, &element);

    IUIAutomationTreeWalker* walker = nullptr;
    automation->get_RawViewWalker(&walker);

    bool pointUsable = false;
    if (SUCCEEDED(pointHr) && element) {
        pointUsable = validatePointElement(element, physical, windowLogical, rootPid, ctx);
        if (!pointUsable) {
            int pointPid = 0;
            element->get_CurrentProcessId(&pointPid);
            const QRect pointRect = uiaRectOf(element);
            Logger::info(QStringLiteral("smart-select: ElementFromPoint 不属于目标窗口，改用 HWND 路径 (pid=%1 rootPid=%2 rect=%3,%4 %5x%6)")
                             .arg(pointPid).arg(rootPid)
                             .arg(pointRect.x()).arg(pointRect.y())
                             .arg(pointRect.width()).arg(pointRect.height()));
        }
    }

    if (pointUsable && walker) {
        ctx.note(QStringLiteral("point(ok)"));

        // 1) 鼠标下元素的祖先链（由内向外）
        appendAncestorChain(walker, element, physical, windowLogical, seen, ctx, out);

        // 2) 同容器内的其他小控件：
        //    鼠标下是大控件 → 搜它的子树；是小控件 → 搜它的父节点（兄弟小控件）
        IUIAutomationElement* parent = nullptr;
        IUIAutomationElement* scope = element;
        const QRect elementRect = uiaRectOf(element);
        if (!elementRect.isEmpty() && elementRect.width() * elementRect.height() <= kUiaSmallArea) {
            if (SUCCEEDED(walker->GetParentElement(element, &parent)) && parent)
                scope = parent;
            else
                scope = nullptr;
        }
        if (scope) {
            int visitedLeft = kUiaVisitedMax;
            int collected = 0;
            uiaCollectSmallControls(walker, scope, 0, visitedLeft, collected, seen, windowLogical,
                                    ctx, out);
        }
        if (parent)
            parent->Release();
        element->Release();
        walker->Release();
        return;
    }
    if (element) {
        element->Release();
        element = nullptr;
    }

    // ElementFromPoint 不可用：先试 MSAA
    QVector<HWND> targets;
    targets.append(rootHwnd);
    for (HWND hwnd : probeHwnds) {
        if (targets.size() > kChildHwndProbeMax)
            break;
        targets.append(hwnd);
    }

    bool msaaGood = false;
    for (HWND hwnd : targets) {
        if (ctx.expired())
            break;
        if (collectMsaaCandidates(hwnd, physical, windowPhysical, windowLogical, ctx, seen, out)) {
            msaaGood = true;
            break;
        }
    }
    if (msaaGood) {
        ctx.note(QStringLiteral("msaaGood"));
        if (walker)
            walker->Release();
        return;
    }

    // 最后回退 UIA 钻取
    if (walker) {
        for (HWND hwnd : targets) {
            if (ctx.expired())
                break;
            collectUiaFromHwnd(walker, hwnd, physical, windowLogical, ctx, seen, out);
        }
        walker->Release();
    }
}

} // namespace

QVector<WindowHit> WinWindowQuery::windowCandidates(const QPoint& globalLogical, int budgetMs,
                                                    quintptr excludeWindow, bool* truncated)
{
    QVector<WindowHit> candidates;

    if (truncated)
        *truncated = false;

    QueryContext ctx;
    ctx.budgetMs = qBound(10, budgetMs, 200);
    ctx.clock.start();

    if (!ScreenMapper::instance().isValid())
        ScreenMapper::instance().refresh();

    TopLevelSearch search;
    search.physical = ScreenMapper::instance().toPhysical(globalLogical);
    search.ownProcess = GetCurrentProcessId();
    search.excludeWindow = reinterpret_cast<HWND>(excludeWindow);
    EnumWindows(topLevelProc, reinterpret_cast<LPARAM>(&search));

    // 只有找不到真实窗口时才使用点击穿透窗口作为兜底
    HWND root = search.result ? search.result : search.transparentFallback;
    if (!root)
        return candidates;

    const QRect windowNative = nativeWindowRect(root, true);
    if (windowNative.width() < 8 || windowNative.height() < 8)
        return candidates;

    // 顶层窗口命中
    WindowHit topHit;
    topHit.rect = ScreenMapper::instance().toLogical(windowNative);
    topHit.windowRect = topHit.rect;
    topHit.title = windowTitle(root);
    topHit.className = windowClassName(root);
    topHit.isChild = false;

    DWORD rootPid = 0;
    GetWindowThreadProcessId(root, &rootPid);

    // 收集所有子窗口候选（按 Z 序，后面的更靠上）
    ChildCollector collector;
    collector.physical = search.physical;
    collector.root = root;
    collector.budgetMs = ctx.budgetMs;
    collector.clock.start();
    EnumChildWindows(root, collectChildrenProc, reinterpret_cast<LPARAM>(&collector));

    // 过滤有效子窗口：必须比顶层窗口小，且面积至少 24×16
    struct ChildEntry
    {
        HWND hwnd;
        QRect rect;
        QString className;
        QString title;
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
        validChildren.append(entry);
    }

    // 按面积从小到大排序（最精确在前）
    std::sort(validChildren.begin(), validChildren.end(),
              [](const ChildEntry& a, const ChildEntry& b) {
                  return a.rect.width() * a.rect.height()
                       < b.rect.width() * b.rect.height();
              });

    // 去重：如果多个子窗口有相同的 rect（嵌套但可见性相同），只保留面积小的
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

    QVector<QRect> childRects;
    for (const ChildEntry& entry : uniqueChildren)
        childRects.append(entry.rect);

    const QVector<HWND> probeHwnds = pointChildWindows(collector.hits, search.physical, windowNative);

    QVector<WindowHit> uiaHits;
    collectUiaCandidates(search.physical, windowNative, topHit.rect, rootPid, root,
                         reinterpret_cast<HWND>(excludeWindow), probeHwnds, childRects, ctx, uiaHits);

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

    // 仅在"只找到整窗候选"时写诊断日志
    bool hasSmallCandidate = false;
    for (const WindowHit& hit : candidates) {
        if (hit.rect != topHit.rect && hit.rect.contains(globalLogical)) {
            hasSmallCandidate = true;
            break;
        }
    }
    if (!hasSmallCandidate) {
        Logger::info(QStringLiteral("smart-select: 只找到整窗候选 point(%1,%2) window=%3 class=%4 uia=%5 children=%6 elapsed=%7ms size=%8x%9 debug=%10")
                         .arg(globalLogical.x()).arg(globalLogical.y())
                         .arg(topHit.title.isEmpty() ? topHit.className : topHit.title)
                         .arg(topHit.className)
                         .arg(uiaHits.size())
                         .arg(collector.hits.size())
                         .arg(ctx.clock.elapsed())
                         .arg(topHit.rect.width()).arg(topHit.rect.height())
                         .arg(ctx.debug.isEmpty() ? QStringLiteral("-") : ctx.debug));
    }

    // 查询被时间预算截断时，上层可以据此再补查一次（预算耗尽意味着可能没钻到真正的控件）
    if (truncated)
        *truncated = ctx.expired();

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
