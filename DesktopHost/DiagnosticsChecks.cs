using System.Diagnostics;
using System.Text.Json;

namespace KeyboardMacro;

internal static class DiagnosticsChecks
{
    internal static void Run(string sourceRoot)
    {
        KeyboardEventChecks.Run();
        RuntimeCompatChecks.Run();
        var metric = new TimingMetric();
        var watch = Stopwatch.StartNew();
        Parallel.For(0, 4, _ => { for (var i = 0; i < 10000; i++) metric.Record(0.25); });
        var result = metric.Take();
        Require(result.次数 == 40000 && result.总毫秒 == 10000 && result.最大毫秒 == 0.25, "并发采样丢失");
        Require(metric.Take().次数 == 0, "采样未清零");
        var checkRoot = Path.Combine(sourceRoot, "logs", "诊断自检", Guid.NewGuid().ToString("N").Substring(0, 8));
        using (var diagnostic = new RuntimeDiagnostics(checkRoot, 1))
        {
            diagnostic.Hook.Record(2);
            diagnostic.Send.Record(3);
            diagnostic.Schedule.Record(25); // 可控延迟，仅验证告警通道，不发送真实按键。
            Require(SpinWait.SpinUntil(() => RuntimeDiagnostics.Active is null, 5000), "采样未自动结束");
        }
        Require(RuntimeDiagnostics.Active is null, "退出后仍在采样");
        var directory = Path.Combine(checkRoot, "logs", "卡顿诊断");
        var normal = File.ReadAllLines(Path.Combine(directory, "运行.jsonl")).Select(line => JsonDocument.Parse(line)).ToArray();
        var errors = File.ReadAllLines(Path.Combine(directory, "错误.jsonl")).Select(line => JsonDocument.Parse(line)).ToArray();
        try
        {
            var sample = normal.Single(line => line.RootElement.GetProperty("数据").GetProperty("类型").GetString() == "采样");
            Require(sample.RootElement.GetProperty("数据").GetProperty("发键调用").GetProperty("次数").GetInt32() == 1, "采样未保存");
            Require(errors.Length == 1 && errors[0].RootElement.GetProperty("数据").GetProperty("类型").GetString() == "延迟提示", "错误通道未保存可控延迟");
            Require(normal[0].RootElement.GetProperty("操作编号").GetString() == errors[0].RootElement.GetProperty("操作编号").GetString(), "日志操作编号不一致");
            Require(normal.All(line => line.RootElement.GetProperty("数据").GetProperty("类型").GetString() != "延迟提示"), "正常日志混入告警");
            Require(normal.Last().RootElement.GetProperty("数据").GetProperty("类型").GetString() == "结束", "日志缺少结束记录");
        }
        finally { foreach (var item in normal.Concat(errors)) item.Dispose(); }
        // 错误目录必须明确失败，不能假装采集成功。
        var invalidRoot = Path.Combine(checkRoot, "不是目录");
        File.WriteAllText(invalidRoot, "自检占位文件");
        var rejected = false;
        try { using var unexpected = new RuntimeDiagnostics(invalidRoot, 1); }
        catch (IOException) { rejected = true; }
        Require(rejected && RuntimeDiagnostics.Active is null, "无效日志目录未拒绝");
        // 模拟运行中日志被占用：采样退出并写入错误通道，不能拖住输入线程。
        var lockedRoot = Path.Combine(checkRoot, "写入失败");
        using (var diagnostic = new RuntimeDiagnostics(lockedRoot, 10))
        using (var locked = new FileStream(Path.Combine(lockedRoot, "logs", "卡顿诊断", "运行.jsonl"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            Require(SpinWait.SpinUntil(() => RuntimeDiagnostics.Active is null, 5000), "写入失败后采样未结束");
        }
        var failure = File.ReadAllText(Path.Combine(lockedRoot, "logs", "卡顿诊断", "错误.jsonl"));
        Require(failure.Contains("采样失败"), "写入失败缺少错误日志");
        File.WriteAllText(Path.Combine(checkRoot, "自检结果.txt"), $"通过：并发计数、耗时写入、正常和错误日志分流、自动结束、无效路径拒绝。耗时 {watch.Elapsed.TotalSeconds:F2} 秒。未发送真实按键、未验证游戏掉帧。", new System.Text.UTF8Encoding(false));
    }
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }
}
