#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <wrl.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "third_party/nlohmann/json.hpp"

namespace km {
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE v = nullptr) : value(v) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    operator HANDLE() const { return value; }
};

inline std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!size) throw std::runtime_error("UTF-8 文本无效");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}
inline std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}
inline std::wstring Environment(const wchar_t* name) {
    DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    result.resize(GetEnvironmentVariableW(name, result.data(), size));
    return result;
}
inline fs::path LocalData() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path))) throw std::runtime_error("无法定位本地数据目录");
    fs::path result(path); CoTaskMemFree(path); return result;
}
inline long long Qpc() { LARGE_INTEGER value; QueryPerformanceCounter(&value); return value.QuadPart; }
inline long long Frequency() { static const auto value = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v.QuadPart; }(); return value; }
inline double Milliseconds(long long ticks) { return ticks * 1000.0 / Frequency(); }
inline std::string Timestamp() {
    SYSTEMTIME time; GetLocalTime(&time);
    char text[40]; sprintf_s(text, "%04u-%02u-%02uT%02u:%02u:%02u.%03u", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
    return text;
}
inline std::string ReadFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("无法读取文件");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
inline void AtomicWrite(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    auto temporary = path; temporary += L".part-" + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(content.data(), static_cast<std::streamsize>(content.size())); output.flush();
        if (!output) throw std::runtime_error("写入文件失败");
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str()); throw std::runtime_error("替换文件失败，原文件已保留");
    }
}
struct Logger {
    fs::path root;
    std::string operation = std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64());
    std::mutex mutex;
    void Write(bool error, const std::string& message) noexcept {
        try {
            std::lock_guard lock(mutex);
            fs::create_directories(root);
            auto path = root / (error ? L"错误.log" : L"运行.log");
            if (fs::exists(path) && fs::file_size(path) >= 1024 * 1024) {
                auto previous = path; previous += L".1";
                MoveFileExW(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
            std::ofstream output(path, std::ios::binary | std::ios::app);
            output << Timestamp() << " [" << operation << "] " << message << "\n";
        } catch (...) {}
    }
};
inline std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); }); return text;
}
inline std::string Trim(std::string text) {
    auto start = text.find_first_not_of(" \t\r\n");
    return start == std::string::npos ? "" : text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}
// Windows 的两个 Enter 共用 VK_RETURN，给小键盘 Enter 单独保留一个编号。
inline constexpr unsigned NumpadEnterKey = 0x100;
inline constexpr unsigned EitherWinKey = 0x101;

inline unsigned PhysicalKey(const KBDLLHOOKSTRUCT& event) {
    const auto key = event.vkCode;
    const bool extended = (event.flags & LLKHF_EXTENDED) != 0;
    if (key == VK_RETURN && extended) return NumpadEnterKey;
    if (key == VK_MENU) return extended ? VK_RMENU : VK_LMENU;
    if (key == VK_CONTROL) return extended ? VK_RCONTROL : VK_LCONTROL;
    if (key == VK_SHIFT && event.scanCode == 0x36) return VK_RSHIFT;
    if (key == VK_SHIFT && event.scanCode == 0x2a) return VK_LSHIFT;
    if (!extended && event.scanCode) {
        // Num Lock 关闭时，同一个小键盘键会生成导航虚拟键。
        switch (key) {
            case VK_INSERT: return VK_NUMPAD0;
            case VK_END: return VK_NUMPAD1;
            case VK_DOWN: return VK_NUMPAD2;
            case VK_NEXT: return VK_NUMPAD3;
            case VK_LEFT: return VK_NUMPAD4;
            case VK_CLEAR: return VK_NUMPAD5;
            case VK_RIGHT: return VK_NUMPAD6;
            case VK_HOME: return VK_NUMPAD7;
            case VK_UP: return VK_NUMPAD8;
            case VK_PRIOR: return VK_NUMPAD9;
            case VK_DELETE: return VK_DECIMAL;
        }
    }
    return key;
}

inline bool KeyMatches(unsigned binding, unsigned physical) {
    if (binding == physical) return true;
    switch (binding) {
        case VK_CONTROL: return physical == VK_LCONTROL || physical == VK_RCONTROL;
        case VK_SHIFT: return physical == VK_LSHIFT || physical == VK_RSHIFT;
        case VK_MENU: return physical == VK_LMENU || physical == VK_RMENU;
        case EitherWinKey: return physical == VK_LWIN || physical == VK_RWIN;
        default: return false;
    }
}

