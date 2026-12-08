#include "backend.h"
#include "tests.h"
#include "webview_startup.h"
#include <WebView2.h>
#include <shellapi.h>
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
bool licensesMode=false;
bool simulateFailure=false;
bool dialogCheck=false;
int exitCode=0;

constexpr UINT trayIconId=1;
constexpr UINT trayMessage=WM_APP+2;
constexpr UINT closeChoiceMessage=WM_APP+3;
constexpr UINT queuedTriggerMessage=WM_APP+4;
constexpr int exitProgram=100;
constexpr int hideToTray=101;
constexpr int openMainWindow=102;
constexpr int restoreClosePrompt=103;
bool trayAvailable=false;
bool trayUsesVersion4=false;
bool macroStateReady=false;
bool choosingClose=false;
int rememberedCloseAction=0;
const UINT taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");

NOTIFYICONDATAW TrayIcon(HWND hwnd) {
    NOTIFYICONDATAW icon{};
    icon.cbSize=sizeof(icon);
    icon.hWnd=hwnd;
    icon.uID=trayIconId;
    icon.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP|NIF_SHOWTIP;
    icon.uCallbackMessage=trayMessage;
    auto instance=reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd,GWLP_HINSTANCE));
    const bool enabled=engine->Enabled();
    icon.hIcon=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(enabled?1:2),IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_SHARED));
    wcscpy_s(icon.szTip,enabled?L"按键助手 · 宏已启用":L"按键助手 · 宏已关闭");
    return icon;
}

void UpdateTrayIcon(HWND hwnd) {
    if(!trayAvailable) return;
    auto icon=TrayIcon(hwnd);
    icon.uFlags=NIF_ICON|NIF_TIP|NIF_SHOWTIP;
    if(!icon.hIcon||!Shell_NotifyIconW(NIM_MODIFY,&icon)) {
        logger.Write(true,"无法更新系统托盘图标");
    }
}

void AddTrayIcon(HWND hwnd) {
    auto icon=TrayIcon(hwnd);
    trayAvailable=icon.hIcon&&Shell_NotifyIconW(NIM_ADD,&icon);
    if(!trayAvailable) {
        logger.Write(true,"无法添加系统托盘图标");
        return;
    }
    logger.Write(false,"已添加系统托盘图标");
    icon.uVersion=NOTIFYICON_VERSION_4;
    trayUsesVersion4=Shell_NotifyIconW(NIM_SETVERSION,&icon)!=FALSE;
    if(!trayUsesVersion4) {
        logger.Write(true,"无法设置系统托盘图标通知版本");
    }
}

void RemoveTrayIcon(HWND hwnd) {
    NOTIFYICONDATAW icon{};
    icon.cbSize=sizeof(icon);
    icon.hWnd=hwnd;
    icon.uID=trayIconId;
    if(Shell_NotifyIconW(NIM_DELETE,&icon)) logger.Write(false,"已移除系统托盘图标");
}

void RestoreMainWindow(HWND hwnd) {
    ShowWindow(hwnd,IsIconic(hwnd)?SW_RESTORE:SW_SHOW);
    SetForegroundWindow(hwnd);
}

void RestoreClosePrompt(HWND hwnd) {
    try {
        AtomicWrite(dataRoot/L"关闭方式.json",Json{{"action","ask"}}.dump());
        rememberedCloseAction=0;
    } catch(const std::exception& error) {
        logger.Write(true,error.what());
        MessageBoxW(hwnd,L"无法保存关闭提示设置，请重试。",L"按键助手",MB_OK|MB_ICONWARNING);
    }
}

void ShowTrayMenu(HWND hwnd, POINT point) {
    if(choosingClose) return;
    auto menu=CreatePopupMenu();
    if(!menu) return;
    AppendMenuW(menu,MF_STRING,openMainWindow,L"打开主窗口");
    AppendMenuW(menu,rememberedCloseAction?MF_STRING:MF_STRING|MF_GRAYED,restoreClosePrompt,L"恢复关闭提示");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,exitProgram,L"退出程序");
    SetForegroundWindow(hwnd);
    const auto command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,
        point.x,point.y,0,hwnd,nullptr);
    DestroyMenu(menu);
    PostMessageW(hwnd,WM_NULL,0,0);
    if(command==openMainWindow) RestoreMainWindow(hwnd);
    if(command==restoreClosePrompt) RestoreClosePrompt(hwnd);
    if(command==exitProgram) PostMessageW(hwnd,WM_CLOSE,0,0);
}

