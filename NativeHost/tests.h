#pragma once
#include "backend.h"
namespace km {
inline void Require(bool condition,const char* message) { if(!condition) throw std::runtime_error(message); }
inline void TestRecording(Logger& logger) {
    Require(ParseToggleShortcut(8).label == "F8", "旧总开关快捷键读取失败");
    const auto combo = ParseToggleShortcut("Ctrl + Shift + K");
    Require(combo.vk == 'K' && combo.modifiers == (MOD_CONTROL | MOD_SHIFT) &&
            combo.functionNumber() == 0, "总开关组合键解析失败");
    Require(ParseToggleShortcut("Alt + F12").vk == VK_F12, "组合功能键读取失败");
    auto recording = Json::parse(R"({
        "keyboard":true, "mouse":true,
        "events":[
            {"at":1200,"action":"down","key":"Ctrl","vk":163},
            {"at":1202,"action":"move","x":0,"y":0},
            {"at":1204,"action":"mouseDown","button":4,"x":0,"y":0},
            {"at":1205,"action":"wheel","delta":-120,"x":0,"y":0},
            {"at":1206,"action":"hWheel","delta":120,"x":0,"y":0},
            {"at":1208,"action":"mouseUp","button":4,"x":0,"y":0},
            {"at":1210,"action":"up","key":"Ctrl","vk":163}
        ]
    })");
    auto profile = [&](const char* behavior, int repeatCount = 0) {
        Json macro{{"id",1},{"trigger","F8"},{"behavior",behavior},{"recording",recording}};
        if (repeatCount) macro["repeatCount"] = repeatCount;
        return ParseProfile(Json{{"macros",Json::array({macro})}});
    };
    const auto complete = recording;
    recording["events"] = Json::array();
    Require(profile("once").macros.empty(), "待录制宏不应占用触发键");
    recording = complete;
    Require(profile("hold").macros.front().loopKeyNames ==
            std::vector<std::string>{"鼠标移动","鼠标侧键 2","鼠标滚轮","水平滚轮","Ctrl"}, "混合录制循环提示遗漏动作");
    Require(profile("hold", 2).macros.front().loopGapMs == 0, "已有录制应默认不增加循环间隔");
    Require(DesktopCoordinate(-1920, -1920, 3840) < 20 && DesktopCoordinate(1919, -1920, 3840) > 65515,
            "多显示器坐标映射错误");
    recording["mouse"] = false;
    Require(profile("hold").macros.front().loopKeyNames == std::vector<std::string>{"Ctrl"}, "循环提示应跳过禁用的鼠标");
    auto keys = ParseRecording(recording);
    Require(keys.size() == 2 && keys.front().delay == 0 && keys.back().delay == 10 &&
            keys.front().key == VK_RCONTROL, "仅键盘回放时序错误");
    recording["mouse"] = true;
    recording["keyboard"] = false;
    auto pointer = ParseRecording(recording);
    Require(pointer.size() == 5 && pointer.front().delay == 0 && pointer[1].delay == 2,
            "仅鼠标回放时序错误");
    recording["preserveStart"] = true;
    Require(ParseRecording(recording).front().delay == 1202, "新录制应保留首个生效动作前的等待");
    auto scaled = complete;
    scaled["preserveStart"] = true;
    scaled["speed"] = 2.0;
    scaled["tailMs"] = 6;
    const auto fast = ParseRecording(scaled);
    const auto elapsed = [](const std::vector<PlaybackEvent>& events) {
        long long total = 0;
        for (const auto& event : events) total += event.delay;
        return total;
    };
    Require(fast.front().delay == 600 && fast.back().delay == 3 && elapsed(fast) == 608,
            "加速回放未缩放等待时间或累计时间发生偏差");
    scaled["speed"] = 0.5;
    const auto slow = ParseRecording(scaled);
    Require(slow.front().delay == 2400 && slow.back().delay == 12 && elapsed(slow) == 2432,
            "减速回放时序错误");
    scaled["preserveStart"] = false;
    Require(elapsed(ParseRecording(scaled)) == 32, "旧录制倍速未以首个动作作为起点");
    recording.erase("preserveStart");
    recording["keyboard"] = true;
    auto invalid = recording;
    invalid["events"][2]["button"] = 5;
    bool rejected = false;
    try { ParseRecording(invalid); } catch (const std::runtime_error&) { rejected = true; }
    Require(rejected, "无效鼠标按键未拒绝");

