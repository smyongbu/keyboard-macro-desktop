#pragma once
#include "common.h"

namespace km {

enum class ShortcutInput { Ignore, Consume, Released };

class RecordingShortcutPress {
    bool pressed = false, captured = false;
public:
    void Reset(bool alreadyDown = false) { pressed = alreadyDown; captured = false; }

    ShortcutInput Update(bool down, bool modified) {
        if (down && !pressed) captured = !modified;
        pressed = down;
        if (!captured) return ShortcutInput::Ignore;
        if (down) return ShortcutInput::Consume;
        captured = false;
        return ShortcutInput::Released;
    }
};

inline bool HasRecordingShortcutModifier(const KBDLLHOOKSTRUCT& key) {
    return (key.flags & LLKHF_ALTDOWN) ||
        ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_SHIFT) |
          GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000);
}

// 所有输入回调和窗口消息在同一线程运行。录制中只保存动作，结束后再生成网页数据。
class Recorder {
    enum class Kind { Down, Up, Move, MouseDown, MouseUp, Wheel, HWheel };
    struct Action {
        DWORD at;
        Kind kind;
        int code;
        POINT point;
    };

    static constexpr size_t limit = 3000;
    static constexpr DWORD duration = 5 * 60 * 1000;
    static constexpr DWORD moveInterval = 20;
    static inline Recorder* current = nullptr;
    HWND owner = nullptr;
    HHOOK keyboardHook = nullptr, mouseHook = nullptr;
    bool keyboard = false;
    DWORD stopKey = 0;
    RecordingShortcutPress stopPress;
    DWORD start = 0, stoppedAt = duration;
    std::vector<Action> events, held;
    const char* reason = nullptr;
    size_t reported = 0, sentEvents = 0;
    bool previewChanged = false;