void ApplyCloseAction(HWND hwnd, int action) {
    if(action==exitProgram) PostMessageW(hwnd,WM_CLOSE,0,0);
    if(action==hideToTray&&trayAvailable) ShowWindow(hwnd,SW_HIDE);
}

void ChooseCloseAction(HWND hwnd) {
    if(choosingClose) return;
    if(rememberedCloseAction==exitProgram||(rememberedCloseAction==hideToTray&&trayAvailable)) {
        ApplyCloseAction(hwnd,rememberedCloseAction);
        return;
    }
    const TASKDIALOG_BUTTON actions[]={{hideToTray,L"隐藏到托盘"},{exitProgram,L"退出程序"}};
    const TASKDIALOG_BUTTON confirm[]={{IDOK,L"确定"},{IDCANCEL,L"取消"}};
    TASKDIALOGCONFIG config{};
    config.cbSize=sizeof(config);
    config.hwndParent=hwnd;
    config.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_POSITION_RELATIVE_TO_WINDOW;
    config.pszWindowTitle=L"按键助手";
    config.pszMainInstruction=L"关闭按键助手";
    config.pszContent=trayAvailable?L"隐藏到托盘后，按键助手会继续运行。":L"系统托盘暂时不可用。";
    config.pRadioButtons=trayAvailable?actions:actions+1;
    config.cRadioButtons=trayAvailable?ARRAYSIZE(actions):1;
    config.nDefaultRadioButton=trayAvailable?hideToTray:exitProgram;
    config.pButtons=confirm;
    config.cButtons=ARRAYSIZE(confirm);
    config.nDefaultButton=IDCANCEL;
    config.pszVerificationText=L"以后不再提示";
    int choice=IDCANCEL, action=0;
    BOOL remember=FALSE;
    choosingClose=true;
    const auto result=TaskDialogIndirect(&config,&choice,&action,&remember);
    choosingClose=false;
    if(FAILED(result)) {
        logger.Write(true,"无法显示关闭选项");
        return;
    }
    if(choice!=IDOK||(action==hideToTray&&!trayAvailable)) return;
    if(remember) {
        try {
            AtomicWrite(dataRoot/L"关闭方式.json",Json{{"action",action==hideToTray?"tray":"exit"}}.dump());
            rememberedCloseAction=action;
        } catch(const std::exception& error) {
            logger.Write(true,error.what());
            MessageBoxW(hwnd,L"无法保存关闭方式，下次仍会提示。",L"按键助手",MB_OK|MB_ICONWARNING);
        }
    }
    ApplyCloseAction(hwnd,action);
}

int toggleKey=8;
int toggleHotkeyId=0;
HHOOK f12Hook=nullptr;
bool f12Down=false;

LRESULT CALLBACK F12Shortcut(int code, WPARAM message, LPARAM data) {
    if(code==HC_ACTION) {
        const auto& key=*reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if(key.vkCode==VK_F12 && !(key.flags & LLKHF_INJECTED)) {
            if(message==WM_KEYUP || message==WM_SYSKEYUP) f12Down=false;
            else if(!f12Down) {
                f12Down=true;
                if(!((GetAsyncKeyState(VK_CONTROL)|GetAsyncKeyState(VK_SHIFT)|
                      GetAsyncKeyState(VK_MENU)|GetAsyncKeyState(VK_LWIN)|
                      GetAsyncKeyState(VK_RWIN)) & 0x8000))
                    PostMessageW(window,WM_HOTKEY,toggleHotkeyId,0);
            }
        }
    }
    return CallNextHookEx(nullptr,code,message,data);
}

bool RegisterToggle(int id, int key) {
    if(key!=12) return RegisterHotKey(window,id,MOD_NOREPEAT,VK_F1+key-1)!=FALSE;
    f12Down=false;
    f12Hook=SetWindowsHookExW(WH_KEYBOARD_LL,F12Shortcut,GetModuleHandleW(nullptr),0);
    return f12Hook!=nullptr;
}