    std::vector<DWORD> keyboard;
    std::vector<long long> keyTimes;
    std::vector<MOUSEINPUT> mouse;
    std::atomic<bool> buttonHeld{false};
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int rounds = 0;
    Engine engine(logger, nullptr, true, [&](BYTE key, BYTE, DWORD flags) {
        Require(key == VK_RCONTROL, "未使用录制虚拟键");
        keyboard.push_back(flags);
        keyTimes.push_back(Qpc());
    }, [](const std::wstring&) { return true; }, [&](const MOUSEINPUT& input) {
        mouse.push_back(input);
        if (input.dwFlags & MOUSEEVENTF_XDOWN) buttonHeld.store(true);
    }, [&] {
        return POINT{left + 100 * ++rounds, top + 100};
    });
    auto wait = [&] {
        for (int i = 0; i < 1000 && engine.Jobs(); ++i) Sleep(2);
        Require(engine.Jobs() == 0, "录制回放未结束");
    };
    engine.Apply(true, profile("once"));
    engine.Input(VK_F8, true);
    engine.Input(VK_F8, false);
    wait();
    Require(keyboard.size() == 2 && keyboard.front() == KEYEVENTF_EXTENDEDKEY && (keyboard.back() & KEYEVENTF_KEYUP),
            "录制键盘回放或右侧修饰键标记错误");
    Require(mouse.size() == 5 && (mouse[0].dwFlags & MOUSEEVENTF_VIRTUALDESK) &&
            (mouse[1].dwFlags & MOUSEEVENTF_XDOWN) && mouse[1].mouseData == XBUTTON2 &&
            (mouse[2].dwFlags & MOUSEEVENTF_WHEEL) && mouse[2].mouseData == static_cast<DWORD>(-120) &&
            (mouse[3].dwFlags & MOUSEEVENTF_HWHEEL) && mouse[3].mouseData == 120 &&
            (mouse[4].dwFlags & MOUSEEVENTF_XUP), "录制移动、侧键或滚轮回放错误");

    keyboard.clear();
    keyTimes.clear();
    mouse.clear();
    recording["loopGapMs"] = 55;
    engine.Apply(true, profile("hold", 3));
    engine.Input(VK_F8, true);
    engine.Input(VK_F8, false);
    wait();
    Require(keyboard.size() == 6 && mouse.size() == 15, "录制宏未按设置完成三轮");
    Require(Milliseconds(keyTimes[2] - keyTimes[1]) >= 54 &&
            Milliseconds(keyTimes[4] - keyTimes[3]) >= 54,
            "录制宏未按设置等待下一轮");
    recording.erase("loopGapMs");

    recording["mouseMode"] = "relative";
    recording["events"][2]["x"] = 25;
    recording["events"][2]["y"] = -10;
    mouse.clear();
    engine.Apply(true, profile("hold", 2));
    engine.Input(VK_F8, true);
    engine.Input(VK_F8, false);
    wait();
    Require(rounds == 2 && mouse.size() == 10 &&
            mouse[0].dx == DesktopCoordinate(left + 100, left, width) &&
            mouse[0].dy == DesktopCoordinate(top + 100, top, height) &&
            mouse[1].dx == DesktopCoordinate(left + 125, left, width) &&
            mouse[1].dy == DesktopCoordinate(top + 90, top, height) &&
            (mouse[1].dwFlags & MOUSEEVENTF_XDOWN) &&
            mouse[5].dx == DesktopCoordinate(left + 200, left, width), "相对轨迹未按每轮起点平移鼠标动作");
    recording = complete;