    static std::string KeyLabel(unsigned key) {
        if (key >= 'A' && key <= 'Z') return std::string(1, static_cast<char>('a' + key - 'A'));
        if (key >= '0' && key <= '9') return std::string(1, static_cast<char>(key));
        if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) return "Num" + std::to_string(key - VK_NUMPAD0);
        if (key >= VK_F1 && key <= VK_F24) return "F" + std::to_string(key - VK_F1 + 1);
        switch (key) {
            case VK_LCONTROL: return "LCtrl";
            case VK_RCONTROL: return "RCtrl";
            case VK_LMENU: return "LAlt";
            case VK_RMENU: return "RAlt";
            case VK_LSHIFT: return "LShift";
            case VK_RSHIFT: return "RShift";
            case VK_LWIN: return "LWin";
            case VK_RWIN: return "RWin";
            case VK_UP: return "Up";
            case VK_DOWN: return "Down";
            case VK_LEFT: return "Left";
            case VK_RIGHT: return "Right";
            case VK_SPACE: return "Space";
            case VK_RETURN: return "Enter";
            case NumpadEnterKey: return "NumEnter";
            case VK_ADD: return "NumAdd";
            case VK_SUBTRACT: return "NumSubtract";
            case VK_MULTIPLY: return "NumMultiply";
            case VK_DIVIDE: return "NumDivide";
            case VK_DECIMAL: return "NumDecimal";
        }
        const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
        wchar_t name[64]{};
        const LONG flags = ((scan & 0xff) << 16) | ((scan & 0xff00) ? 1 << 24 : 0);
        if (GetKeyNameTextW(flags, name, ARRAYSIZE(name))) return Utf8(name);
        return "VK " + std::to_string(key);
    }

    DWORD Elapsed(DWORD time) const {
        // 消息时间按 DWORD 回绕，两个输入队列偶尔会给出稍早的时间。
        const LONG elapsed = static_cast<LONG>(time - start);
        const DWORD previous = events.empty() ? 0 : events.back().at;
        return std::clamp<DWORD>(elapsed < 0 ? 0 : elapsed, previous, duration);
    }

    static bool OnSegment(POINT first, POINT middle, POINT last) {
        if (middle.x < std::min(first.x, last.x) || middle.x > std::max(first.x, last.x) ||
            middle.y < std::min(first.y, last.y) || middle.y > std::max(first.y, last.y)) return false;
        const auto dx = static_cast<long long>(last.x) - first.x;
        const auto dy = static_cast<long long>(last.y) - first.y;
        // Windows 桌面远小于此上限，也确保下面的叉积不会溢出。
        if (std::abs(dx) > 1000000 || std::abs(dy) > 1000000) return false;
        return (static_cast<long long>(middle.x) - first.x) * dy ==
            (static_cast<long long>(middle.y) - first.y) * dx;
    }

    void Append(Action event) {
        if (event.at >= duration) { reason = "录制已满 5 分钟。"; return; }
        if (event.kind == Kind::Move && events.size() >= 2) {
            const auto& previous = events[events.size() - 2];
            if (previous.kind == Kind::Move && events.back().kind == Kind::Move &&
                    event.at - previous.at <= moveInterval &&
                    OnSegment(previous.point, events.back().point, event.point)) {
                events.back() = event;
                previewChanged = true;
                return;
            }
        }
        const bool down = event.kind == Kind::Down || event.kind == Kind::MouseDown;
        const bool up = event.kind == Kind::Up || event.kind == Kind::MouseUp;
        if (down || up) {
            const auto kind = event.kind == Kind::Down || event.kind == Kind::Up ? Kind::Down : Kind::MouseDown;
            auto item = std::find_if(held.begin(), held.end(), [&](const Action& old) {
                return old.kind == kind && old.code == event.code;
            });
            if (down == (item != held.end())) return; // 系统重复按下，或录制开始前已有的按键松开。
            // 给每次按下预留松开的位置，即使达到上限也不会留下半个动作。
            if (down && events.size() + held.size() + 2 > limit) {
                stoppedAt = event.at;
                reason = "已达到录制数量上限。";
                return;
            }
            if (down) held.push_back(event);
            else held.erase(item);
        }
        events.push_back(event);
        previewChanged = true;
        if (events.size() + held.size() >= limit) {
            stoppedAt = event.at;
            reason = "已达到录制数量上限。";
        }
    }

    bool OnKey(WPARAM message, const KBDLLHOOKSTRUCT& data, bool modified = false) {
        if (data.flags & LLKHF_INJECTED) return false;
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        if (stopKey && data.vkCode == stopKey) {
            const auto input = stopPress.Update(down, modified);
            // 松开后再结束，起止按键都留在录制控制流程中。
            if (input == ShortcutInput::Released) {
                stoppedAt = Elapsed(data.time);
                reason = "";
            }
            if (input != ShortcutInput::Ignore) return true;
        }
        const auto key = PhysicalKey(data);
        if (!keyboard || !IsRecordableKey(key)) return false;
        Append({Elapsed(data.time), down ? Kind::Down : Kind::Up, static_cast<int>(key), {}});
        return false;
    }

    void OnMouse(WPARAM message, const MSLLHOOKSTRUCT& data) {
        if (data.flags & LLMHF_INJECTED) return;
        const bool up = message == WM_LBUTTONUP || message == WM_MBUTTONUP ||
                        message == WM_RBUTTONUP || message == WM_XBUTTONUP;
        // 排除录制面板，保留从目标窗口拖入本窗口的松开动作。
        if (!up && owner && GetAncestor(WindowFromPoint(data.pt), GA_ROOT) == owner) return;
        Action event{Elapsed(data.time), up ? Kind::MouseUp : Kind::MouseDown, 0, data.pt};
        switch (message) {
            case WM_MOUSEMOVE: event.kind = Kind::Move; break;
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: break;
            case WM_MBUTTONDOWN: case WM_MBUTTONUP: event.code = 1; break;
            case WM_RBUTTONDOWN: case WM_RBUTTONUP: event.code = 2; break;
            case WM_XBUTTONDOWN: case WM_XBUTTONUP:
                event.code = HIWORD(data.mouseData) == XBUTTON1 ? 3 : 4;
                break;
            case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
                event.kind = message == WM_MOUSEWHEEL ? Kind::Wheel : Kind::HWheel;
                event.code = static_cast<short>(HIWORD(data.mouseData));
                if (!event.code) return;
                break;
            default: return;
        }
        Append(event);
    }

    static LRESULT CALLBACK Keyboard(int code, WPARAM message, LPARAM data) noexcept {
        if (code == HC_ACTION && current && !current->reason) {
            const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
            const bool modified = key.vkCode == current->stopKey && HasRecordingShortcutModifier(key);
            if (current->OnKey(message, key, modified)) return 1;
        }
        return CallNextHookEx(nullptr, code, message, data);
    }
    static LRESULT CALLBACK Mouse(int code, WPARAM message, LPARAM data) noexcept {
        if (code == HC_ACTION && current && !current->reason)
            current->OnMouse(message, *reinterpret_cast<const MSLLHOOKSTRUCT*>(data));
        return CallNextHookEx(nullptr, code, message, data);
    }

    void Detach() {
        if (current == this) current = nullptr;
        if (keyboardHook) UnhookWindowsHookEx(keyboardHook);
        if (mouseHook) UnhookWindowsHookEx(mouseHook);
        keyboardHook = mouseHook = nullptr;
    }

