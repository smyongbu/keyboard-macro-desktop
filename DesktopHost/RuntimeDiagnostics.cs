using System.Diagnostics;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;

namespace KeyboardMacro;

// 仅诊断模式启用。输入线程只计数，所有磁盘写入都在后台线程执行。
internal sealed class RuntimeDiagnostics : IDisposable
{
    internal static RuntimeDiagnostics? Active;
    internal readonly TimingMetric Hook = new(), Send = new(), Schedule = new(), InputAge = new(), SequenceWait = new(), UiDelay = new();
    internal long PhysicalEvents, InjectedEvents;
    internal int Enabled, Workers;
    private readonly ManualResetEvent stop = new(false);
    private readonly Thread writer;
    private readonly string directory;
    private readonly string session = Guid.NewGuid().ToString("N").Substring(0, 8);
    private readonly int durationSeconds;
    private readonly Dictionary<int, double> gameCpu = new();
    private readonly JsonSerializerOptions jsonOptions = new() { Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    private bool disposed;

    internal RuntimeDiagnostics(string sourceRoot, int durationSeconds = 300)
    {
        this.durationSeconds = durationSeconds;
        directory = Path.Combine(sourceRoot, "logs", "卡顿诊断");
        Directory.CreateDirectory(directory);
        Write(false, new { 类型 = "开始", 说明 = "只采集计数和耗时，不记录按键内容，不测量游戏帧率", 最长秒数 = durationSeconds, 进程 = RuntimeCompat.ProcessId, 发键协议 = "keybd_event-有效虚拟键与扫描码", 构建标识 = typeof(MacroEngine).Module.ModuleVersionId });
        Active = this;
        writer = new Thread(Collect) { IsBackground = true, Name = "卡顿诊断记录", Priority = ThreadPriority.Lowest };
        writer.Start();
    }

    internal static double Elapsed(long started) => RuntimeCompat.Elapsed(started).TotalMilliseconds;

    private void Collect()
    {
        try
        {
            using var process = Process.GetCurrentProcess();
            var lastTime = Stopwatch.GetTimestamp();
            var initialTime = lastTime;
            var lastCpu = process.TotalProcessorTime.TotalMilliseconds;
            var stopping = false;
            while (!stopping)
            {
                stopping = stop.WaitOne(1000);
                var now = Stopwatch.GetTimestamp();
                var elapsed = RuntimeCompat.Elapsed(lastTime, now).TotalMilliseconds;
                process.Refresh();
                var cpu = process.TotalProcessorTime.TotalMilliseconds;
                var hook = Hook.Take();
                var send = Send.Take();
                var schedule = Schedule.Take();
                var wait = SequenceWait.Take();
                var ui = UiDelay.Take();
                Write(false, new
                {
                    类型 = "采样", 区间毫秒 = Math.Round(elapsed, 2), 宏启用 = Volatile.Read(ref Enabled) != 0,
                    执行线程数 = Volatile.Read(ref Workers),
                    物理输入事件数 = Interlocked.Exchange(ref PhysicalEvents, 0),
                    注入输入事件数 = Interlocked.Exchange(ref InjectedEvents, 0),
                    输入回调含后续钩子 = hook, 发键调用 = send, 调度迟到 = schedule,
                    序列排队 = wait, 界面心跳迟到 = ui, 输入到回调延迟 = InputAge.Take(),
                    助手单核CPU百分比 = Math.Round((cpu - lastCpu) / Math.Max(1, elapsed) * 100, 2),
                    DNF = ReadGameCpu(elapsed)
                });
                if (hook.最大毫秒 >= 16.7 || send.最大毫秒 >= 16.7 || ui.最大毫秒 >= 100 || schedule.最大毫秒 >= 16.7)
                    Write(true, new { 类型 = "延迟提示", 说明 = "较长等待仅用于关联卡顿，不能单独证明掉帧原因", 输入回调 = hook, 发键调用 = send, 调度迟到 = schedule, 界面心跳 = ui });
                lastTime = now;
                lastCpu = cpu;
                if (RuntimeCompat.Elapsed(initialTime).TotalSeconds >= durationSeconds) stopping = true;
            }
            Write(false, new { 类型 = "结束", 说明 = "采样已结束，宏执行方式未改变" });
        }
        catch (Exception error)
        {
            try { Write(true, new { 类型 = "采样失败", 错误类型 = error.GetType().Name, 错误 = error.Message }); }
            catch { Debug.WriteLine("卡顿诊断日志不可写，已停止采样。"); }
        }
        finally { Interlocked.CompareExchange(ref Active, null, this); }
    }

    private object[] ReadGameCpu(double elapsed)
    {
        var results = new List<object>();
        var alive = new HashSet<int>();
        foreach (var game in Process.GetProcessesByName("DNF"))
        {
            using (game)
            {
                try
                {
                    alive.Add(game.Id);
                    var cpu = game.TotalProcessorTime.TotalMilliseconds;
                    double? percent = gameCpu.TryGetValue(game.Id, out var previous)
                        ? Math.Round(Math.Max(0, cpu - previous) / Math.Max(1, elapsed) * 100, 2) : null;
                    gameCpu[game.Id] = cpu;
                    results.Add(new { 进程 = game.Id, 单核CPU百分比 = percent });
                }
                catch (Exception error) when (error is System.ComponentModel.Win32Exception or InvalidOperationException)
                { results.Add(new { 状态 = "进程已退出或无法读取CPU" }); }
            }
        }
        foreach (var id in gameCpu.Keys.Where(id => !alive.Contains(id)).ToArray()) gameCpu.Remove(id);
        return results.ToArray();
    }

    private void Write(bool error, object data)
    {
        var path = Path.Combine(directory, error ? "错误.jsonl" : "运行.jsonl");
        if (File.Exists(path) && new FileInfo(path).Length >= 1024 * 1024)
        {
            if (File.Exists(path + ".1")) File.Delete(path + ".1");
            File.Move(path, path + ".1");
        }
        var line = JsonSerializer.Serialize(new { 时间 = DateTimeOffset.Now, 操作编号 = session, 数据 = data }, jsonOptions);
        File.AppendAllText(path, line + Environment.NewLine, new UTF8Encoding(false));
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        Interlocked.CompareExchange(ref Active, null, this);
        stop.Set();
        if (writer.Join(2000)) stop.Dispose();
    }
}

internal sealed class TimingMetric
{
    private long count, totalMicroseconds, maximumMicroseconds;
    internal void Record(double milliseconds)
    {
        var value = Math.Max(0, (long)(milliseconds * 1000));
        Interlocked.Add(ref totalMicroseconds, value);
        long old;
        do { old = Volatile.Read(ref maximumMicroseconds); if (value <= old) break; }
        while (Interlocked.CompareExchange(ref maximumMicroseconds, value, old) != old);
        Interlocked.Increment(ref count);
    }
    // 跨线程区间边界近似；用于找耗时尖峰，不是逐事件跟踪或帧率。
    internal TimingSnapshot Take() => new(Interlocked.Exchange(ref count, 0),
        Interlocked.Exchange(ref totalMicroseconds, 0) / 1000d, Interlocked.Exchange(ref maximumMicroseconds, 0) / 1000d);
}
internal sealed record TimingSnapshot(long 次数, double 总毫秒, double 最大毫秒);
