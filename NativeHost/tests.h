#pragma once
#include "backend.h"
namespace km {
inline void Require(bool condition,const char* message) { if(!condition) throw std::runtime_error(message); }
inline void TestRecording(Logger& logger) {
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
    Require(profile("hold", 2).macros.front().loopGapMs == 0, "已有录制应默认不增加循环间隔");
    Require(DesktopCoordinate(-1920, -1920, 3840) < 20 && DesktopCoordinate(1919, -1920, 3840) > 65515,
            "多显示器坐标映射错误");
    recording["mouse"] = false;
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
    for (bool changeDevice : {false, true}) {
        mouse.clear();
        keyboard.clear();
        buttonHeld.store(false);
        engine.Apply(true, profile("hold"));
        engine.Input(VK_F8, true);
        for (int i = 0; i < 500 && !buttonHeld.load(); ++i) Sleep(2);
        Require(buttonHeld.load(), "按住回放未按下鼠标侧键");
        if (changeDevice) {
            recording["mouse"] = false;
            engine.Apply(true, profile("hold"));
        } else engine.Input(VK_F8, false);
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
    Require(Keys(" S + D + I + S ")==std::vector<unsigned>({0x53,0x44,0x49}),"组合键解析错误");
    Require(Key("F24")==VK_F24&&Key("Num9")==VK_NUMPAD9&&Key(";")==0xBA,"特殊键解析错误");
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
        engine.Input(trigger,false);wait(engine);engine.Disable();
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
        Require(size()==25, "提前松手测试未按下序列首键");
        engine.Input(VK_F8,false);
        wait(engine);
        Require(size()==26 && (events.back().second & KEYEVENTF_KEYUP), "提前松手后未立即释放首键");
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
    Backend backend(directory/L"state",logger);int code=0;
    auto state=Json{{"profiles",Json::array({{{"id",1},{"name","兼容配置"},{"program",""},{"macros",Json::array()}}})},{"macroEnabled",false}};
    Require(backend.Request("POST","/api/state",state.dump(),code)["saved"]==true&&code==200,"配置保存失败");
    auto original=backend.Load();backend.Request("POST","/api/state","{bad",code);
    Require(code==400&&backend.Load()==original,"无效配置覆盖了原配置");
    auto legacy=directory/L"旧数据"/L"配置.json",portable=directory/L"便携目录 中文 空格";
    AtomicWrite(legacy,state.dump(2));
    Require(MigrateConfig(portable,legacy),"旧配置没有迁移");
    Require(ReadFile(portable/ConfigName)==ReadFile(legacy),"迁移后配置不一致");
    AtomicWrite(legacy,"{bad");
    Require(!MigrateConfig(portable,legacy)&&Json::parse(ReadFile(portable/ConfigName))==state,"覆盖了已有便携配置");
    bool rejected=false;try { MigrateConfig(directory/L"坏配置目标",legacy); } catch(...) { rejected=true; }
    Require(rejected&&!fs::exists(directory/L"坏配置目标"/ConfigName),"损坏旧配置没有被拒绝");
    Require(!MigrateConfig(directory/L"首次运行",directory/L"不存在.json"),"无旧配置时错误迁移");
    Require(fs::exists(directory/L"state"/ConfigName),"配置文件名不正确");
    Require(backend.Request("GET","/api/windows","",code)["windows"].is_array(),"程序列表无效");
    AtomicWrite(directory/L"C++自检.json",Json{{"result","通过"},{"modes",4},{"recursiveInputIgnored",true},{"releaseOnStop",true},{"configuration",true},{"recordingPlayback",true},{"realKeysSent",false}}.dump(2));
}
}
