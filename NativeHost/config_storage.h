#pragma once
#include "common.h"
namespace km {
inline constexpr auto ConfigName=L"按键助手配置.json";
inline fs::path ExecutableDirectory() {
    std::vector<wchar_t> path(32768);
    auto length=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if(!length||length>=path.size()) throw std::runtime_error("无法定位程序目录");
    return fs::path(std::wstring(path.data(),length)).parent_path();
}
inline bool MigrateConfig(const fs::path& directory,const fs::path& legacy) {
    auto target=directory/ConfigName;
    if(fs::exists(target)||!fs::exists(legacy)) return false;
    if(fs::file_size(legacy)>1024*1024) throw std::runtime_error("旧配置文件过大，原文件已保留");
    auto content=ReadFile(legacy);auto state=Json::parse(content);
    if(!state.is_object()||!state.contains("profiles")||!state["profiles"].is_array()||state["profiles"].empty())
        throw std::runtime_error("旧配置格式无效，原文件已保留");
    fs::create_directories(directory);
    // 不覆盖已经存在的便携配置；保留旧文件供用户核对和回退。
    auto temporary=target;temporary+=L".migration-"+std::to_wstring(GetCurrentProcessId());
    if(!CopyFileW(legacy.c_str(),temporary.c_str(),FALSE)) {
        throw std::runtime_error("无法复制旧配置，请将程序放在允许写入的文件夹；原配置已保留");
    }
    if(ReadFile(temporary)!=content) { DeleteFileW(temporary.c_str());throw std::runtime_error("配置迁移校验失败，原配置已保留"); }
    if(!MoveFileExW(temporary.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH)) {
        auto error=GetLastError();DeleteFileW(temporary.c_str());
        if(error==ERROR_FILE_EXISTS||error==ERROR_ALREADY_EXISTS) return false;
        throw std::runtime_error("无法保存同目录配置，请检查文件夹写入权限；原配置已保留");
    }
    return true;
}
}
