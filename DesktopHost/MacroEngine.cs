using System.Collections.Concurrent;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace KeyboardMacro;

internal sealed class MacroEngine : IDisposable
{
    private const int WhKeyboardLl = 13;
    private const int WmKeyDown = 0x0100;
    private const int WmKeyUp = 0x0101;
    private const int WmSysKeyDown = 0x0104;
    private const int WmSysKeyUp = 0x0105;
    private const uint LlkhfInjected = 0x10;
    private const uint KeyeventfExtendedkey = 0x0001;
    private const uint KeyeventfKeyup = 0x0002;
    private static readonly Action<byte, byte, uint, UIntPtr> NativeSend = keybd_event;
    private readonly HookProc hookProc;
    private static readonly ConcurrentDictionary<string, uint[]> VirtualKeyCache = new(StringComparer.OrdinalIgnoreCase);
    private static readonly ConcurrentDictionary<uint, ushort> ScanCodeCache = new();
    private readonly object stateLock = new();
    private readonly HashSet<uint> pressed = [];
    private readonly ConcurrentDictionary<string, CancellationTokenSource> running = new();
    private readonly SemaphoreSlim sequenceGate = new(1, 1);
    private MacroProfile profile = new();
    private IntPtr hook;
    private bool enabled;

    internal event Action<string>? StatusChanged;

    internal MacroEngine() => hookProc = KeyboardHook;

    internal bool Enabled => enabled;

    internal void Apply(bool shouldEnable, MacroProfile? nextProfile)
    {
        var next = nextProfile ?? new MacroProfile();
        bool programChanged;
        lock (stateLock)
        {
            programChanged = !string.Equals(profile.Program, next.Program, StringComparison.OrdinalIgnoreCase);
            profile = next;
        }
        if (programChanged) CancelAll(); else CancelInactiveMacros();
        if (shouldEnable == enabled) return;
        if (shouldEnable) Enable(); else Disable("宏已关闭。");
    }

    private void Enable()
    {
        hook = SetWindowsHookEx(WhKeyboardLl, hookProc, GetModuleHandle(null), 0);
        if (hook == IntPtr.Zero) throw new InvalidOperationException($"无法安装全局键盘监听，错误代码 {Marshal.GetLastWin32Error()}。");
        enabled = true;
        if (RuntimeDiagnostics.Active is { } diagnostic) Volatile.Write(ref diagnostic.Enabled, 1);
        HostLog.Info("全局宏引擎已启用；执行器使用旧游戏兼容按键事件、最低优先级线程和绝对时间轴");
        StatusChanged?.Invoke("宏已启用；Ctrl+Shift+F12 可紧急关闭。");
    }

    internal void Disable(string message = "宏已关闭。")
    {
        enabled = false;
        if (RuntimeDiagnostics.Active is { } diagnostic) Volatile.Write(ref diagnostic.Enabled, 0);
        CancelAll(waitForCompletion: true);
        lock (stateLock) pressed.Clear();
        if (hook != IntPtr.Zero)
        {
            UnhookWindowsHookEx(hook);
            hook = IntPtr.Zero;
        }
        HostLog.Info(message);
        StatusChanged?.Invoke(message);
    }

    private IntPtr KeyboardHook(int code, IntPtr wParam, IntPtr lParam)
    {
        var diagnostic = RuntimeDiagnostics.Active;
        if (diagnostic is null) return KeyboardHookCore(code, wParam, lParam);
        var started = Stopwatch.GetTimestamp();
        try { return KeyboardHookCore(code, wParam, lParam); }
        finally { diagnostic.Hook.Record(RuntimeDiagnostics.Elapsed(started)); }
    }