void UnregisterToggle(int id, int key) {
    if(key!=12) UnregisterHotKey(window,id);
    else if(f12Hook) {
        UnhookWindowsHookEx(f12Hook);
        f12Hook=nullptr;
    }
}

void ReplyShortcut(bool saved, const std::string& error={}) {
    if(browser) browser->PostWebMessageAsJson(Wide(Json{
        {"type","shortcut-result"},{"key",toggleKey},{"saved",saved},{"error",error},{"triggerDispatchSupported",true}
    }.dump()).c_str());
}

void ChangeShortcut(int key) {
    if(key<1 || key>12) { ReplyShortcut(false,"请选择 F1 到 F12。");return; }
    if(key==toggleKey && toggleHotkeyId) { ReplyShortcut(true);return; }
    const int nextId=toggleHotkeyId==100 ? 101 : 100;
    if(!RegisterToggle(nextId,key)) {
        ReplyShortcut(false,"该快捷键无法注册，可能已被其他程序占用。");return;
    }
    try {
        AtomicWrite(dataRoot/L"宏快捷键.json",Json{{"key",key}}.dump());
    } catch(const std::exception& error) {
        UnregisterToggle(nextId,key);
        logger.Write(true,error.what());
        ReplyShortcut(false,"保存快捷键失败，仍使用原设置。");return;
    }
    if(toggleHotkeyId) UnregisterToggle(toggleHotkeyId,toggleKey);
    toggleHotkeyId=nextId;
    toggleKey=key;
    ReplyShortcut(true);
}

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
void ToggleMacros() {
    if(!browser||!macroStateReady) return;
    try {
        engine->SetEnabled(!engine->Enabled());
        UpdateTrayIcon(window);
        browser->PostWebMessageAsJson(Wide(Json{
            {"type","macro-toggle-result"},{"enabled",engine->Enabled()}
        }.dump()).c_str());
    } catch(const std::exception& error) {
        logger.Write(true,std::string("切换宏总开关失败：")+error.what());
        browser->PostWebMessageAsJson(LR"({"type":"macro-status","enabled":false,"message":"无法启用宏，请查看错误日志。"})");
    }
}

