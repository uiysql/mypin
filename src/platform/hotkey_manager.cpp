#include "platform/hotkey_manager.h"

#include "infra/logger.h"

#include <QCoreApplication>

#include <windows.h>

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

namespace mypin {

namespace {

QString lastErrorText()
{
    const DWORD code = GetLastError();
    wchar_t* buffer = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                       | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    QString message = buffer ? QString::fromWCharArray(buffer).trimmed() : QString();
    if (buffer)
        LocalFree(buffer);
    if (message.isEmpty())
        message = QStringLiteral("错误码 %1").arg(code);
    return message;
}

UINT toVirtualKey(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return static_cast<UINT>('A' + (key - Qt::Key_A));
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return static_cast<UINT>('0' + (key - Qt::Key_0));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24)
        return static_cast<UINT>(VK_F1 + (key - Qt::Key_F1));

    switch (key) {
    case Qt::Key_Space: return VK_SPACE;
    case Qt::Key_Tab: return VK_TAB;
    case Qt::Key_Escape: return VK_ESCAPE;
    case Qt::Key_Return:
    case Qt::Key_Enter: return VK_RETURN;
    case Qt::Key_Backspace: return VK_BACK;
    case Qt::Key_Insert: return VK_INSERT;
    case Qt::Key_Delete: return VK_DELETE;
    case Qt::Key_Home: return VK_HOME;
    case Qt::Key_End: return VK_END;
    case Qt::Key_PageUp: return VK_PRIOR;
    case Qt::Key_PageDown: return VK_NEXT;
    case Qt::Key_Left: return VK_LEFT;
    case Qt::Key_Right: return VK_RIGHT;
    case Qt::Key_Up: return VK_UP;
    case Qt::Key_Down: return VK_DOWN;
    case Qt::Key_Print: return VK_PRINT;
    case Qt::Key_Pause: return VK_PAUSE;
    case Qt::Key_ScrollLock: return VK_SCROLL;
    case Qt::Key_CapsLock: return VK_CAPITAL;
    case Qt::Key_NumLock: return VK_NUMLOCK;
    default: return 0;
    }
}

} // namespace

HotkeyManager::HotkeyManager(QObject* parent)
    : QObject(parent)
{
    QCoreApplication::instance()->installNativeEventFilter(this);
}

HotkeyManager::~HotkeyManager()
{
    if (QCoreApplication::instance())
        QCoreApplication::instance()->removeNativeEventFilter(this);
    unregisterAll();
}

bool HotkeyManager::registerHotkey(int id, const QKeySequence& sequence, QString* error)
{
    unregisterHotkey(id);

    if (sequence.isEmpty()) {
        if (error)
            *error = QStringLiteral("未设置快捷键");
        return false;
    }

    int combo = sequence[0];
    UINT modifiers = 0;
    if (combo & Qt::ControlModifier)
        modifiers |= MOD_CONTROL;
    if (combo & Qt::AltModifier)
        modifiers |= MOD_ALT;
    if (combo & Qt::ShiftModifier)
        modifiers |= MOD_SHIFT;
    if (combo & Qt::MetaModifier)
        modifiers |= MOD_WIN;

    const int key = combo & ~Qt::KeyboardModifierMask;
    const UINT virtualKey = toVirtualKey(key);
    if (virtualKey == 0) {
        if (error)
            *error = QStringLiteral("不支持的按键：%1").arg(sequence.toString());
        return false;
    }

    if (!RegisterHotKey(nullptr, id, modifiers | MOD_NOREPEAT, virtualKey)) {
        if (error)
            *error = QStringLiteral("快捷键 %1 注册失败：%2").arg(sequence.toString(), lastErrorText());
        return false;
    }

    m_registered.insert(id, sequence);
    Logger::info(QStringLiteral("hotkey registered: %1 -> %2").arg(id).arg(sequence.toString()));
    return true;
}

void HotkeyManager::unregisterHotkey(int id)
{
    if (m_registered.contains(id)) {
        UnregisterHotKey(nullptr, id);
        m_registered.remove(id);
    }
}

void HotkeyManager::unregisterAll()
{
    const auto ids = m_registered.keys();
    for (int id : ids)
        UnregisterHotKey(nullptr, id);
    m_registered.clear();
}

bool HotkeyManager::nativeEventFilter(const QByteArray& eventType, void* message, long* result)
{
    Q_UNUSED(result)
    if (eventType != QByteArrayLiteral("windows_generic_MSG")
        && eventType != QByteArrayLiteral("windows_dispatcher_MSG"))
        return false;

    MSG* msg = static_cast<MSG*>(message);
    if (msg && msg->message == WM_HOTKEY) {
        const int id = static_cast<int>(msg->wParam);
        if (m_registered.contains(id)) {
            emit hotkeyPressed(id);
            return true;
        }
    }
    return false;
}

} // namespace mypin
