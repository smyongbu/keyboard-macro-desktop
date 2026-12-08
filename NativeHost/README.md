# 按键助手 C++ 主程序

2026-11-21交付1.2.3：同步标题栏配置选择与开关布局、菜单重命名、逐行悬浮删除、生效程序同行，以及宏列表不压缩和填满侧栏修复。成品753,664字节，SHA-256为 `a0c17b27a17f5a71c0b26e12f8f271500a1e61ad1512494dc596b7caffc11140`。隔离成品验收（核心、配置API、真实WebView2、窗口和引导）通过，正式目录成品已启动并检查配置菜单；没有发送真实按键。首次构建检查复用了旧测试目录而触发迁移前置条件失败，随后全新隔离目录验收通过。桌面快捷方式已更新，旧版EXE保留。

2026-11-13交付1.2.2：配置改为EXE同目录的“按键助手配置.json”，首次启动复制旧配置，保留原文件且不覆盖已有便携配置。成品750,592字节（733KiB），SHA-256为 `d7b7fa6cd6d99fa903830605a5c37c29ccb2f83bc2940dbb615e9b7601c87140`。配置迁移、配置API、真实WebView2启动及安装引导回归全部通过。源码、配置和测试记录保留；下方旧版本路径仅作历史说明，不表示旧成品仍存在。

当前版本 1.2.17，版本唯一来源为上级 `Version.props`。C++17、Win32、WebView2、静态 MSVC CRT。网页仍使用上级正式 HTML/CSS/JavaScript；桌面版关闭演示分支并保留严格 CSP，没有新增原生主要界面。


1.2.1 新增启动前的 WebView2 检测，使用微软 `GetAvailableCoreWebView2BrowserVersionString` API，不凭 Edge 浏览器是否存在或注册表路径猜测。已安装且可用时直接创建窗口，不显示提示、不打开下载页。未检测到可用运行环境时，在创建网页窗口和宏执行器之前显示系统安装引导，按钮为“打开微软下载页／重新检测／退出”；打开页面后引导窗口保留，用户安装完成可重新检测并继续启动。不会自动下载或静默安装；取消正常退出。浏览器打开失败时提供可手动使用的官方完整网址。

原生引导使用 Common Controls 6 TaskDialog，组件清单内嵌到 EXE，不需要额外 manifest 文件。检测策略采用可注入依赖测试，覆盖跳过提示、缺失→打开下载页→重试成功、退出及浏览器打开失败；另以真实原生对话框和无障碍接口验证按钮文字、手动下载网址及取消。缺失状态在测试中模拟，没有卸载本机 WebView2；正常路径使用本机真实运行环境并验收网页启动。