    private IntPtr KeyboardHookCore(int code, IntPtr wParam, IntPtr lParam)
    {
        if (code < 0 || !enabled) return CallNextHookEx(hook, code, wParam, lParam);
        var data = Marshal.PtrToStructure<KbdLlHookStruct>(lParam);
        if (RuntimeDiagnostics.Active is { } diagnostic)
        {
            // Windows 输入时间戳只有毫秒级精度，差值用于观察排队尖峰。
            if (data.Time != 0) diagnostic.InputAge.Record(unchecked((uint)Environment.TickCount - data.Time));
            if ((data.Flags & LlkhfInjected) != 0) Interlocked.Increment(ref diagnostic.InjectedEvents);
            else Interlocked.Increment(ref diagnostic.PhysicalEvents);
        }
        if ((data.Flags & LlkhfInjected) != 0) return CallNextHookEx(hook, code, wParam, lParam);
        var isDown = wParam == (IntPtr)WmKeyDown || wParam == (IntPtr)WmSysKeyDown;
        var isUp = wParam == (IntPtr)WmKeyUp || wParam == (IntPtr)WmSysKeyUp;
        if (!isDown && !isUp) return CallNextHookEx(hook, code, wParam, lParam);

        bool firstDown;
        lock (stateLock)
        {
            firstDown = isDown && pressed.Add(data.VkCode);
            if (isUp) pressed.Remove(data.VkCode);
        }

        if (isDown && data.VkCode == 0x7B && ModifierPressed(0x11) && ModifierPressed(0x10))
        {
            _ = Task.Run(() => Disable("已通过 Ctrl+Shift+F12 紧急关闭宏。"));
            return (IntPtr)1;
        }

        MacroProfile snapshot;
        lock (stateLock) snapshot = profile;
        if (!ForegroundMatches(snapshot.Program)) return CallNextHookEx(hook, code, wParam, lParam);

        var handled = false;
        foreach (var macro in snapshot.Macros)
        {
            if (!macro.Enabled) continue;
            if (macro.Behavior == "repeat")
            {
                var step = macro.Steps.FirstOrDefault(item => KeyToVirtualKey(item.Key) == data.VkCode);
                if (step is null) continue;
                var id = $"repeat:{macro.Id}:{data.VkCode}";
                if (firstDown) Start(id, (token, timeline) => RunLoop([step], snapshot.Program, token, timeline));
                if (isUp) Stop(id);
                handled = true;
                continue;
            }

            var trigger = ParseTrigger(macro.Trigger);
            if (trigger is null || trigger.Key != data.VkCode) continue;
            var triggerId = $"trigger:{macro.Id}:{data.VkCode}";
            if (isUp && macro.Behavior is "hold" or "latch")
            {
                Stop(triggerId);
                handled = true;
                continue;
            }
            if (!trigger.Modifiers.All(ModifierPressed)) continue;
            if (firstDown)
            {
                if (macro.Behavior == "hold") Start(triggerId, (token, timeline) => RunLoop(macro.Steps, snapshot.Program, token, timeline));
                else if (macro.Behavior == "latch") Start(triggerId, (token, timeline) => RunSerialized(snapshot.Program, token, timeline, () => RunHoldLast(macro.Steps, snapshot.Program, token, timeline)));
                else Start(triggerId, (token, timeline) => RunSerialized(snapshot.Program, token, timeline, () => RunOnce(macro.Steps, token, timeline, includeFinalGap: false)));
            }
            handled = true;
        }
        return handled ? (IntPtr)1 : CallNextHookEx(hook, code, wParam, lParam);
    }

    private bool ModifierPressed(uint vk)
    {
        lock (stateLock)
        {
            return vk switch
            {
                0x10 => pressed.Contains(0x10) || pressed.Contains(0xA0) || pressed.Contains(0xA1),
                0x11 => pressed.Contains(0x11) || pressed.Contains(0xA2) || pressed.Contains(0xA3),
                0x12 => pressed.Contains(0x12) || pressed.Contains(0xA4) || pressed.Contains(0xA5),
                0x5B => pressed.Contains(0x5B) || pressed.Contains(0x5C),
                _ => pressed.Contains(vk)
            };
        }
    }

