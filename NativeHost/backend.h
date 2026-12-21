#pragma once
#include "engine.h"
#include "config_storage.h"

namespace km {
inline std::wstring DisplayName(const std::wstring& path) {
    DWORD ignored=0, size=GetFileVersionInfoSizeW(path.c_str(),&ignored);
    if(size) {
        std::vector<BYTE> data(size);
        if(GetFileVersionInfoW(path.c_str(),0,size,data.data())) {
            struct Translation { WORD language,codepage; };
            Translation* languages=nullptr; UINT bytes=0;
            if(VerQueryValueW(data.data(),L"\\VarFileInfo\\Translation",reinterpret_cast<void**>(&languages),&bytes)) {
                for(UINT i=0;i<bytes/sizeof(Translation);++i) for(const auto* field:{L"FileDescription",L"ProductName"}) {
                    wchar_t query[128]; swprintf_s(query,L"\\StringFileInfo\\%04x%04x\\%s",languages[i].language,languages[i].codepage,field);
                    wchar_t* value=nullptr; UINT length=0;
                    if(VerQueryValueW(data.data(),query,reinterpret_cast<void**>(&value),&length) && length>1) return value;
                }
            }
        }
    }
    return fs::path(path).stem().wstring();
}
inline Json VisibleWindows() {
    struct Collection { Json result=Json::array(); std::set<std::wstring> seen; std::map<DWORD, std::wstring> names; bool snapshotTaken = false; } collection;
    EnumWindows([](HWND window,LPARAM param)->BOOL {
        auto& output=*reinterpret_cast<Collection*>(param);
        if(!IsWindowVisible(window)||GetWindow(window,GW_OWNER)||GetWindowTextLengthW(window)<=0) return TRUE;
        DWORD pid=0; GetWindowThreadProcessId(window,&pid);
        const auto path = ProcessImagePath(pid);
        std::wstring executable, name;
        if (!path.empty()) {
            executable = fs::path(path).filename().wstring();
            name = DisplayName(path);
        } else {
            if (!output.snapshotTaken) {
                output.names = ProcessExecutableNames();
                output.snapshotTaken = true;
            }
            const auto found = output.names.find(pid);
            if (found == output.names.end()) return TRUE;
            executable = found->second;
            wchar_t title[512]{};
            GetWindowTextW(window, title, ARRAYSIZE(title));
            name = *title ? title : executable;
        }
        auto folded = executable;
        std::transform(folded.begin(),folded.end(),folded.begin(),towlower);
        if(!output.seen.insert(folded).second) return TRUE;
        try { output.result.push_back({{"name",Utf8(name)},{"executable",Utf8(executable)},{"pid",pid}}); }
        catch(...) { return TRUE; }
        return TRUE;
    },reinterpret_cast<LPARAM>(&collection));
    std::sort(collection.result.begin(),collection.result.end(),[](const Json& a,const Json& b) { return a["name"].get<std::string>()<b["name"].get<std::string>(); });
    return collection.result;
}
class Backend {
    fs::path root;
    Logger& logger;
    std::mutex storageMutex;
public:
    Backend(fs::path data,Logger& log):root(std::move(data)),logger(log) {}
    Json Load() {
        std::lock_guard lock(storageMutex);
        auto snapshot=ReadProfiles(root);
        const auto settings=LoadSoftwareSettings(root);
        auto state=snapshot.state;
        const bool hasSavedProfiles=!state.is_null()||fs::exists(root/ConfigName);
        if(state.is_null()) {
            if(hasSavedProfiles) state=ReadConfigJson(root/ConfigName);
            else state={{"profiles",Json::array({{{"id",1},{"name","默认配置"},{"program",""},{"macros",Json::array()}}})}};
        }
        for(const auto* key:SoftwareStateKeys) state[key]=settings.at(key);
        if(hasSavedProfiles) {
            if(!settings.contains("profileFiles")) WriteProfiles(root,state,snapshot,HasOldNumberedProfiles(root));
            try {
                ArchiveLegacyConfig(root);
            } catch(const std::exception& error) {
                logger.Write(true,std::string("旧配置归档失败：")+error.what());
            }
        }
        return state;
    }
    void Save(const std::string& content) {
        std::lock_guard lock(storageMutex);
        if(content.empty()||content.size()>1024*1024) throw std::runtime_error("配置大小无效");
        auto state=Json::parse(content);
        auto snapshot=ReadProfiles(root);
        WriteProfiles(root,state,snapshot);
    }
    Json Request(const std::string& method,const std::string& path,const std::string& body,int& code) {
        try {
            code=200;
            if(method=="GET"&&path=="/api/state") return {{"state",Load()}};
            if(method=="POST"&&path=="/api/state") { Save(body); return {{"saved",true}}; }
            if(method=="GET"&&path=="/api/windows") return {{"windows",VisibleWindows()}};
            code=404; return {{"error","接口不存在。"}};
        } catch(const std::exception& error) {
            code=method=="POST"?400:500;
            logger.Write(true,std::string("本地接口失败：")+error.what());
            return {{"error",method=="POST"?"无法保存本地配置。":"无法读取本地数据。"}};
        }
    }
};
}
