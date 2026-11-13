#pragma once
#include "common.h"
#include <WebView2.h>
#include <commctrl.h>
#include <oleacc.h>
#pragma comment(linker,"\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace km {
inline constexpr wchar_t WebViewDownloadUrl[]=L"https://developer.microsoft.com/en-us/microsoft-edge/webview2/#download-section";
struct WebViewState { bool available=false;HRESULT result=E_FAIL;std::wstring version; };
inline WebViewState DetectWebView() {
    LPWSTR version=nullptr;auto result=GetAvailableCoreWebView2BrowserVersionString(nullptr,&version);
    WebViewState state{SUCCEEDED(result)&&version&&*version,result,version?version:L""};CoTaskMemFree(version);return state;
}
inline bool OpenWebViewDownload() {
    auto result=ShellExecuteW(nullptr,L"open",WebViewDownloadUrl,nullptr,nullptr,SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result)>32;
}
inline std::wstring WebViewGuideAccessibleText(HWND dialog) {
    Microsoft::WRL::ComPtr<IAccessible> root;
    if(FAILED(AccessibleObjectFromWindow(dialog,static_cast<DWORD>(OBJID_CLIENT),__uuidof(IAccessible),reinterpret_cast<void**>(root.GetAddressOf())))) return {};
    std::wstring text;
    std::function<void(IAccessible*,int)> visit=[&](IAccessible* object,int depth) {
        if(depth>10) return;
        VARIANT self{};self.vt=VT_I4;self.lVal=CHILDID_SELF;BSTR name=nullptr;
        if(SUCCEEDED(object->get_accName(self,&name))&&name) { text+=name;text+=L"\n";SysFreeString(name); }
        long count=0;object->get_accChildCount(&count);count=std::min(count,256L);if(count<=0) return;
        std::vector<VARIANT> children(static_cast<size_t>(count));long obtained=0;
        if(FAILED(AccessibleChildren(object,0,count,children.data(),&obtained))) return;
        for(long i=0;i<obtained;++i) {
            auto& child=children[i];
            if(child.vt==VT_DISPATCH&&child.pdispVal) { Microsoft::WRL::ComPtr<IAccessible> accessible;if(SUCCEEDED(child.pdispVal->QueryInterface(IID_PPV_ARGS(&accessible)))) visit(accessible.Get(),depth+1); }
            else if(child.vt==VT_I4) { name=nullptr;if(SUCCEEDED(object->get_accName(child,&name))&&name) { text+=name;text+=L"\n";SysFreeString(name); } }
            VariantClear(&child);
        }
    };
    visit(root.Get(),0);return text;
}
inline int WebViewGuide(const std::function<bool()>& open,bool inspect=false,Json* receipt=nullptr) {
    struct Context { const std::function<bool()>* open;bool inspect;Json* receipt;int stage=0; } context{&open,inspect,receipt};
    const TASKDIALOG_BUTTON buttons[]={{100,L"打开微软下载页"},{101,L"重新检测"},{IDCANCEL,L"退出"}};
    TASKDIALOGCONFIG config{};config.cbSize=sizeof(config);config.hInstance=GetModuleHandleW(nullptr);
    config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_SIZE_TO_CONTENT|(inspect?TDF_CALLBACK_TIMER:0);
    config.pszWindowTitle=L"按键助手";config.pszMainIcon=TD_INFORMATION_ICON;
    config.pszMainInstruction=L"需要安装 WebView2";
    config.pszContent=L"未找到可用的微软 WebView2 运行环境，暂时无法显示软件界面。\n\n请打开微软官方下载页，选择 Evergreen Bootstrapper（联网安装器）并完成安装。\n\n安装完成后回到此窗口，点击“重新检测”，即可继续启动。";
    config.cButtons=ARRAYSIZE(buttons);config.pButtons=buttons;config.nDefaultButton=100;
    config.lpCallbackData=reinterpret_cast<LONG_PTR>(&context);
    config.pfCallback=[](HWND dialog,UINT notification,WPARAM button,LPARAM,LONG_PTR value)->HRESULT {
        auto& data=*reinterpret_cast<Context*>(value);
        if(notification==TDN_TIMER&&data.inspect&&data.stage==0) {
            auto text=WebViewGuideAccessibleText(dialog);
            Json result=Json::object();
            for(auto item:std::vector<std::pair<int,std::wstring>>{{100,L"打开微软下载页"},{101,L"重新检测"},{IDCANCEL,L"退出"}}) {
                result[std::to_string(item.first)]=text.find(item.second)!=std::wstring::npos;
            }
            if(data.receipt) *data.receipt=result;
            data.stage=1;
            PostMessageW(dialog,TDM_CLICK_BUTTON,100,0);
        }
        if(notification==TDN_TIMER&&data.inspect&&data.stage==2) {
            auto text=WebViewGuideAccessibleText(dialog);
            if(data.receipt) (*data.receipt)["manual_url_visible_on_browser_failure"]=text.find(WebViewDownloadUrl)!=std::wstring::npos;
            data.stage=3;PostMessageW(dialog,TDM_CLICK_BUTTON,IDCANCEL,0);
        }
        if(notification==TDN_BUTTON_CLICKED&&button==100) {
            bool opened=(*data.open)();
            auto text=opened?L"已打开微软官方下载页。\n\n选择 Evergreen Bootstrapper 并安装。完成后回到此窗口，点击“重新检测”。":L"无法自动打开浏览器。\n\n请手动复制下面的网址，在浏览器中打开并安装：\nhttps://developer.microsoft.com/en-us/microsoft-edge/webview2/#download-section\n\n安装完成后点击“重新检测”。";
            SendMessageW(dialog,TDM_SET_ELEMENT_TEXT,TDE_CONTENT,reinterpret_cast<LPARAM>(text));
            if(data.inspect) {
                data.stage=2;
            }
            return S_FALSE; // 下载页打开后保留引导窗口，等待用户安装与重新检测。
        }
        return S_OK;
    };
    int selected=IDCANCEL;
    if(FAILED(TaskDialogIndirect(&config,&selected,nullptr,nullptr))) throw std::runtime_error("无法显示 WebView2 安装引导");
    return selected;
}
inline bool EnsureWebView(Logger& logger,
    const std::function<WebViewState()>& detect=DetectWebView,
    const std::function<int(const std::function<bool()>&)>& guide=[](const auto& open) { return WebViewGuide(open); },
    const std::function<bool()>& open=OpenWebViewDownload) {
    for(;;) {
        auto state=detect();
        if(state.available) { logger.Write(false,"WebView2 检测通过，版本 "+Utf8(state.version));return true; }
        logger.Write(false,"未检测到可用 WebView2，显示微软官方下载引导，检测结果 "+std::to_string(static_cast<unsigned long>(state.result)));
        auto action=guide([&] { bool success=open();logger.Write(!success,success?"已打开微软 WebView2 官方下载页":"无法打开 WebView2 官方下载页，已提供手动网址");return success; });
        if(action!=101) { logger.Write(false,"用户退出 WebView2 安装引导");return false; }
    }
}
inline void CheckWebViewStartup(const fs::path& root,Logger& logger) {
    auto require=[](bool value) { if(!value) throw std::runtime_error("WebView2 启动检测测试失败"); };
    Json report;
    auto available=[] { return WebViewState{true,S_OK,L"测试版本"}; };
    int dialogs=0,opens=0;
    require(EnsureWebView(logger,available,[&](const auto&) { ++dialogs;return IDCANCEL; },[&] { ++opens;return true; }));
    require(dialogs==0&&opens==0);report["installed_skips_guide"]=true;
    int checks=0;
    require(EnsureWebView(logger,[&] { return ++checks==1?WebViewState{}:available(); },[&](const auto& open) { require(open());return 101; },[&] { ++opens;return true; }));
    require(checks==2&&opens==1);report["missing_open_retry_installed"]=true;
    require(!EnsureWebView(logger,[] { return WebViewState{}; },[](const auto&) { return IDCANCEL; }));report["cancel_exits"]=true;
    checks=0;
    require(EnsureWebView(logger,[&] { return ++checks==1?WebViewState{}:available(); },[&](const auto& open) { require(!open());return 101; },[] { return false; }));
    report["browser_failure_can_retry"]=true;
    AtomicWrite(root/L"WebView2检测验收.json",report.dump(2));
}
}
