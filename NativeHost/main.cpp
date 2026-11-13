#include "backend.h"
#include "tests.h"
#include "diagnostics.h"
#include "webview_startup.h"
#include <WebView2.h>
#include <windowsx.h>
#include "assets.h"
using namespace km;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Callback;

namespace {
const std::wstring origin=L"https://keyboard-macro.local";
Logger logger;
std::unique_ptr<Backend> backend;
std::unique_ptr<Engine> engine;
ComPtr<ICoreWebView2Environment> environment;
ComPtr<ICoreWebView2Controller> controller;
ComPtr<ICoreWebView2> browser;
HWND window=nullptr;
fs::path dataRoot;
bool checking=false;
bool selfTest=false;
bool diagnosticMode=false;
bool licensesMode=false;
bool simulateFailure=false;
bool dialogCheck=false;
Metrics metrics;
std::unique_ptr<Diagnostics> diagnostics;
long long heartbeat=Qpc();
int timerTicks=0;
int exitCode=0;

void Fail(const std::string& message) {
    logger.Write(true,message);exitCode=1;
    if(!checking&&!selfTest) MessageBoxW(window,Wide(message).c_str(),L"按键助手",MB_OK|MB_ICONERROR);
    if(window) PostMessageW(window,WM_CLOSE,0,0);
}
std::string Resource(int id) {
    auto module=GetModuleHandleW(nullptr);
    auto found=FindResourceW(module,MAKEINTRESOURCEW(id),RT_RCDATA);
    if(!found) throw std::runtime_error("内嵌资源缺失");
    auto loaded=LoadResource(module,found);
    return {static_cast<const char*>(LockResource(loaded)),SizeofResource(module,found)};
}
HRESULT Request(ICoreWebView2WebResourceRequestedEventArgs* args) {
    ComPtr<ICoreWebView2WebResourceRequest> request;args->get_Request(&request);
    LPWSTR rawUri=nullptr,rawMethod=nullptr;request->get_Uri(&rawUri);request->get_Method(&rawMethod);
    std::wstring uri=rawUri?rawUri:L"";std::string method=Utf8(rawMethod?rawMethod:L"");CoTaskMemFree(rawUri);CoTaskMemFree(rawMethod);
    int code=404;std::string result="资源不存在。",type="text/plain; charset=utf-8";
    try {
        auto path=Utf8(uri.substr(origin.size()));path=path.substr(0,path.find('?'));
        if(path.empty()) path="/";
        if(path.rfind("/api/",0)==0) {
            ComPtr<IStream> input;request->get_Content(&input);std::string body;
            if(input) { char buffer[4096];ULONG size=0;while(SUCCEEDED(input->Read(buffer,sizeof(buffer),&size))&&size) { body.append(buffer,size);if(body.size()>1024*1024) throw std::runtime_error("请求过大"); } }
            result=backend->Request(method,path,body,code).dump();type="application/json; charset=utf-8";
        } else if(method=="GET") for(const auto& asset:assets) if(path==asset.path) { result=Resource(asset.id);type=asset.type;code=200;break; }
    } catch(const std::exception& error) { logger.Write(true,error.what());code=400;result="本地请求失败。"; }
    ComPtr<IStream> stream;stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(result.data()),static_cast<UINT>(result.size())));
    ComPtr<ICoreWebView2WebResourceResponse> response;
    auto headers=Wide("Content-Type: "+type+"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n");
    environment->CreateWebResourceResponse(stream.Get(),code,code==200?L"OK":L"Error",headers.c_str(),&response);
    return args->put_Response(response.Get());
}
void Message(const std::wstring& text) {
    if(text==L"close") { PostMessageW(window,WM_CLOSE,0,0);return; }
    if(text==L"minimize") { ShowWindow(window,SW_MINIMIZE);return; }
    if(text==L"drag") { ReleaseCapture();SendMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,0);return; }
    try {
        auto message=Json::parse(Utf8(text));auto type=message.value("type",std::string());
        if(type=="startup-check-result"&&checking) {
            RECT outer,inner;GetWindowRect(window,&outer);GetClientRect(window,&inner);
            message["nativeFrame"]=outer.right-outer.left==inner.right&&outer.bottom-outer.top==inner.bottom;
            message["resizeEdges"]=SendMessageW(window,WM_NCHITTEST,0,MAKELPARAM(outer.left+1,outer.top+1))==HTTOPLEFT&&SendMessageW(window,WM_NCHITTEST,0,MAKELPARAM(outer.right-2,outer.bottom-2))==HTBOTTOMRIGHT;
            ShowWindow(window,SW_MINIMIZE);message["minimize"]=IsIconic(window)!=FALSE;ShowWindow(window,SW_RESTORE);
            bool passed=true;for(const char* key:{"title","fonts","controls","macroDisabled","demoDisabled","apiSave","apiWindows"}) passed=passed&&message.value(key,false);
            passed=passed&&message.value("nativeFrame",false)&&message.value("resizeEdges",false)&&message.value("minimize",false);
            AtomicWrite(dataRoot/L"启动验收.json",message.dump(2));exitCode=passed?0:1;PostMessageW(window,WM_CLOSE,0,0);return;
        }
        if(type=="macro-state") engine->Apply(!checking&&message.value("enabled",false),ParseProfile(message.value("profile",Json::object())));
    } catch(const std::exception& error) { engine->Disable();logger.Write(true,std::string("应用宏配置失败：")+error.what()); }
}
void Ready() {
    EventRegistrationToken token{};
    browser->AddWebResourceRequestedFilter((origin+L"/*").c_str(),COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    browser->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>([](ICoreWebView2*,ICoreWebView2WebResourceRequestedEventArgs* args)->HRESULT { return Request(args); }).Get(),&token);
    browser->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* args)->HRESULT { LPWSTR text=nullptr;if(SUCCEEDED(args->TryGetWebMessageAsString(&text))) { Message(text);CoTaskMemFree(text); }return S_OK; }).Get(),&token);
    browser->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([](ICoreWebView2*,ICoreWebView2NavigationStartingEventArgs* args)->HRESULT { LPWSTR uri=nullptr;args->get_Uri(&uri);std::wstring value=uri?uri:L"";CoTaskMemFree(uri);if(value.rfind(origin+L"/",0)!=0) args->put_Cancel(TRUE);return S_OK; }).Get(),&token);
    browser->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* args)->HRESULT { args->put_Handled(TRUE);return S_OK; }).Get(),&token);
    ComPtr<ICoreWebView2Settings> settings;browser->get_Settings(&settings);settings->put_AreDevToolsEnabled(FALSE);settings->put_AreDefaultContextMenusEnabled(FALSE);
    engine->OnStatus([](bool enabled,const std::string& message) { if(browser) browser->PostWebMessageAsJson(Wide(Json{{"type","macro-status"},{"enabled",enabled},{"message",message}}.dump()).c_str()); });
    if(checking) browser->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>([](ICoreWebView2*,ICoreWebView2NavigationCompletedEventArgs* args)->HRESULT {
        BOOL success=FALSE;args->get_IsSuccess(&success);if(!success) { Fail("网页导航失败");return S_OK; }
        browser->ExecuteScript(LR"JS((async()=>{try{await document.fonts.ready;for(let i=0;i<100&&document.getElementById('enable-macros').disabled;i++)await new Promise(r=>setTimeout(r,50));const state=(await(await fetch('/api/state')).json()).state;const save=await fetch('/api/state',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(state)});const windows=await(await fetch('/api/windows')).json();window.chrome.webview.postMessage(JSON.stringify({type:'startup-check-result',title:document.title==='按键助手',fonts:document.fonts.size===0,controls:!document.getElementById('enable-macros').disabled,macroDisabled:state.macroEnabled===false,demoDisabled:!location.search.includes('dev='),apiSave:save.ok,apiWindows:Array.isArray(windows.windows)}));}catch(e){window.chrome.webview.postMessage(JSON.stringify({type:'startup-check-result',error:String(e)}));}})())JS",nullptr);return S_OK;
    }).Get(),&token);
    RECT bounds;GetClientRect(window,&bounds);controller->put_Bounds(bounds);
    browser->Navigate((origin+L"/?desktop=1").c_str());
}
LRESULT CALLBACK Procedure(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam) {
    if(message==WM_NCCALCSIZE&&wParam) return 0;
    if(message==WM_NCHITTEST) { RECT rect;GetWindowRect(hwnd,&rect);int x=GET_X_LPARAM(lParam)-rect.left,y=GET_Y_LPARAM(lParam)-rect.top;bool l=x<8,r=x>=rect.right-rect.left-8,t=y<8,b=y>=rect.bottom-rect.top-8;return t&&l?HTTOPLEFT:t&&r?HTTOPRIGHT:b&&l?HTBOTTOMLEFT:b&&r?HTBOTTOMRIGHT:l?HTLEFT:r?HTRIGHT:t?HTTOP:b?HTBOTTOM:HTCLIENT; }
    if(message==WM_GETMINMAXINFO) { auto info=reinterpret_cast<MINMAXINFO*>(lParam);info->ptMinTrackSize={760,560};return 0; }
    if(message==WM_SYSCOMMAND&&(wParam&0xfff0)==SC_MAXIMIZE) return 0;
    if(message==WM_SIZE&&controller) { RECT rect;GetClientRect(hwnd,&rect);controller->put_Bounds(rect);return 0; }
    if(message==WM_APP+1) { engine->Disable();if(browser) browser->PostWebMessageAsJson(L"{\"type\":\"macro-status\",\"enabled\":false,\"message\":\"已紧急关闭宏。\"}");return 0; }
    if(message==WM_TIMER) { engine->Tick();if(wParam==2) Fail("窗口启动验收超时");else if(diagnostics) { auto now=Qpc();metrics.uiDelay.Record(std::max(0.0,Milliseconds(now-heartbeat)-100));heartbeat=now;if(++timerTicks%10==0) try { diagnostics->Sample(); } catch(const std::exception& error) { logger.Write(true,error.what());diagnostics.reset(); } }return 0; }
    if(message==WM_HOTKEY&&diagnostics) { if(wParam==9) diagnostics->Finish();else diagnostics->Mark(wParam==6?"关闭宏":wParam==7?"空打":"命中");return 0; }
    if(message==WM_CLOSE) { engine->Disable();if(controller) controller->Close();browser.Reset();controller.Reset();DestroyWindow(hwnd);return 0; }
    if(message==WM_DESTROY) { PostQuitMessage(exitCode);return 0; }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int) {
    int argc=0;auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    for(int i=1;i<argc;++i) { if(std::wstring(argv[i])==L"--startup-check") checking=true;if(std::wstring(argv[i])==L"--check") selfTest=true;if(std::wstring(argv[i])==L"--licenses") licensesMode=true;if(std::wstring(argv[i])==L"--simulate-failure") simulateFailure=true;if(std::wstring(argv[i])==L"--diagnostics"||std::wstring(argv[i])==L"--performance") diagnosticMode=true; }
    for(int i=1;i<argc;++i) if(std::wstring(argv[i])==L"--webview-dialog-check") { dialogCheck=true;checking=true; }
    LocalFree(argv);
    try {
        if(licensesMode) { auto text=Resource(107);DWORD written;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text.data(),static_cast<DWORD>(text.size()),&written,nullptr);return 0; }
        auto override=Environment(L"KEYBOARD_MACRO_DATA_ROOT");if((checking||selfTest)&&override.empty()) throw std::runtime_error("验收必须指定隔离配置目录");
        dataRoot=override.empty()?ExecutableDirectory():fs::path(override);
        logger.root=override.empty()?LocalData()/L"按键助手"/L"logs":dataRoot/L"logs";
        logger.Write(false,"C++ 主程序启动，不加载 .NET 或 Python");
        if(simulateFailure) throw std::runtime_error("已触发 C++ 可控失败测试");
        if(selfTest) { for(const auto& asset:assets) Require(!Resource(asset.id).empty(),"内嵌资源为空");Require(!Resource(107).empty(),"许可证缺失");SelfTest(dataRoot,logger);CheckWebViewStartup(dataRoot,logger);return 0; }
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        if(dialogCheck) { Json receipt;int selected=WebViewGuide([] { return false; },true,&receipt);receipt["cancel_exits"]=selected==IDCANCEL;AtomicWrite(dataRoot/L"WebView2引导窗口验收.json",receipt.dump(2));for(const auto& item:receipt.items()) if(!item.value().get<bool>()) return 1;CoUninitialize();return 0; }
        Handle instanceMutex(!checking?CreateMutexW(nullptr,FALSE,L"Local\\KeyboardMacroNativeInstance"):nullptr);
        if(!checking&&!instanceMutex.value) throw std::runtime_error("无法建立单实例保护");
        if(!checking&&GetLastError()==ERROR_ALREADY_EXISTS) { auto existing=FindWindowW(L"KeyboardMacroNative",nullptr);if(existing) { ShowWindow(existing,SW_RESTORE);SetForegroundWindow(existing); }return 0; }
        if(!EnsureWebView(logger)) { CoUninitialize();return 0; }
        if(override.empty()&&MigrateConfig(dataRoot,LocalData()/L"键盘宏"/L"配置.json")) logger.Write(false,"旧配置已复制到程序同目录，原文件保留");
        backend=std::make_unique<Backend>(dataRoot,logger);engine=std::make_unique<Engine>(logger,diagnosticMode?&metrics:nullptr);
        if(diagnosticMode) diagnostics=std::make_unique<Diagnostics>(logger.root,logger,metrics);
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW cls{};cls.hInstance=instance;cls.lpfnWndProc=Procedure;cls.lpszClassName=L"KeyboardMacroNative";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        window=CreateWindowExW(0,cls.lpszClassName,L"按键助手",WS_POPUP|WS_THICKFRAME|WS_MINIMIZEBOX|WS_SYSMENU,(GetSystemMetrics(SM_CXSCREEN)-1430)/2,(GetSystemMetrics(SM_CYSCREEN)-860)/2,1430,860,nullptr,nullptr,instance,nullptr);
        if(!window) throw std::runtime_error("创建窗口失败");
        engine->OnEmergency([] { PostMessageW(window,WM_APP+1,0,0); });
        if(diagnosticMode) for(int key=6;key<=9;++key) if(!RegisterHotKey(window,key,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,VK_F6+key-6)) logger.Write(true,"性能标记快捷键被其他程序占用");
        SetTimer(window,1,100,nullptr);if(checking) SetTimer(window,2,45000,nullptr);
        ShowWindow(window,SW_SHOW);
        auto webData=override.empty()?LocalData()/L"键盘宏"/L"WebView2":dataRoot/L"WebView2";
        auto result=CreateCoreWebView2EnvironmentWithOptions(nullptr,webData.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT result,ICoreWebView2Environment* value)->HRESULT {
            if(FAILED(result)||!value) { Fail("无法加载 WebView2，请安装微软 WebView2 运行环境。");return S_OK; }environment=value;
            return environment->CreateCoreWebView2Controller(window,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([](HRESULT result,ICoreWebView2Controller* value)->HRESULT { if(FAILED(result)||!value) { Fail("无法创建网页窗口");return S_OK; }controller=value;controller->get_CoreWebView2(&browser);Ready();return S_OK; }).Get());
        }).Get());
        if(FAILED(result)) Fail("缺少 WebView2 运行环境。");
        MSG message;while(GetMessageW(&message,nullptr,0,0)>0) { TranslateMessage(&message);DispatchMessageW(&message); }
        engine.reset();diagnostics.reset();environment.Reset();CoUninitialize();logger.Write(false,"C++ 主程序正常退出");return exitCode;
    } catch(const std::exception& error) { Fail(error.what());return 1; }
}