    recording["events"].erase(recording["events"].begin() + 3, recording["events"].end());
    recording["events"].push_back({{"action","up"},{"key","Ctrl"},{"vk",163},{"at",90100}});
    for (const auto* behavior : {"once", "hold"}) {
        mouse.clear();
        keyboard.clear();
        buttonHeld.store(false);
        engine.Apply(true, profile(behavior, 3));
        engine.Input(VK_F8, true);
        for (int i = 0; i < 500 && !buttonHeld.load(); ++i) Sleep(2);
        Require(buttonHeld.load(), "按下执行未开始录制回放");
        engine.Input(VK_F8, true); // 系统自动重复不算第二次按键。
        for (int i = 0; i < 10; ++i) Sleep(2);
        Require(engine.Jobs() == 1, "长按触发键时自动重复取消了宏");
        engine.Input(VK_F8, false);
        engine.Input(VK_F8, true);
        engine.Input(VK_F8, false);
        wait();
        Require(keyboard.size() == 2 && (keyboard.back() & KEYEVENTF_KEYUP) &&
                mouse.size() == 3 && mouse.back().dwFlags == MOUSEEVENTF_XUP,
                "再次按下触发键未停止并释放键鼠");
    }
    {
        mouse.clear();
        keyboard.clear();
        buttonHeld.store(false);
        auto held = profile("hold", 3);
        held.macros.front().stopOnRelease = true;
        engine.Apply(true, held);
        engine.Input(VK_F8, true);
        for (int i = 0; i < 500 && !buttonHeld.load(); ++i) Sleep(2);
        Require(buttonHeld.load(), "按住触发未开始录制回放");
        engine.Input(VK_F8, false);
        wait();
        Require(keyboard.size() == 2 && (keyboard.back() & KEYEVENTF_KEYUP) &&
                mouse.size() == 3 && mouse.back().dwFlags == MOUSEEVENTF_XUP,
                "松开触发键未中止录制并释放键盘和鼠标侧键");
    }
    for (bool changeDevice : {false, true}) {
        mouse.clear();
        keyboard.clear();
        buttonHeld.store(false);
        engine.Apply(true, profile("hold"));
        engine.Input(VK_F8, true);
        for (int i = 0; i < 500 && !buttonHeld.load(); ++i) Sleep(2);
        Require(buttonHeld.load(), "循环回放未按下鼠标侧键");
        engine.Input(VK_F8, false);
        Sleep(30);
        Require(engine.Jobs() == 1, "松开触发键意外停止录制循环");
        if (changeDevice) {
            recording["mouse"] = false;
            engine.Apply(true, profile("hold"));
        } else {
            engine.Input(VK_F8, true);
            engine.Input(VK_F8, false);
        }
        wait();
        Require(keyboard.size() == 2 && (keyboard.back() & KEYEVENTF_KEYUP) &&
                mouse.size() == 3 && mouse.back().dwFlags == MOUSEEVENTF_XUP,
                "停止或切换回放设备后未原地释放鼠标和键盘");
    }
}
inline void SelfTest(const fs::path& directory,Logger& logger) {
    TestRecording(logger);
    std::mutex mutex;std::vector<std::pair<BYTE,DWORD>> events;
    auto emit=[&](BYTE key,BYTE scan,DWORD flags) { Require(scan!=0,"扫描码为空");std::lock_guard lock(mutex);events.emplace_back(key,flags); };
    auto size=[&] { std::lock_guard lock(mutex);return events.size(); };
    auto wait=[&](Engine& engine) { for(int i=0;i<1000&&engine.Jobs();++i) Sleep(2);Require(engine.Jobs()==0,"执行线程未结束"); };
    {
        std::vector<DWORD> flags;
        std::vector<DWORD> data;
        Engine engine(logger,nullptr,true,
            [&](BYTE key,BYTE,DWORD) { flags.push_back(key); },
            [](const std::wstring&){return true;},
            [&](const MOUSEINPUT& mouse) { flags.push_back(mouse.dwFlags); data.push_back(mouse.mouseData); });
        Json steps = Json::array();
        for (const auto name : {"x","鼠标左键","鼠标右键","鼠标中键","鼠标侧键 1","鼠标侧键 2","滚轮向上","w","滚轮向下"})
            steps.push_back({{"key",name},{"hold",2},{"gap",1}});
        auto profile = ParseProfile(Json{{"macros", Json::array({
            {{"id",1},{"trigger","F6"},{"behavior","once"},{"steps",steps}}
        })}});
        engine.Apply(true,profile);
        engine.Input(VK_F6,true);
        wait(engine);
        Require(flags == std::vector<DWORD>{'X','X',MOUSEEVENTF_LEFTDOWN,MOUSEEVENTF_LEFTUP,
            MOUSEEVENTF_RIGHTDOWN,MOUSEEVENTF_RIGHTUP,MOUSEEVENTF_MIDDLEDOWN,MOUSEEVENTF_MIDDLEUP,
            MOUSEEVENTF_XDOWN,MOUSEEVENTF_XUP,MOUSEEVENTF_XDOWN,MOUSEEVENTF_XUP,
            MOUSEEVENTF_WHEEL,'W','W',MOUSEEVENTF_WHEEL}, "手动键鼠混排顺序或原地点击标志错误");
        Require(data[6]==XBUTTON1 && data[8]==XBUTTON2 && data[10]==WHEEL_DELTA &&
                data[11]==static_cast<DWORD>(-WHEEL_DELTA), "侧键或滚轮方向错误");
        engine.Input(VK_F6,false);
        auto& macro = profile.macros.front();
        macro.steps={{{MouseStepBase},0,0}};
        engine.Apply(true,profile);
        engine.Input(VK_F6,true);
        Sleep(100);
        engine.Disable();
        Require(flags.size()==18 && flags.back()==MOUSEEVENTF_LEFTUP, "停止时未释放手动鼠标末键");
    }
    {
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        engine.EnableWatchdog();
        Macro macro;
        macro.id=1; macro.enabled=true; macro.behavior="hold"; macro.triggerKey=VK_F6;
        macro.steps={{{0x41},60000,0}};
        Profile profile; profile.macros={macro};
        engine.Apply(true,profile);
        engine.Input(VK_F6,true);
        engine.Input(VK_F6,false);
        for (int i=0;i<500 && !size();++i) Sleep(2);
        Require(size()==1,"超时测试未按下首键");
        for (int i=0;i<7;++i) {
            Sleep(500);
            engine.Heartbeat();
            Require(engine.Jobs()==1 && size()==1,"界面正常响应时长按意外停止");
        }
        const auto interrupted = GetTickCount64();
        for (int i=0;i<450 && engine.Jobs();++i) Sleep(10);
        const auto elapsed = GetTickCount64()-interrupted;
        Require(engine.Jobs()==0 && elapsed>=2900 && elapsed<4500,"界面超时未在约三秒内停止");
        Require(size()==2 && (events.back().second & KEYEVENTF_KEYUP),"界面失去响应后未释放长按键");
        Require(!engine.Input(VK_F6,true),"超时期间仍能启动宏");
        engine.Heartbeat();
        Require(engine.Jobs()==0,"恢复响应后意外重启旧宏");
        engine.Input(VK_F6,true);
        for (int i=0;i<500 && size()==2;++i) Sleep(2);
        engine.Disable();
        Require(size()==4 && (events.back().second & KEYEVENTF_KEYUP),"退出时未释放长按键");
    }
    for (const bool wasReleaseTrigger : {false, true}) {
        events.clear();
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        Macro macro;
        macro.id=1; macro.enabled=true; macro.behavior="hold"; macro.triggerKey=VK_F6;
        macro.steps={{{0x41},5,5},{{0x42},0,30}};
        macro.lastStepName="B";
        macro.triggerOnRelease = wasReleaseTrigger;
        Profile profile; profile.macros={macro};
        engine.Apply(true,profile);
        engine.Input(VK_F6,true);
        for (int i=0;i<500 && size()<3;++i) Sleep(2);
        Sleep(80);
        Require(size()==3 && engine.Jobs()==1 && !engine.HasUnlimitedLoop() && engine.HeldLastKeyName()==L"B", "零时长末键状态不正确");
        Require(engine.Input(VK_F6,false), "松开触发键未结束保持末键");
        wait(engine);
        Require(engine.HeldLastKeyName().empty() && size()==4 && events.back().first==0x42 && (events.back().second & KEYEVENTF_KEYUP),
                "停止后未释放零时长末键");
    }
    events.clear();
    Require(Keys(" S + D + I + S ")==std::vector<unsigned>({0x53,0x44,0x49}),"组合键解析错误");
    Require(Key("F24")==VK_F24&&Key("Num9")==VK_NUMPAD9&&Key(";")==0xBA,"特殊键解析错误");
    {
        events.clear();
        KBDLLHOOKSTRUCT key{};
        key.vkCode = VK_RETURN;
        key.scanCode = 0x1c;
        Require(PhysicalKey(key) == VK_RETURN,"主键区 Enter 键位错误");
        key.flags = LLKHF_EXTENDED;
        Require(PhysicalKey(key) == NumpadEnterKey,"小键盘 Enter 键位错误");
        key.vkCode = VK_END;
        key.scanCode = 0x4f;
        Require(PhysicalKey(key) == VK_END,"独立 End 键误认为小键盘");
        key.flags = 0;
        Require(PhysicalKey(key) == VK_NUMPAD1 && Key("1") != Key("Num1"),
                "关闭 Num Lock 后小键盘 1 键位错误");
        Require(KeyMatches(Key("Ctrl"), VK_RCONTROL) && KeyMatches(Key("Win"), VK_RWIN) &&
                !KeyMatches(Key("LCtrl"), VK_RCONTROL) && !KeyMatches(Key("LWin"), VK_RWIN),
                "左右键绑定或旧绑定兼容错误");

        auto profile = ParseProfile(Json{{"macros", Json::array({
            {{"id",1},{"trigger","RCtrl + NumEnter"},{"behavior","latch"},
             {"steps",Json::array({{{"key","NumEnter"},{"hold",5},{"gap",0}}})}}
        })}});
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        engine.Apply(true,profile);
        engine.Input(VK_LCONTROL,true);
        Require(!engine.Input(NumpadEnterKey,true),"左 Ctrl 误触发右 Ctrl 组合");
        engine.Input(NumpadEnterKey,false);
        engine.Input(VK_LCONTROL,false);
        engine.Input(VK_RCONTROL,true);
        Require(!engine.Input(VK_RETURN,true),"主键区 Enter 误触发小键盘组合");
        engine.Input(VK_RETURN,false);
        Require(engine.Input(NumpadEnterKey,true),"右 Ctrl 加小键盘 Enter 未触发");
        for(int i=0;i<500 && !size();++i) Sleep(2);
        Require(size()==1,"小键盘 Enter 未发出");
        engine.Input(VK_RETURN,false);
        Require(engine.Jobs()==1,"松开主键区 Enter 停止了小键盘宏");
        engine.Input(NumpadEnterKey,false);
        wait(engine);
        Require(size()==2 && events.front().first==VK_RETURN &&
                events.front().second==KEYEVENTF_EXTENDEDKEY &&
                events.back().second==(KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP),
                "回放未保留小键盘 Enter 的扩展键标志");
    }
    for (const auto* binding : {"F8", "鼠标右键"}) {
        events.clear();
        Engine engine(logger, nullptr, true, emit, [](const std::wstring&) { return true; });
        Json item{{"id",1},{"trigger",binding},{"behavior","hold"},{"repeatCount",3},{"triggerOnRelease",true},
                  {"steps",Json::array({{{"key","a"},{"hold",5},{"gap",5}}})}};
        engine.Apply(true, ParseProfile(Json{{"macros",Json::array({item})}}));
        auto input = [&](bool down) {
            return std::string(binding) == "F8" ? engine.Input(VK_F8, down)
                : engine.MouseInput(down ? WM_RBUTTONDOWN : WM_RBUTTONUP, {});
        };
        Require(!input(false), "未按下就松开不应触发");
        Require(input(true) && input(true), "未接管按下或重复按下");
        Require(engine.Jobs() == 0 && size() == 0, "松开触发提前执行");
        Require(input(false), "松开未触发");
        wait(engine);
        Require(size() == 2 && !input(false), "松开触发次数错误");
        engine.Disable();
    }
    for(const auto* behavior:{"once","hold","repeat","latch"}) {
        events.clear();Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        Macro macro;macro.id=1;macro.enabled=true;macro.behavior=behavior;macro.triggerKey=VK_F8;macro.steps={{{0x41},5,5}};
        Profile profile;profile.macros={macro};engine.Apply(true,profile);
        auto trigger=std::string(behavior)=="repeat"?0x41:VK_F8;
        Require(!engine.Input(trigger,true,true),"注入事件被递归处理");Require(size()==0,"注入事件触发了宏");
        Require(engine.Input(trigger,true),"触发键未处理");
        for(int i=0;i<500&&size()==0;++i) Sleep(2);
        Require(size()>0,"宏未产生按下事件");
        if(std::string(behavior)=="hold"||std::string(behavior)=="repeat") { for(int i=0;i<500&&size()<4;++i) Sleep(2);Require(size()>=4,"循环没有执行下一轮"); }
        if(std::string(behavior)=="latch") { Sleep(25);Require(size()==1,"保持末键被重复按下或提前释放"); }
        engine.Input(trigger,false);
        if (macro.behavior == "hold") {
            const auto released = size();
            for (int i=0; i<500 && size()<released+4; ++i) Sleep(2);
            Require(size()>=released+4, "松开触发键后没有继续循环");
            engine.Input(trigger,true);
            engine.Input(trigger,false);
        }
        wait(engine);engine.Disable();
        std::lock_guard lock(mutex);Require(events.front().first==0x41&&events.front().second==0,"按下事件错误");
        Require((events.back().second&KEYEVENTF_KEYUP)!=0,"停止后未释放按键");
    }
    events.clear();{
        const auto parse = [](const Json& macro) {
            return ParseProfile(Json{{"macros", Json::array({macro})}});
        };
        Json macro{{"id",1},{"trigger","F8"},{"behavior","hold"},
                   {"steps", Json::array({{{"key","a"},{"hold",5},{"gap",5}},
                                           {{"key","b"},{"hold",5},{"gap",5}}})}};
        Require(parse(macro).macros.front().repeatCount == 0, "旧配置未保留不限次数");
        for (const auto& invalid : Json::array({-1, 10000, 1.5, "2", ULLONG_MAX})) {
            macro["repeatCount"] = invalid;
            bool rejected = false;
            try { parse(macro); } catch (const std::runtime_error&) { rejected = true; }
            Require(rejected, "无效循环次数未拒绝");
        }
        macro["repeatCount"] = 3;
        auto profile = parse(macro);
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        engine.Apply(true,profile);
        engine.Input(VK_F8,true);
        wait(engine);
        Require(size()==12 && events[0].first==0x41 && events[2].first==0x42 &&
                events[8].first==0x41 && events[10].first==0x42, "普通宏未按设置执行三轮完整序列");
        engine.Input(VK_F8,true);
        wait(engine);
        Require(size()==12, "按住触发键的重复事件重启了已达上限的宏");
        engine.Input(VK_F8,false);
        engine.Input(VK_F8,true);
        engine.Input(VK_F8,false);
        wait(engine);
        Require(size()==24, "轻按后未完成指定次数");
        profile.macros.front().repeatCount=0;
        profile.macros.front().steps.front().hold=3000;
        engine.Apply(true,profile);
        engine.Input(VK_F8,true);
        for(int i=0;i<500&&size()==24;++i) Sleep(2);
        Require(size()==25, "无限循环未按下序列首键");
        engine.Input(VK_F8,false);
        Sleep(30);
        Require(size()==25 && engine.Jobs()==1 && engine.HasUnlimitedLoop(), "松开触发键意外结束无限循环");
        engine.SetEnabled(false);
        Require(!engine.HasUnlimitedLoop() && engine.Jobs()==0 && size()==26 && (events.back().second & KEYEVENTF_KEYUP), "关闭宏总开关未释放首键");
    }
    events.clear();{
        Json macro{{"id",1},{"trigger","F8"},{"behavior","hold"},{"stopOnRelease",true},
                   {"steps",Json::array({{{"key","a"},{"hold",3000},{"gap",5}}})}};
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        auto apply = [&] { engine.Apply(true,ParseProfile(Json{{"macros",Json::array({macro})}})); };
        for (int count : {0, 1, 3}) {
            macro["behavior"] = count == 1 ? "once" : "hold";
            macro["repeatCount"] = count;
            apply();
            const auto before = size();
            engine.Input(VK_F8,true);
            for(int i=0;i<500 && size()==before;++i) Sleep(2);
            Require(size()==before+1,"按住触发未启动");
            engine.Input(VK_F8,false);
            wait(engine);
            Require(size()==before+2 && (events.back().second & KEYEVENTF_KEYUP),"松开触发键未中止连招并释放按键");
        }
        macro["steps"][0]["hold"]=5;
        apply();
        engine.Input(VK_F8,true);
        wait(engine);
        engine.Input(VK_F8,true);
        wait(engine);
        Require(size()==12,"一直按住未正确限制三轮或重复按下重启了连招");
        engine.Input(VK_F8,false);
        macro["steps"][0]["hold"]=3000;
        apply();
        engine.Input(VK_F8,true);
        for(int i=0;i<500 && size()==12;++i) Sleep(2);
        macro["stopOnRelease"]=false;
        apply();
        wait(engine);
        Require(size()==14 && (events.back().second & KEYEVENTF_KEYUP),"切换触发方式未释放旧连招");
        engine.Input(VK_F8,false);
    }
    events.clear();{
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        Macro macro;macro.id=1;macro.enabled=true;macro.behavior="latch";macro.triggerKey=VK_F8;macro.steps={{{0x41,0x44},5,5}};
        Profile profile;profile.macros={macro};engine.Apply(true,profile);engine.Input(VK_F8,true);
        for(int i=0;i<500&&size()<2;++i) Sleep(2);engine.Disable();
        Require(size()==4&&events[2].first==0x44&&events[3].first==0x41,"组合按键未反序释放");
    }
    events.clear();{
        std::atomic<bool> foreground{true};
        Engine engine(logger,nullptr,true,emit,[&](const std::wstring&){return foreground.load();});
        Macro macro;macro.id=1;macro.enabled=true;macro.behavior="latch";macro.triggerKey=VK_F8;macro.modifiers={VK_CONTROL};macro.steps={{{0x41},5,5}};
        Profile profile;profile.program=L"测试.exe";profile.macros={macro};engine.Apply(true,profile);
        engine.Input(VK_F8,true);engine.Input(VK_F8,false);Require(size()==0,"缺少修饰键仍被触发");
        engine.Input(VK_CONTROL,true);engine.Input(VK_F8,true);for(int i=0;i<500&&size()<1;++i) Sleep(2);
        engine.Input(VK_CONTROL,false);engine.Input(VK_F8,false);wait(engine);Require(size()==2,"先松开修饰键时末键没有释放");
        engine.Input(VK_CONTROL,true);engine.Input(VK_F8,true);for(int i=0;i<500&&size()<3;++i) Sleep(2);
        foreground=false;engine.Tick();wait(engine);Require(size()==4,"切换生效程序后没有释放");
        foreground=true;engine.Input(VK_F8,false);engine.Input(VK_F8,true);for(int i=0;i<500&&size()<5;++i) Sleep(2);
        engine.Input(VK_SHIFT,true);Require(!engine.Input(VK_F12,true)&&engine.Enabled(),"旧紧急停止组合键仍被拦截");
        engine.Disable();Require(!engine.Enabled()&&size()==6,"关闭宏没有释放末键");
    }
    events.clear();{
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        Macro first;first.id=1;first.behavior="once";first.triggerKey=VK_F8;first.steps={{{0x41},5,5},{{0x43},5,5}};
        auto second=first;second.id=2;second.steps={{{0x44},5,5},{{0x45},5,5}};
        Profile profile;profile.macros={first,second};engine.Apply(true,profile);engine.Input(VK_F8,true);wait(engine);
        Require(size()==8,"同时匹配的两条宏未完整执行");
        Require((events[0].first==0x41&&events[2].first==0x43&&events[4].first==0x44&&events[6].first==0x45)||
                (events[0].first==0x44&&events[2].first==0x45&&events[4].first==0x41&&events[6].first==0x43),"两条宏的序列相互穿插");
    }
    {
        std::atomic<long long> firstRelease{0}, nextPress{0};
        int presses = 0;
        Engine engine(logger,nullptr,true,[&](BYTE,BYTE,DWORD flags) {
            if (flags & KEYEVENTF_KEYUP) {
                if (presses == 1) firstRelease.store(Qpc());
            } else if (++presses == 1) {
                // 模拟一次长于连发周期的发键延迟。
                Sleep(80);
            } else if (presses == 2) {
                nextPress.store(Qpc());
            }
        },[](const std::wstring&) { return true; });
        Macro macro;
        macro.id=1; macro.enabled=true; macro.behavior="repeat";
        macro.steps={{{0x41},10,30}};
        Profile profile;
        profile.macros={macro};
        engine.Apply(true,profile);
        engine.Input(0x41,true);
        for(int i=0;i<500&&!nextPress.load();++i) Sleep(2);
        engine.Input(0x41,false);
        wait(engine);
        Require(nextPress.load()!=0,"延迟后未继续连发");
        Require(Milliseconds(nextPress.load()-firstRelease.load())>=25,
                "连发在调度延迟后吞掉了松开间隔");
    }
    {
        struct ButtonCase { const char* name; UINT down, up; DWORD data, press, release; };
        const ButtonCase buttons[] = {
            {"鼠标左键",WM_LBUTTONDOWN,WM_LBUTTONUP,0,MOUSEEVENTF_LEFTDOWN,MOUSEEVENTF_LEFTUP},
            {"鼠标中键",WM_MBUTTONDOWN,WM_MBUTTONUP,0,MOUSEEVENTF_MIDDLEDOWN,MOUSEEVENTF_MIDDLEUP},
            {"鼠标右键",WM_RBUTTONDOWN,WM_RBUTTONUP,0,MOUSEEVENTF_RIGHTDOWN,MOUSEEVENTF_RIGHTUP},
            {"鼠标侧键 1",WM_XBUTTONDOWN,WM_XBUTTONUP,XBUTTON1,MOUSEEVENTF_XDOWN,MOUSEEVENTF_XUP},
            {"鼠标侧键 2",WM_XBUTTONDOWN,WM_XBUTTONUP,XBUTTON2,MOUSEEVENTF_XDOWN,MOUSEEVENTF_XUP}
        };
        Json steps = Json::array({{{"key","a"}}});
        for (const auto& button : buttons)
            steps.push_back({{"key",button.name},{"hold",3},{"gap",4}});
        auto profile = ParseProfile(Json{{"macros", Json::array({
            {{"id",1},{"behavior","repeat"},{"steps",steps}}
        })}});
        std::vector<MOUSEINPUT> clicks;
        std::atomic<int> count{0};
        std::atomic<bool> matches{true};
        Engine engine(logger,nullptr,true,emit,[&](const std::wstring&){return matches.load();},
            [&](const MOUSEINPUT& packet) { clicks.push_back(packet); ++count; });
        engine.Apply(true,profile);
        const auto initialKeys = size();
        for (const auto& button : buttons) {
            MSLLHOOKSTRUCT data{};
            data.mouseData = button.data << 16;
            data.flags = LLMHF_INJECTED;
            Require(!engine.MouseInput(button.down,data),"连发误接管模拟点击");
            data.flags = 0;
            Require(engine.MouseInput(button.down,data),"鼠标按下未启动单键连发");
            for (int i=0;i<500 && count.load()<4;++i) Sleep(2);
            Require(engine.MouseInput(button.up,data),"鼠标松开未停止连发");
            wait(engine);
            Require(clicks.size()>=4 && clicks.size()%2==0 && size()==initialKeys,"鼠标连发次数或键鼠隔离错误");
            for (size_t i=0;i<clicks.size();++i)
                Require(clicks[i].dwFlags==(i%2 ? button.release : button.press) &&
                        clicks[i].mouseData==button.data,"连发按钮或原地点击标志错误");
            clicks.clear();
            count=0;
        }
        matches=false;
        Require(!engine.MouseInput(WM_LBUTTONDOWN,{}) && !engine.MouseInput(WM_LBUTTONUP,{}),
                "非目标窗口的鼠标点击被拦截");
        matches=true;
        Require(engine.MouseInput(WM_LBUTTONDOWN,{}),"未能重新启动连发");
        profile.macros.front().steps.resize(1);
        engine.Apply(true,profile);
        wait(engine);
        Require(!engine.MouseInput(WM_LBUTTONDOWN,{}),"删除鼠标键后仍拦截点击");
    }
    Backend backend(directory/L"state",logger);int code=0;
    auto state=Json{{"profiles",Json::array({{{"id",1},{"name","兼容配置"},{"program",""},{"macros",Json::array()}}})},{"macroEnabled",false}};
    Require(backend.Request("POST","/api/state",state.dump(),code)["saved"]==true&&code==200,"配置保存失败");
    auto original=backend.Load();backend.Request("POST","/api/state","{bad",code);
    Require(code==400&&backend.Load()==original,"无效配置覆盖了原配置");
    const auto fresh=directory/L"首次运行";
    MigrateProfileFolder(fresh);
    Backend firstRun(fresh,logger);
    const auto defaults=firstRun.Load();
    Require(defaults.at("profiles").size()==1&&defaults.at("profiles").front().at("macros").empty(),
            "首次启动应只有一个空配置");
    firstRun.Save(defaults.dump());
    Backend reopened(fresh,logger);
    Require(reopened.Load()==defaults&&!fs::exists(fresh/ProfileFolder/LegacyBackupFolder)&&
            !fs::exists(fresh/ConfigName),"全新目录启动或重新打开时产生了旧配置");
    const auto portable=directory/L"便携目录 中文 空格";
    AtomicWrite(portable/ConfigName,state.dump(2));
    Require(LoadSoftwareSettings(directory/L"state").at("profileFiles").size()==1,
            "软件设置缺少配置清单");
    const auto separate=directory/L"旧版分文件";
    const auto separateFolder=separate/ProfileFolder;
    const auto oldIndex=Json{{"profileFiles",Json::array({"配置 A.json"})},
                             {"selectedProfile",1},{"macroEnabled",false}};
    const auto oldSettings=Json{{"closeAction","tray"},{"toggleKey",7},{"defaultHold",123},
                                {"defaultGap",9},{"showLoopNotice",false}};
    const auto profileBytes=state.at("profiles").at(0).dump(2);
    AtomicWrite(separateFolder/L"配置 A.json",profileBytes);
    AtomicWrite(separateFolder/IndexName,oldIndex.dump());
    AtomicWrite(separateFolder/SettingsName,oldSettings.dump());
    Backend separateBackend(separate,logger);
    auto mergedState=separateBackend.Load();
    auto expectedSettings=oldSettings;
    expectedSettings.update(oldIndex);
    Require(LoadSoftwareSettings(separate)==expectedSettings&&mergedState.at("defaultHold")==123&&
            mergedState.at("profiles")==state.at("profiles"),"旧索引和设置未完整合并");
    Require(!fs::exists(separateFolder/IndexName)&&
            ReadConfigJson(separateFolder/LegacyBackupFolder/L"旧版配置清单.json")==oldIndex,
            "单独的旧索引没有归档");
    UpdateSoftwareSettings(separate,{{"toggleKey",8}});
    mergedState["selectedMacro"]=nullptr;
    separateBackend.Save(mergedState.dump());
    Require(separateBackend.Load()==mergedState&&!fs::exists(separateFolder/IndexName)&&
            ReadFile(separateFolder/L"配置 A.json")==profileBytes&&
            LoadSoftwareSettings(separate).at("toggleKey")==8,"保存后重新生成索引或改写了未修改的配置");
    AtomicWrite(portable/L"关闭方式.json",R"({"action":"tray"})");
    AtomicWrite(portable/L"宏快捷键.json",R"({"key":6})");
    Backend migrated(portable,logger);
    auto migratedState=state;
    migratedState["defaultHold"]=50;
    migratedState["defaultGap"]=30;
    migratedState["showLoopNotice"]=true;
    Require(migrated.Load()==migratedState,"旧配置拆分失败");
    const auto backup=portable/ProfileFolder/LegacyBackupFolder;
    Require(!fs::exists(portable/ConfigName)&&!fs::exists(portable/L"关闭方式.json")&&
            !fs::exists(portable/L"宏快捷键.json"),"首次迁移后仍有外层旧配置");
    Require(ReadConfigJson(backup/ConfigName)==state,"旧合并配置未完整归档");
    auto secondLegacy=state;
    secondLegacy["selectedProfile"]=1;
    AtomicWrite(portable/ConfigName,secondLegacy.dump());
    Require(migrated.Load()==migratedState&&!fs::exists(portable/ConfigName),"残留旧配置影响现用配置");
    Require(ReadConfigJson(backup/L"按键助手配置-2.json")==secondLegacy,"同名备份未独立归档");
    auto settings=LoadSoftwareSettings(portable);
    Require(settings.at("closeAction")=="tray"&&settings.at("toggleKey")==6,"旧软件设置迁移失败");
    auto split=migratedState;
    split["showLoopNotice"]=false;
    split["profiles"].push_back(state["profiles"][0]);
    split["profiles"][1]["id"]=2;
    for(auto& item:split["profiles"]) item["name"]="同名/测试?";
    migrated.Save(split.dump());
    auto before=ReadProfiles(portable);
    Require(before.files.size()==2&&before.state.at("profiles")==split.at("profiles"),"同名配置未独立保存");
    split["profiles"][1]["name"]="改名";
    migrated.Save(split.dump());
    auto after=ReadProfiles(portable);
    Require(after.files.at(1)==before.files.at(1)&&after.state.at("profiles")==split.at("profiles"),"改名影响其他配置");
    Require(!fs::exists(portable/ProfileFolder/before.files.at(2)),"旧名称文件未清理");
    split["profiles"].erase(1);
    migrated.Save(split.dump());
    Require(migrated.Load()==split&&!fs::exists(portable/ProfileFolder/after.files.at(2)),"删除配置失败");
    Require(ReadConfigJson(backup/ConfigName)==state,"旧配置被覆盖");
    const auto damaged=portable/ProfileFolder/after.files.at(1);
    AtomicWrite(damaged,"{bad");
    migrated.Request("POST","/api/state",state.dump(),code);
    Require(code==400&&ReadFile(damaged)=="{bad","损坏配置被覆盖");
    Require(backend.Request("GET","/api/windows","",code)["windows"].is_array(),"程序列表无效");
    AtomicWrite(directory/L"C++自检.json",Json{{"result","通过"},{"modes",4},{"recursiveInputIgnored",true},{"releaseOnStop",true},{"configuration",true},{"recordingPlayback",true},{"realKeysSent",false}}.dump(2));
}
}
