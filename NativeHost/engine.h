#pragma once
#include "common.h"
#include "third_party/quickinput/keyboard.h"
#include <exception>
#include <optional>

namespace km {
struct Metric {
    std::atomic<long long> count{0}, total{0}, maximum{0};
    void Record(double ms) {
        auto n = static_cast<long long>(std::max(0.0, ms) * 1000000.0);
        count.fetch_add(1,std::memory_order_relaxed); total.fetch_add(n,std::memory_order_relaxed);
        auto current = maximum.load(std::memory_order_relaxed);
        while (n > current && !maximum.compare_exchange_weak(current,n,std::memory_order_relaxed)) {}
    }
    Json Take() { return {{"次数",count.exchange(0)},{"总毫秒",total.exchange(0)/1000000.0},{"最大毫秒",maximum.exchange(0)/1000000.0}}; }
};
struct Metrics {
    Metric hook, send, schedule, sequenceWait, uiDelay, inputAge;
    std::atomic<int> workers{0}, enabled{0};
    std::atomic<long long> physical{0}, injected{0};
};
struct Cancelled {};
enum class InputMethod { KeybdEvent, SendInput, QuickInput };
inline LONG DesktopCoordinate(int pixel, int origin, int extent) {
    const auto offset = static_cast<long long>(pixel) - origin;
    if (offset < 0 || offset >= extent) throw std::runtime_error("录制坐标超出当前桌面范围");
    // 取像素格中心，避免归一化后向下取整偏移一格。
    return static_cast<LONG>((offset * 65536 + 32768) / extent);
}
struct Timeline {
    Handle timer;
    long long deadline = Qpc();
    HANDLE watchdog;
    explicit Timeline(HANDLE guard = nullptr) : timer(CreateWaitableTimerExW(nullptr,nullptr,0x2,TIMER_ALL_ACCESS)), watchdog(guard) {
        if (!timer.value) timer.value = CreateWaitableTimerExW(nullptr,nullptr,0,TIMER_ALL_ACCESS);
        if (!timer.value) throw std::runtime_error("无法创建高精度计时器");
    }
    void Reset() { deadline = Qpc(); }
    void Advance(int ms, HANDLE cancellation, Metrics* metrics = nullptr) {
        if (WaitForSingleObject(cancellation,0) == WAIT_OBJECT_0) throw Cancelled{};
        deadline += static_cast<long long>(std::clamp(ms,0,60000)) * Frequency() / 1000;
        auto remaining = deadline-Qpc();
        if (remaining > 0) {
            LARGE_INTEGER due; due.QuadPart = -std::max(1LL, remaining * 10000000LL / Frequency());
            if (!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)) throw std::runtime_error("高精度计时器启动失败");
            HANDLE handles[] = {cancellation,timer.value,watchdog};
            auto result = WaitForMultipleObjects(watchdog ? 3 : 2,handles,FALSE,INFINITE);
            if (result == WAIT_OBJECT_0 || result == WAIT_OBJECT_0+2) throw Cancelled{};
            if (result != WAIT_OBJECT_0+1) throw std::runtime_error("高精度等待失败");
        }
        while (Qpc() < deadline) {
            if (WaitForSingleObject(cancellation,0) == WAIT_OBJECT_0) throw Cancelled{};
            YieldProcessor();
        }
        if (metrics) metrics->schedule.Record(std::max(0.0,Milliseconds(Qpc()-deadline)));
    }
};

