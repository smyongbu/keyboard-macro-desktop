// 开发验收工具：正式执行器真实发键，测试窗口通过 Windows 消息接收。
// 触发端直接调用 Input；不伪装 LLKHF_INJECTED 为实体键盘输入。
#include "engine.h"
#include <imm.h>
#include <iomanip>
using namespace km;
namespace {
struct Event { unsigned key; bool up; long long ticks; bool ctrl; };
std::vector<Event> received;
HWND receiver=nullptr;
HWND previousForeground=nullptr;
Engine* active=nullptr;
Logger logger;
Metrics metrics;
std::string phase;
Json raw=Json::array();
void Activate(HWND target) {
    DWORD foregroundThread=GetWindowThreadProcessId(GetForegroundWindow(),nullptr),currentThread=GetCurrentThreadId();
    bool attached=foregroundThread!=currentThread&&AttachThreadInput(currentThread,foregroundThread,TRUE)!=FALSE;
    ShowWindow(target,SW_RESTORE);BringWindowToTop(target);BOOL activated=SetForegroundWindow(target);SetActiveWindow(target);SetFocus(target);
    logger.Write(false,"窗口激活："+Json{{"attached",attached},{"activated",activated!=FALSE},{"foreground",reinterpret_cast<uintptr_t>(GetForegroundWindow())},{"target",reinterpret_cast<uintptr_t>(target)}}.dump());
    if(attached) AttachThreadInput(currentThread,foregroundThread,FALSE);
}
void Require(bool value,const char* message) { if(!value) throw std::runtime_error(message); }
LRESULT CALLBACK Procedure(HWND window,UINT message,WPARAM key,LPARAM param) {
    if(message==WM_KEYDOWN||message==WM_KEYUP||message==WM_SYSKEYDOWN||message==WM_SYSKEYUP) {
        bool up=message==WM_KEYUP||message==WM_SYSKEYUP;
        received.push_back({static_cast<unsigned>(key),up,Qpc(),(GetKeyState(VK_CONTROL)&0x8000)!=0});
        return 0;
    }
    if(message==WM_CLOSE) return 0; // 测试结束由驱动关闭；失焦则立即中止。
    return DefWindowProcW(window,message,key,param);
}
void Pump(int ms,bool requireFocus=true) {
    auto end=Clock::now()+std::chrono::milliseconds(ms);
    do {
        MSG message;
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&message);DispatchMessageW(&message); }
        if(active) active->Tick();
        if(requireFocus&&GetForegroundWindow()!=receiver) { if(active) active->Disable();
            auto foreground=GetForegroundWindow();DWORD pid=0;GetWindowThreadProcessId(foreground,&pid);wchar_t name[256]{};GetClassNameW(foreground,name,256);
            logger.Write(true,"焦点详情："+Json{{"foreground",reinterpret_cast<uintptr_t>(foreground)},{"receiver",reinterpret_cast<uintptr_t>(receiver)},{"pid",pid},{"class",Utf8(name)}}.dump());
            throw std::runtime_error("测试窗口失去焦点，已停止发键"); }
        // 按真实窗口的消息唤醒方式接收，避免 Sleep(1) 被系统粒度放大而批量处理键盘事件。
        MsgWaitForMultipleObjectsEx(0,nullptr,5,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    } while(Clock::now()<end);
}
void SavePhase() {
    for(const auto& item:received) raw.push_back({{"phase",phase},{"key",item.key},{"up",item.up},{"qpc",item.ticks},{"ctrl",item.ctrl}});
}
void Clear(const std::string& name) { SavePhase();received.clear();phase=name; }
Profile Make(const std::string& behavior,int hold,int gap,const std::vector<unsigned>& keys={VK_F13}) {
    wchar_t module[32768];GetModuleFileNameW(nullptr,module,ARRAYSIZE(module));
    Macro macro;macro.id=1;macro.enabled=true;macro.behavior=behavior;macro.triggerKey=VK_F8;
    macro.steps={Step{keys,hold,gap}};
    Profile profile;profile.program=fs::path(module).filename().wstring();profile.macros={macro};return profile;
}
Json Stats(const std::vector<double>& values) {
    Require(!values.empty(),"没有收到足够的时间样本");auto sorted=values;std::sort(sorted.begin(),sorted.end());
    double total=0;for(double value:values) total+=value;
    return {{"count",values.size()},{"mean_ms",total/values.size()},{"min_ms",sorted.front()},{"p95_ms",sorted[static_cast<size_t>((sorted.size()-1)*0.95)]},{"max_ms",sorted.back()}};
}
Json Timing(int hold,int gap,long long stop) {
    std::vector<double> holds,gaps,periods;long long down=0,lastUp=0,previousDown=0;
    size_t interrupted=0;
    std::set<unsigned> pressed;
    for(const auto& event:received) {
        Require(event.key==VK_F13,"连发窗口收到错误按键");
        if(!event.up) {
            Require(pressed.insert(event.key).second,"连发按下事件未配对");
            if(previousDown) periods.push_back(Milliseconds(event.ticks-previousDown));
            if(lastUp) gaps.push_back(Milliseconds(event.ticks-lastUp));
            down=previousDown=event.ticks;
        } else {
            Require(pressed.erase(event.key)==1,"连发释放事件未配对");
            if(event.ticks<stop) holds.push_back(Milliseconds(event.ticks-down));else ++interrupted;
            lastUp=event.ticks;
        }
    }
    Require(pressed.empty(),"连发停止后仍有按键保持");
    Require(holds.size()>=20,"连发次数不足");
    auto h=Stats(holds),g=Stats(gaps),p=Stats(periods);
    // Windows 调度不是硬实时；检查均值和绝对时间轴漂移，而非宣称零误差。
    Require(std::abs(h["mean_ms"].get<double>()-hold)<5.0,"平均按住时间偏差超过5ms");
    Require(std::abs(g["mean_ms"].get<double>()-gap)<5.0,"平均间隔偏差超过5ms");
    Require(std::abs(p["mean_ms"].get<double>()-(hold+gap))<5.0,"平均周期偏差超过5ms");
    return {{"requested_hold_ms",hold},{"requested_gap_ms",gap},{"hold",h},{"gap",g},{"period",p},{"cancelled_hold_excluded",interrupted}};
}
}
void AwaitEvents(size_t count) {
    const auto timeout = Clock::now() + std::chrono::seconds(2);
    while (received.size() < count && Clock::now() < timeout) Pump(5);
}
void CheckQuickInput(Json& report) {
    Engine engine(logger,&metrics,true,{},[](const std::wstring&) {return GetForegroundWindow()==receiver;});
    Clear("quickinput-overlap");
    auto custom = Make("once",30,50);
    custom.macros.front().steps.clear();
    custom.macros.front().playback = {
        {KeyAction::Down,VK_F13,0}, {KeyAction::Down,VK_F14,0}, {KeyAction::Wait,0,40},
        {KeyAction::Up,VK_F13,0}, {KeyAction::Up,VK_F14,0}
    };
    engine.Apply(true,custom,InputMethod::QuickInput);
    engine.Input(VK_F8,true); AwaitEvents(4); engine.Input(VK_F8,false);
    Require(received.size()==4 && received[0].key==VK_F13 && !received[0].up &&
            received[1].key==VK_F14 && !received[1].up && received[2].key==VK_F13 &&
            received[2].up && received[3].key==VK_F14 && received[3].up,"键盘回放交错顺序错误");
    report["quickinput_wait_ms"]=Milliseconds(received[2].ticks-received[1].ticks);
    Require(report["quickinput_wait_ms"].get<double>()>=30,"自定义回放跳过等待");
    Clear("quickinput-cancel");
    custom.macros.front().playback[2].delay=60000;
    engine.Apply(true,custom,InputMethod::QuickInput);
    engine.Input(VK_F8,true); AwaitEvents(2); engine.SetEnabled(false); AwaitEvents(4);
    Require(received.size()==4 && received[2].key==VK_F14 && received[2].up &&
            received[3].key==VK_F13 && received[3].up,"中止回放没有释放全部按键");
    report["quickinput_overlap_and_cancel"]=true;
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int) {
    auto directory=Environment(L"KEYBOARD_MACRO_REAL_TEST_ROOT");
    if(directory.empty()) return 2;
    fs::path output(directory);logger.root=output/L"logs";
    Json report={{"trigger","Engine::Input 模拟按住/松开；不是实体键盘事件"},{"output","Windows 输入队列 → 独立测试窗口 WM_KEYDOWN/WM_KEYUP"},{"qpc_frequency",Frequency()}};
    try {
        logger.Write(false,"开始真实发键和计时验收");
        WNDCLASSW cls{};cls.hInstance=instance;cls.lpfnWndProc=Procedure;cls.lpszClassName=L"KeyboardMacroInputProbe";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        receiver=CreateWindowExW(WS_EX_TOPMOST,cls.lpszClassName,L"按键助手真实发键验收窗口（测试中请勿切换）",WS_OVERLAPPEDWINDOW,180,150,900,500,nullptr,nullptr,instance,nullptr);
        Require(receiver!=nullptr,"测试窗口创建失败");ImmAssociateContext(receiver,nullptr);previousForeground=GetForegroundWindow();ShowWindow(receiver,SW_SHOW);Activate(receiver);Pump(300,false);Pump(50);
        CheckQuickInput(report);
        if (!Environment(L"KEYBOARD_MACRO_PLAYBACK_CHECK").empty()) {
            SavePhase();
            DestroyWindow(receiver);
            if (IsWindow(previousForeground)) Activate(previousForeground);
            report["result"]="通过";
            AtomicWrite(output/L"真实发键验收.json",report.dump(2));
            AtomicWrite(output/L"收到的按键.json",raw.dump(2));
            return 0;
        }
        Engine engine(logger,&metrics,false);active=&engine;
        Clear("switch-input-method");
        const auto latch=Make("latch",30,50,{VK_CONTROL,VK_F15});
        engine.Apply(true,latch);
        engine.Input(VK_F8,true);Pump(80);
        Require(received.size()==2,"切换方式前未保持组合键");
        engine.Apply(true,latch,InputMethod::SendInput);Pump(100);
        Require(engine.Jobs()==0&&received.size()==4&&received[2].up&&received[3].up,
                "切换发送方式没有停止并释放旧宏");
        engine.Input(VK_F8,false);
        Clear("send-input");
        engine.Input(VK_F8,true);Pump(80);
        Require(received.size()==2&&received[1].key==VK_F15&&received[1].ctrl,
                "SendInput 未发送组合键");
        engine.Input(VK_F8,false);Pump(100);engine.Disable();
        Require(received.size()==4&&received[2].up&&received[2].key==VK_F15&&received[3].up&&received[3].key==VK_CONTROL,
                "SendInput 未按顺序释放组合键");
        report["switch_input_method"]=true;
        report["send_input_combination"]=true;
        for(auto rhythm:std::vector<std::pair<int,int>>{{25,20},{30,50},{5,5}}) {
            Clear("repeat-"+std::to_string(rhythm.first)+"-"+std::to_string(rhythm.second));
            engine.Apply(true,Make("repeat",rhythm.first,rhythm.second));
            engine.Input(VK_F13,true);Pump(rhythm.first+rhythm.second==10?700:2200);
            auto stop=Qpc();engine.Input(VK_F13,false);Pump(150);
            Require(engine.Jobs()==0,"松开触发键后执行线程未停止");
            auto count=received.size();Pump(150);Require(received.size()==count,"松开后仍在连发");
            auto timing=Timing(rhythm.first,rhythm.second,stop);
            timing["release_after_stop_ms"]=received.empty()?0:std::max(0.0,Milliseconds(received.back().ticks-stop));
            report["repeat"].push_back(timing);engine.Disable();
        }
        Clear("combination");engine.Apply(true,Make("once",30,50,{VK_CONTROL,VK_F15}));
        engine.Input(VK_F8,true);Pump(180);engine.Input(VK_F8,false);engine.Disable();Pump(20);
        Require(received.size()==4,"组合键事件数量错误");
        Require(received[0].key==VK_CONTROL&&!received[0].up&&received[1].key==VK_F15&&!received[1].up&&received[1].ctrl&&received[2].key==VK_F15&&received[2].up&&received[3].key==VK_CONTROL&&received[3].up,"组合键按下、修饰状态或释放顺序错误");
        report["combination"]=true;
        Clear("hold-loop");engine.Apply(true,Make("hold",15,20,{VK_F15}));engine.Input(VK_F8,true);Pump(500);engine.Input(VK_F8,false);Pump(100);
        const auto releasedCount=received.size();
        Pump(150);
        Require(received.size()>releasedCount,"松开触发键后未继续循环");
        engine.Input(VK_F8,true);engine.Input(VK_F8,false);Pump(100);
        auto count=received.size();Require(count>=20,"循环未执行");Pump(150);Require(count==received.size(),"再次按下触发键后仍发键");engine.Disable();report["hold_stop"]=true;
        Clear("latch");engine.Apply(true,Make("latch",30,50,{VK_CONTROL,VK_F15}));engine.Input(VK_F8,true);Pump(150);
        Require(received.size()==2,"保持末键未持续保持");auto stop=Qpc();engine.Input(VK_F8,false);Pump(100);
        Require(received.size()==4&&received.back().up,"保持末键停止后未释放");report["latch_stop_ms"]=Milliseconds(received.back().ticks-stop);engine.Disable();
        Clear("disable-cancels-long-timer");engine.Apply(true,Make("latch",30,50,{VK_F15}));engine.Input(VK_F8,true);Pump(80);stop=Qpc();engine.Disable();Pump(100);
        Require(received.size()==2&&received.back().up,"关闭总开关未释放按键");report["disable_release_ms"]=Milliseconds(received.back().ticks-stop);
        Clear("timer-cancel");engine.Apply(true,Make("once",60000,0,{VK_F15}));engine.Input(VK_F8,true);Pump(80);stop=Qpc();engine.Disable();Pump(100);
        Require(received.size()==2&&received.back().up,"长计时器取消后未释放按键");report["timer_cancel_ms"]=Milliseconds(received.back().ticks-stop);Require(report["timer_cancel_ms"].get<double>()<100,"长计时器不能及时取消");
        for(auto key:{VK_CONTROL,VK_SHIFT,VK_F13,VK_F14,VK_F15}) Require((GetAsyncKeyState(key)&0x8000)==0,"系统中仍有按键保持");
        report["injected_events_seen_by_real_hook"]=metrics.injected.load();Require(metrics.injected.load()>100,"全局键盘钩子未观察到真实输出");
        SetWindowTextW(receiver,L"按键助手：正在独立测量高精度计时器（不发键）");
        for(int duration:{1,5,25,100}) {
            Timeline timeline;Handle cancellation(CreateEventW(nullptr,TRUE,FALSE,nullptr));
            int rounds=duration==100?20:duration==25?40:100;
            std::vector<double> lateness;auto started=Qpc();timeline.Reset();
            for(int index=0;index<rounds;++index) {
                timeline.Advance(duration,cancellation);
                lateness.push_back(Milliseconds(Qpc()-started)-(index+1)*duration);
                // 执行器此时已停用、按键已全部释放；独立计时测量不需要前台焦点。
            }
            auto stats=Stats(lateness);stats["wait_ms"]=duration;stats["rounds"]=rounds;stats["final_error_ms"]=lateness.back();
            report["timer_lateness"].push_back(stats);
            Require(lateness.back()<10.0&&stats["p95_ms"].get<double>()<10.0,"独立计时器调度迟到超过10ms");
        }
        SavePhase();active=nullptr;DestroyWindow(receiver);receiver=nullptr;if(IsWindow(previousForeground)) Activate(previousForeground);
        report["result"]="通过";AtomicWrite(output/L"真实发键验收.json",report.dump(2));AtomicWrite(output/L"收到的按键.json",raw.dump(2));logger.Write(false,"真实发键和计时验收通过");return 0;
    } catch(const std::exception& error) {
        active=nullptr;report["result"]="失败";report["error"]=error.what();logger.Write(true,error.what());
        SavePhase();AtomicWrite(output/L"真实发键验收.json",report.dump(2));AtomicWrite(output/L"收到的按键.json",raw.dump(2));if(receiver) DestroyWindow(receiver);return 1;
    }
}
