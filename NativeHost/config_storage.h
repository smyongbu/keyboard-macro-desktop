#pragma once
#include "common.h"
namespace km {
inline constexpr auto ConfigName=L"按键助手配置.json";
inline constexpr auto ProfileFolder=L"按键助手配置";
inline constexpr auto IndexName=L"配置索引.json";
inline constexpr auto SettingsName=L"软件设置.json";
inline fs::path ExecutableDirectory() {
    std::vector<wchar_t> path(32768);
    auto length=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if(!length||length>=path.size()) throw std::runtime_error("无法定位程序目录");
    return fs::path(std::wstring(path.data(),length)).parent_path();
}
inline Json ReadConfigJson(const fs::path& path) {
    if(fs::file_size(path)>1024*1024) throw std::runtime_error("配置文件过大");
    return Json::parse(ReadFile(path));
}

inline void ValidateProfiles(const Json& state) {
    const auto& profiles=state.at("profiles");
    if(!profiles.is_array()||profiles.empty()) throw std::runtime_error("配置格式无效");
    std::set<int> ids;
    for(const auto& profile:profiles) {
        const auto& id=profile.at("id");
        if(!id.is_number_integer()||id.get<double>()<0||id.get<double>()>INT_MAX||
           !ids.insert(id.get<int>()).second) throw std::runtime_error("配置编号无效或重复");
        if(!profile.at("macros").is_array()) throw std::runtime_error("宏列表格式无效");
        ParseProfile(profile);
    }
}

inline std::wstring ProfileStem(const Json& profile) {
    auto name=Wide(profile.value("name",""));
    if(name.size()>48) {
        name.resize(48);
        if(IS_HIGH_SURROGATE(name.back())) name.pop_back();
    }
    for(auto& c:name) {
        if(c<32||wcschr(L"<>:\"/\\|?*",c)) c=L'_';
    }
    while(!name.empty()&&(name.back()==L'.'||name.back()==L' ')) name.pop_back();
    if(name.empty()) name=L"未命名配置";
    auto device=name.substr(0,name.find(L'.'));
    std::transform(device.begin(),device.end(),device.begin(),towupper);
    if(device==L"CON"||device==L"PRN"||device==L"AUX"||device==L"NUL"||
       (device.size()==4&&(device.compare(0,3,L"COM")==0||device.compare(0,3,L"LPT")==0)))
        name=L"_"+name;
    return name;
}

inline constexpr const char* SoftwareStateKeys[]={"defaultHold","defaultGap","showLoopNotice"};

inline Json LoadSoftwareSettings(const fs::path& root) {
    const auto path=root/ProfileFolder/SettingsName;
    if(fs::exists(path)) {
        auto settings=ReadConfigJson(path);
        if(!settings.is_object()) throw std::runtime_error("软件设置格式无效");
        if (!settings.contains("showLoopNotice")) settings["showLoopNotice"] = true;
        return settings;
    }
    Json settings={{"closeAction","ask"},{"toggleKey",8},{"defaultHold",50},{"defaultGap",30},{"showLoopNotice",true}};
    const auto copy=[&](const Json& old,const char* from,const char* to) {
        if(old.contains(from)) settings[to]=old.at(from);
    };
    if(fs::exists(root/L"关闭方式.json"))
        copy(ReadConfigJson(root/L"关闭方式.json"),"action","closeAction");
    if(fs::exists(root/L"宏快捷键.json"))
        copy(ReadConfigJson(root/L"宏快捷键.json"),"key","toggleKey");
    const auto index=root/ProfileFolder/IndexName;
    const auto source=fs::exists(index)?index:root/ConfigName;
    if(fs::exists(source)) {
        const auto old=ReadConfigJson(source);
        for(const auto* key:SoftwareStateKeys) copy(old,key,key);
    }
    AtomicWrite(path,settings.dump(2));
    return settings;
}

inline void UpdateSoftwareSettings(const fs::path& root,const Json& changes) {
    auto settings=LoadSoftwareSettings(root);
    const auto previous=settings;
    settings.update(changes);
    if(settings!=previous) AtomicWrite(root/ProfileFolder/SettingsName,settings.dump(2));
}

struct ProfileSnapshot {
    Json state=nullptr;
    std::map<int,std::wstring> files;
};

inline ProfileSnapshot ReadProfiles(const fs::path& root,bool legacy=false) {
    ProfileSnapshot snapshot;
    const auto folder=root/(legacy?L"配置":ProfileFolder);
    const auto index=(legacy?root:folder)/IndexName;
    const auto settings=folder/SettingsName;
    Json metadata;
    if(!legacy&&fs::exists(settings)) metadata=ReadConfigJson(settings);
    if(!metadata.contains("profileFiles")) {
        if(!fs::exists(index)) return snapshot;
        metadata=ReadConfigJson(index);
    }
    auto& state=snapshot.state;
    state=std::move(metadata);
    const auto files=state.at("profileFiles");
    if(!files.is_array()) throw std::runtime_error("配置索引格式无效");
    state.erase("profileFiles");
    state.erase("closeAction");
    state.erase("toggleKey");
    for(const auto* key:SoftwareStateKeys) state.erase(key);
    state["profiles"]=Json::array();
    size_t total=0;
    for(const auto& entry:files) {
        const auto filename=Wide(entry.get<std::string>());
        if(filename.empty()||filename==SettingsName||filename==IndexName||
           filename.find_first_of(L"/\\:")!=std::wstring::npos||
           filename.find(L'\0')!=std::wstring::npos||fs::path(filename).extension()!=L".json")
            throw std::runtime_error("配置文件名无效");
        auto profile=ReadConfigJson(folder/filename);
        total+=profile.dump().size();
        if(total>1024*1024) throw std::runtime_error("配置总大小超限");
        snapshot.files.emplace(profile.at("id").get<int>(),filename);
        state["profiles"].push_back(std::move(profile));
    }
    ValidateProfiles(state);
    return snapshot;
}

// 先写变更的配置，最后替换索引。写入中断时，旧索引指向的文件仍然完整。
inline void WriteProfiles(const fs::path& root,const Json& state,const ProfileSnapshot& previous,bool renameLegacy=false) {
    ValidateProfiles(state);
    const auto settings=LoadSoftwareSettings(root);
    auto metadata=settings;
    for(const auto& [key,value]:state.items()) {
        if(key!="profiles"&&key!="closeAction"&&key!="toggleKey") metadata[key]=value;
    }
    metadata["profileFiles"]=Json::array();
    auto& files=metadata["profileFiles"];
    const auto folder=root/ProfileFolder;
    std::map<int,const Json*> oldProfiles;
    if(!previous.state.is_null()) {
        for(const auto& item:previous.state.at("profiles")) oldProfiles[item.at("id").get<int>()]=&item;
    }
    std::vector<fs::path> created;
    auto obsolete=previous.files;
    try {
        for(const auto& item:state.at("profiles")) {
            const auto id=item.at("id").get<int>();
            const auto old=oldProfiles.find(id);
            const auto stem=ProfileStem(item);
            if(!renameLegacy&&old!=oldProfiles.end()&&ProfileStem(*old->second)==stem) {
                const auto& filename=previous.files.at(id);
                if(*old->second!=item) {
                    auto content=item.dump(2);
                    if(content.size()>1024*1024) content=item.dump();
                    AtomicWrite(folder/filename,content);
                }
                files.push_back(Utf8(filename));
                obsolete.erase(id);
                continue;
            }
            auto filename=stem+L".json";
            for(int suffix=2;filename==IndexName||filename==SettingsName||fs::exists(folder/filename);++suffix)
                filename=stem+L"-"+std::to_wstring(suffix)+L".json";
            created.push_back(folder/filename);
            auto content=item.dump(2);
            if(content.size()>1024*1024) content=item.dump();
            AtomicWrite(created.back(),content);
            files.push_back(Utf8(filename));
        }
        if(metadata!=settings) {
            const auto content=metadata.dump(2);
            if(content.size()>1024*1024) throw std::runtime_error("软件设置过大");
            AtomicWrite(folder/SettingsName,content);
        }
    } catch(...) {
        for(const auto& path:created) DeleteFileW(path.c_str());
        throw;
    }
    for(const auto& entry:obsolete) DeleteFileW((folder/entry.second).c_str());
}

// 1.2.22 的索引在外层，配置文件在「配置」目录。
inline void MigrateProfileFolder(const fs::path& root) {
    const auto target=root/ProfileFolder;
    if(!fs::exists(target)&&fs::exists(root/IndexName)) {
        ReadProfiles(root,true);
        const auto previous=root/L"配置";
        AtomicWrite(previous/IndexName,ReadFile(root/IndexName));
        fs::rename(previous,target);
    }
}

inline bool HasOldNumberedProfiles(const fs::path& root) {
    const auto outer=root/IndexName;
    const auto inner=root/ProfileFolder/IndexName;
    return fs::exists(outer)&&fs::exists(inner)&&
        ReadConfigJson(outer).at("profileFiles")==ReadConfigJson(inner).at("profileFiles");
}

inline constexpr auto LegacyBackupFolder=L"旧版备份";

// 统一设置写入后再归档旧文件，失败时下次读取可以重试。
inline void ArchiveLegacyConfig(const fs::path& root) {
    const auto folder=root/ProfileFolder;
    const auto backup=folder/LegacyBackupFolder;
    const fs::path sources[]={folder/IndexName,root/IndexName,root/ConfigName,
                             root/L"关闭方式.json",root/L"宏快捷键.json"};
    for(const auto& source:sources) {
        if(!fs::exists(source)) continue;
        fs::create_directories(backup);
        const auto name=source.filename()==IndexName?fs::path(L"旧版配置清单.json"):source.filename();
        auto target=backup/name;
        for(int suffix=2;fs::exists(target);++suffix)
            target=backup/(name.stem().wstring()+L"-"+std::to_wstring(suffix)+name.extension().wstring());
        fs::rename(source,target);
    }
}
}