class Engine {
public:
    using Emit = std::function<void(BYTE,BYTE,DWORD)>;
    using EmitMouse = std::function<void(const MOUSEINPUT&)>;
    using ReadPointer = std::function<POINT()>;
    using Foreground = std::function<bool(const std::wstring&)>;
    struct Job {
        std::string id; int macroId; std::wstring program;
        InputMethod inputMethod = InputMethod::KeybdEvent;
        bool unlimited = false;
        bool stopOnRelease = false;
        std::wstring heldKeyName, loopKeyNames;
        std::atomic<bool> holdingLast{false};
        Handle cancellation{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        std::thread thread; std::atomic<bool> done{false};
        ~Job() { if (thread.joinable()) thread.join(); }
    };
private:
    // 手动复位计时器到期后，所有执行线程都能观察到同一次超时。
    Handle watchdog;
    bool TimedOut() const {
        return watchdog.value && WaitForSingleObject(watchdog,0) != WAIT_TIMEOUT;
    }
    Profile profile;
    std::set<unsigned> pressed;
    std::set<std::string> pendingReleases;
    std::map<std::string,std::shared_ptr<Job>> jobs;
    std::timed_mutex sequence;
    HHOOK hook = nullptr;
    HHOOK mouseHook = nullptr;
    HWND owner = nullptr;
    std::set<unsigned> mouseBindings;
    bool enabled = false, test;
    Emit emit;
    EmitMouse emitMouse;
    ReadPointer readPointer;
    InputMethod inputMethod = InputMethod::KeybdEvent;
    Foreground foreground;
    Logger& logger;
    Metrics* metrics;
    static inline Engine* current = nullptr;
    std::function<void(bool,const std::string&)> status;

