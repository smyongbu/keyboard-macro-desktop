using System.Diagnostics;
using System.Runtime.InteropServices;

namespace KeyboardMacro;

internal sealed class HighPrecisionTimeline : IDisposable
{
    private const uint CreateWaitableTimerHighResolution = 0x00000002;
    private const uint TimerAllAccess = 0x001F0003;
    private const uint Infinite = 0xFFFFFFFF;
    private const uint WaitObject0 = 0;
    private static readonly long Frequency = Stopwatch.Frequency;
    // 连发以稳定和低占用为优先，完整等待交给 Windows 高精度计时器，
    // 不预留固定的 CPU 忙等窗口；若极少数提前唤醒，末尾循环只补足实际差值。
    private const long SpinWindowTicks = 0;
    private readonly IntPtr timer;
    private long deadline = Stopwatch.GetTimestamp();
    private double totalLateMilliseconds;
    private double maximumLateMilliseconds;
    private int samples;

    internal HighPrecisionTimeline()
    {
        timer = CreateWaitableTimerExW(IntPtr.Zero, null, CreateWaitableTimerHighResolution, TimerAllAccess);
        if (timer == IntPtr.Zero) timer = CreateWaitableTimerExW(IntPtr.Zero, null, 0, TimerAllAccess);
        if (timer == IntPtr.Zero)
            throw new InvalidOperationException($"无法创建 Windows 高精度计时器，错误代码 {Marshal.GetLastWin32Error()}。");
    }

    internal void Reset() => deadline = Stopwatch.GetTimestamp();

    internal int Samples => samples;
    internal double AverageLateMilliseconds => samples == 0 ? 0 : totalLateMilliseconds / samples;
    internal double MaximumLateMilliseconds => maximumLateMilliseconds;

    internal static bool VerifyRuntime()
    {
        using var timeline = new HighPrecisionTimeline();
        for (var index = 0; index < 25; index++) timeline.Advance(4, CancellationToken.None);
        return timeline.Samples == 25 && timeline.MaximumLateMilliseconds < 5;
    }

    internal void Advance(int milliseconds, CancellationToken token)
    {
        deadline += MillisecondsToTicks(milliseconds);
        WaitUntil(deadline, token);
        var late = Math.Max(0, Stopwatch.GetTimestamp() - deadline) * 1000d / Frequency;
        RuntimeDiagnostics.Active?.Schedule.Record(late);
        samples++;
        totalLateMilliseconds += late;
        maximumLateMilliseconds = Math.Max(maximumLateMilliseconds, late);
    }

    private void WaitUntil(long target, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var remaining = target - Stopwatch.GetTimestamp();
        if (remaining > SpinWindowTicks)
        {
            var nativeWaitTicks = remaining - SpinWindowTicks;
            var dueTime = -Math.Max(1, nativeWaitTicks * 10_000_000 / Frequency);
            if (!SetWaitableTimer(timer, ref dueTime, 0, IntPtr.Zero, IntPtr.Zero, false))
                throw new InvalidOperationException($"无法启动 Windows 高精度计时器，错误代码 {Marshal.GetLastWin32Error()}。");
            var handles = new[] { timer, token.WaitHandle.SafeWaitHandle.DangerousGetHandle() };
            var result = WaitForMultipleObjects((uint)handles.Length, handles, false, Infinite);
            if (result == WaitObject0 + 1) throw new OperationCanceledException(token);
            if (result != WaitObject0)
                throw new InvalidOperationException($"等待 Windows 高精度计时器失败，返回值 {result}。");
        }

        var spinner = new SpinWait();
        while (Stopwatch.GetTimestamp() < target)
        {
            token.ThrowIfCancellationRequested();
            // Framework 的 SpinOnce 最终会 Sleep(1)，这里保持原来的不睡眠补时行为。
            if (spinner.NextSpinWillYield) Thread.Yield(); else spinner.SpinOnce();
        }
    }

    private static long MillisecondsToTicks(int milliseconds) =>
        (long)RuntimeCompat.Clamp(milliseconds, 0, 60000) * Frequency / 1000;

    public void Dispose()
    {
        if (timer == IntPtr.Zero) return;
        CancelWaitableTimer(timer);
        CloseHandle(timer);
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateWaitableTimerExW(IntPtr timerAttributes, string? timerName, uint flags, uint desiredAccess);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetWaitableTimer(IntPtr timer, ref long dueTime, int period, IntPtr completionRoutine, IntPtr argument, bool resume);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CancelWaitableTimer(IntPtr timer);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint WaitForMultipleObjects(uint count, IntPtr[] handles, bool waitAll, uint milliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr handle);
}