    private void Start(string id, Action<CancellationToken, HighPrecisionTimeline> action)
    {
        if (running.ContainsKey(id)) return;
        var source = new CancellationTokenSource();
        if (!running.TryAdd(id, source)) { source.Dispose(); return; }
        var thread = new Thread(() =>
        {
            var diagnostic = RuntimeDiagnostics.Active;
            if (diagnostic is not null) Interlocked.Increment(ref diagnostic.Workers);
            HighPrecisionTimeline? timeline = null;
            try
            {
                timeline = new HighPrecisionTimeline();
                action(source.Token, timeline);
            }
            catch (OperationCanceledException) { }
            catch (Exception error) { HostLog.Error($"执行宏 {id} 失败", error); }
            finally
            {
                if (timeline is { Samples: > 0, MaximumLateMilliseconds: >= 2 })
                    HostLog.Info($"宏 {id} 调度抖动：平均 {timeline.AverageLateMilliseconds:F3} 毫秒，最大 {timeline.MaximumLateMilliseconds:F3} 毫秒，采样 {timeline.Samples} 次");
                if (diagnostic is not null) Interlocked.Decrement(ref diagnostic.Workers);
                timeline?.Dispose();
                if (running.TryRemove(id, out var completed)) completed.Dispose();
            }
        })
        {
            IsBackground = true,
            Name = $"按键宏-{id}",
            // DNF 进程可能以低优先级运行，宏线程使用最低优先级避免压过游戏渲染。
            Priority = ThreadPriority.Lowest
        };
        thread.Start();
    }

    private void Stop(string id)
    {
        if (running.TryGetValue(id, out var source)) source.Cancel();
    }

    private void RunLoop(IReadOnlyList<MacroStep> steps, string program, CancellationToken token, HighPrecisionTimeline timeline)
    {
        if (steps.Count == 0) return;
        while (!token.IsCancellationRequested && ForegroundMatches(program))
            RunSerialized(program, token, timeline, () => RunOnce(steps, token, timeline));
    }

    private void RunSerialized(string program, CancellationToken token, HighPrecisionTimeline timeline, Action action)
    {
        var diagnostic = RuntimeDiagnostics.Active;
        var waitStarted = diagnostic is null ? 0 : Stopwatch.GetTimestamp();
        sequenceGate.Wait(token);
        diagnostic?.SequenceWait.Record(RuntimeDiagnostics.Elapsed(waitStarted));
        try
        {
            token.ThrowIfCancellationRequested();
            if (!ForegroundMatches(program)) return;
            timeline.Reset();
            action();
        }
        finally
        {
            sequenceGate.Release();
        }
    }

    private static void RunHoldLast(IReadOnlyList<MacroStep> steps, string program, CancellationToken token, HighPrecisionTimeline timeline)
    {
        if (steps.Count == 0) return;
        for (var index = 0; index < steps.Count - 1; index++) RunStep(steps[index], token, timeline, includeGap: true);

        token.ThrowIfCancellationRequested();
        if (!ForegroundMatches(program)) return;
        var keys = StepToVirtualKeys(steps[steps.Count - 1].Key);
        if (keys.Length == 0) return;
        var pressedCount = 0;
        try
        {
            foreach (var key in keys) { SendKey(key, false); pressedCount++; }
            while (!token.IsCancellationRequested && ForegroundMatches(program)) timeline.Advance(10, token);
        }
        finally
        {
            for (var keyIndex = pressedCount - 1; keyIndex >= 0; keyIndex--) SendKey(keys[keyIndex], true);
        }
    }

    private static void RunOnce(IReadOnlyList<MacroStep> steps, CancellationToken token, HighPrecisionTimeline timeline, bool includeFinalGap = true)
    {
        for (var index = 0; index < steps.Count; index++)
        {
            RunStep(steps[index], token, timeline, includeFinalGap || index < steps.Count - 1);
        }
    }

