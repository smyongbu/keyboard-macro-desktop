#pragma once
#include "backend.h"
namespace km {
inline void Require(bool condition,const char* message) { if(!condition) throw std::runtime_error(message); }
inline void SelfTest(const fs::path& directory,Logger& logger) {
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
    events.clear();{
        Engine engine(logger,nullptr,true,emit,[](const std::wstring&){return true;});
        int wakes=0;
        engine.OnQueuedTrigger([&] { ++wakes; return true; });
        Macro macro;macro.id=1;macro.behavior="latch";macro.triggerKey=VK_F8;macro.steps={{{0x41},5,5}};
        Profile profile;profile.macros={macro};
        engine.Apply(true,profile,InputMethod::KeybdEvent,TriggerDispatch::Queued);
        Require(engine.Input(VK_F8,true)&&engine.Jobs()==0&&wakes==1,"触发未交给队列");
        engine.Input(VK_F8,false);
        engine.DrainTriggers();
        Require(engine.Jobs()==0&&size()==0,"已松开的触发仍然启动");
        engine.Input(VK_F8,true);
        engine.DrainTriggers();
        for(int i=0;i<500&&size()==0;++i) Sleep(2);
        Require(size()==1,"队列未启动保持末键");
        engine.Input(VK_F8,false);
        Require(engine.Jobs()==1,"松开动作未交给队列");
        engine.DrainTriggers();
        wait(engine);
        Require(size()==2&&(events.back().second&KEYEVENTF_KEYUP),"队列未释放保持键");
        engine.Input(VK_F8,true);
        engine.Disable();
        engine.SetEnabled(true);
        engine.DrainTriggers();
        Require(engine.Jobs()==0&&size()==2,"禁用前留下的触发在重新启用后执行");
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
    AtomicWrite(directory/L"C++自检.json",Json{{"result","通过"},{"modes",4},{"recursiveInputIgnored",true},{"releaseOnStop",true},{"configuration",true},{"queuedTrigger",true},{"realKeysSent",false}}.dump(2));
}
}