inline bool IsRecordableKey(unsigned key) {
    return key == NumpadEnterKey ||
           (key >= VK_BACK && key <= 254 && MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
}

inline unsigned Key(const std::string& text) {
    auto key = Lower(text);
    if (key.size() == 1) {
        unsigned char c = key[0];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return std::toupper(c);
        const std::string chars = ";=,-./`[\\]'";
        const unsigned keys[] = {0xBA,0xBB,0xBC,0xBD,0xBE,0xBF,0xC0,0xDB,0xDC,0xDD,0xDE};
        auto i = chars.find(c); return i == std::string::npos ? 0 : keys[i];
    }
    if (key.size() >= 2 && key[0] == 'f') {
        try { size_t used; int n = std::stoi(key.substr(1), &used); if (used == key.size()-1 && n >= 1 && n <= 24) return VK_F1 + n - 1; } catch (...) {}
    }
    if (key.size() == 4 && key.substr(0,3) == "num" && isdigit(static_cast<unsigned char>(key[3]))) return VK_NUMPAD0 + key[3] - '0';
    static const std::map<std::string,unsigned> values = {
        {"space",VK_SPACE},{"enter",VK_RETURN},{"tab",VK_TAB},{"esc",VK_ESCAPE},{"escape",VK_ESCAPE},
        {"backspace",VK_BACK},{"delete",VK_DELETE},{"insert",VK_INSERT},{"home",VK_HOME},{"end",VK_END},
        {"pageup",VK_PRIOR},{"pagedown",VK_NEXT},{"up",VK_UP},{"down",VK_DOWN},{"left",VK_LEFT},{"right",VK_RIGHT},
        {"ctrl",VK_CONTROL},{"control",VK_CONTROL},{"shift",VK_SHIFT},{"alt",VK_MENU},{"win",EitherWinKey},{"meta",EitherWinKey},
        {"lctrl",VK_LCONTROL},{"rctrl",VK_RCONTROL},{"lshift",VK_LSHIFT},{"rshift",VK_RSHIFT},
        {"lalt",VK_LMENU},{"ralt",VK_RMENU},{"lwin",VK_LWIN},{"rwin",VK_RWIN},
        {"numenter",NumpadEnterKey},
        {"capslock",VK_CAPITAL},{"numlock",VK_NUMLOCK},{"scrolllock",VK_SCROLL},{"pause",VK_PAUSE},
        {"printscreen",VK_SNAPSHOT},{"contextmenu",VK_APPS},
        {"numadd",VK_ADD},{"numsubtract",VK_SUBTRACT},{"numsub",VK_SUBTRACT},{"nummultiply",VK_MULTIPLY},{"numdivide",VK_DIVIDE},{"numdecimal",VK_DECIMAL}};
    auto found = values.find(key); return found == values.end() ? 0 : found->second;
}
struct ToggleShortcut {
    std::string label = "F8";
    unsigned vk = VK_F8;
    unsigned modifiers = 0;
    int functionNumber() const {
        return !modifiers && vk >= VK_F1 && vk <= VK_F12 ? int(vk - VK_F1 + 1) : 0;
    }
};

inline ToggleShortcut ParseToggleShortcut(const Json& value) {
    ToggleShortcut result;
    if (value.is_number_integer() && value >= 1 && value <= 12)
        result.label = "F" + std::to_string(value.get<int>());
    else if (value.is_string()) result.label = value.get<std::string>();
    else throw std::runtime_error("快捷键设置无效");
    std::string terminal = result.label;
    for (const auto& [prefix, mask] : std::initializer_list<std::pair<std::string,unsigned>>{
            {"Ctrl + ", MOD_CONTROL}, {"Alt + ", MOD_ALT}, {"Shift + ", MOD_SHIFT}, {"Win + ", MOD_WIN}}) {
        if (terminal.rfind(prefix, 0) == 0) {
            result.modifiers |= mask;
            terminal.erase(0, prefix.size());
        }
    }
    result.vk = Key(terminal);
    const auto vk = result.vk;
    const bool function = vk >= VK_F1 && vk <= VK_F12;
    const bool mainKey = (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') ||
        (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) || (vk >= VK_PRIOR && vk <= VK_DOWN) ||
        vk == VK_SPACE || vk == VK_RETURN || vk == VK_INSERT || vk == VK_DELETE;
    if (!function && !(result.modifiers && mainKey)) throw std::runtime_error("请选择功能键或组合快捷键");
    return result;
}

inline std::vector<unsigned> Keys(const std::string& text, bool distinct = true) {
    std::vector<unsigned> result;
    std::istringstream stream(text); std::string item;
    while (std::getline(stream,item,'+')) {
        auto key = Key(Trim(item));
        if (key && (!distinct || std::find(result.begin(),result.end(),key) == result.end())) result.push_back(key);
    }
    return result;
}
// 手动鼠标步骤使用独立编号，前五个按 DOM button 顺序排列。
inline constexpr unsigned MouseStepBase = 0x200;
inline constexpr unsigned WheelUpStep = MouseStepBase + 5;
inline constexpr unsigned WheelDownStep = MouseStepBase + 6;
inline bool IsWheelStep(const std::vector<unsigned>& keys) {
    return keys.size() == 1 && (keys.front() == WheelUpStep || keys.front() == WheelDownStep);
}
inline constexpr const char* MouseStepNames[] = {"鼠标左键","鼠标中键","鼠标右键","鼠标侧键 1","鼠标侧键 2","滚轮向上","滚轮向下"};
inline std::vector<unsigned> StepKeys(const std::string& name) {
    for (unsigned i = 0; i < ARRAYSIZE(MouseStepNames); ++i) {
        if (name == MouseStepNames[i]) return {MouseStepBase + i};
    }
    return Keys(name);
}
struct Step { std::vector<unsigned> keys; int hold = 30, gap = 50; };
enum class KeyAction { Down, Up, Wait, MouseDown, MouseUp, Move, Wheel, HWheel };
inline bool IsMouseAction(KeyAction action) {
    return action != KeyAction::Down && action != KeyAction::Up && action != KeyAction::Wait;
}
struct PlaybackEvent {
    KeyAction action;
    unsigned key; // 键盘键位编号，或鼠标的 DOM button 编号。
    long long delay;
    int x = 0, y = 0, delta = 0;
    bool operator==(const PlaybackEvent& other) const {
        return action == other.action && key == other.key && delay == other.delay &&
               x == other.x && y == other.y && delta == other.delta;
    }
};
struct Macro {
    int id = 0;
    bool enabled = true;
    std::string behavior, trigger, lastStepName;
    std::vector<std::string> loopKeyNames;
    int repeatCount = 0;
    bool stopOnRelease = false;
    bool triggerOnRelease = false;
    unsigned triggerKey = 0;
    std::vector<unsigned> modifiers;
    std::vector<Step> steps;
    std::vector<PlaybackEvent> playback;
    // 触发时仅复制引用，避免在低级键盘钩子里复制整段鼠标轨迹。
    std::shared_ptr<const std::vector<PlaybackEvent>> recording;
    bool relativeMouse = false;
    int loopGapMs = 0;
};
struct Profile { std::wstring program; std::vector<Macro> macros; };
inline int RecordingNumber(const Json& event, const char* field, int minimum = INT_MIN, int maximum = INT_MAX) {
    const auto& number = event.at(field);
    if (!number.is_number_integer() || (number.is_number_unsigned() && number.get<unsigned long long>() > INT_MAX) ||
        number.get<long long>() < minimum || number.get<long long>() > maximum)
        throw std::runtime_error(std::string("录制数值无效：") + field);
    return number.get<int>();
}
inline std::vector<PlaybackEvent> ParseRecording(const Json& recording) {
    const auto& events = recording.at("events");
    if (!events.is_array() || events.size() > 60000) throw std::runtime_error("录制动作数量无效");
    const bool preserveStart = recording.value("preserveStart", false);
    const bool keyboard = recording.value("keyboard", true);
    const bool mouse = recording.value("mouse", true);
    const double speed = recording.value("speed", 1.0);
    if (!std::isfinite(speed) || speed < 0.01 || speed > 100)
        throw std::runtime_error("录制倍速需在 0.01 至 100 之间");
    int previous = 0, origin = 0;
    long long scheduledTime = 0;
    std::vector<PlaybackEvent> result;
    result.reserve(events.size());
    for (const auto& source : events) {
        const auto action = source.at("action").get<std::string>();
        const bool isKey = action == "down" || action == "up";
        if (isKey ? !keyboard : !mouse) continue;
        // 新录制从开始计时，旧录制保留从首个生效动作起算的规则。
        const int at = RecordingNumber(source, "at", previous);
        if (result.empty() && !preserveStart) origin = at;
        // 先缩放绝对时间，再计算间隔，避免连续短动作逐段舍入产生偏差。
        const auto nextTime = std::llround((at - origin) / speed);
        PlaybackEvent event{KeyAction::Move, 0, nextTime - scheduledTime};
        scheduledTime = nextTime;
        previous = at;
        if (isKey) {
            event.action = action == "down" ? KeyAction::Down : KeyAction::Up;
            event.key = source.contains("vk") ? static_cast<unsigned>(RecordingNumber(source, "vk", 8, NumpadEnterKey))
                                              : Key(source.at("key").get<std::string>());
            if (!IsRecordableKey(event.key) && event.key != EitherWinKey) throw std::runtime_error("录制按键无效");
        } else {
            event.x = RecordingNumber(source, "x");
            event.y = RecordingNumber(source, "y");
            if (action == "mouseDown" || action == "mouseUp") {
                event.action = action == "mouseDown" ? KeyAction::MouseDown : KeyAction::MouseUp;
                event.key = static_cast<unsigned>(RecordingNumber(source, "button", 0, 4));
            } else if (action == "wheel" || action == "hWheel") {
                event.action = action == "wheel" ? KeyAction::Wheel : KeyAction::HWheel;
                event.delta = RecordingNumber(source, "delta");
                if (!event.delta) throw std::runtime_error("滚轮距离无效");
            } else if (action != "move") throw std::runtime_error("录制动作无效");
        }
        result.push_back(event);
    }
    if (result.empty()) throw std::runtime_error("请至少选择一种有动作的回放设备");
    if (recording.contains("tailMs")) {
        const int tail = RecordingNumber(recording, "tailMs", 0, 300000);
        const auto endTime = std::llround((static_cast<long long>(previous) - origin + tail) / speed);
        if (endTime > scheduledTime) result.push_back({KeyAction::Wait, 0, endTime - scheduledTime});
    }
    return result;
}
inline Profile ParseProfile(const Json& data) {
    Profile result;
    result.program = fs::path(Wide(data.value("program", std::string()))).filename().wstring();
    if (!data.contains("macros")) return result;
    if (!data["macros"].is_array() || data["macros"].size() > 1000) throw std::runtime_error("宏列表格式无效");
    std::set<int> ids;
    for (const auto& item : data["macros"]) {
        Macro macro; macro.id = item.value("id", 0);
        if (!ids.insert(macro.id).second) throw std::runtime_error("宏编号重复");
        macro.enabled = item.value("enabled", true);
        macro.behavior = item.value("behavior", std::string("once"));
        if (macro.behavior != "once" && macro.behavior != "hold" && macro.behavior != "repeat" && macro.behavior != "latch") throw std::runtime_error("触发方式无效");
        if (const auto count = item.find("repeatCount"); count != item.end()) {
            if (!count->is_number_integer() || count->get<double>() < 0 || count->get<double>() > 9999)
                throw std::runtime_error("循环次数需为 0 至 9999 的整数");
            macro.repeatCount = count->get<int>();
        }
        // 旧版的 hold 只表示多轮执行，缺少新字段时仍采用开关触发。
        macro.stopOnRelease = (macro.behavior == "once" || macro.behavior == "hold") &&
                              item.value("stopOnRelease", false);
        macro.triggerOnRelease = !macro.stopOnRelease && macro.behavior != "latch" &&
                                 macro.behavior != "repeat" && item.value("triggerOnRelease", false);
        if (macro.triggerOnRelease) {
            macro.behavior = "once";
            macro.repeatCount = 1;
        }
        macro.trigger = item.value("trigger", std::string());
        auto trigger = Keys(macro.trigger, false);
        if (trigger.empty()) {
            for (unsigned i = 0; i < WheelUpStep - MouseStepBase; ++i) {
                if (macro.trigger == MouseStepNames[i]) trigger.push_back(MouseStepBase + i);
            }
        }
        if (!trigger.empty()) { macro.triggerKey = trigger.back(); trigger.pop_back(); macro.modifiers = trigger; }
        const auto addLoopKey = [&](const std::string& name) {
            if (macro.behavior != "hold" || macro.repeatCount != 0 || name.empty()) return;
            if (std::find(macro.loopKeyNames.begin(), macro.loopKeyNames.end(), name) == macro.loopKeyNames.end())
                macro.loopKeyNames.push_back(name);
        };
        if (item.contains("steps")) {
            if (!item["steps"].is_array() || item["steps"].size() > 10000) throw std::runtime_error("按键序列格式无效");
            if (!item["steps"].empty()) macro.lastStepName = item["steps"].back().value("key", std::string());
            const auto& steps = item["steps"];
            const int defaultHold = std::clamp(item.value("hold", 50), 1, 60000);
            for (size_t index=0; index<steps.size(); ++index) {
                const auto& source = steps[index];
                int hold = std::clamp(source.value("hold",30),0,60000);
                const bool canHold = index+1 == steps.size() &&
                    (macro.behavior == "once" || macro.behavior == "hold");
                if (hold == 0 && !canHold) hold = defaultHold;
                auto keys = StepKeys(source.value("key",std::string()));
                if (IsWheelStep(keys)) hold = 0;
                macro.steps.push_back({std::move(keys), hold,
                                       std::clamp(source.value("gap",50),0,60000)});
            }
        }
        if (item.contains("recording") && !item.at("recording").is_null()) {
            if (macro.behavior != "once" && macro.behavior != "hold" && macro.behavior != "latch") throw std::runtime_error("录制宏触发方式无效");
            const auto& recording = item.at("recording");
            const auto& events = recording.at("events");
            // 待录制的宏可保存触发设置，但还没有可执行的动作。
            if (events.is_array() && events.empty()) continue;
            macro.recording = std::make_shared<const std::vector<PlaybackEvent>>(ParseRecording(recording));
            // 鼠标动作优先显示，避免被提示的八项上限截掉。
            if (macro.behavior == "hold" && macro.repeatCount == 0) {
                for (const auto& event : *macro.recording) {
                    switch (event.action) {
                    case KeyAction::Move: addLoopKey("鼠标移动"); break;
                    case KeyAction::MouseDown: addLoopKey(MouseStepNames[event.key]); break;
                    case KeyAction::Wheel: addLoopKey("鼠标滚轮"); break;
                    case KeyAction::HWheel: addLoopKey("水平滚轮"); break;
                    default: break;
                    }
                }
            }
            if (recording.value("keyboard", true)) {
                for (const auto& event : events)
                    if (event.value("action", std::string()) == "down") addLoopKey(event.value("key", std::string()));
            }
            macro.relativeMouse = recording.value("mouseMode", std::string{}) == "relative";
            if (recording.contains("loopGapMs"))
                macro.loopGapMs = RecordingNumber(recording, "loopGapMs", 0, 60000);
        } else if (data.value("playbackMode", std::string{}) == "quickInput" && item.contains("playback")) {
            const auto& events = item.at("playback");
            if (!events.is_array() || events.size() > 60000) throw std::runtime_error("键盘动作数量无效");
            for (const auto& event : events) {
                const auto action = event.at("action").get<std::string>();
                if (action == "wait") {
                    const auto delay = event.at("ms").get<int>();
                    if (delay < 0 || delay > 60000) throw std::runtime_error("等待时间无效");
                    macro.playback.push_back({KeyAction::Wait, 0, delay});
                } else {
                    const auto key = Key(event.at("key").get<std::string>());
                    if (!key || (action != "down" && action != "up")) throw std::runtime_error("键盘动作无效");
                    if (action == "down") addLoopKey(event.at("key").get<std::string>());
                    macro.playback.push_back({action == "down" ? KeyAction::Down : KeyAction::Up, key, 0});
                }
            }
        }
        if (!macro.recording && macro.playback.empty() && item.contains("steps")) {
            for (const auto& step : item["steps"]) addLoopKey(step.value("key", std::string()));
        }
        result.macros.push_back(std::move(macro));
    }
    return result;
}
inline std::wstring ProcessImagePath(DWORD pid) {
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t path[32768];
    DWORD size = ARRAYSIZE(path);
    if (!process.value || !QueryFullProcessImageNameW(process, 0, path, &size)) return {};
    return std::wstring(path, size);
}
inline std::map<DWORD, std::wstring> ProcessExecutableNames() {
    std::map<DWORD, std::wstring> names;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.value == INVALID_HANDLE_VALUE) return names;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL found = Process32FirstW(snapshot, &entry); found; found = Process32NextW(snapshot, &entry)) {
        names.emplace(entry.th32ProcessID, entry.szExeFile);
    }
    return names;
}
inline bool ForegroundMatches(const std::wstring& program) {
    if (program.empty()) return true;
    const auto window = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid) return false;

    const auto path = ProcessImagePath(pid);
    if (!path.empty()) return _wcsicmp(fs::path(path).filename().c_str(), program.c_str()) == 0;

    // Avoid taking a system-wide snapshot on every repeat cycle.
    struct Lookup { HWND window{}; DWORD pid{}; Clock::time_point expires{}; std::wstring executable; };
    thread_local Lookup lookup;
    const auto now = Clock::now();
    if (lookup.window != window || lookup.pid != pid || now >= lookup.expires) {
        const auto names = ProcessExecutableNames();
        const auto found = names.find(pid);
        lookup = {window, pid, now + std::chrono::milliseconds(500),
                  found == names.end() ? std::wstring{} : found->second};
    }
    return GetForegroundWindow() == window && _wcsicmp(lookup.executable.c_str(), program.c_str()) == 0;
}
}