void Message(const std::wstring& text) {
    if(text==L"close") { PostMessageW(window,closeChoiceMessage,0,0);return; }
    if(text==L"minimize") { ShowWindow(window,SW_MINIMIZE);return; }
    if(text==L"drag") { ReleaseCapture();SendMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,0);return; }
    const bool wasEnabled=engine->Enabled();
    try {
        auto message=Json::parse(Utf8(text));auto type=message.value("type",std::string());
        if(type=="startup-check-result"&&checking) {
            RECT outer,inner;GetWindowRect(window,&outer);GetClientRect(window,&inner);
            message["nativeFrame"]=outer.right-outer.left==inner.right&&outer.bottom-outer.top==inner.bottom;
            message["resizeEdges"]=SendMessageW(window,WM_NCHITTEST,0,MAKELPARAM(outer.left+1,outer.top+1))==HTTOPLEFT&&SendMessageW(window,WM_NCHITTEST,0,MAKELPARAM(outer.right-2,outer.bottom-2))==HTBOTTOMRIGHT;
            ShowWindow(window,SW_MINIMIZE);message["minimize"]=IsIconic(window)!=FALSE;ShowWindow(window,SW_RESTORE);
            bool passed=true;for(const char* key:{"title","fonts","controls","macroDisabled","demoDisabled","apiSave","apiWindows","inputMethodSettings","triggerDispatchSettings","playbackVerified"}) passed=passed&&message.value(key,false);
            passed=passed&&message.value("nativeFrame",false)&&message.value("resizeEdges",false)&&message.value("minimize",false);
            AtomicWrite(dataRoot/L"启动验收.json",message.dump(2));exitCode=passed?0:1;PostMessageW(window,WM_CLOSE,0,0);return;
        }
        if(type=="shortcut-get") { ReplyShortcut(false);return; }
        if(type=="shortcut-set") {
            const auto key=message.value("key",0);
            if(checking) ReplyShortcut(key==toggleKey);
            else ChangeShortcut(key);
            return;
        }
        if(type=="macro-state") {
            const auto methodName = message.value("inputMethod",std::string{});
            auto method = InputMethod::KeybdEvent;
            if (methodName == "sendInput") method = InputMethod::SendInput;
            if (message.at("profile").value("playbackMode",std::string{}) == "quickInput") method = InputMethod::QuickInput;
            engine->Apply(!checking&&message.value("enabled",false),ParseProfile(message.value("profile",Json::object())),method,
                message.value("triggerDispatch",std::string{})=="queued" ? TriggerDispatch::Queued : TriggerDispatch::Immediate);
            macroStateReady=true;
        }
    } catch(const std::exception& error) {
        engine->Disable();
        logger.Write(true,std::string("应用宏配置失败：")+error.what());
        if(browser) browser->PostWebMessageAsJson(LR"({"type":"macro-status","enabled":false,"message":"无法启用宏，请查看错误日志。"})");
    }
    if(wasEnabled!=engine->Enabled()) UpdateTrayIcon(window);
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
        browser->ExecuteScript(LR"JS((async()=>{
            const byId=id=>document.getElementById(id);
            const until=async condition=>{
                for(let i=0;i<100&&!condition();i++)await new Promise(r=>setTimeout(r,50));
                if(!condition())throw Error('等待设置界面响应超时');
            };
            const readState=async()=> (await (await fetch('/api/state')).json()).state;
            const writeState=state=>fetch('/api/state',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(state)});
            const report=fields=>window.chrome.webview.postMessage(JSON.stringify({type:'startup-check-result',...fields}));
            try {
                await document.fonts.ready;
                await until(()=>!byId('enable-macros').disabled);
                const state=await readState();
                const dialog=byId('shortcut-dialog'),method=byId('input-method'),save=byId('shortcut-save');
                byId('shortcut-settings').click();
                await until(()=>!save.disabled);
                const dispatch=byId('trigger-dispatch');
                const initialDispatch=state.triggerDispatch==='queued'?'queued':'immediate';
                const otherDispatch=initialDispatch==='queued'?'immediate':'queued';
                const dispatchVisible=!byId('trigger-dispatch-row').hidden && dispatch.value===initialDispatch && dispatch.options.length===2;
                const activeProfile=state.profiles.find(item=>item.id===state.selectedProfile)||state.profiles[0];
                const initialMethod=normalizedInputMethod(activeProfile.inputMethod??state.inputMethod);
                const otherMethod=initialMethod==='sendInput'?'keybd_event':'sendInput';
                const inputIsGlobal=dialog.contains(method);
                dispatch.value=otherDispatch;
                save.click();
                await until(()=>!dialog.open);
                const saved=await readState();
                byId('shortcut-settings').click();
                await until(()=>!save.disabled);
                const dispatchReopened=dispatch.value===otherDispatch;
                dispatch.value=initialDispatch;
                byId('shortcut-cancel').click();
                const afterCancel=await readState();
                byId('profile-program').click();
                byId('program-other-settings').click();
                const initialOk=!inputIsGlobal && method.value===initialMethod && Array.from(method.options,o=>o.value).join(',')==='keybd_event,sendInput,quickInput';
                method.value=otherMethod;
                method.dispatchEvent(new Event('change'));
                let profileSaved=false;
                for(let i=0;i<40&&!profileSaved;i++){
                    await new Promise(r=>setTimeout(r,50));
                    const profiles=(await readState()).profiles;
                    profileSaved=profiles.find(item=>item.id===activeProfile.id)?.inputMethod===otherMethod
                        && state.profiles.filter(item=>item.id!==activeProfile.id).every(item=>{
                            const expected=normalizedInputMethod(item.inputMethod??state.inputMethod);
                            return profiles.find(saved=>saved.id===item.id)?.inputMethod===expected;
                        });
                }
                const otherHint=byId('playback-hint').textContent;
                method.value='quickInput';
                method.dispatchEvent(new Event('change'));
                await until(()=>byId('playback-hint').textContent.includes('键盘回收'));
                const quickHint=byId('playback-hint').textContent;
                await new Promise(r=>setTimeout(r,300));
                const updated=(await readState()).profiles.find(p=>p.id===activeProfile.id);
                byId('program-settings-dialog').close();
                byId('program-other-settings').click();
                const quickSelected=method.value==='quickInput' && method.selectedOptions[0].textContent==='键盘回收';
                byId('program-settings-dialog').close();
                byId('program-dialog').close();
                byId('add-macro').click();
                const editorRemoved=!Array.from(document.querySelectorAll('#sequence-keys button')).some(b=>b.textContent==='编辑键盘动作');
                await new Promise(r=>setTimeout(r,300));
                byId('profile-program').click();
                byId('program-other-settings').click();
                method.value=initialMethod;
                method.dispatchEvent(new Event('change'));
                await new Promise(r=>setTimeout(r,300));
                const standard=(await readState()).profiles.find(p=>p.id===activeProfile.id);
                const distinctHints=new Set([otherHint,quickHint,byId('playback-hint').textContent]).size===3;
                const playbackVerified=quickSelected && distinctHints && editorRemoved &&
                    updated.playbackMode==='quickInput' && updated.inputMethod===otherMethod &&
                    standard.playbackMode==='standard' && standard.inputMethod===initialMethod;
                const restored=await writeState(state);
                const windows=await(await fetch('/api/windows')).json();
                report({title:document.title==='按键助手',fonts:document.fonts.size===0,controls:!byId('enable-macros').disabled,
                    macroDisabled:state.macroEnabled===false,demoDisabled:!location.search.includes('dev='),
                    apiSave:restored.ok,apiWindows:Array.isArray(windows.windows),
                    inputMethodSettings:initialOk&&profileSaved,playbackVerified,
                    triggerDispatchSettings:dispatchVisible&&dispatchReopened&&saved.triggerDispatch===otherDispatch&&afterCancel.triggerDispatch===otherDispatch});
            } catch(e) { report({error:String(e)}); }
        })())JS",nullptr);return S_OK;
    }).Get(),&token);
    RECT bounds;GetClientRect(window,&bounds);controller->put_Bounds(bounds);
    browser->Navigate((origin+L"/?desktop=1").c_str());
    if(!checking) AddTrayIcon(window);
}
LRESULT CALLBACK Procedure(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam) {
    if(!checking&&browser&&taskbarCreated&&message==taskbarCreated) {
        AddTrayIcon(hwnd);
        return 0;
    }
    if(message==closeChoiceMessage) {
        ChooseCloseAction(hwnd);
        return 0;
    }
    if(!checking&&message==trayMessage) {
        const auto event=LOWORD(lParam);
        const bool activate=event==WM_LBUTTONUP||(trayUsesVersion4&&event==NIN_KEYSELECT);
        if(activate) {
            if(!choosingClose) ToggleMacros();
        }
        if(event==(trayUsesVersion4?WM_CONTEXTMENU:WM_RBUTTONUP)) {
            POINT point{GET_X_LPARAM(wParam),GET_Y_LPARAM(wParam)};
            if(event==WM_RBUTTONUP||(point.x==-1&&point.y==-1)) GetCursorPos(&point);
            ShowTrayMenu(hwnd,point);
        }
        return 0;
    }
    if(message==WM_NCCALCSIZE&&wParam) return 0;
    if(message==WM_NCHITTEST) { RECT rect;GetWindowRect(hwnd,&rect);int x=GET_X_LPARAM(lParam)-rect.left,y=GET_Y_LPARAM(lParam)-rect.top;bool l=x<8,r=x>=rect.right-rect.left-8,t=y<8,b=y>=rect.bottom-rect.top-8;return t&&l?HTTOPLEFT:t&&r?HTTOPRIGHT:b&&l?HTBOTTOMLEFT:b&&r?HTBOTTOMRIGHT:l?HTLEFT:r?HTRIGHT:t?HTTOP:b?HTBOTTOM:HTCLIENT; }
    if(message==WM_GETMINMAXINFO) { auto info=reinterpret_cast<MINMAXINFO*>(lParam);info->ptMinTrackSize={760,560};return 0; }
    if(message==WM_SYSCOMMAND&&(wParam&0xfff0)==SC_MAXIMIZE) return 0;
    if(message==WM_SIZE&&controller) { RECT rect;GetClientRect(hwnd,&rect);controller->put_Bounds(rect);return 0; }
    if(message==queuedTriggerMessage) { engine->DrainTriggers();return 0; }
    if(message==WM_TIMER) { engine->Tick();if(wParam==2) Fail("窗口启动验收超时");return 0; }
    if(message==WM_HOTKEY && toggleHotkeyId && wParam==static_cast<WPARAM>(toggleHotkeyId)) {
        ToggleMacros();
        return 0;
    }
    if(message==WM_CLOSE) { engine->Disable();if(controller) controller->Close();browser.Reset();controller.Reset();DestroyWindow(hwnd);return 0; }
    if(message==WM_DESTROY) { if(!checking) RemoveTrayIcon(hwnd);if(toggleHotkeyId) UnregisterToggle(toggleHotkeyId,toggleKey);PostQuitMessage(exitCode);return 0; }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int) {
    int argc=0;auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    for(int i=1;i<argc;++i) { if(std::wstring(argv[i])==L"--startup-check") checking=true;if(std::wstring(argv[i])==L"--check") selfTest=true;if(std::wstring(argv[i])==L"--licenses") licensesMode=true;if(std::wstring(argv[i])==L"--simulate-failure") simulateFailure=true; }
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
        backend=std::make_unique<Backend>(dataRoot,logger);engine=std::make_unique<Engine>(logger);
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW cls{};cls.hInstance=instance;cls.lpfnWndProc=Procedure;cls.lpszClassName=L"KeyboardMacroNative";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);cls.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1));RegisterClassW(&cls);
        window=CreateWindowExW(0,cls.lpszClassName,L"按键助手",WS_POPUP|WS_THICKFRAME|WS_MINIMIZEBOX|WS_SYSMENU,(GetSystemMetrics(SM_CXSCREEN)-1430)/2,(GetSystemMetrics(SM_CYSCREEN)-860)/2,1430,860,nullptr,nullptr,instance,nullptr);
        if(!window) throw std::runtime_error("创建窗口失败");
        engine->OnQueuedTrigger([] { return PostMessageW(window,queuedTriggerMessage,0,0)!=FALSE; });
        if(!checking) {
            try {
                std::ifstream closeSettings(dataRoot/L"关闭方式.json");
                if(closeSettings) {
                    const auto action=Json::parse(closeSettings).value("action","");
                    if(action=="tray") rememberedCloseAction=hideToTray;
                    if(action=="exit") rememberedCloseAction=exitProgram;
                }
            } catch(const std::exception& error) { logger.Write(true,error.what()); }
            try {
                std::ifstream settings(dataRoot/L"宏快捷键.json");
                if(settings) {
                    const int key=Json::parse(settings).value("key",8);
                    if(key>=1 && key<=12) toggleKey=key;
                }
            } catch(const std::exception& error) { logger.Write(true,error.what()); }
            if(RegisterToggle(100,toggleKey)) toggleHotkeyId=100;
            else logger.Write(true,"宏总开关快捷键注册失败，可能已被占用");
        }
        SetTimer(window,1,100,nullptr);if(checking) SetTimer(window,2,45000,nullptr);
        ShowWindow(window,SW_SHOW);
        auto webData=override.empty()?LocalData()/L"键盘宏"/L"WebView2":dataRoot/L"WebView2";
        auto result=CreateCoreWebView2EnvironmentWithOptions(nullptr,webData.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT result,ICoreWebView2Environment* value)->HRESULT {
            if(FAILED(result)||!value) { Fail("无法加载 WebView2，请安装微软 WebView2 运行环境。");return S_OK; }environment=value;
            return environment->CreateCoreWebView2Controller(window,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([](HRESULT result,ICoreWebView2Controller* value)->HRESULT { if(FAILED(result)||!value) { Fail("无法创建网页窗口");return S_OK; }controller=value;controller->get_CoreWebView2(&browser);Ready();return S_OK; }).Get());
        }).Get());
        if(FAILED(result)) Fail("缺少 WebView2 运行环境。");
        MSG message;while(GetMessageW(&message,nullptr,0,0)>0) { TranslateMessage(&message);DispatchMessageW(&message); }
        engine.reset();environment.Reset();CoUninitialize();logger.Write(false,"C++ 主程序正常退出");return exitCode;
    } catch(const std::exception& error) { Fail(error.what());return 1; }
}