历史 1.2.1 交付文件为742,400字节（725KiB），FileVersion／ProductVersion为1.2.1.0／1.2.1，SHA-256为 `825fb52c39e659572c645520f6abe534673cae3e0acee13dd6c25c3739b1aaa8`。已从交付目录中的最终文件完成检测策略、真实引导窗口和完整启动回归，证据位于 `logs\C++验收-20261113-211858\验收结果.json`。检测采用[微软官方API](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/webview2-idl)，引导使用[微软推荐的官方下载入口](https://learn.microsoft.com/microsoft-edge/webview2/concepts/distribution)。本轮没有修改宏执行器、卸载或重装本机运行环境。

历史 1.2.0 最终交付文件为 715,776 字节（699 KiB），SHA-256 为 `4ccb2724044626478d47b09e1ba460e2747e9d4d45f0a27a9bf86c654860d6e1`；已直接从交付文件复制并启动验收。完整证据位于 `logs\C++验收-20261113-190549\验收结果.json`。PE 实际版本为 1.2.0.0／1.2.0，导入项仅为 USER32、SHELL32、SHLWAPI、OLE32、VERSION、ADVAPI32、KERNEL32。该次验收全部通过，未发送真实按键。源码一键入口和可控失败日志也已验证；GitHub 工作流仅更新配置，本轮没有推送或运行云构建。

2026-11-13补充真实发键验收已通过，证据位于 `logs\真实发键-20261113-192552`。使用同一份 `engine.h` 编译独立测试驱动，启用真实全局钩子和默认 `keybd_event` 发送函数，由测试窗口的 Windows 键盘消息记录按下／释放及 QPC 时间。触发端直接调用 `Engine::Input` 模拟按住和松开，不是实体键盘输入；因此该验收证明真实输出、停止和计时路径，不证明交付 EXE 中实体键盘→钩子→网页宿主的完整人工链路。正式执行器及交付EXE均未改动。

| 设定按住／间隔（ms） | 接收端平均按住／间隔（ms） | 平均周期（ms） |
| --- | --- | --- |
| 25／20 | 25.56／20.21 | 45.77 |
| 30／50 | 30.55／50.22 | 80.77 |
| 5／5 | 5.68／5.14 | 10.82 |

停止命令之后收到释放的延迟为约1.52–2.93ms，总开关关闭约1.97ms；正在等待60秒的计时器被取消后约1.80ms内收到释放。停止后继续观察150ms没有新增连发，测试用 Ctrl/F13/F14/F15 均未保持按下。组合 Ctrl+F15 在接收端确认了 Ctrl 状态和反序释放，按住循环与保持末键也通过。独立测试1/5/25/100ms等待共260次，四组95%唤醒迟到均小于0.95ms，本次最大约1.15ms。Windows调度与输入队列仍有抖动，不能承诺每次精确或零延迟；极短5ms节奏相对误差更大。

复查命令：`.venv\Scripts\python.exe -X utf8 scripts\verify_real_input.py`。该命令会显示并激活专用窗口，测试时不要切换；发键阶段失焦立即停用，输出只使用测试窗口，结束后仅释放测试键。接收窗口单独解除输入法关联，避免中文输入法把测试F13改成VK_PROCESSKEY，不改变其他窗口设置。原始事件和失败尝试均保留在忽略Git的日志目录。

1.2.13 支持在设置中选择 Windows 按键发送接口。发送方式保存在各配置的 `inputMethod` 字段；旧文件中的全局值作为已有配置的初始值，缺省使用 `keybd_event`。运行中的宏切换方式时，通过原发送接口释放已按下的键；若 `SendInput` 调用失败，本轮宏停止，错误写入日志。

1.2.14 新增宏触发处理设置，旧配置默认直接处理。队列模式在钩子中判定原键是否需要拦截，通过窗口消息队列调度宏的启动和停止，宏步骤由原执行线程运行。

1.2.15 在每个配置的 `playbackMode` 中保存回放方式。QuickInput 模式复用上游 2026-11-26 普通前台键盘分支的虚拟键、扫描码及按下／松开标志，保留本程序的事件附加信息值 0，并检查 SendInput 返回值。手动动作由本程序执行，在相邻动作之间按设定的相对时长等待；取消或发键异常时反序释放仍按住的键。来源见 [QuickInput Input::State](https://github.com/ChiyukiGana/Quickinput/blob/0fa64459e2e8455947d35f43fc42b0ea4970dec3/source/src/tools/input.h#L31-L51)。

## 运行与依赖

成品是 `编译程序\按键助手-1.2.17-win-x64-C++.exe`。只需单独复制 EXE，常规运行不启动 Python、不加载 CLR、不解压配套文件。仍需要系统 WebView2，缺少时安装[微软 WebView2 Evergreen Runtime](https://developer.microsoft.com/en-us/microsoft-edge/webview2/#download-section)。支持范围为 Windows 10 1903及更新版本、Windows 11 的 x64；没有验证 Windows 7/8、32位或 ARM 版本。

配置保存于 EXE 同目录的 `按键助手配置.json`（按 EXE 实际路径定位，不随启动工作目录改变）。同目录没有配置时，自动复制 `%LOCALAPPDATA%\键盘宏\配置.json`，校验内容一致后启用，原文件保留；已有同目录配置时不覆盖。移动软件时一起复制 EXE 和配置文件，目录必须允许写入。原始 JSON 字段保留。修改先写同目录临时文件，再使用 Windows 原子替换，格式错误不会覆盖原文件。正常和错误日志分别保存于 `%LOCALAPPDATA%\按键助手\logs`，均为 UTF-8、共享操作编号、每份达到1MiB轮转。WebView2 浏览缓存仍保存于 `%LOCALAPPDATA%\键盘宏\WebView2`，属于浏览器正常数据，不是解压的程序依赖。

桌面网页地址为专用虚拟 HTTPS 来源 `https://keyboard-macro.local/`。所有网页和 API 请求由 WebView2 原生拦截处理，不开启 HTTP 监听端口；保留 `/api/state` 和 `/api/windows` 契约。禁止导航到其他来源或打开网页新窗口。页面不能任意读写文件或执行命令。

## 开发构建

Python 仅作为开发构建工具，不进入最终成品。项目 `.venv` 需 Python 3.11+。设置 `KEYBOARD_MACRO_MSVC_ROOT` 为包含 `VC\Tools\MSVC` 和 `Windows Kits\10` 的便携工具链根目录，未设置时尝试集合所在盘的 `X86\MSVC2022`。MSVC 和 Windows SDK 均选择已安装目录中的最新版本。便携工具链按源码所在盘定位，不依赖源码目录层级；适用于 GitHub 的浅层检出目录。

WebView2 SDK 固定为 1.0.4191.47；默认读取用户 NuGet 缓存，可用 `KEYBOARD_MACRO_WEBVIEW_SDK` 覆盖 SDK 根目录。C++ 依赖文件哈希位于 `dependencies.json`，构建前逐项核验；校验不符拒绝编译。nlohmann/json 3.12.0 单头文件与 MIT 许可证在 `third_party`。WebView2 SDK 使用其自有许可；许可证和 NOTICE 与 JSON 许可证均嵌入 EXE，可通过 `--licenses` 输出。QuickInput 键盘适配代码和上游 GPL-3.0 许可证位于 `third_party/quickinput`，许可证随 EXE 内嵌。

从源码根目录执行 `.venv\Scripts\python.exe -X utf8 scripts\build_native.py`。生成文件在忽略 Git 的 `dist\native`，使用 `/MT` 静态 CRT、WebView2 静态加载器。生成的资源和版本信息以当前源码及正式版本为准。此过程仅本地构建，没有上传代码。

`启动按键助手.cmd` 编译当前源码并打开新输出；`--check` 编译后运行无窗口检查；`--simulate-failure` 验证开发入口错误日志。中文和空格路径均使用结构化参数传递。旧 C# 源码仍保留在 `DesktopHost` 供历史对照，不再是默认启动入口。

## 验证

执行 `.venv\Scripts\python.exe -X utf8 scripts\verify_native.py`。脚本把 EXE 单独复制到中文和空格目录，设置独立 `KEYBOARD_MACRO_DATA_ROOT`，不读取真实配置、不向系统或游戏注入测试按键。

1.2.2 配置迁移测试覆盖逐字节一致、保留旧文件、已有配置不覆盖、损坏配置拒绝和无旧配置的首次运行。

核心自检通过真实执行器的输入处理和工作线程，将底层发送函数替换为捕获器，验证四种行为、循环多轮、注入事件忽略、组合键按下和反序释放、修饰键先松开、程序范围变化、关闭宏释放末键以及多宏完整序列互斥。配置接口验证读写、坏JSON拒绝和原配置保留；嵌入资源与许可证均检查存在。

真实 WebView2 窗口检查标题、系统字体、控件启用、关闭宏状态、正式模式、API读写及程序清单；原生宿主检查客户区覆盖整个窗口、角落缩放命中和最小化。正常关闭同样经过执行器停止与释放路径。PE检查确认x64且CLR目录为空，单文件目录没有生成附属文件。可控失败必须返回非零并写入独立错误日志。


验收证据位于 `logs\C++验收-*\验收结果.json`，不会提交到 Git。当前测试没有包含游戏内实测，也没有证明解决历史掉帧。

## 迁移选择

微软 [WebView2 Win32 官方样例](https://learn.microsoft.com/en-us/microsoft-edge/webview2/samples/webview2apissample)支持 C++ 与网页界面组合；JSON 使用 [nlohmann/json 3.12.0](https://github.com/nlohmann/json/tree/v3.12.0) 的 MIT 单头库。选择这一组合是为了保留正式网页界面和 Windows 按键协议，同时去掉 .NET、Python 和解压启动器。收藏数查询当次受 GitHub API 限制，未将未核实的数字写入记录。如果未来转向跨平台，需要重新选择窗口和按键接口。
