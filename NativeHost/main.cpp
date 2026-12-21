#include "backend.h"
#include "recorder.h"
#include "mouse_trail.h"
#include "tests.h"
#include "webview_startup.h"
#include <WebView2.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <utility>
#include <vector>
using namespace km;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Callback;

// 直接送入模拟结构，不安装系统钩子、注册热键或移动实际指针。
void km::Recorder::SelfCheck() {
    Recorder session;
    KBDLLHOOKSTRUCT key{};
    key.vkCode=VK_ESCAPE;
    Require(!session.OnKey(WM_KEYDOWN,key) && !session.reason && !session.NewCount(),
            "仅录鼠标时 Esc 不应停止录制或进入结果");
    key.vkCode='A';
    key.time=10;
    session.OnKey(WM_KEYDOWN,key);
    Require(!session.NewCount(),"仅录鼠标时记录了按键");
    session.keyboard=true;
    key.flags=LLKHF_INJECTED;
    session.OnKey(WM_KEYDOWN,key);
    MSLLHOOKSTRUCT mouse{};
    mouse.flags=LLMHF_INJECTED;
    session.OnMouse(WM_LBUTTONDOWN,mouse);
    Require(!session.NewCount(),"录制接受了注入输入");
    key.flags=mouse.flags=0;
    session.OnKey(WM_KEYDOWN,key);
    session.OnKey(WM_KEYDOWN,key);
    for(int i=0;i<10;++i) {
        mouse.time=20+i;
        mouse.pt={-100+i,80};
        session.OnMouse(WM_MOUSEMOVE,mouse);
        if(i==4) {
            const auto update=session.PreviewUpdate();
            Require(update["offset"]==0 && update["count"]==2 && update["events"].size()==3,
                    "录制时间轴未收到首批事件");
        }
    }
    const auto movementUpdate=session.PreviewUpdate();
    Require(movementUpdate["offset"]==2 && movementUpdate["count"]==0 &&
            movementUpdate["events"].size()==1 && movementUpdate["events"][0]["x"]==-91 &&
            session.PreviewUpdate().is_null(),"录制时间轴未收到合并后的鼠标移动");
    mouse.time=30;
    mouse.mouseData=static_cast<DWORD>(MAKELONG(0,-WHEEL_DELTA));
    session.OnMouse(WM_MOUSEWHEEL,mouse);
    session.OnMouse(WM_RBUTTONDOWN,mouse);
    key.vkCode=VK_ESCAPE;
    key.time=100;
    Require(!session.OnKey(WM_KEYDOWN,key) && !session.reason,"Esc 按下不应停止录制");
    key.time=120;
    Require(!session.OnKey(WM_KEYUP,key) && !session.reason,"Esc 松开不应停止录制");
    const auto rows=session.Finish(165);
    Require(rows.size()==9 && rows[0]["key"]=="a" && rows[0]["at"]==10 &&
        rows[1]["x"]==-100 && rows[2]["x"]==-91 && rows[3]["delta"]==-120 &&
        rows[4]["button"]==2 && rows[5]["vk"]==VK_ESCAPE && rows[5]["action"]=="down" &&
        rows[6]["vk"]==VK_ESCAPE && rows[6]["action"]=="up" && rows[6]["at"]==120 &&
        rows[7]["action"]=="mouseUp" && rows[8]["action"]=="up" && rows[8]["at"]==165,
        "录制采样、Esc 记录、计时或停止补松开失败");
    const auto playback=ParseRecording(Json{{"events",rows},{"preserveStart",true}});
    Require(playback.size()==rows.size() && playback.front().delay==10,"录制动作或开头等待无法回放");
    Recorder shortcut;
    shortcut.stopKey = VK_F4;
    shortcut.keyboard = true;
    key.vkCode = VK_F4;
    Require(!shortcut.OnKey(WM_SYSKEYDOWN,key,true) && !shortcut.OnKey(WM_SYSKEYUP,key,true) &&
            !shortcut.reason, "功能键组合不应结束录制");
    Require(shortcut.OnKey(WM_KEYDOWN,key) && shortcut.OnKey(WM_KEYDOWN,key) &&
            !shortcut.reason && shortcut.OnKey(WM_KEYUP,key) && shortcut.reason &&
            shortcut.Finish(100).size()==2, "单独使用功能键应在松开时停止，且不进入录制动作");
    RecordingShortcutPress prepared;
    prepared.Reset(true);
    Require(prepared.Update(true, false) == ShortcutInput::Ignore &&
            prepared.Update(false, false) == ShortcutInput::Ignore &&
            prepared.Update(true, false) == ShortcutInput::Consume &&
            prepared.Update(true, false) == ShortcutInput::Consume &&
            prepared.Update(false, false) == ShortcutInput::Released &&
            prepared.Update(false, false) == ShortcutInput::Ignore,
            "准备时已按住的键或系统重复按键不应启动录制");
    Recorder corner;
    for (const POINT point : {POINT{-100, 80}, POINT{-90, 80}, POINT{-90, 95}}) {
        mouse.pt = point;
        corner.OnMouse(WM_MOUSEMOVE, mouse);
    }
    Require(corner.Finish(100).size() == 3, "鼠标轨迹转角被合并");
    Recorder capped;
    capped.OnMouse(WM_LBUTTONDOWN,mouse);
    for(size_t i=0;i<limit-2;++i) capped.OnMouse(WM_MOUSEWHEEL,mouse);
    Require(capped.reason && capped.Finish(100).size()==limit,"录制未为松开动作预留空间");
}

