#pragma once
#include "engine.h"
#include <psapi.h>
namespace km {
class Diagnostics {
    fs::path directory;
    Logger& logger;
    Metrics& metrics;
    Json samples=Json::array(),marks=Json::array();
    std::map<std::pair<DWORD,unsigned long long>,std::pair<unsigned long long,long long>> previous;
    long long started=Qpc();
    bool finished=false;
    std::string phase="未标记";
    static unsigned long long Number(FILETIME value) { return (static_cast<unsigned long long>(value.dwHighDateTime)<<32)|value.dwLowDateTime; }
public:
    Diagnostics(fs::path root,Logger& log,Metrics& data):directory(std::move(root)/L"性能检测"/std::to_wstring(GetTickCount64())),logger(log),metrics(data) { fs::create_directories(directory);logger.Write(false,"性能采样开始，最长五分钟，不采集游戏帧率"); }
    void Mark(const std::string& name) { phase=name;marks.push_back({{"时间",Timestamp()},{"阶段",name}}); }
    void Sample() {
        if(finished) return;
        Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
        std::map<DWORD,PROCESSENTRY32W> processes;PROCESSENTRY32W item{};item.dwSize=sizeof(item);
        if(Process32FirstW(snapshot,&item)) do { processes[item.th32ProcessID]=item; } while(Process32NextW(snapshot,&item));
        Json list=Json::array();
        for(const auto& [pid,entry]:processes) {
            DWORD ancestor=pid;std::set<DWORD> seen;
            while(ancestor!=GetCurrentProcessId()&&processes.count(ancestor)&&seen.insert(ancestor).second) ancestor=processes.at(ancestor).th32ParentProcessID;
            bool family=ancestor==GetCurrentProcessId();
            if(!family&&Lower(Utf8(entry.szExeFile)).rfind("dnf",0)!=0) continue;
            Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_VM_READ,FALSE,pid));
            if(!process.value) { list.push_back({{"pid",pid},{"名称",Utf8(entry.szExeFile)},{"读取失败",true}});continue; }
            FILETIME creation,exit,kernel,user;
            if(!GetProcessTimes(process,&creation,&exit,&kernel,&user)) continue;
            auto ticks=Number(kernel)+Number(user);auto now=Qpc();auto identity=std::make_pair(pid,Number(creation));
            Json cpu=nullptr;auto old=previous.find(identity);
            if(old!=previous.end()&&now>old->second.second) cpu=(ticks-old->second.first)/10000.0/Milliseconds(now-old->second.second)*100.0;
            previous[identity]={ticks,now};
            PROCESS_MEMORY_COUNTERS_EX memory{};memory.cb=sizeof(memory);
            bool read=GetProcessMemoryInfo(process,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory))!=FALSE;
            list.push_back({{"pid",pid},{"名称",Utf8(entry.szExeFile)},{"助手进程",family},{"单核CPU百分比",cpu},{"私有字节",read?Json(memory.PrivateUsage):Json(nullptr)},{"工作集字节",read?Json(memory.WorkingSetSize):Json(nullptr)}});
        }
        Json row={{"时间",Timestamp()},{"阶段",phase},{"已启用",metrics.enabled.load()!=0},{"执行线程",metrics.workers.load()},
            {"进程",list},{"输入回调",metrics.hook.Take()},{"发键调用",metrics.send.Take()},{"调度迟到",metrics.schedule.Take()},{"序列排队",metrics.sequenceWait.Take()},{"界面心跳",metrics.uiDelay.Take()}};
        samples.push_back(row);
        std::ofstream stream(directory/L"采样.jsonl",std::ios::binary|std::ios::app);stream<<row.dump()<<"\n";
        if(!stream) throw std::runtime_error("性能采样日志写入失败");
        if(Milliseconds(Qpc()-started)>=300000) Finish();
    }
    void Finish() {
        if(finished) return;finished=true;
        AtomicWrite(directory/L"报告.json",Json{{"采样",samples},{"阶段标记",marks},{"限制","区间CPU可能漏过尖峰；工作集可能重复共享页面；未读取游戏帧率，不能单独判断掉帧原因。"}}.dump(2));
        std::ostringstream csv;csv<<"时间,阶段,已启用,执行线程\n";
        for(const auto& row:samples) csv<<row["时间"].get<std::string>()<<","<<row["阶段"].get<std::string>()<<","<<row["已启用"]<<","<<row["执行线程"]<<"\n";
        AtomicWrite(directory/L"采样数据.csv",csv.str());
        AtomicWrite(directory/L"性能报告.txt","按键助手 C++ 性能检测\n采样次数："+std::to_string(samples.size())+"\n完整进程CPU、内存及内部耗时见同目录报告.json。\nCtrl+Shift+F6/F7/F8 标记关闭宏、空打、命中，F9 结束采样。\n没有采集游戏帧率，不能据此宣称解决游戏掉帧。\n");
        logger.Write(false,"性能检测已结束，报告已保存");
    }
    ~Diagnostics() { try { Finish(); } catch(const std::exception& e) { logger.Write(true,e.what()); } }
};
}