    static LRESULT CALLBACK Hook(int code, WPARAM message, LPARAM param) noexcept {
        if (!current || code < 0) return CallNextHookEx(nullptr,code,message,param);
        auto& data = *reinterpret_cast<KBDLLHOOKSTRUCT*>(param);
        auto started = Qpc(); bool handled = false;
        try {
            if (current->metrics) {
                if (data.time) current->metrics->inputAge.Record(static_cast<DWORD>(GetTickCount()-data.time));
                ((data.flags & LLKHF_INJECTED) ? current->metrics->injected : current->metrics->physical).fetch_add(1);
            }
            bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
            if (down || up) handled = current->Input(PhysicalKey(data),down,(data.flags & LLKHF_INJECTED) != 0);
        } catch (const std::exception& error) { current->logger.Write(true,std::string("键盘监听失败：")+error.what()); }
        auto result = handled ? 1 : CallNextHookEx(nullptr,code,message,param);
        if (current && current->metrics) current->metrics->hook.Record(Milliseconds(Qpc()-started));
        return result;
    }
    static LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM param) noexcept {
        if (code == HC_ACTION && current && message != WM_MOUSEMOVE) {
            try {
                if (current->MouseInput(message, *reinterpret_cast<const MSLLHOOKSTRUCT*>(param))) return 1;
            } catch (const std::exception& error) {
                current->logger.Write(true, std::string("鼠标连发监听失败：") + error.what());
            }
        }
        return CallNextHookEx(nullptr, code, message, param);
    }
    void UpdateMouseHook() {
        mouseBindings.clear();
        for (const auto& macro : profile.macros) {
            if (!macro.enabled) continue;
            if (macro.behavior != "repeat") {
                if (macro.triggerKey >= MouseStepBase && macro.triggerKey < WheelUpStep)
                    mouseBindings.insert(macro.triggerKey);
                continue;
            }
            for (const auto& step : macro.steps) {
                if (step.keys.size() == 1 && step.keys.front() >= MouseStepBase && step.keys.front() < WheelUpStep)
                    mouseBindings.insert(step.keys.front());
            }
        }
        if (mouseBindings.empty()) {
            pressed.erase(pressed.lower_bound(MouseStepBase), pressed.end());
        }
        if (mouseBindings.empty() && mouseHook) {
            UnhookWindowsHookEx(mouseHook);
            mouseHook = nullptr;
        }
        if (!test && !mouseBindings.empty() && !mouseHook) {
            mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, GetModuleHandleW(nullptr), 0);
            if (!mouseHook) {
                Disable();
                throw std::runtime_error("无法安装鼠标按键监听");
            }
        }
    }
    bool Modifier(unsigned key) const {
        return std::any_of(pressed.begin(), pressed.end(),
                           [key](unsigned physical) { return KeyMatches(key, physical); });
    }
    bool Stopped(const Job& job) const { return TimedOut() || WaitForSingleObject(job.cancellation,0) == WAIT_OBJECT_0; }
    void Send(const Job& job, unsigned key, bool up) {
        const bool numpadEnter = key == NumpadEnterKey;
        if (numpadEnter) key = VK_RETURN;
        if (key == EitherWinKey) key = VK_LWIN;
        if (key == 0 || key > 254) throw std::runtime_error("虚拟键超出有效范围");
        INPUT packet{};
        if (job.inputMethod == InputMethod::QuickInput) {
            packet = quickinput::KeyboardState(static_cast<BYTE>(key), !up, 0);
        } else {
            packet.type = INPUT_KEYBOARD;
            packet.ki.wVk = static_cast<WORD>(key);
            packet.ki.wScan = static_cast<WORD>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
            packet.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
            if ((key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE ||
                key == VK_LWIN || key == VK_RWIN || key == VK_DIVIDE) packet.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        if (numpadEnter || key == VK_RCONTROL || key == VK_RMENU || key == VK_APPS || key == VK_NUMLOCK ||
            key == VK_SNAPSHOT) packet.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        const auto scan = packet.ki.wScan;
        const auto flags = packet.ki.dwFlags;
        if (!scan) throw std::runtime_error("无法转换硬件扫描码");
        auto started = metrics ? Qpc() : 0;
        if (emit) {
            emit(static_cast<BYTE>(key),static_cast<BYTE>(scan),flags);
        } else if (job.inputMethod != InputMethod::KeybdEvent) {
            SetLastError(ERROR_SUCCESS);
            if (SendInput(1, &packet, sizeof(packet)) != 1) {
                throw std::runtime_error("SendInput 未能发送按键，Windows 错误码 " + std::to_string(GetLastError()));
            }
        } else {
            keybd_event(static_cast<BYTE>(key),static_cast<BYTE>(scan),flags,0);
        }
        if (metrics) metrics->send.Record(Milliseconds(Qpc()-started));
    }
    struct MouseOffset { long long x, y; };
    void SendEvent(const Job& job, const PlaybackEvent& event, bool release = false,
                   const std::optional<MouseOffset>& offset = std::nullopt, bool atCursor = false) {
        if (event.action == KeyAction::Down || event.action == KeyAction::Up) {
            Send(job, event.key, release || event.action == KeyAction::Up);
            return;
        }
        INPUT packet{};
        packet.type = INPUT_MOUSE;
        auto& mouse = packet.mi;
        // 停止或异常时原地松开，防止拖拽返回按下位置。
        if (!release && !atCursor) {
            const auto coordinate = [&](int pixel, long long shift, int origin, int extent) {
                if (!offset || extent <= 0) return DesktopCoordinate(pixel, origin, extent);
                const auto target = std::clamp(pixel + shift, static_cast<long long>(origin),
                                               static_cast<long long>(origin) + extent - 1);
                return DesktopCoordinate(static_cast<int>(target), origin, extent);
            };
            mouse.dx = coordinate(event.x, offset ? offset->x : 0, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_CXVIRTUALSCREEN));
            mouse.dy = coordinate(event.y, offset ? offset->y : 0, GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
            mouse.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        }
        if (event.action == KeyAction::MouseDown || event.action == KeyAction::MouseUp) {
            struct Button { DWORD down, up, data; };
            static constexpr Button buttons[] = {
                {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0},
                {MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0},
                {MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0},
                {MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1},
                {MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2}
            };
            if (event.key >= ARRAYSIZE(buttons)) throw std::runtime_error("鼠标按钮编号无效");
            const auto& button = buttons[event.key];
            mouse.dwFlags |= (release || event.action == KeyAction::MouseUp) ? button.up : button.down;
            mouse.mouseData = button.data;
        } else if (event.action == KeyAction::Wheel || event.action == KeyAction::HWheel) {
            mouse.dwFlags |= event.action == KeyAction::Wheel ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
            mouse.mouseData = static_cast<DWORD>(event.delta);
        }
        if (emitMouse) emitMouse(mouse);
        else if (test) throw std::runtime_error("自检缺少鼠标事件接收器");
        else if (SendInput(1, &packet, sizeof(packet)) != 1)
            throw std::runtime_error("鼠标动作发送失败，Windows 错误码 " + std::to_string(GetLastError()));
    }
    void SendStepKey(const Job& job, unsigned key, bool up) {
        if (key < MouseStepBase) {
            Send(job, key, up);
            return;
        }
        if (key == WheelUpStep || key == WheelDownStep) {
            if (up) return;
            PlaybackEvent wheel{KeyAction::Wheel, 0, 0};
            wheel.delta = key == WheelUpStep ? WHEEL_DELTA : -WHEEL_DELTA;
            SendEvent(job, wheel, false, std::nullopt, true);
            return;
        }
        PlaybackEvent button{up ? KeyAction::MouseUp : KeyAction::MouseDown, key - MouseStepBase, 0};
        SendEvent(job, button, false, std::nullopt, true);
    }
    template<class Action>
    void WithHeldKeys(const std::vector<unsigned>& keys, Job& job, Action action) {
        size_t count = 0;
        std::exception_ptr failure;
        try {
            for (auto key : keys) { SendStepKey(job,key,false); ++count; }
            action();
        } catch (...) {
            failure = std::current_exception();
        }
        while (count) {
            try { SendStepKey(job,keys[--count],true); }
            catch (...) { failure = std::current_exception(); }
        }
        if (failure) std::rethrow_exception(failure);
    }
    void StepRun(const Step& step, Job& job, Timeline& timeline, bool gap, bool preserveIntervals = false) {
        preserveIntervals = preserveIntervals || job.inputMethod == InputMethod::QuickInput;
        if (Stopped(job)) throw Cancelled{};
        if (step.keys.empty()) return;
        WithHeldKeys(step.keys,job,[&] {
            if (preserveIntervals) timeline.Reset();
            timeline.Advance(step.hold,job.cancellation,metrics);
        });
        if (gap) {
            if (preserveIntervals) timeline.Reset();
            timeline.Advance(step.gap,job.cancellation,metrics);
        }
    }
    void Serialized(Job& job, Timeline& timeline, const std::function<void()>& action) {
        auto started = metrics ? Qpc() : 0;
        std::unique_lock<std::timed_mutex> lock(sequence,std::defer_lock);
        while (!lock.try_lock_for(std::chrono::milliseconds(5))) if (Stopped(job)) throw Cancelled{};
        if (metrics) metrics->sequenceWait.Record(Milliseconds(Qpc()-started));
        if (Stopped(job)) throw Cancelled{};
        if (!foreground(job.program)) return;
        timeline.Reset(); action();
    }
    void Once(const std::vector<Step>& steps, Job& job, Timeline& timeline, bool finalGap) {
        for (size_t i = 0; i < steps.size(); ++i) StepRun(steps[i],job,timeline,finalGap || i+1 < steps.size());
    }
    void PlayEvents(const std::vector<PlaybackEvent>& events, Job& job, Timeline& timeline, bool latch, bool relativeMouse) {
        std::optional<MouseOffset> offset;
        if (relativeMouse) {
            const auto first = std::find_if(events.begin(), events.end(), [](const PlaybackEvent& event) {
                return IsMouseAction(event.action);
            });
            if (first != events.end()) {
                const POINT start = readPointer();
                offset = MouseOffset{static_cast<long long>(start.x) - first->x,
                                     static_cast<long long>(start.y) - first->y};
            }
        }
        const PlaybackEvent* lastPress = nullptr;
        if (latch) {
            const auto last = std::find_if(events.rbegin(), events.rend(), [](const PlaybackEvent& event) {
                return event.action == KeyAction::Down || event.action == KeyAction::MouseDown;
            });
            if (last != events.rend()) lastPress = &*last;
        }
        bool holdingLast = false;
        std::vector<const PlaybackEvent*> held;
        held.reserve(260);
        std::exception_ptr failure;
        try {
            for (const auto& event : events) {
                const bool wait = event.action == KeyAction::Wait;
                if (wait) {
                    if (Stopped(job) || !foreground(job.program)) throw Cancelled{};
                    timeline.Reset();
                }
                // 慢速回放或跨设备筛选后，间隔可能超过单次计时上限。
                for (auto remaining = event.delay; remaining > 0; remaining -= 60000)
                    timeline.Advance(static_cast<int>(std::min(remaining, 60000LL)), job.cancellation, metrics);
                if (wait) continue;
                if (Stopped(job) || !foreground(job.program)) throw Cancelled{};
                if (holdingLast && event.key == lastPress->key &&
                    event.action == (lastPress->action == KeyAction::Down ? KeyAction::Up : KeyAction::MouseUp)) continue;
                SendEvent(job, event, false, offset);
                if (&event == lastPress) holdingLast = true;
                const bool keyboard = event.action == KeyAction::Down || event.action == KeyAction::Up;
                if (!keyboard && event.action != KeyAction::MouseDown && event.action != KeyAction::MouseUp) continue;
                const auto down = keyboard ? KeyAction::Down : KeyAction::MouseDown;
                auto position = std::find_if(held.begin(), held.end(), [&](const PlaybackEvent* pressedEvent) {
                    return pressedEvent->action == down && pressedEvent->key == event.key;
                });
                if (event.action == down) {
                    if (position == held.end()) held.push_back(&event);
                } else if (position != held.end()) held.erase(position);
            }
            while (holdingLast && !Stopped(job) && foreground(job.program))
                timeline.Advance(10,job.cancellation,metrics);
        } catch (...) { failure = std::current_exception(); }
        for (auto it = held.rbegin(); it != held.rend(); ++it) {
            try { SendEvent(job,**it,true); }
            catch (...) { failure = std::current_exception(); }
        }
        if (failure) std::rethrow_exception(failure);
    }
    static bool HoldsLastUntilStopped(const Macro& macro) {
        return (macro.behavior == "once" || macro.behavior == "hold") &&
               !macro.recording && macro.playback.empty() && !macro.steps.empty() &&
               !IsWheelStep(macro.steps.back().keys) && macro.steps.back().hold == 0;
    }
    void Run(const Macro& macro, Job& job, Timeline& timeline) {
        const bool looping = macro.behavior == "hold";
        int remaining = macro.repeatCount;
        const auto canLoop = [&] {
            return (macro.repeatCount == 0 || remaining > 0) && !Stopped(job) && foreground(job.program);
        };
        const bool legacy = !macro.playback.empty() && (macro.behavior == "once" || looping);
        if (macro.recording || legacy) {
            const auto& events = macro.recording ? *macro.recording : macro.playback;
            do {
                Serialized(job,timeline,[&] {
                    const auto started = Qpc();
                    PlayEvents(events,job,timeline,macro.behavior == "latch",macro.relativeMouse);
                    if (remaining > 0) --remaining;
                    if (looping && !macro.loopGapMs && canLoop() && Milliseconds(Qpc()-started) < 1) {
                        timeline.Reset();
                        timeline.Advance(1,job.cancellation,metrics);
                    }
                });
                if (looping && macro.loopGapMs > 0 && canLoop()) {
                    timeline.Reset();
                    timeline.Advance(macro.loopGapMs, job.cancellation, metrics);
                }
            } while (looping && canLoop());
            return;
        }
        if (macro.steps.empty()) return;
        if (macro.behavior == "repeat") {
            while (!Stopped(job) && foreground(job.program)) {
                Serialized(job,timeline,[&] {
                    const auto& step = macro.steps.front();
                    StepRun(step,job,timeline,true,true);
                    if (!step.hold && !step.gap) timeline.Advance(1,job.cancellation,metrics);
                });
            }
        } else if (looping && !HoldsLastUntilStopped(macro)) {
            const bool hasTiming = std::any_of(macro.steps.begin(), macro.steps.end(), [](const Step& step) {
                return !step.keys.empty() && (step.hold || step.gap);
            });
            while (canLoop()) {
                Serialized(job,timeline,[&] {
                    Once(macro.steps,job,timeline,remaining != 1);
                    if (!hasTiming && remaining != 1) timeline.Advance(1,job.cancellation,metrics);
                    if (remaining > 0) --remaining;
                });
            }
        } else if (macro.behavior == "latch" || HoldsLastUntilStopped(macro)) {
            Serialized(job,timeline,[&] {
                for (size_t i=0;i+1<macro.steps.size();++i) StepRun(macro.steps[i],job,timeline,true);
                if (Stopped(job)) throw Cancelled{};
                if (!foreground(job.program)) return;
                const auto& keys = macro.steps.back().keys;
                if (keys.empty()) return;
                if (IsWheelStep(keys)) {
                    SendStepKey(job, keys.front(), false);
                    return;
                }
                WithHeldKeys(keys,job,[&] {
                    job.holdingLast.store(!job.heldKeyName.empty(), std::memory_order_release);
                    while (!Stopped(job) && foreground(job.program)) timeline.Advance(10,job.cancellation,metrics);
                });
            });
        } else Serialized(job,timeline,[&] { Once(macro.steps,job,timeline,false); });
    }
    void Start(const std::string& id, Macro macro, bool cancelRunning = false) {
        Reap();
        if (const auto running = jobs.find(id); running != jobs.end()) {
            if (cancelRunning) SetEvent(running->second->cancellation);
            return;
        }
        auto job = std::make_shared<Job>(); job->id=id; job->macroId=macro.id; job->program=profile.program;
        job->inputMethod=inputMethod;
        if (HoldsLastUntilStopped(macro)) job->heldKeyName = Wide(macro.lastStepName);
        job->stopOnRelease = macro.stopOnRelease;
        job->unlimited = macro.behavior == "hold" && macro.repeatCount == 0 && !HoldsLastUntilStopped(macro);
        if (job->unlimited) {
            for (size_t i=0; i<std::min<size_t>(macro.loopKeyNames.size(), 8); ++i) {
                if (i) job->loopKeyNames += L"、";
                job->loopKeyNames += Wide(macro.loopKeyNames[i]);
            }
            if (macro.loopKeyNames.size() > 8)
                job->loopKeyNames += L" 等 " + std::to_wstring(macro.loopKeyNames.size()) + L" 项";
            if (job->loopKeyNames.empty()) job->loopKeyNames = L"鼠标动作";
        }
        if (!job->cancellation.value) throw std::runtime_error("无法创建宏取消信号");
        jobs.emplace(id,job);
        try {
            job->thread=std::thread([this,job,macro=std::move(macro)] {
                SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_LOWEST);
                if (metrics) metrics->workers.fetch_add(1);
                try { Timeline timeline(watchdog.value); Run(macro,*job,timeline); }
                catch (const Cancelled&) {}
                catch (const std::exception& error) { logger.Write(true,std::string("执行宏失败：")+error.what()); }
                if (metrics) metrics->workers.fetch_sub(1);
                job->done.store(true,std::memory_order_release);
            });
        } catch (...) { jobs.erase(id); throw; }
    }
    void Stop(const std::string& id) { auto i=jobs.find(id); if(i!=jobs.end()) SetEvent(i->second->cancellation); }
public:
    Engine(Logger& log, Metrics* data=nullptr, bool testing=false, Emit sink={}, Foreground match={}, EmitMouse mouseSink={},
           ReadPointer pointerSource={})
        : test(testing),emit(std::move(sink)),emitMouse(std::move(mouseSink)),readPointer(std::move(pointerSource)),
          foreground(std::move(match)),logger(log),metrics(data) {
        if (!foreground) foreground=ForegroundMatches;
        if (!readPointer) readPointer = [] {
            POINT point{};
            if (!GetCursorPos(&point)) throw std::runtime_error("无法读取回放起点");
            return point;
        };
    }
    ~Engine() { Disable(); }
    void EnableWatchdog() {
        if (watchdog.value || enabled) throw std::logic_error("请在启用宏前初始化超时保护");
        watchdog.value = CreateWaitableTimerW(nullptr,TRUE,nullptr);
        if (!watchdog.value) throw std::runtime_error("无法创建界面超时保护");
        Heartbeat();
    }
    void Heartbeat() {
        // 恢复响应时先回收旧任务，避免重新计时让旧循环复活。
        if (TimedOut()) {
            CancelAll();
            pressed.clear();
        }
        LARGE_INTEGER due;
        due.QuadPart = -10000LL * 3000;
        if (!SetWaitableTimer(watchdog,&due,0,nullptr,nullptr,FALSE)) Disable();
    }
    void OnStatus(std::function<void(bool,const std::string&)> callback) { status=std::move(callback); }
    void Apply(bool active, Profile next, InputMethod method = InputMethod::KeybdEvent) {
        for (auto& macro : next.macros) {
            if (HoldsLastUntilStopped(macro)) {
                macro.triggerOnRelease = false;
                macro.stopOnRelease = true;
            }
        }
        const bool processingChanged = method != inputMethod;
        inputMethod = method;
        bool changed = _wcsicmp(profile.program.c_str(),next.program.c_str()) != 0;
        if(changed) CancelAll();
        else {
            const auto enabledMacro=[&](int id) {
                const auto sameId = [id](const Macro& macro) { return macro.id == id; };
                const auto updated = std::find_if(next.macros.begin(), next.macros.end(), sameId);
                if (updated == next.macros.end() || !updated->enabled) return false;
                const auto old = std::find_if(profile.macros.begin(), profile.macros.end(), sameId);
                if (old == profile.macros.end() || old->behavior != updated->behavior ||
                    old->repeatCount != updated->repeatCount || old->stopOnRelease != updated->stopOnRelease ||
                    old->triggerOnRelease != updated->triggerOnRelease || old->trigger != updated->trigger) return false;
                if (old->behavior == "repeat") {
                    return std::equal(old->steps.begin(), old->steps.end(), updated->steps.begin(), updated->steps.end(),
                        [](const Step& a, const Step& b) {
                            return a.keys == b.keys && a.hold == b.hold && a.gap == b.gap;
                        });
                }
                if (!old->recording && !updated->recording) return true;
                // 修改回放通道、动作或触发键后，正在执行的旧录制都应停止。
                return old->recording && updated->recording && old->relativeMouse == updated->relativeMouse &&
                       old->loopGapMs == updated->loopGapMs && *old->recording == *updated->recording;
            };
            for (auto& [id,job]:jobs) {
                if (processingChanged || !enabledMacro(job->macroId)) SetEvent(job->cancellation);
            }
        }
        pendingReleases.clear();
        profile=std::move(next);
        if (enabled && active) UpdateMouseHook();
        else SetEnabled(active);
    }
    void SetEnabled(bool active) {
        if(active==enabled) return;
        if(!active) { Disable(); return; }
        if(!test) {
            if(current && current!=this) throw std::runtime_error("已有全局宏引擎");
            current=this;
            hook=SetWindowsHookExW(WH_KEYBOARD_LL,Hook,GetModuleHandleW(nullptr),0);
            if(!hook) { current=nullptr; throw std::runtime_error("无法安装全局键盘监听"); }
        }
        UpdateMouseHook();
        enabled=true; if(metrics) metrics->enabled=1;
        logger.Write(false,"全局宏引擎已启用");
        if(status) status(true,"宏已启用。");
    }
    void CancelAll() {
        pendingReleases.clear();
        for(auto& [id,job]:jobs) SetEvent(job->cancellation);
        for(auto& [id,job]:jobs) if(job->thread.joinable()) job->thread.join();
        jobs.clear();
    }
    void Disable() {
        enabled=false; if(metrics) metrics->enabled=0;
        if(hook) { UnhookWindowsHookEx(hook); hook=nullptr; }
        if(mouseHook) { UnhookWindowsHookEx(mouseHook); mouseHook=nullptr; }
        mouseBindings.clear();
        if(current==this) current=nullptr;
        CancelAll(); pressed.clear();
    }
    void Reap() { for(auto i=jobs.begin();i!=jobs.end();) { if(i->second->done.load(std::memory_order_acquire)) { if(i->second->thread.joinable()) i->second->thread.join();i=jobs.erase(i); } else ++i; } }
    void Tick() {
        Reap();
        if (!pendingReleases.empty() && !foreground(profile.program)) pendingReleases.clear();
        for(auto& [id,job]:jobs) if(!foreground(job->program)) SetEvent(job->cancellation);
    }
    std::shared_ptr<Job> NoticeJob() const {
        std::shared_ptr<Job> looping;
        for (const auto& [id, job] : jobs) {
            if (job->done.load(std::memory_order_acquire) || Stopped(*job)) continue;
            if (!job->stopOnRelease && job->holdingLast.load(std::memory_order_acquire)) return job;
            if (!looping && job->unlimited) looping = job;
        }
        return looping;
    }
    std::wstring HeldLastKeyName() const {
        for (const auto& [id, job] : jobs) {
            if (!job->done.load(std::memory_order_acquire) &&
                job->holdingLast.load(std::memory_order_acquire) && !Stopped(*job))
                return job->heldKeyName;
        }
        return {};
    }
    bool HasUnlimitedLoop() const {
        return std::any_of(jobs.begin(), jobs.end(), [this](const auto& entry) {
            const auto& job = *entry.second;
            return job.unlimited && !job.done.load(std::memory_order_acquire) && !Stopped(job);
        });
    }
    size_t Jobs() { Reap(); return jobs.size(); }
    bool Enabled() const { return enabled; }
    void SetOwner(HWND window) { owner = window; }
    bool MouseInput(WPARAM message, const MSLLHOOKSTRUCT& data) {
        if (!enabled || (data.flags & LLMHF_INJECTED)) return false;
        unsigned key = MouseStepBase;
        switch (message) {
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: break;
            case WM_MBUTTONDOWN: case WM_MBUTTONUP: key += 1; break;
            case WM_RBUTTONDOWN: case WM_RBUTTONUP: key += 2; break;
            case WM_XBUTTONDOWN: case WM_XBUTTONUP:
                if (HIWORD(data.mouseData) == XBUTTON1) key += 3;
                else if (HIWORD(data.mouseData) == XBUTTON2) key += 4;
                else return false;
                break;
            default: return false;
        }
        const bool down = message == WM_LBUTTONDOWN || message == WM_MBUTTONDOWN ||
                          message == WM_RBUTTONDOWN || message == WM_XBUTTONDOWN;
        // 仅拦截已接管的按键对，拖回助手窗口后松开也要结束连发。
        if (!down) {
            if (!pressed.count(key)) return false;
            Input(key, false);
            return true;
        }
        if (!mouseBindings.count(key) || (owner && GetAncestor(WindowFromPoint(data.pt), GA_ROOTOWNER) == owner))
            return false;
        if (Input(key, true)) return true;
        pressed.erase(key);
        return false;
    }
    bool Input(unsigned key,bool down,bool injected=false) {
        if(!enabled || injected || TimedOut()) return false;
        bool first=down && pressed.insert(key).second;
        if(!down) pressed.erase(key);
        bool matches=foreground(profile.program), handled=false;
        for(const auto& macro:profile.macros) {
            if(!macro.enabled) continue;
            if(macro.behavior=="repeat") {
                auto step=std::find_if(macro.steps.begin(),macro.steps.end(),[key](const Step& s) { return s.keys.size()==1 && KeyMatches(s.keys[0], key); });
                if(step==macro.steps.end()) continue;
                auto id="repeat:"+std::to_string(macro.id)+":"+std::to_string(key);
                if(!down) Stop(id);
                if(!matches) continue;
                if(first) { auto copy=macro; copy.steps={*step}; copy.steps.front().keys={key}; Start(id,std::move(copy)); }
                handled=true;
            } else {
                if(!KeyMatches(macro.triggerKey, key)) continue;
                auto id="trigger:"+std::to_string(macro.id)+":"+std::to_string(key);
                // 按下时匹配组合键，松开主键时只执行已配对的那一次。
                if (macro.triggerOnRelease) {
                    if (first && matches && std::all_of(macro.modifiers.begin(), macro.modifiers.end(),
                            [&](unsigned mod) { return Modifier(mod); })) {
                        pendingReleases.insert(id);
                    }
                    if (down) {
                        if (pendingReleases.count(id)) handled = true;
                    } else if (pendingReleases.erase(id)) {
                        if (matches) Start(id, macro, true);
                        handled = true;
                    }
                    continue;
                }
                const bool stopOnRelease = macro.behavior == "latch" || macro.stopOnRelease;
                if(!down && stopOnRelease && jobs.count(id)) { Stop(id); handled=true; continue; }
                if(!matches || !std::all_of(macro.modifiers.begin(),macro.modifiers.end(),[&](unsigned mod) { return Modifier(mod); })) continue;
                if(first) Start(id,macro,!stopOnRelease);
                handled=true;
            }
        }
        return handled;
    }
};
}