namespace {
constexpr int desktopPageId=101;
Logger logger;
std::unique_ptr<Backend> backend;
std::unique_ptr<Engine> engine;
std::unique_ptr<Recorder> recorder;
bool recordingTimerActive = false;
MouseTrail mouseTrail;
bool resumeMacros=false;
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

constexpr int initialWindowWidth = 1430;
constexpr int initialWindowHeight = 860;
constexpr int resizeBorder = 8;
constexpr std::pair<const wchar_t*, LRESULT> resizeCommands[] = {
    {L"resize:nw", HTTOPLEFT}, {L"resize:n", HTTOP}, {L"resize:ne", HTTOPRIGHT},
    {L"resize:w", HTLEFT}, {L"resize:e", HTRIGHT},
    {L"resize:sw", HTBOTTOMLEFT}, {L"resize:s", HTBOTTOM}, {L"resize:se", HTBOTTOMRIGHT}
};
std::vector<LRESULT> checkedResizeCommands;
constexpr UINT_PTR recordingTimerId=3;
constexpr UINT trayIconId=1;
constexpr UINT trayMessage=WM_APP+2;
constexpr UINT closeChoiceMessage=WM_APP+3;
constexpr UINT resizeWindowMessage=WM_APP+4;
constexpr UINT recordingShortcutMessage=WM_APP+5;
constexpr int exitProgram=100;
constexpr int hideToTray=101;
constexpr int openMainWindow=102;
constexpr int restoreClosePrompt=103;
bool trayAvailable=false;
bool trayUsesVersion4=false;
bool macroStateReady=false;
bool firstFrameShown=false;
bool startupCloaked=false;
constexpr UINT_PTR startupTimerId=4;
constexpr UINT restoreWindowMessage=WM_APP+6;
constexpr UINT presentWindowMessage=WM_APP+7;
bool showLoopNotice=true;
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
    wcscpy_s(icon.szTip,recorder?L"按键助手 · 正在录制":
        enabled?L"按键助手 · 宏已启用":L"按键助手 · 宏已关闭");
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
    if(!firstFrameShown) return;
    ShowWindow(hwnd,IsIconic(hwnd)?SW_RESTORE:SW_SHOW);
    SetForegroundWindow(hwnd);
}

void RestoreClosePrompt(HWND hwnd) {
    try {
        UpdateSoftwareSettings(dataRoot,{{"closeAction","ask"}});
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
            UpdateSoftwareSettings(dataRoot,{{"closeAction",action==hideToTray?"tray":"exit"}});
            rememberedCloseAction=action;
        } catch(const std::exception& error) {
            logger.Write(true,error.what());
            MessageBoxW(hwnd,L"无法保存关闭方式，下次仍会提示。",L"按键助手",MB_OK|MB_ICONWARNING);
        }
    }
    ApplyCloseAction(hwnd,action);
}

ToggleShortcut toggleKey;
int toggleHotkeyId=0;
HHOOK f12Hook=nullptr;
bool f12Down=false;
HHOOK recordingShortcutHook=nullptr;
int recordingShortcutKey=0, recordingShortcutVersion=0;
bool recordingShortcutPending=false;
RecordingShortcutPress recordingShortcutPress;

void DisarmRecordingShortcut() {
    if (recordingShortcutHook) UnhookWindowsHookEx(recordingShortcutHook);
    recordingShortcutHook = nullptr;
    recordingShortcutKey = recordingShortcutVersion = 0;
    recordingShortcutPending = false;
}