    private static void RunStep(MacroStep step, CancellationToken token, HighPrecisionTimeline timeline, bool includeGap)
    {
        token.ThrowIfCancellationRequested();
        var keys = StepToVirtualKeys(step.Key);
        if (keys.Length == 0) return;
        var pressedCount = 0;
        try
        {
            foreach (var key in keys) { SendKey(key, false); pressedCount++; }
            timeline.Advance(RuntimeCompat.Clamp(step.Hold, 1, 60000), token);
        }
        finally
        {
            for (var keyIndex = pressedCount - 1; keyIndex >= 0; keyIndex--) SendKey(keys[keyIndex], true);
        }
        if (includeGap) timeline.Advance(RuntimeCompat.Clamp(step.Gap, 0, 60000), token);
    }

    private static uint[] StepToVirtualKeys(string? text) =>
        VirtualKeyCache.GetOrAdd(text ?? "", static value =>
            value
            .Split(new[] { '+' }, StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()).Where(part => part.Length > 0).ToArray()
            .Select(KeyToVirtualKey)
            .Where(key => key != 0)
            .Distinct()
            .ToArray());

    private static Trigger? ParseTrigger(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        var parts = text.Split(new[] { '+' }, StringSplitOptions.RemoveEmptyEntries).Select(part => part.Trim()).Where(part => part.Length > 0).ToArray();
        if (parts.Length == 0) return null;
        var key = KeyToVirtualKey(parts[parts.Length - 1]);
        if (key == 0) return null;
        var modifiers = parts.Take(parts.Length - 1).Select(KeyToVirtualKey).Where(value => value != 0).ToArray();
        return new Trigger(key, modifiers);
    }

    internal static uint KeyToVirtualKey(string? key)
    {
        if (string.IsNullOrWhiteSpace(key)) return 0;
        if (key!.Length == 1)
        {
            var character = char.ToUpperInvariant(key[0]);
            if (character is >= 'A' and <= 'Z' or >= '0' and <= '9') return character;
            return character switch { ';' => 0xBA, '=' => 0xBB, ',' => 0xBC, '-' => 0xBD, '.' => 0xBE, '/' => 0xBF, '`' => 0xC0, '[' => 0xDB, '\\' => 0xDC, ']' => 0xDD, '\'' => 0xDE, _ => 0 };
        }
        if (key.StartsWith("F", StringComparison.Ordinal) && int.TryParse(key.Substring(1), out var function) && function is >= 1 and <= 24) return (uint)(0x70 + function - 1);
        if (key.StartsWith("Num", StringComparison.OrdinalIgnoreCase) && int.TryParse(key.Substring(3), out var num) && num is >= 0 and <= 9) return (uint)(0x60 + num);
        return key.ToLowerInvariant() switch
        {
            "space" => 0x20, "enter" => 0x0D, "tab" => 0x09, "esc" or "escape" => 0x1B,
            "backspace" => 0x08, "delete" => 0x2E, "insert" => 0x2D, "home" => 0x24, "end" => 0x23,
            "pageup" => 0x21, "pagedown" => 0x22, "up" => 0x26, "down" => 0x28, "left" => 0x25, "right" => 0x27,
            "ctrl" or "control" => 0x11, "shift" => 0x10, "alt" => 0x12, "win" or "meta" => 0x5B,
            "numadd" => 0x6B, "numsubtract" => 0x6D, "nummultiply" => 0x6A, "numdivide" => 0x6F, "numdecimal" => 0x6E,
            _ => 0
        };
    }

    private static bool ForegroundMatches(string? executable)
    {
        if (string.IsNullOrWhiteSpace(executable)) return true;
        var window = GetForegroundWindow();
        if (window == IntPtr.Zero) return false;
        GetWindowThreadProcessId(window, out var processId);
        try
        {
            using var process = Process.GetProcessById((int)processId);
            return string.Equals(process.ProcessName + ".exe", Path.GetFileName(executable), StringComparison.OrdinalIgnoreCase);
        }
        catch { return false; }
    }

