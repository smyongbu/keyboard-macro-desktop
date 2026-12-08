#pragma once
#include "common.h"
#include "third_party/quickinput/keyboard.h"
#include <deque>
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
enum class TriggerDispatch { Immediate, Queued };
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
    using Foreground = std::function<bool(const std::wstring&)>;
    struct Job {
        std::string id; int macroId; std::wstring program;
        InputMethod inputMethod = InputMethod::KeybdEvent;
        Handle cancellation{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        std::thread thread; std::atomic<bool> done{false};
        ~Job() { if (thread.joinable()) thread.join(); }
    };
private:
    struct TriggerCommand {
        std::string id;
        std::optional<Macro> macro;
    };
    Profile profile;
    TriggerDispatch triggerDispatch = TriggerDispatch::Immediate;
    std::deque<TriggerCommand> pendingTriggers;
    std::function<bool()> wakeTriggers;
    std::set<unsigned> pressed;
    std::map<std::string,std::shared_ptr<Job>> jobs;
    std::timed_mutex sequence;
    HHOOK hook = nullptr;
    bool enabled = false, test;
    Emit emit;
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
    void PlayEvents(const std::vector<PlaybackEvent>& events, Job& job, Timeline& timeline) {
        std::vector<unsigned> held;
        held.reserve(256);
        std::exception_ptr failure;
        try {
            for (const auto& event : events) {
                if (Stopped(job) || !foreground(job.program)) throw Cancelled{};
                if (event.action == KeyAction::Wait) {
                    timeline.Reset();
                    timeline.Advance(event.delay,job.cancellation,metrics);
                    continue;
                }
                const bool up = event.action == KeyAction::Up;
                Send(job,event.key,up);
                auto position = std::find(held.begin(),held.end(),event.key);
                if (up && position != held.end()) held.erase(position);
                if (!up && position == held.end()) held.push_back(event.key);
            }
        } catch (...) { failure = std::current_exception(); }
        for (auto it = held.rbegin(); it != held.rend(); ++it) {
            try { Send(job,*it,true); }
            catch (...) { failure = std::current_exception(); }
        }
        if (failure) std::rethrow_exception(failure);
    }
    void Run(const Macro& macro, Job& job, Timeline& timeline) {
        if (job.inputMethod == InputMethod::QuickInput && !macro.playback.empty() &&
            (macro.behavior == "once" || macro.behavior == "hold")) {
            do {
                Serialized(job,timeline,[&] {
                    const auto started = Qpc();
                    PlayEvents(macro.playback,job,timeline);
                    if (macro.behavior == "hold" && Milliseconds(Qpc()-started) < 1) {
                        timeline.Reset();
                        timeline.Advance(1,job.cancellation,metrics);
                    }
                });
            } while (macro.behavior == "hold" && !Stopped(job) && foreground(job.program));
            return;
        }
        if (macro.steps.empty()) return;
        if (macro.behavior == "repeat") {
            while (!Stopped(job) && foreground(job.program)) {
                Serialized(job,timeline,[&] { StepRun(macro.steps.front(),job,timeline,true,true); });
            }
        } else if (macro.behavior == "hold") {
            while (!Stopped(job) && foreground(job.program)) Serialized(job,timeline,[&] { Once(macro.steps,job,timeline,true); });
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
    void Start(const std::string& id, Macro macro) {
        Reap();
        if (jobs.count(id)) return;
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
    void DispatchTrigger(TriggerCommand command) {
        if (command.macro) Start(command.id,std::move(*command.macro));
        else Stop(command.id);
    }
    void SubmitTrigger(std::string id, std::optional<Macro> macro = std::nullopt) {
        if (triggerDispatch == TriggerDispatch::Immediate) {
            DispatchTrigger({std::move(id),std::move(macro)});
            return;
        }
        const bool needsWake = pendingTriggers.empty();
        if (!macro) {
            // A hold released before dispatch must never start after release.
            pendingTriggers.erase(std::remove_if(pendingTriggers.begin(),pendingTriggers.end(),[&](const TriggerCommand& pending) {
                return pending.macro && pending.id == id;
            }),pendingTriggers.end());
        }
        pendingTriggers.push_back({std::move(id),std::move(macro)});
        if (needsWake && (!wakeTriggers || !wakeTriggers())) DrainTriggers();
    }
public:
    Engine(Logger& log, Metrics* data=nullptr, bool testing=false, Emit sink={}, Foreground match={})
        : test(testing),emit(std::move(sink)),foreground(std::move(match)),logger(log),metrics(data) {
        if (!foreground) foreground=ForegroundMatches;
    }
    ~Engine() { Disable(); }
    void OnStatus(std::function<void(bool,const std::string&)> callback) { status=std::move(callback); }
    void OnQueuedTrigger(std::function<bool()> wake) { wakeTriggers=std::move(wake); }
    void DrainTriggers() {
        while (!pendingTriggers.empty()) {
            auto command=std::move(pendingTriggers.front());
            pendingTriggers.pop_front();
            try {
                if (!command.macro || (enabled && foreground(profile.program))) DispatchTrigger(std::move(command));
            } catch (const std::exception& error) {
                logger.Write(true,std::string("处理宏触发失败：")+error.what());
            }
        }
    }
    void Apply(bool active, Profile next, InputMethod method = InputMethod::KeybdEvent,
               TriggerDispatch dispatch = TriggerDispatch::Immediate) {
        const bool processingChanged = method != inputMethod || dispatch != triggerDispatch;
        inputMethod = method;
        triggerDispatch = dispatch;
        bool changed = _wcsicmp(profile.program.c_str(),next.program.c_str()) != 0;
        profile=std::move(next);
        if(changed) CancelAll();
        else {
            const auto enabledMacro=[&](int id) {
                return std::any_of(profile.macros.begin(),profile.macros.end(),[id](const Macro& macro) {
                    return macro.id == id && macro.enabled;
                });
            };
            if (processingChanged) pendingTriggers.clear();
            else pendingTriggers.erase(std::remove_if(pendingTriggers.begin(),pendingTriggers.end(),[&](const TriggerCommand& command) {
                return command.macro && !enabledMacro(command.macro->id);
            }),pendingTriggers.end());
            for (auto& [id,job]:jobs) {
                if (processingChanged || !enabledMacro(job->macroId)) SetEvent(job->cancellation);
            }
        }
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
        pendingTriggers.clear();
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
                if(!down) SubmitTrigger(id);
                if(!matches) continue;
                if(first) { auto copy=macro; copy.steps={*step}; SubmitTrigger(id,std::move(copy)); }
                handled=true;
            } else {
                if(macro.triggerKey!=key) continue;
                auto id="trigger:"+std::to_string(macro.id)+":"+std::to_string(key);
                if(!down && (macro.behavior=="hold" || macro.behavior=="latch")) { SubmitTrigger(id); handled=true; continue; }
                if(!matches || !std::all_of(macro.modifiers.begin(),macro.modifiers.end(),[&](unsigned mod) { return Modifier(mod); })) continue;
                if(first) SubmitTrigger(id,macro);
                handled=true;
            }
        }
        return handled;
    }
};
}
