using System.Diagnostics;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

namespace KeyboardMacro;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "--runtime-check")
        {
            using var output = new StreamWriter(Console.OpenStandardOutput(), new System.Text.UTF8Encoding(false));
            output.WriteLine(JsonSerializer.Serialize(new { clr = Environment.Version.ToString(), x64 = Environment.Is64BitProcess }));
            return;
        }
        if (args.Length == 1 && args[0] == "--webview-check")
        {
            try { _ = CoreWebView2Environment.GetAvailableBrowserVersionString(); }
            catch { Environment.ExitCode = 1; }
            return;
        }
        if (args.Length == 1 && args[0] == "--precision-check")
        {
            try { Environment.ExitCode = HighPrecisionTimeline.VerifyRuntime() ? 0 : 2; }
            catch { Environment.ExitCode = 1; }
            return;
        }
        if (args.Contains("--diagnostics-check"))
        {
            Console.SetError(new StreamWriter(Console.OpenStandardError(), new System.Text.UTF8Encoding(false)) { AutoFlush = true });
            try { DiagnosticsChecks.Run(ResolveSourceRoot(args)); }
            catch (Exception error)
            {
                Console.Error.WriteLine(error);
                Environment.ExitCode = 1;
            }
            return;
        }
        try
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            var sourceRoot = ResolveSourceRoot(args);
            HostLog.Configure(sourceRoot);
            var startupCheck = args.Contains("--startup-check");
            if (startupCheck && string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("KEYBOARD_MACRO_DATA_ROOT")))
                throw new InvalidOperationException("启动验收必须指定独立的 KEYBOARD_MACRO_DATA_ROOT，避免读写实际配置。");
            if (args.Contains("--diagnostics"))
            {
                foreach (var other in Process.GetProcesses())
                {
                    using (other)
                        if (other.Id != RuntimeCompat.ProcessId && (other.ProcessName.Equals("KeyboardMacro", StringComparison.OrdinalIgnoreCase) || other.ProcessName.StartsWith("按键助手-", StringComparison.OrdinalIgnoreCase)))
                            throw new InvalidOperationException("请先关闭已打开的按键助手，再启动卡顿诊断，避免两个宏同时发键。");
                }
            }
            using var diagnostic = args.Contains("--diagnostics") ? new RuntimeDiagnostics(sourceRoot) : null;
            HostLog.Info($"桌面宿主开始启动，版本 {typeof(Program).Assembly.GetName().Version}");
            Application.Run(new MainWindow(sourceRoot, startupCheck));
            HostLog.Info("桌面宿主正常退出");
        }
        catch (Exception error)
        {
            Environment.ExitCode = 1;
            HostLog.Error("桌面宿主启动失败", error);
            if (!args.Contains("--startup-check"))
                MessageBox.Show(error.ToString(), "按键助手启动失败", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    private static string ResolveSourceRoot(string[] args)
    {
        if (args.Length > 0 && File.Exists(Path.Combine(args[0], "dev.py")))
            return Path.GetFullPath(args[0]);

        var directory = new DirectoryInfo(AppContext.BaseDirectory);
        while (directory is not null)
        {
            if (File.Exists(Path.Combine(directory.FullName, "dev.py")))
                return directory.FullName;
            directory = directory.Parent;
        }
        throw new FileNotFoundException("找不到按键助手前端源码 dev.py。");
    }
}

internal sealed class MainWindow : Form
{
    private readonly string sourceRoot;
    private readonly WebView2 browser = new() { Dock = DockStyle.Fill };
    private readonly MacroEngine macroEngine = new();
    private Process? server;
    private readonly System.Windows.Forms.Timer diagnosticHeartbeat = new() { Interval = 100 };
    private long previousHeartbeat;
    private readonly bool startupCheck;
    private readonly System.Windows.Forms.Timer checkTimeout = new() { Interval = 45000 };

    internal MainWindow(string sourceRoot, bool startupCheck = false)
    {
        this.sourceRoot = sourceRoot;
        this.startupCheck = startupCheck;
        Text = "按键助手";
        Font = new Font("Segoe UI", 9f);
        FormBorderStyle = FormBorderStyle.None;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        MinimumSize = new Size(760, 560);
        ClientSize = new Size(1430, 860);
        AutoScaleMode = AutoScaleMode.Dpi;
        SetStyle(ControlStyles.ResizeRedraw, true);
        Controls.Add(browser);
        macroEngine.StatusChanged += PostMacroStatus;
        Shown += async (_, _) => await StartAsync();
        FormClosed += (_, _) => { checkTimeout.Dispose(); diagnosticHeartbeat.Dispose(); macroEngine.Dispose(); StopServer(); };
        if (startupCheck)
        {
            checkTimeout.Tick += (_, _) => { Environment.ExitCode = 1; HostLog.Error("启动验收超时", new TimeoutException("45 秒内未收到界面验收结果。")); Close(); };
            checkTimeout.Start();
        }
        if (RuntimeDiagnostics.Active is not null)
        {
            previousHeartbeat = Stopwatch.GetTimestamp();
            diagnosticHeartbeat.Tick += (_, _) =>
            {
                var now = Stopwatch.GetTimestamp();
                RuntimeDiagnostics.Active?.UiDelay.Record(Math.Max(0, RuntimeCompat.Elapsed(previousHeartbeat, now).TotalMilliseconds - 100));
                previousHeartbeat = now;
                if (RuntimeDiagnostics.Active is null) diagnosticHeartbeat.Stop();
            };
            diagnosticHeartbeat.Start();
        }
    }

    private async Task StartAsync()
    {
        try
        {
            var port = ReservePort();
            server = StartServer(port);
            var query = RuntimePaths.IsPackaged(sourceRoot) || startupCheck ? "desktop=1" : "dev=1&desktop=1";
            var url = $"http://127.0.0.1:{port}/?{query}";
            await WaitForServerAsync(url);

            var userData = RuntimePaths.WebViewData();
            var environment = await CoreWebView2Environment.CreateAsync(userDataFolder: userData);
            await browser.EnsureCoreWebView2Async(environment);
            browser.CoreWebView2.Settings.AreDevToolsEnabled = false;
            browser.CoreWebView2.Settings.AreDefaultContextMenusEnabled = false;
            browser.CoreWebView2.WebMessageReceived += (_, eventArgs) => HandleWindowCommand(eventArgs.TryGetWebMessageAsString());
            if (startupCheck)
                browser.CoreWebView2.NavigationCompleted += async (_, navigation) =>
                {
                    if (!navigation.IsSuccess) { Environment.ExitCode = 1; Close(); return; }
                    await browser.CoreWebView2.ExecuteScriptAsync("""
                        (async () => {
                          try {
                            await document.fonts.ready;
                            for (let i=0; i<100 && document.getElementById('enable-macros')?.disabled; i++)
                              await new Promise(resolve => setTimeout(resolve, 50));
                            const state = await (await fetch('/api/state')).json();
                            const check = {
                              type:'startup-check-result',
                              title:document.title === '按键助手',
                              fonts:document.fonts.size === 0 &&
                                getComputedStyle(document.documentElement).fontFamily.includes('system-ui') &&
                                document.fonts.check('14px system-ui', '按键助手'),
                              controls:!!document.getElementById('enable-macros') && !document.getElementById('enable-macros').disabled,
                              macroDisabled:state.state?.macroEnabled === false,
                              demoDisabled:new URLSearchParams(location.search).get('dev') !== '1'
                            };
                            window.chrome.webview.postMessage(JSON.stringify(check));
                          } catch(error) {
                            window.chrome.webview.postMessage(JSON.stringify({type:'startup-check-result',error:String(error)}));
                          }
                        })();
                        """);
                };
            browser.Source = new Uri(url);
        }
        catch (Exception error)
        {
            Environment.ExitCode = 1;
            HostLog.Error("加载界面失败", error);
            if (!startupCheck)
                MessageBox.Show(this, error is WebView2RuntimeNotFoundException ? "缺少 WebView2，请运行程序包中的“安装WebView2.exe”。" : error.Message, "按键助手启动失败", MessageBoxButtons.OK, MessageBoxIcon.Error);
            Close();
        }
    }

    private void HandleWindowCommand(string command)
    {
        if (command.StartsWith("{", StringComparison.Ordinal))
        {
            HandleMacroCommand(command);
            return;
        }
        switch (command)
        {
            case "minimize": WindowState = FormWindowState.Minimized; break;
            case "close": Close(); break;
            case "drag" when WindowState == FormWindowState.Normal:
                ReleaseCapture();
                SendMessage(Handle, 0x00A1, (IntPtr)2, IntPtr.Zero);
                break;
        }
    }

    private void HandleMacroCommand(string command)
    {
        try
        {
            using var document = JsonDocument.Parse(command);
            var root = document.RootElement;
            if (!root.TryGetProperty("type", out var type)) return;
            if (startupCheck && type.GetString() == "startup-check-result")
            {
                var pass = new[] { "title", "fonts", "controls", "macroDisabled", "demoDisabled" }
                    .All(key => root.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.True);
                File.WriteAllText(Path.Combine(sourceRoot, "logs", "启动验收.json"), command, new System.Text.UTF8Encoding(false));
                Environment.ExitCode = pass ? 0 : 1;
                if (!pass) HostLog.Error("启动验收失败", new InvalidOperationException(command));
                Close();
                return;
            }
            if (type.GetString() != "macro-state") return;
            var enabled = root.TryGetProperty("enabled", out var enabledProperty) && enabledProperty.GetBoolean();
            if (startupCheck) enabled = false;
            var profile = root.TryGetProperty("profile", out var profileProperty)
                ? profileProperty.Deserialize<MacroProfile>(new JsonSerializerOptions { PropertyNameCaseInsensitive = true })
                : null;
            macroEngine.Apply(enabled, profile);
        }
        catch (Exception error)
        {
            macroEngine.Disable("宏配置无效，已自动关闭。");
            HostLog.Error("应用宏配置失败", error);
        }
    }

    private void PostMacroStatus(string message) => PostMacroStatus(message, macroEngine.Enabled);

    private void PostMacroStatus(string message, bool enabled)
    {
        if (IsDisposed || browser.CoreWebView2 is null) return;
        if (InvokeRequired)
        {
            BeginInvoke(new Action(() => PostMacroStatus(message, enabled)));
            return;
        }
        browser.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(new { type = "macro-status", enabled, message }));
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        MaximizedBounds = Screen.FromHandle(Handle).WorkingArea;
    }

    protected override CreateParams CreateParams
    {
        get
        {
            var parameters = base.CreateParams;
            parameters.Style |= 0x00040000;
            parameters.Style &= ~0x00010000;
            return parameters;
        }
    }

    protected override void WndProc(ref Message message)
    {
        // 保留 WS_THICKFRAME 的系统缩放能力，但让网页覆盖包括顶边在内的整个窗口。
        // 否则 Windows 会在网页按钮上方保留一条无法由 CSS 覆盖的非客户区。
        const int wmNcCalcSize = 0x0083;
        if (message.Msg == wmNcCalcSize && message.WParam != IntPtr.Zero)
        {
            message.Result = IntPtr.Zero;
            return;
        }
        // 保留 WS_THICKFRAME 的系统缩放能力，但让网页覆盖包括顶边在内的整个窗口。
        // 否则 Windows 会在网页按钮上方保留一条无法由 CSS 覆盖的非客户区。
        const int wmNcCalcSize = 0x0083;
        if (message.Msg == wmNcCalcSize && message.WParam != IntPtr.Zero)
        {
            message.Result = IntPtr.Zero;
            return;
        }
        if (message.Msg == 0x0112 && ((long)message.WParam & 0xfff0) == 0xf030) return;
        const int wmNcHitTest = 0x0084;
        const int htClient = 1;
        base.WndProc(ref message);
        if (message.Msg != wmNcHitTest || message.Result != (IntPtr)htClient || WindowState != FormWindowState.Normal) return;
        var value = message.LParam.ToInt64();
        var point = PointToClient(new Point(unchecked((short)(value & 0xffff)), unchecked((short)((value >> 16) & 0xffff))));
        const int edge = 8;
        var left = point.X < edge;
        var right = point.X >= ClientSize.Width - edge;
        var top = point.Y < edge;
        var bottom = point.Y >= ClientSize.Height - edge;
        message.Result = (IntPtr)(top && left ? 13 : top && right ? 14 : bottom && left ? 16 : bottom && right ? 17 : left ? 10 : right ? 11 : top ? 12 : bottom ? 15 : htClient);
    }

    [DllImport("user32.dll")] private static extern bool ReleaseCapture();
    [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr handle, int message, IntPtr wParam, IntPtr lParam);

    private Process StartServer(int port)
    {
        var start = new ProcessStartInfo
        {
            FileName = RuntimePaths.Python(sourceRoot),
            Arguments = $"\"{Path.Combine(sourceRoot, "dev.py")}\" --no-browser --port {port}",
            WorkingDirectory = sourceRoot,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true
        };
        return Process.Start(start) ?? throw new InvalidOperationException("无法启动按键助手本地服务。");
    }

    private static int ReservePort()
    {
        var listener = new TcpListener(IPAddress.Loopback, 0);
        try
        {
            listener.Start();
            return ((IPEndPoint)listener.LocalEndpoint).Port;
        }
        finally { listener.Stop(); }
    }

    private async Task WaitForServerAsync(string url)
    {
        using var client = new HttpClient { Timeout = TimeSpan.FromMilliseconds(500) };
        for (var attempt = 0; attempt < 30; attempt++)
        {
            if (server?.HasExited == true)
            {
                var details = await server.StandardError.ReadToEndAsync();
                throw new InvalidOperationException(string.IsNullOrWhiteSpace(details)
                    ? "按键助手本地服务意外退出。"
                    : details.Trim());
            }
            try
            {
                using var response = await client.GetAsync(url);
                if (response.IsSuccessStatusCode) return;
            }
            catch (HttpRequestException) { }
            catch (TaskCanceledException) { }
            await Task.Delay(100);
        }
        throw new TimeoutException("等待按键助手界面启动超时。");
    }

    private void StopServer()
    {
        if (server is null) return;
        try
        {
            // 此服务只使用线程，不派生子进程；仅终止本窗口创建的 Python 进程。
            if (!server.HasExited) { server.Kill(); server.WaitForExit(5000); }
            server.Dispose();
        }
        catch { }
        finally { server = null; }
    }
}

internal static class HostLog
{
    private static string? directory;

    internal static void Configure(string sourceRoot)
    {
        directory = Path.Combine(sourceRoot, "logs");
        Directory.CreateDirectory(directory);
    }

    internal static void Info(string message) => Write("桌面运行.log", message);
    internal static void Error(string message, Exception error) => Write("桌面错误.log", $"{message}：{error}");

    private static void Write(string name, string message)
    {
        if (directory is null) return;
        var path = Path.Combine(directory, name);
        var bytes = System.Text.Encoding.UTF8.GetBytes($"{DateTime.Now:O} {message}{Environment.NewLine}");
        using var stream = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.ReadWrite);
        stream.Write(bytes, 0, bytes.Length);
    }
}