    internal static void SendKey(uint virtualKey, bool keyUp, Action<byte, byte, uint, UIntPtr>? emit = null)
    {
        if (virtualKey is 0 or > 254)
            throw new ArgumentOutOfRangeException(nameof(virtualKey), "传统键盘事件的虚拟键必须在 1 到 254 之间。");
        var scanCode = ScanCodeCache.GetOrAdd(virtualKey, static key =>
        {
            var mapped = MapVirtualKeyW(key, 0);
            if (mapped == 0) throw new InvalidOperationException($"无法转换按键扫描码：{key}。");
            return (ushort)mapped;
        });
        var flags = 0u;
        if (keyUp) flags |= KeyeventfKeyup;
        if (IsExtendedKey(virtualKey)) flags |= KeyeventfExtendedkey;
        // keybd_event 同时需要有效的虚拟键和硬件扫描码。
        // 其公开标记只有扩展键与释放，不能沿用 SendInput 的扫描码模式参数。
        var diagnostic = RuntimeDiagnostics.Active;
        var started = diagnostic is null ? 0 : Stopwatch.GetTimestamp();
        var send = emit ?? NativeSend;
        send((byte)virtualKey, (byte)scanCode, flags, UIntPtr.Zero);
        diagnostic?.Send.Record(RuntimeDiagnostics.Elapsed(started));
    }

    private static bool IsExtendedKey(uint virtualKey) => virtualKey is
        0x21 or 0x22 or 0x23 or 0x24 or 0x25 or 0x26 or 0x27 or 0x28 or 0x2D or 0x2E or 0x5B or 0x5C or 0x6F;

    private void CancelAll(bool waitForCompletion = false)
    {
        foreach (var pair in running.ToArray()) Stop(pair.Key);
        if (waitForCompletion) SpinWait.SpinUntil(() => running.IsEmpty, 250);
    }

    private void CancelInactiveMacros()
    {
        HashSet<int> activeIds;
        lock (stateLock) activeIds = profile.Macros.Where(macro => macro.Enabled).Select(macro => macro.Id).ToHashSet();
        foreach (var id in running.Keys)
        {
            var parts = id.Split(new[] { ':' }, 3);
            if (parts.Length > 1 && int.TryParse(parts[1], out var macroId) && !activeIds.Contains(macroId)) Stop(id);
        }
    }

    public void Dispose() => Disable("宏引擎已随软件关闭。");

    private sealed record Trigger(uint Key, uint[] Modifiers);
    private delegate IntPtr HookProc(int code, IntPtr wParam, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)] private struct KbdLlHookStruct { public uint VkCode, ScanCode, Flags, Time; public UIntPtr ExtraInfo; }

    [DllImport("user32.dll", SetLastError = true)] private static extern IntPtr SetWindowsHookEx(int idHook, HookProc callback, IntPtr module, uint threadId);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool UnhookWindowsHookEx(IntPtr hook);
    [DllImport("user32.dll")] private static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr wParam, IntPtr lParam);
    [DllImport("kernel32.dll", CharSet = CharSet.Auto)] private static extern IntPtr GetModuleHandle(string? moduleName);
    [DllImport("user32.dll")] private static extern void keybd_event(byte virtualKey, byte scanCode, uint flags, UIntPtr extraInfo);
    [DllImport("user32.dll")] private static extern uint MapVirtualKeyW(uint code, uint mapType);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
}

internal sealed class MacroProfile
{
    public string Program { get; set; } = "";
    public List<MacroDefinition> Macros { get; set; } = [];
}

internal sealed class MacroDefinition
{
    public int Id { get; set; }
    public bool Enabled { get; set; } = true;
    public string Trigger { get; set; } = "";
    public string Behavior { get; set; } = "once";
    public List<MacroStep> Steps { get; set; } = [];
}

internal sealed class MacroStep
{
    public string Key { get; set; } = "";
    public int Hold { get; set; } = 30;
    public int Gap { get; set; } = 50;
}