LRESULT CALLBACK RecordingShortcutHook(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && recordingShortcutKey && IsWindowVisible(window) && !choosingClose) {
        const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if (key.vkCode == static_cast<DWORD>(VK_F1 + recordingShortcutKey - 1) && !(key.flags & LLKHF_INJECTED)) {
            const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            const auto input = recordingShortcutPress.Update(down, HasRecordingShortcutModifier(key));
            if (input == ShortcutInput::Released)
                PostMessageW(window, recordingShortcutMessage, recordingShortcutVersion, 0);
            if (input != ShortcutInput::Ignore) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK F12Shortcut(int code, WPARAM message, LPARAM data) {
    if(code==HC_ACTION) {
        const auto& key=*reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if(key.vkCode==VK_F12 && !(key.flags & LLKHF_INJECTED)) {
            if(message==WM_KEYUP || message==WM_SYSKEYUP) f12Down=false;
            else if(!f12Down) {
                f12Down=true;
                unsigned modifiers = 0;
                if (GetAsyncKeyState(VK_CONTROL) & 0x8000) modifiers |= MOD_CONTROL;
                if (GetAsyncKeyState(VK_SHIFT) & 0x8000) modifiers |= MOD_SHIFT;
                if (GetAsyncKeyState(VK_MENU) & 0x8000) modifiers |= MOD_ALT;
                if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) modifiers |= MOD_WIN;
                if (modifiers == toggleKey.modifiers)
                    PostMessageW(window,WM_HOTKEY,toggleHotkeyId,0);
            }
        }
    }
    return CallNextHookEx(nullptr,code,message,data);
}

bool RegisterToggle(int id, const ToggleShortcut& key) {
    if(key.vk!=VK_F12) return RegisterHotKey(window,id,MOD_NOREPEAT | key.modifiers,key.vk)!=FALSE;
    f12Down=false;
    f12Hook=SetWindowsHookExW(WH_KEYBOARD_LL,F12Shortcut,GetModuleHandleW(nullptr),0);
    return f12Hook!=nullptr;
}

void UnregisterToggle(int id, const ToggleShortcut& key) {
    if(key.vk!=VK_F12) UnregisterHotKey(window,id);
    else if(f12Hook) {
        UnhookWindowsHookEx(f12Hook);
        f12Hook=nullptr;
    }
}

void ReplyShortcut(bool saved, const std::string& error={}) {
    if(browser) browser->PostWebMessageAsJson(Wide(Json{
        {"type","shortcut-result"},{"key",toggleKey.label},{"saved",saved},{"error",error}
    }.dump()).c_str());
}

void ChangeShortcut(const ToggleShortcut& key) {
    if(key.label==toggleKey.label && toggleHotkeyId) { ReplyShortcut(true);return; }
    if(recordingShortcutKey && key.functionNumber()==recordingShortcutKey) { ReplyShortcut(false,"该按键已用于准备中的录制，请另选按键。");return; }
    const int nextId=toggleHotkeyId==100 ? 101 : 100;
    const bool reuseHook = f12Hook && key.vk == VK_F12;
    if(!reuseHook && !RegisterToggle(nextId,key)) {
        ReplyShortcut(false,"该快捷键无法注册，可能已被其他程序占用。");return;
    }
    try {
        UpdateSoftwareSettings(dataRoot,{{"toggleKey",key.functionNumber() ? Json(key.functionNumber()) : Json(key.label)}});
    } catch(const std::exception& error) {
        if(!reuseHook) UnregisterToggle(nextId,key);
        logger.Write(true,error.what());
        ReplyShortcut(false,"保存快捷键失败，仍使用原设置。");return;
    }
    if(toggleHotkeyId && !reuseHook) UnregisterToggle(toggleHotkeyId,toggleKey);
    toggleHotkeyId=nextId;
    toggleKey=key;
    ReplyShortcut(true);
}

void SetRecordingShortcut(const Json& message) {
    DisarmRecordingShortcut();
    if (checking || recorder) return;
    const int key = RecordingNumber(message, "key", 0, 12);
    if (!key) return;
    const int version = RecordingNumber(message, "version", 1);
    std::string error;
    if (key == toggleKey.functionNumber() && toggleHotkeyId) {
        error = "该按键已用于宏总开关，请另选录制快捷键。";
    } else {
        recordingShortcutPress.Reset((GetAsyncKeyState(VK_F1 + key - 1) & 0x8000) != 0);
        recordingShortcutHook = SetWindowsHookExW(WH_KEYBOARD_LL, RecordingShortcutHook, GetModuleHandleW(nullptr), 0);
        if (recordingShortcutHook) {
            recordingShortcutKey = key;
            recordingShortcutVersion = version;
        } else {
            error = "无法启用后台录制快捷键，仍可点击「开始录制」。";
        }
    }
    if (!error.empty() && browser)
        browser->PostWebMessageAsJson(Wide(Json{{"type","record-shortcut-error"},{"version",version},{"message",error}}.dump()).c_str());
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
void ReplyToRequest(const Json& message) {
    int code=0;
    auto result=backend->Request(message.at("method"),message.at("path"),message.at("body"),code);
    const Json response={{"type","api-response"},{"id",message.at("id")},{"status",code},{"data",std::move(result)}};
    browser->PostWebMessageAsJson(Wide(response.dump()).c_str());
}
void ToggleMacros() {
    if(!browser||!macroStateReady||recorder) return;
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

void ReplyRecording(const Json& payload) {
    if(browser) browser->PostWebMessageAsJson(Wide(payload.dump()).c_str());
}

void EndRecording(bool keep, const char* reason="") {
    if(!recorder) return;
    Json events;
    DWORD endedAt = 0;
    try {
        if(keep) events=recorder->Finish(GetTickCount(), &endedAt);
    } catch(const std::exception&) {
        ReplyRecording({{"type","record-error"},{"message","无法读取本次录制，请重试。"}});
        keep=false;
    }
    if(recordingTimerActive) {
        KillTimer(window,recordingTimerId);
        recordingTimerActive=false;
    }
    recorder.reset();
    SetWindowTextW(window,L"按键助手");
    try {
        engine->SetEnabled(resumeMacros);
    } catch(const std::exception&) {
        if(browser) browser->PostWebMessageAsJson(LR"({"type":"macro-status","enabled":false,"message":"录制已结束，请重新启用宏。"})");
    }
    UpdateTrayIcon(window);
    if(keep) {
        Json result{{"type","record-finished"},{"reason",reason},{"endedAt",endedAt}};
        result["events"]=std::move(events);
        ReplyRecording(result);
    }
}

void StartRecording(const Json& message) {
    if(recorder) return;
    const int version = message.value("version", 0);
    const int shortcut = message.contains("shortcut") ? RecordingNumber(message, "shortcut", 0, 12) : 0;
    const bool backgroundStart = version && recordingShortcutPending &&
        version == recordingShortcutVersion && shortcut == recordingShortcutKey;
    DisarmRecordingShortcut();
    if(checking || !macroStateReady || !IsWindowVisible(window) || choosingClose ||
            (version && !backgroundStart) || (!backgroundStart && (GetForegroundWindow()!=window || IsIconic(window)))) {
        ReplyRecording({{"type","record-error"},{"message","请在按键助手窗口内开始录制。"}});
        return;
    }
    resumeMacros=engine->Enabled();
    engine->Disable();
    try {
        recorder=std::make_unique<Recorder>();
        recorder->Start(window,message.value("keyboard",false),message.value("mouse",false),
                        shortcut ? VK_F1 + shortcut - 1 : 0);
    } catch(const std::exception&) {
        EndRecording(false);
        ReplyRecording({{"type","record-error"},{"message","无法开始录制，请检查录制选项后重试。"}});
        return;
    }
    const auto title = shortcut
        ? L"正在录制 · F" + std::to_wstring(shortcut) + L" 停止 · 按键助手"
        : L"正在录制 · 按键助手";
    SetWindowTextW(window,title.c_str());
    UpdateTrayIcon(window);
    ReplyRecording({{"type","record-started"}});
    recordingTimerActive=SetTimer(window,recordingTimerId,33,nullptr)!=0;
}

void CheckRecording() {
    if(!recorder) return;
    if(const auto reason=recorder->StopReason()) EndRecording(true,reason);
    else if(auto update=recorder->PreviewUpdate(); !update.is_null()) ReplyRecording(update);
}

RECT WebViewContentBounds(RECT client) {
    // 把右侧滚动条留在网页内，右边缘和右下角由原生窗口接收鼠标。
    client.right = std::max(client.left, client.right - resizeBorder);
    client.bottom = std::max(client.top, client.bottom - resizeBorder);
    return client;
}

bool HasResizeEdges(HWND hwnd) {
    RECT rect{};
    GetWindowRect(hwnd, &rect);
    const int left = rect.left + 1, top = rect.top + 1;
    const int midX = (rect.left + rect.right) / 2, midY = (rect.top + rect.bottom) / 2;
    const int right = rect.right - 2, bottom = rect.bottom - 2;
    const POINT points[] = {{left, top}, {midX, top}, {right, top}, {left, midY},
                            {right, midY}, {left, bottom}, {midX, bottom}, {right, bottom}};
    static_assert(ARRAYSIZE(points) == ARRAYSIZE(resizeCommands));
    for (size_t i = 0; i < ARRAYSIZE(points); ++i) {
        if (SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(points[i].x, points[i].y)) != resizeCommands[i].second)
            return false;
    }
    return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(midX, midY)) == HTCLIENT;
}

ULONGLONG lastPing = 0;
bool awaitingHeartbeat = false;
void CheckLoadedPage() {
    browser->ExecuteScript(LR"JS((async()=>{
            const byId=id=>document.getElementById(id);
            const until=async condition=>{
                for(let i=0;i<100&&!condition();i++)await new Promise(r=>setTimeout(r,50));
                if(!condition())throw Error('等待设置界面响应超时');
            };
            const readState=async()=> (await (await appRequest('/api/state')).json()).state;
            const writeState=state=>appRequest('/api/state',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(state)});
            const report=fields=>window.chrome.webview.postMessage(JSON.stringify({type:'startup-check-result',...fields}));
            try {
                await document.fonts.ready;
                await until(()=>!byId('enable-macros').disabled);
                for (const y of [1, Math.floor(innerHeight / 2), innerHeight - 2]) {
                    for (const x of [1, Math.floor(innerWidth / 2), innerWidth - 2]) {
                        if (x === Math.floor(innerWidth / 2) && y === Math.floor(innerHeight / 2)) continue;
                        const down = new MouseEvent('mousedown', {bubbles:true, cancelable:true, clientX:x, clientY:y});
                        document.body.dispatchEvent(down);
                        if (down.defaultPrevented !== (x===1 || y===1)) throw Error('网页缩放边缘范围错误');
                    }
                }
                const state=await readState();
                const current=state.profiles.find(p=>p.id===state.selectedProfile);
                const label=byId('profile-label');
                const profileReady=label.getClientRects().length>0 && label.textContent===current?.name;
                const list=byId('macro-list');
                const count=list.childElementCount;
                const selectedIndex=()=>Array.from(list.children).findIndex(row=>row.getAttribute('aria-current')==='true');
                const originalIndex=selectedIndex();
                byId('add-macro').dispatchEvent(new MouseEvent('contextmenu',{button:2,cancelable:true}));
                const added=list.childElementCount===count+1 && selectedIndex()===count;
                const panel=byId('recorder'),start=byId('record-start');
                const inlineRecorder=added && Number(byId('macro-count').textContent)===count+1 &&
                    panel.matches('#editor section') && panel.getClientRects().length>0 &&
                    !document.querySelector('dialog[open],#open-recorder') &&
                    panel.contains(start) && start.getClientRects().length>0 && !start.disabled &&
                    byId('capture-keyboard').checked && byId('capture-mouse').checked;
                if(added) {
                    byId('record-cancel').click();
                    if(originalIndex>=0 && selectedIndex()!==originalIndex) list.children[originalIndex].click();
                }
                const recorderReady=inlineRecorder && list.childElementCount===count &&
                    Number(byId('macro-count').textContent)===count && selectedIndex()===originalIndex;
                const dialog=byId('shortcut-dialog'),save=byId('shortcut-save');
                byId('shortcut-settings').click();
                await until(()=>!save.disabled);
                const shortcutSettings=dialog.open && !byId('trigger-dispatch-row');
                save.click();
                await until(()=>!dialog.open);
                byId('profile-program').click();
                const programPickerReady=byId('program-dialog').open && !!byId('program-list') &&
                    !byId('program-other-settings') && !byId('program-settings-dialog');
                byId('program-close').click();
                byId('add-macro').click();
                byId('add-manual-macro').click();
                const playbackVerified=!Array.from(document.querySelectorAll('#sequence-keys button')).some(b=>b.textContent==='编辑键盘动作');
                await new Promise(r=>setTimeout(r,300));
                const restored=await writeState(state);
                const windows=await(await appRequest('/api/windows')).json();
                report({profileReady,title:document.title==='按键助手',fonts:document.fonts.size===0,controls:!byId('enable-macros').disabled,
                    macroDisabled:state.macroEnabled===false,demoDisabled:!location.search.includes('dev='),
                    apiSave:restored.ok,apiWindows:Array.isArray(windows.windows),
                    programPickerReady,playbackVerified,recorderReady,
                    shortcutSettings});
            } catch(e) { report({error:String(e)}); }
        })())JS",nullptr);
}

