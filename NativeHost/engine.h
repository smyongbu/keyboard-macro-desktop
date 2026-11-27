#pragma once
#include "common.h"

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
    void Send(unsigned key, bool up) {
        if (key == 0 || key > 254) throw std::runtime_error("虚拟键超出有效范围");
        unsigned scan = MapVirtualKeyW(key,0);
        if (!scan) throw std::runtime_error("无法转换硬件扫描码");
        DWORD flags = up ? KEYEVENTF_KEYUP : 0;
        if ((key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE || key == VK_LWIN || key == VK_RWIN || key == VK_DIVIDE) flags |= KEYEVENTF_EXTENDEDKEY;
        auto started = metrics ? Qpc() : 0;
        emit(static_cast<BYTE>(key),static_cast<BYTE>(scan),flags);
        if (metrics) metrics->send.Record(Milliseconds(Qpc()-started));
    }
    void StepRun(const Step& step, Job& job, Timeline& timeline, bool gap, bool preserveIntervals = false) {
        if (Stopped(job)) throw Cancelled{};
        if (step.keys.empty()) return;
        size_t count = 0;
        auto release = [&] { while (count) Send(step.keys[--count],true); };
        try {
            for (auto key : step.keys) { Send(key,false); ++count; }
            if (preserveIntervals) timeline.Reset();
            timeline.Advance(step.hold,job.cancellation,metrics);
        } catch (...) { release(); throw; }
        release();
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
    void Run(const Macro& macro, Job& job, Timeline& timeline) {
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
                size_t count = 0;
                auto release = [&] { while(count) Send(keys[--count],true); };
                try {
                    for (auto key:keys) { Send(key,false); ++count; }
                    while (!Stopped(job) && foreground(job.program)) timeline.Advance(10,job.cancellation,metrics);
                } catch (...) { release(); throw; }
                release();
            });
        } else Serialized(job,timeline,[&] { Once(macro.steps,job,timeline,false); });
    }
    void Start(const std::string& id, Macro macro) {
        Reap();
        if (jobs.count(id)) return;
        auto job = std::make_shared<Job>(); job->id=id; job->macroId=macro.id; job->program=profile.program;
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
    Engine(Logger& log, Metrics* data=nullptr, bool testing=false, Emit sink={}, Foreground match={})
        : test(testing),emit(std::move(sink)),foreground(std::move(match)),logger(log),metrics(data) {
        if (!emit) emit=[](BYTE key,BYTE scan,DWORD flags) { keybd_event(key,scan,flags,0); };
        if (!foreground) foreground=ForegroundMatches;
    }
    ~Engine() { Disable(); }
    void OnStatus(std::function<void(bool,const std::string&)> callback) { status=std::move(callback); }
    void Apply(bool active, Profile next) {
        bool changed = _wcsicmp(profile.program.c_str(),next.program.c_str()) != 0;
        profile=std::move(next);
        if(changed) CancelAll();
        else for(auto& [id,job]:jobs) {
            auto found=std::find_if(profile.macros.begin(),profile.macros.end(),[&](const Macro& m) { return m.id==job->macroId && m.enabled; });
            if(found==profile.macros.end()) SetEvent(job->cancellation);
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
        logger.Write(false,"全局宏引擎已启用；C++、keybd_event、最低优先级线程和绝对时间轴");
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
                if(!down && (macro.behavior=="hold" || macro.behavior=="latch")) { Stop(id); handled=true; continue; }
                if(!matches || !std::all_of(macro.modifiers.begin(),macro.modifiers.end(),[&](unsigned mod) { return Modifier(mod); })) continue;
                if(first) Start(id,macro);
                handled=true;
            }
        }
        return handled;
    }
};
}
