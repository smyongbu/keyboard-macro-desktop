using System.Diagnostics;

namespace KeyboardMacro
{
    internal static class RuntimeCompat
    {
        internal static int ProcessId { get { using var process = Process.GetCurrentProcess(); return process.Id; } }
        internal static int Clamp(int value, int minimum, int maximum) => Math.Min(Math.Max(value, minimum), maximum);
        internal static TimeSpan Elapsed(long start) => Elapsed(start, Stopwatch.GetTimestamp());
        internal static TimeSpan Elapsed(long start, long end) => TimeSpan.FromTicks(
            (long)((end - start) * ((double)TimeSpan.TicksPerSecond / Stopwatch.Frequency)));
    }
}

// C# 记录类型只需要此编译标记，运行时仍使用 Windows 自带 Framework。
namespace System.Runtime.CompilerServices { internal static class IsExternalInit { } }