void PresentFirstFrame() {
    if(firstFrameShown) return;
    KillTimer(window,startupTimerId);
    if(startupCloaked) {
        const BOOL cloak=FALSE;
        if(FAILED(DwmSetWindowAttribute(window,DWMWA_CLOAK,&cloak,sizeof(cloak)))) {
            Fail("无法显示按键助手窗口。");
            return;
        }
    }
    firstFrameShown=true;
    ShowWindow(window,SW_SHOW);
    logger.Write(false,"主界面已显示");
    if(checking) CheckLoadedPage();
    else AddTrayIcon(window);
}

void Message(const std::wstring& text) {
    if(text==L"desktop-ready") {
        PostMessageW(window,presentWindowMessage,0,0);
        return;
    }
    if (text == L"macro-alive") {
        if (awaitingHeartbeat && GetTickCount64() - lastPing < 3000) engine->Heartbeat();
        awaitingHeartbeat = false;
        return;
    }
    if(text==L"close") { PostMessageW(window,closeChoiceMessage,0,0);return; }
    if(text==L"minimize") { ShowWindow(window,SW_MINIMIZE);return; }
    if(text==L"drag") { ReleaseCapture();SendMessageW(window,WM_NCLBUTTONDOWN,HTCAPTION,0);return; }
    if (text.rfind(L"resize:", 0) == 0) {
        for (size_t i = 0; i < ARRAYSIZE(resizeCommands); ++i) {
            const auto& [command, hit] = resizeCommands[i];
            if (text != command) continue;
            if (checking) {
                checkedResizeCommands.push_back(hit);
            } else {
                // 在 WebView2 消息回调返回后进入 Windows 的缩放消息循环。
                PostMessageW(window, resizeWindowMessage, hit, 0);
            }
            return;
        }
        return;
    }
    const bool wasEnabled=engine->Enabled();
    try {
        auto message=Json::parse(Utf8(text));auto type=message.value("type",std::string());
        if(type=="api-request") { ReplyToRequest(message);return; }
        if(type=="mouse-trail-clear") { mouseTrail.Clear();return; }
        if(type=="mouse-trail-draw") {
            if(checking || recorder || !IsWindowVisible(window) || IsIconic(window) ||
                GetForegroundWindow() != window) return;
            try {
                if (message.contains("bounds")) mouseTrail.Begin(window, message.at("bounds"));
                mouseTrail.Draw(message.at("points"), message.value("replace", false));
            } catch(const std::exception& error) {
                mouseTrail.Clear();
                logger.Write(true,std::string("鼠标轨迹预览失败：")+error.what());
                ReplyRecording({{"type","mouse-trail-error"}});
            }
            return;
        }
        if(type=="record-start") { mouseTrail.Clear();StartRecording(message);return; }
        if(type=="record-shortcut") { SetRecordingShortcut(message);return; }
        if(type=="record-stop") { EndRecording(true);return; }
        if(type=="record-cancel") { EndRecording(false);return; }
        if(type=="startup-check-result"&&checking) {
            RECT outer,inner;GetWindowRect(window,&outer);GetClientRect(window,&inner);
            message["nativeFrame"]=outer.right-outer.left==inner.right&&outer.bottom-outer.top==inner.bottom;
            message["resizeEdges"] = HasResizeEdges(window);
            RECT webBounds{};
            controller->get_Bounds(&webBounds);
            const RECT content = WebViewContentBounds(inner);
            message["webViewReservesResizeEdges"] = EqualRect(&webBounds, &content) != FALSE;
            // 网页只处理上边和左边，右侧和底部的原生边缘由 HasResizeEdges 独立验收。
            const std::vector<LRESULT> expected{HTTOPLEFT, HTTOP, HTTOP, HTLEFT, HTLEFT};
            message["webResizeCommands"] = checkedResizeCommands == expected;
            message["firstFrame"] = firstFrameShown && IsWindowVisible(window) && message.value("profileReady",false);
            // 程序化缩放用于验收 WebView 布局，避免 CI 小屏幕的最大跟踪尺寸限制测试窗口。
            constexpr UINT checkResizeFlags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING;
            const bool enlarged = SetWindowPos(window, nullptr, 0, 0, inner.right + 80, inner.bottom + 60,
                checkResizeFlags);
            RECT expanded{};
            controller->get_Bounds(&expanded);
            message["resizeUpdatesWebView"] = enlarged && expanded.right == webBounds.right + 80 &&
                expanded.bottom == webBounds.bottom + 60;
            SetWindowPos(window, nullptr, 0, 0, inner.right, inner.bottom,
                checkResizeFlags);
            ShowWindow(window,SW_MINIMIZE);message["minimize"]=IsIconic(window)!=FALSE;ShowWindow(window,SW_RESTORE);
            bool passed=true;for(const char* key:{"firstFrame","title","fonts","controls","macroDisabled","demoDisabled","apiSave","apiWindows","programPickerReady","shortcutSettings","playbackVerified","recorderReady"}) passed=passed&&message.value(key,false);
            passed=passed&&message.value("nativeFrame",false)&&message.value("resizeEdges",false)&&message.value("webViewReservesResizeEdges",false)&&
                message.value("webResizeCommands",false)&&message.value("resizeUpdatesWebView",false)&&message.value("minimize",false);
            AtomicWrite(dataRoot/L"启动验收.json",message.dump(2));exitCode=passed?0:1;PostMessageW(window,WM_CLOSE,0,0);return;
        }
        if(type=="shortcut-get") { ReplyShortcut(false);return; }
        if(type=="shortcut-set") {
            try {
                const auto key = ParseToggleShortcut(message.at("key"));
                if(checking) ReplyShortcut(key.label==toggleKey.label);
                else ChangeShortcut(key);
            } catch(const std::exception&) { ReplyShortcut(false,"快捷键无效，请重新录入。"); }
            return;
        }
        if(type=="macro-state") {
            const bool enabled=!checking&&message.value("enabled",false);
            engine->Apply(!recorder&&enabled,ParseProfile(message.value("profile",Json::object())),InputMethod::KeybdEvent);
            if(recorder) resumeMacros=enabled;
            showLoopNotice = message.value("showLoopNotice", true);
            macroStateReady=true;
        }
    } catch(const std::exception& error) {
        resumeMacros=false;
        engine->Disable();
        logger.Write(true,std::string("应用宏配置失败：")+error.what());
        if(browser) browser->PostWebMessageAsJson(LR"({"type":"macro-status","enabled":false,"message":"无法启用宏，请查看错误日志。"})");
    }
    if(wasEnabled!=engine->Enabled()) UpdateTrayIcon(window);
}
void UpdateWebViewBounds(HWND hwnd) {
    RECT client{};
    GetClientRect(hwnd, &client);
    controller->put_Bounds(WebViewContentBounds(client));
}
void Ready() {
    EventRegistrationToken token{};
    browser->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>([](ICoreWebView2*,ICoreWebView2WebMessageReceivedEventArgs* args)->HRESULT {
        LPWSTR source=nullptr,text=nullptr;
        args->get_Source(&source);
        if(source && wcscmp(source,L"about:blank")==0 && SUCCEEDED(args->TryGetWebMessageAsString(&text))) {
            Message(text);
        }
        CoTaskMemFree(source);
        CoTaskMemFree(text);
        return S_OK;
    }).Get(),&token);
    browser->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>([initial=true](ICoreWebView2*,ICoreWebView2NavigationStartingEventArgs* args) mutable ->HRESULT {
        // 只接受下方 NavigateToString 发起的首次加载。后续跳转和刷新都不能替换内嵌页面。
        if(!std::exchange(initial,false)) args->put_Cancel(TRUE);
        return S_OK;
    }).Get(),&token);
    browser->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>([](ICoreWebView2*,ICoreWebView2ProcessFailedEventArgs*)->HRESULT {
        mouseTrail.Clear();
        DisarmRecordingShortcut();
        EndRecording(false);
        return S_OK;
    }).Get(),&token);
    browser->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>([](ICoreWebView2*,ICoreWebView2NewWindowRequestedEventArgs* args)->HRESULT {
        args->put_Handled(TRUE);
        BOOL userInitiated=FALSE;
        LPWSTR uri=nullptr;
        args->get_IsUserInitiated(&userInitiated);
        args->get_Uri(&uri);
        constexpr wchar_t website[]=L"https://macro.215656.xyz/";
        if(userInitiated && uri && wcscmp(uri,website)==0) {
            if(reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",website,nullptr,nullptr,SW_SHOWNORMAL))<=32)
                logger.Write(true,"无法打开按键助手官网。");
        }
        CoTaskMemFree(uri);
        return S_OK;
    }).Get(),&token);
    ComPtr<ICoreWebView2Settings> settings;browser->get_Settings(&settings);settings->put_AreDevToolsEnabled(FALSE);settings->put_AreDefaultContextMenusEnabled(FALSE);
    engine->OnStatus([](bool enabled,const std::string& message) { if(browser) browser->PostWebMessageAsJson(Wide(Json{{"type","macro-status"},{"enabled",enabled},{"message",message}}.dump()).c_str()); });
    browser->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>([](ICoreWebView2*,ICoreWebView2NavigationCompletedEventArgs* args)->HRESULT {
        BOOL success=FALSE;
        args->get_IsSuccess(&success);
        if(!success&&!firstFrameShown) Fail("网页导航失败");
        return S_OK;
    }).Get(),&token);
    UpdateWebViewBounds(window);
    if(FAILED(browser->NavigateToString(Wide(Resource(desktopPageId)).c_str()))) Fail("无法加载内嵌界面。");
}
std::weak_ptr<Engine::Job> displayedNoticeJob;

