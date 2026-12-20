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
    explicit Timeline() : timer(CreateWaitableTimerExW(nullptr,nullptr,0x2,TIMER_ALL_ACCESS)) {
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
            HANDLE handles[] = {cancellation,timer.value};
            auto result = WaitForMultipleObjects(2,handles,FALSE,INFINITE);
            if (result == WAIT_OBJECT_0) throw Cancelled{};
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
        Handle cancellation{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        std::thread thread; std::atomic<bool> done{false};
        ~Job() { if (thread.joinable()) thread.join(); }
    };
private:
    Profile profile;
    std::set<unsigned> pressed;
    std::map<std::string,std::shared_ptr<Job>> jobs;
    std::timed_mutex sequence;
    HHOOK hook = nullptr;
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
            if (down || up) handled = current->Input(data.vkCode,down,(data.flags & LLKHF_INJECTED) != 0);
        } catch (const std::exception& error) { current->logger.Write(true,std::string("键盘监听失败：")+error.what()); }
        auto result = handled ? 1 : CallNextHookEx(nullptr,code,message,param);
        if (current && current->metrics) current->metrics->hook.Record(Milliseconds(Qpc()-started));
        return result;
    }
    bool Modifier(unsigned key) const {
        if (key == VK_SHIFT) return pressed.count(VK_SHIFT)||pressed.count(VK_LSHIFT)||pressed.count(VK_RSHIFT);
        if (key == VK_CONTROL) return pressed.count(VK_CONTROL)||pressed.count(VK_LCONTROL)||pressed.count(VK_RCONTROL);
        if (key == VK_MENU) return pressed.count(VK_MENU)||pressed.count(VK_LMENU)||pressed.count(VK_RMENU);
        if (key == VK_LWIN) return pressed.count(VK_LWIN)||pressed.count(VK_RWIN);
        return pressed.count(key) != 0;
    }
    bool Stopped(const Job& job) const { return WaitForSingleObject(job.cancellation,0) == WAIT_OBJECT_0; }
    void Send(const Job& job, unsigned key, bool up) {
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
        if (key == VK_RCONTROL || key == VK_RMENU || key == VK_APPS || key == VK_NUMLOCK ||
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
                   const std::optional<MouseOffset>& offset = std::nullopt) {
        if (event.action == KeyAction::Down || event.action == KeyAction::Up) {
            Send(job, event.key, release || event.action == KeyAction::Up);
            return;
        }
        INPUT packet{};
        packet.type = INPUT_MOUSE;
        auto& mouse = packet.mi;
        // 停止或异常时原地松开，防止拖拽返回按下位置。
        if (!release) {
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
    template<class Action>
    void WithHeldKeys(const std::vector<unsigned>& keys, Job& job, Action action) {
        size_t count = 0;
        std::exception_ptr failure;
        try {
            for (auto key : keys) { Send(job,key,false); ++count; }
            action();
        } catch (...) {
            failure = std::current_exception();
        }
        while (count) {
            try { Send(job,keys[--count],true); }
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
                Serialized(job,timeline,[&] { StepRun(macro.steps.front(),job,timeline,true,true); });
            }
        } else if (looping) {
            while (canLoop()) {
                Serialized(job,timeline,[&] {
                    Once(macro.steps,job,timeline,remaining != 1);
                    if (remaining > 0) --remaining;
                });
            }
        } else if (macro.behavior == "latch") {
            Serialized(job,timeline,[&] {
                for (size_t i=0;i+1<macro.steps.size();++i) StepRun(macro.steps[i],job,timeline,true);
                if (Stopped(job)) throw Cancelled{};
                if (!foreground(job.program)) return;
                const auto& keys = macro.steps.back().keys;
                if (keys.empty()) return;
                WithHeldKeys(keys,job,[&] {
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
        if (!job->cancellation.value) throw std::runtime_error("无法创建宏取消信号");
        jobs.emplace(id,job);
        try {
            job->thread=std::thread([this,job,macro=std::move(macro)] {
                SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_LOWEST);
                if (metrics) metrics->workers.fetch_add(1);
                try { Timeline timeline; Run(macro,*job,timeline); }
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
    void OnStatus(std::function<void(bool,const std::string&)> callback) { status=std::move(callback); }
    void Apply(bool active, Profile next, InputMethod method = InputMethod::KeybdEvent) {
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
                    old->repeatCount != updated->repeatCount || old->trigger != updated->trigger) return false;
                if (!old->recording && !updated->recording) return true;
                // 修改回放通道、动作或触发键后，正在执行的旧录制都应停止。
                return old->recording && updated->recording && old->relativeMouse == updated->relativeMouse &&
                       old->loopGapMs == updated->loopGapMs && *old->recording == *updated->recording;
            };
            for (auto& [id,job]:jobs) {
                if (processingChanged || !enabledMacro(job->macroId)) SetEvent(job->cancellation);
            }
        }
        profile=std::move(next);
        SetEnabled(active);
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
        enabled=true; if(metrics) metrics->enabled=1;
        logger.Write(false,"全局宏引擎已启用");
        if(status) status(true,"宏已启用。");
    }
    void CancelAll() {
        for(auto& [id,job]:jobs) SetEvent(job->cancellation);
        for(auto& [id,job]:jobs) if(job->thread.joinable()) job->thread.join();
        jobs.clear();
    }
    void Disable() {
        enabled=false; if(metrics) metrics->enabled=0;
        if(hook) { UnhookWindowsHookEx(hook); hook=nullptr; }
        if(current==this) current=nullptr;
        CancelAll(); pressed.clear();
    }
    void Reap() { for(auto i=jobs.begin();i!=jobs.end();) { if(i->second->done.load(std::memory_order_acquire)) { if(i->second->thread.joinable()) i->second->thread.join();i=jobs.erase(i); } else ++i; } }
    void Tick() {
        Reap();
        for(auto& [id,job]:jobs) if(!foreground(job->program)) SetEvent(job->cancellation);
    }
    size_t Jobs() { Reap(); return jobs.size(); }
    bool Enabled() const { return enabled; }
    bool Input(unsigned key,bool down,bool injected=false) {
        if(!enabled || injected) return false;
        bool first=down && pressed.insert(key).second;
        if(!down) pressed.erase(key);
        bool matches=foreground(profile.program), handled=false;
        for(const auto& macro:profile.macros) {
            if(!macro.enabled) continue;
            if(macro.behavior=="repeat") {
                auto step=std::find_if(macro.steps.begin(),macro.steps.end(),[key](const Step& s) { return s.keys.size()==1 && s.keys[0]==key; });
                if(step==macro.steps.end()) continue;
                auto id="repeat:"+std::to_string(macro.id)+":"+std::to_string(key);
                if(!down) Stop(id);
                if(!matches) continue;
                if(first) { auto copy=macro; copy.steps={*step}; Start(id,std::move(copy)); }
                handled=true;
            } else {
                if(macro.triggerKey!=key) continue;
                auto id="trigger:"+std::to_string(macro.id)+":"+std::to_string(key);
                const bool stopOnRelease = macro.behavior == "latch" || (macro.behavior == "hold" && macro.repeatCount == 0);
                if(!down && stopOnRelease) { Stop(id); handled=true; continue; }
                if(!matches || !std::all_of(macro.modifiers.begin(),macro.modifiers.end(),[&](unsigned mod) { return Modifier(mod); })) continue;
                if(first) Start(id,macro,!stopOnRelease);
                handled=true;
            }
        }
        return handled;
    }
};
}
