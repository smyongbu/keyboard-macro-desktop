using System.Diagnostics;
using System.Reflection;
using System.Text.Json;

namespace KeyboardMacro;

internal static class RuntimeCompatChecks
{
    internal static void Run()
    {
        Require(Environment.Version.Major == 4 && Environment.Is64BitProcess, "必须使用 Framework 4.x x64 运行");
        var options = new JsonSerializerOptions { PropertyNameCaseInsensitive = true };
        foreach (var behavior in new[] { "once", "loop", "repeat", "hold-last" })
        {
            var json = "{\"program\":\"测试.exe\",\"macros\":[{\"id\":7,\"enabled\":false,\"trigger\":\"Ctrl+F12\",\"behavior\":\"" + behavior + "\",\"steps\":[{\"key\":\"S+D+I\",\"hold\":25,\"gap\":20}]}]}";
            var profile = JsonSerializer.Deserialize<MacroProfile>(json, options)!;
            var roundtrip = JsonSerializer.Deserialize<MacroProfile>(JsonSerializer.Serialize(profile), options)!;
            Require(roundtrip.Program == "测试.exe" && roundtrip.Macros.Count == 1 &&
                roundtrip.Macros[0].Behavior == behavior && !roundtrip.Macros[0].Enabled &&
                roundtrip.Macros[0].Steps[0].Hold == 25 && roundtrip.Macros[0].Steps[0].Gap == 20, "旧配置序列化兼容性失败");
        }
        var parser = typeof(MacroEngine).GetMethod("StepToVirtualKeys", BindingFlags.NonPublic | BindingFlags.Static)!;
        var keys = (uint[])parser.Invoke(null, new object[] { " S + + D + I + S " })!;
        Require(keys.SequenceEqual(new uint[] { 0x53, 0x44, 0x49 }), "组合按键空白、去重或顺序改变");
        Require(MacroEngine.KeyToVirtualKey("F24") == 0x87 && MacroEngine.KeyToVirtualKey("Num9") == 0x69, "功能键解析改变");
        var triggerParser = typeof(MacroEngine).GetMethod("ParseTrigger", BindingFlags.NonPublic | BindingFlags.Static)!;
        var trigger = triggerParser.Invoke(null, new object[] { " Ctrl + + Shift + F12 " })!;
        Require((uint)trigger.GetType().GetProperty("Key")!.GetValue(trigger)! == 0x7B &&
            ((uint[])trigger.GetType().GetProperty("Modifiers")!.GetValue(trigger)!).SequenceEqual(new uint[] { 0x11, 0x10 }), "组合触发键解析改变");
        var start = Stopwatch.GetTimestamp();
        Require(Math.Abs(RuntimeCompat.Elapsed(start, start + Stopwatch.Frequency).TotalMilliseconds - 1000) < 0.001, "高精度时间换算失败");
        using var cancellation = new CancellationTokenSource();
        using var timeline = new HighPrecisionTimeline();
        cancellation.Cancel();
        var cancelled = false;
        try { timeline.Advance(60000, cancellation.Token); }
        catch (OperationCanceledException) { cancelled = true; }
        Require(cancelled, "取消信号未终止高精度等待");
    }

    private static void Require(bool passed, string message)
    {
        if (!passed) throw new InvalidOperationException(message);
    }
}