public:
    static void SelfCheck();
    Recorder() = default;
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    ~Recorder() { Detach(); }

    void Start(HWND window, bool keys, bool mouse, DWORD shortcut) {
        if (current || (!keys && !mouse)) throw std::runtime_error("录制选项无效");
        events.reserve(limit);
        held.reserve(256);
        owner = window;
        keyboard = keys;
        stopKey = shortcut;
        auto module = GetModuleHandleW(nullptr);
        // 仅录鼠标时，键盘回调只处理自定义停录快捷键。
        keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, Keyboard, module, 0);
        if (mouse) mouseHook = SetWindowsHookExW(WH_MOUSE_LL, Mouse, module, 0);
        if (!keyboardHook || (mouse && !mouseHook)) {
            Detach();
            throw std::runtime_error("无法开始录制");
        }
        start = GetTickCount();
        current = this;
    }
    const char* StopReason() const {
        if (reason) return reason;
        return GetTickCount() - start >= duration ? "录制已满 5 分钟。" : nullptr;
    }
    size_t NewCount() {
        const auto otherCount = static_cast<size_t>(std::count_if(events.begin(), events.end(),
            [](const Action& event) { return event.kind != Kind::Move; }));
        const size_t count = otherCount + (otherCount < events.size());
        if (reported == count) return 0;
        reported = count;
        return reported;
    }
    Json Finish(DWORD time, DWORD* endedAt = nullptr) {
        Detach();
        // 停录快捷键和数量上限在回调中即刻生效，避免把计时器延迟算进按住时长。
        const DWORD releaseAt = std::min(Elapsed(time), stoppedAt);
        if (endedAt) *endedAt = releaseAt;
        const auto lastMouse = std::find_if(events.rbegin(), events.rend(), [](const Action& event) {
            return event.kind != Kind::Down && event.kind != Kind::Up;
        });
        const POINT lastPoint = lastMouse == events.rend() ? POINT{} : lastMouse->point;
        for (auto item = held.rbegin(); item != held.rend(); ++item) {
            const auto release = item->kind == Kind::Down ? Kind::Up : Kind::MouseUp;
            events.push_back({releaseAt, release, item->code, lastPoint});
        }
        return EventRows(0);
    }
    Json PreviewUpdate() {
        if (!previewChanged) return nullptr;
        previewChanged = false;
        // A compressed movement can replace the last event already sent.
        const size_t offset = sentEvents ? sentEvents - 1 : 0;
        sentEvents = events.size();
        return {{"type", "record-progress"}, {"count", NewCount()},
                {"offset", offset}, {"events", EventRows(offset)}};
    }

private:
    Json EventRows(size_t offset) const {
        Json result = Json::array();
        for (size_t i = offset; i < events.size(); ++i) {
            const auto& event = events[i];
            Json row{{"at", event.at}};
            if (event.kind == Kind::Down || event.kind == Kind::Up) {
                row["action"] = event.kind == Kind::Down ? "down" : "up";
                row["vk"] = event.code;
                row["key"] = KeyLabel(event.code);
            } else {
                row["x"] = event.point.x;
                row["y"] = event.point.y;
                if (event.kind == Kind::Move) row["action"] = "move";
                else if (event.kind == Kind::Wheel || event.kind == Kind::HWheel) {
                    row["action"] = event.kind == Kind::Wheel ? "wheel" : "hWheel";
                    row["delta"] = event.code;
                } else {
                    row["action"] = event.kind == Kind::MouseDown ? "mouseDown" : "mouseUp";
                    row["button"] = event.code;
                }
            }
            result.push_back(std::move(row));
        }
        return result;
    }
};
}