LRESULT CALLBACK LoopNoticeProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_COMMAND && LOWORD(wParam) == 1 && HIWORD(wParam) == BN_CLICKED) {
        if (auto job = displayedNoticeJob.lock()) SetEvent(job->cancellation);
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void UpdateLoopNotice(HWND owner, const std::shared_ptr<Engine::Job>& job = {}) {
    static HWND notice = nullptr, description = nullptr, action = nullptr;
    displayedNoticeJob = job;
    if (!job) {
        if (notice) DestroyWindow(notice);
        notice = nullptr;
        return;
    }
    const bool holding = job->holdingLast.load(std::memory_order_acquire);
    const auto buttonText = holding ? L"松开" : L"停止循环";
    auto text = holding ? L"正在按住 " + job->heldKeyName : L"正在循环 " + job->loopKeyNames;
    if (job->stopOnRelease) text += L"\r\n松开触发键停止";
    else text += holding ? L"\r\n再按触发键松开" : L"\r\n再按触发键停止";
    if (toggleHotkeyId) text += L"，或按 " + Wide(toggleKey.label) + L" 关闭全部宏";
    if (!notice) {
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = LoopNoticeProcedure;
        cls.lpszClassName = L"KeyAssistantLoopNotice";
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        notice = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
            cls.lpszClassName, L"宏运行提示", WS_POPUP | WS_BORDER,
            0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
        if (!notice) return;
        description = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
            0, 0, 0, 0, notice, nullptr, cls.hInstance, nullptr);
        action = CreateWindowW(L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            0, 0, 0, 0, notice, reinterpret_cast<HMENU>(1), cls.hInstance, nullptr);
        if (!description || !action) {
            DestroyWindow(notice);
            notice = nullptr;
            return;
        }
        const auto font = reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT));
        SendMessageW(description, WM_SETFONT, font, FALSE);
        SendMessageW(action, WM_SETFONT, font, FALSE);
    }
    wchar_t currentText[512]{}, currentButton[32]{};
    GetWindowTextW(description, currentText, ARRAYSIZE(currentText));
    GetWindowTextW(action, currentButton, ARRAYSIZE(currentButton));
    if (text != currentText) SetWindowTextW(description, text.c_str());
    if (std::wstring_view(buttonText) != currentButton) SetWindowTextW(action, buttonText);

    HWND target = GetForegroundWindow();
    if (!target) target = owner;
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const UINT dpi = GetDpiForWindow(target);
    const int width = MulDiv(400, dpi ? dpi : 96, 96);
    const int height = MulDiv(76, dpi ? dpi : 96, 96);
    const int margin = MulDiv(16, dpi ? dpi : 96, 96);
    const int x = monitor.rcWork.right - width - margin;
    const int y = monitor.rcWork.bottom - height - margin;
    RECT current{};
    GetWindowRect(notice, &current);
    if (!IsWindowVisible(notice) || current.left != x || current.top != y ||
        current.right-current.left != width || current.bottom-current.top != height) {
        const int buttonWidth = MulDiv(82, dpi ? dpi : 96, 96);
        const int buttonHeight = MulDiv(28, dpi ? dpi : 96, 96);
        const int padding = MulDiv(10, dpi ? dpi : 96, 96);
        MoveWindow(description, padding, padding, width-buttonWidth-3*padding, height-2*padding, TRUE);
        MoveWindow(action, width-buttonWidth-padding, (height-buttonHeight)/2, buttonWidth, buttonHeight, TRUE);
        SetWindowPos(notice, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

LRESULT CALLBACK Procedure(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam) {
    if (message == recordingShortcutMessage) {
        if (recordingShortcutHook && wParam == static_cast<WPARAM>(recordingShortcutVersion) &&
            !recorder && IsWindowVisible(hwnd) && !choosingClose) {
            recordingShortcutPending = true;
            ReplyRecording({{"type","record-shortcut-pressed"},{"version",recordingShortcutVersion}});
        }
        return 0;
    }
    if (message == resizeWindowMessage) {
        const int primaryButton = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
        POINT cursor{};
        if ((GetAsyncKeyState(primaryButton) & 0x8000) && GetCursorPos(&cursor)) {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, wParam, MAKELPARAM(cursor.x, cursor.y));
        }
        return 0;
    }
    if(message==presentWindowMessage) { PresentFirstFrame();return 0; }
    if(message==restoreWindowMessage) { RestoreMainWindow(hwnd);return 0; }
    if(firstFrameShown&&!checking&&browser&&taskbarCreated&&message==taskbarCreated) {
        AddTrayIcon(hwnd);
        return 0;
    }
    if(message==closeChoiceMessage) {
        mouseTrail.Clear();
        EndRecording(true);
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
    if(message==WM_NCPAINT) return 0;
    if(message==WM_NCHITTEST) { RECT rect;GetWindowRect(hwnd,&rect);int x=GET_X_LPARAM(lParam)-rect.left,y=GET_Y_LPARAM(lParam)-rect.top;bool l=x<resizeBorder,r=x>=rect.right-rect.left-resizeBorder,t=y<resizeBorder,b=y>=rect.bottom-rect.top-resizeBorder;return t&&l?HTTOPLEFT:t&&r?HTTOPRIGHT:b&&l?HTBOTTOMLEFT:b&&r?HTBOTTOMRIGHT:l?HTLEFT:r?HTRIGHT:t?HTTOP:b?HTBOTTOM:HTCLIENT; }
    if(message==WM_GETMINMAXINFO) { auto info=reinterpret_cast<MINMAXINFO*>(lParam);info->ptMinTrackSize={initialWindowWidth,initialWindowHeight};return 0; }
    if(message==WM_SYSCOMMAND&&(wParam&0xfff0)==SC_MAXIMIZE) return 0;
    if(message==WM_DISPLAYCHANGE || (message==WM_SHOWWINDOW&&!wParam) ||
        (message==WM_ACTIVATE&&LOWORD(wParam)==WA_INACTIVE)) mouseTrail.Clear();
    if(message==WM_SHOWWINDOW&&!wParam) {
        recordingShortcutPending = false;
        recordingShortcutPress.Reset();
    }
    if(message==WM_SIZE&&controller) {
        if(wParam==SIZE_MINIMIZED) { mouseTrail.Clear();EndRecording(true,"窗口已最小化，录制已停止。"); }
        if(wParam!=SIZE_MINIMIZED) UpdateWebViewBounds(hwnd);
        return 0;
    }
    if(message==WM_TIMER) {
        if(wParam==1) {
            engine->Tick();
            if (!checking) UpdateLoopNotice(hwnd, showLoopNotice ? engine->NoticeJob() : nullptr);
            const auto now = GetTickCount64();
            if (browser && macroStateReady && now-lastPing >= (awaitingHeartbeat ? 3000 : 500)) {
                lastPing = now;
                awaitingHeartbeat = SUCCEEDED(browser->PostWebMessageAsString(L"macro-ping"));
            }
            if(!recordingTimerActive) CheckRecording();
        } else if(wParam==recordingTimerId) {
            if(recordingTimerActive) CheckRecording();
        } else if(wParam==startupTimerId&&!firstFrameShown) {
            KillTimer(hwnd,startupTimerId);
            Fail("加载按键助手界面超时，请重新启动。");
        } else if(wParam==2) Fail("窗口启动验收超时");
        return 0;
    }
    if(message==WM_HOTKEY && toggleHotkeyId && wParam==static_cast<WPARAM>(toggleHotkeyId)) {
        ToggleMacros();
        return 0;
    }
    if(message==WM_CLOSE) { UpdateLoopNotice(hwnd);mouseTrail.Clear();recorder.reset();engine->Disable();if(controller) controller->Close();browser.Reset();controller.Reset();DestroyWindow(hwnd);return 0; }
    if(message==WM_DESTROY) { UpdateLoopNotice(hwnd);DisarmRecordingShortcut();if(!checking) RemoveTrayIcon(hwnd);if(toggleHotkeyId) UnregisterToggle(toggleHotkeyId,toggleKey);PostQuitMessage(exitCode);return 0; }
    return DefWindowProcW(hwnd,message,wParam,lParam);
}
HWND CreateMainWindow(HINSTANCE instance) {
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = Procedure;
    cls.lpszClassName = L"KeyboardMacroNative";
    cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassW(&cls);
    const int x = (GetSystemMetrics(SM_CXSCREEN) - initialWindowWidth) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - initialWindowHeight) / 2;
    HWND hwnd = CreateWindowExW(0, cls.lpszClassName, L"按键助手",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, initialWindowWidth, initialWindowHeight, nullptr, nullptr, instance, nullptr);
    if (!hwnd) throw std::runtime_error("创建窗口失败");
    constexpr COLORREF noBorder = DWMWA_COLOR_NONE;
    if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder)))) {
        constexpr DWMNCRENDERINGPOLICY noFrame = DWMNCRP_DISABLED;
        DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &noFrame, sizeof(noFrame));
    }
    return hwnd;
}

void CheckMainWindowSize(HINSTANCE instance) {
    const HWND hwnd = CreateMainWindow(instance);
    RECT initial{}, larger{};
    GetWindowRect(hwnd, &initial);
    MINMAXINFO limits{};
    SendMessageW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    const int width = initial.right - initial.left;
    const int height = initial.bottom - initial.top;
    const bool edges = HasResizeEdges(hwnd);
    RECT client{};
    GetClientRect(hwnd, &client);
    const RECT content = WebViewContentBounds(client);
    const bool nativeResizeArea = client.right - content.right == resizeBorder &&
        client.bottom - content.bottom == resizeBorder && content.left == 0 && content.top == 0;
    const bool enlarged = SetWindowPos(hwnd, nullptr, 0, 0, width + 80, height + 60,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING) && GetWindowRect(hwnd, &larger) &&
        larger.right - larger.left == width + 80 && larger.bottom - larger.top == height + 60;
    DestroyWindow(hwnd);
    Require(limits.ptMinTrackSize.x == width && limits.ptMinTrackSize.y == height,
        "窗口最小尺寸与默认尺寸不一致");
    Require(edges, "八个窗口边缘的缩放命中异常");
    Require(nativeResizeArea, "WebView 未留出原生缩放区域");
    Require(enlarged, "程序化扩大窗口后尺寸不符");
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
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if(selfTest) { Require(!Resource(desktopPageId).empty(),"内嵌资源为空");Require(!Resource(107).empty(),"许可证缺失");SelfTest(dataRoot,logger);if(fs::exists(dataRoot/ConfigName)||fs::exists(dataRoot/IndexName)||fs::exists(dataRoot/ProfileFolder/IndexName)||fs::exists(dataRoot/ProfileFolder/SettingsName)) { MigrateProfileFolder(dataRoot);Backend migration(dataRoot,logger);Require(!migration.Load().is_null(),"配置迁移验收失败"); }Recorder::SelfCheck();Require(MouseTrail::CheckPixels(),"鼠标轨迹覆盖层坐标或连续性错误");CheckWebViewStartup(dataRoot,logger);CheckMainWindowSize(instance);return 0; }
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        if(dialogCheck) { Json receipt;int selected=WebViewGuide([] { return false; },true,&receipt);receipt["cancel_exits"]=selected==IDCANCEL;AtomicWrite(dataRoot/L"WebView2引导窗口验收.json",receipt.dump(2));for(const auto& item:receipt.items()) if(!item.value().get<bool>()) return 1;CoUninitialize();return 0; }
        Handle instanceMutex(!checking?CreateMutexW(nullptr,FALSE,L"Local\\KeyboardMacroNativeInstance"):nullptr);
        if(!checking&&!instanceMutex.value) throw std::runtime_error("无法建立单实例保护");
        if(!checking&&GetLastError()==ERROR_ALREADY_EXISTS) { auto existing=FindWindowW(L"KeyboardMacroNative",nullptr);if(existing) PostMessageW(existing,restoreWindowMessage,0,0);return 0; }
        if(!EnsureWebView(logger)) { CoUninitialize();return 0; }
        MigrateProfileFolder(dataRoot);
        backend=std::make_unique<Backend>(dataRoot,logger);engine=std::make_unique<Engine>(logger);
        engine->EnableWatchdog();
        window = CreateMainWindow(instance);
        engine->SetOwner(window);
        if(!checking) {
            try {
                const auto settings=LoadSoftwareSettings(dataRoot);
                const auto action=settings.value("closeAction","ask");
                if(action=="tray") rememberedCloseAction=hideToTray;
                if(action=="exit") rememberedCloseAction=exitProgram;
                if (settings.contains("toggleKey")) toggleKey = ParseToggleShortcut(settings.at("toggleKey"));
            } catch(const std::exception& error) { logger.Write(true,error.what()); }
            if(RegisterToggle(100,toggleKey)) toggleHotkeyId=100;
            else logger.Write(true,"宏总开关快捷键注册失败，可能已被占用");
        }
        SetTimer(window,1,100,nullptr);if(checking) SetTimer(window,2,45000,nullptr);
        // 主窗口参与合成，但在页面加载配置并完成首帧前不呈现给用户。
        const BOOL cloak=TRUE;
        startupCloaked=SUCCEEDED(DwmSetWindowAttribute(window,DWMWA_CLOAK,&cloak,sizeof(cloak)));
        if(startupCloaked) ShowWindow(window,SW_SHOWNOACTIVATE);
        SetTimer(window,startupTimerId,30000,nullptr);
        auto webData=override.empty()?LocalData()/L"键盘宏"/L"WebView2":dataRoot/L"WebView2";
        auto result=CreateCoreWebView2EnvironmentWithOptions(nullptr,webData.c_str(),nullptr,Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT result,ICoreWebView2Environment* value)->HRESULT {
            if(FAILED(result)||!value) { Fail("无法加载 WebView2，请安装微软 WebView2 运行环境。");return S_OK; }environment=value;
            auto created=environment->CreateCoreWebView2Controller(window,Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([](HRESULT status,ICoreWebView2Controller* view)->HRESULT {
                if(FAILED(status)||!view) { Fail("无法创建网页窗口");return S_OK; }
                controller=view;
                if(FAILED(controller->get_CoreWebView2(&browser))||!browser) { Fail("无法获取网页控件");return S_OK; }
                try { Ready(); } catch(const std::exception& error) { Fail(error.what()); }
                return S_OK;
            }).Get());
            if(FAILED(created)) Fail("无法初始化网页窗口。");
            return S_OK;
        }).Get());
        if(FAILED(result)) Fail("缺少 WebView2 运行环境。");
        MSG message;while(GetMessageW(&message,nullptr,0,0)>0) { TranslateMessage(&message);DispatchMessageW(&message); }
        engine.reset();environment.Reset();CoUninitialize();logger.Write(false,"C++ 主程序正常退出");return exitCode;
    } catch(const std::exception& error) { Fail(error.what());return 1; }
}
