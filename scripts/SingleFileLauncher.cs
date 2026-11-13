using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;

// 只封装已验证的便携包；宏执行和配置保存继续由包内原程序负责。
internal static class SingleFileLauncher
{
    private static string logRoot;
    private static readonly string operation = Guid.NewGuid().ToString("N");

    [STAThread]
    private static int Main(string[] args)
    {
        bool check = Array.IndexOf(args, "--single-check") >= 0;
        try
        {
            string baseRoot = Environment.GetEnvironmentVariable("KEYBOARD_MACRO_SINGLE_CACHE");
            if (String.IsNullOrWhiteSpace(baseRoot))
                baseRoot = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "按键助手", "单文件缓存");
            baseRoot = Path.GetFullPath(baseRoot);
            logRoot = Path.Combine(baseRoot, "logs");
            Log(false, "开始启动单文件版");
            string hash;
            using (Stream payload = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
            using (SHA256 sha = SHA256.Create()) hash = Hex(sha.ComputeHash(payload));
            string root = Path.Combine(baseRoot, PackageInfo.Version + "-" + hash.Substring(0, 16));
            using (Mutex mutex = new Mutex(false, "Local\\KeyboardMacroSingle-" + hash))
            {
                bool locked = false;
                try
                {
                    try { locked = mutex.WaitOne(TimeSpan.FromMinutes(3)); }
                    catch (AbandonedMutexException) { locked = true; }
                    if (!locked) throw new TimeoutException("另一进程正在准备程序，请稍后重试。");
                    using (Stream payload = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
                    using (ZipArchive archive = new ZipArchive(payload, ZipArchiveMode.Read))
                    {
                        bool complete = File.Exists(Path.Combine(root, ".complete"));
                        if (complete)
                        {
                            foreach (ZipArchiveEntry entry in archive.Entries)
                            {
                                string relative = Relative(entry.FullName);
                                if (relative.Length == 0 || entry.Name.Length == 0) continue;
                                string target = SafePath(root, relative);
                                if (!File.Exists(target) || new FileInfo(target).Length != entry.Length)
                                { complete = false; break; }
                            }
                        }
                        if (!complete)
                        {
                            Directory.CreateDirectory(root);
                            string marker = Path.Combine(root, ".complete");
                            if (File.Exists(marker)) File.Delete(marker);
                            foreach (ZipArchiveEntry entry in archive.Entries)
                            {
                                string relative = Relative(entry.FullName);
                                if (relative.Length == 0 || entry.Name.Length == 0) continue;
                                string target = SafePath(root, relative);
                                Directory.CreateDirectory(Path.GetDirectoryName(target));
                                string partial = target + ".part-" + operation;
                                try
                                {
                                    using (Stream input = entry.Open())
                                    using (FileStream output = File.Create(partial)) input.CopyTo(output);
                                    if (new FileInfo(partial).Length != entry.Length)
                                        throw new InvalidDataException("释放文件长度不符：" + relative);
                                    if (File.Exists(target)) File.Delete(target);
                                    File.Move(partial, target);
                                }
                                finally { if (File.Exists(partial)) File.Delete(partial); }
                            }
                            Verify(root);
                            File.WriteAllText(marker, hash, Encoding.UTF8);
                            Log(false, "缓存释放与 SHA-256 校验通过：" + root);
                        }
                        else if (check) Verify(root);
                    }
                }
                finally { if (locked) mutex.ReleaseMutex(); }
            }
            if (check) { Log(false, "单文件完整性检查通过"); return 0; }
            string exe = Path.Combine(root, PackageInfo.Executable);
            ProcessStartInfo start = new ProcessStartInfo(exe);
            start.WorkingDirectory = root;
            start.UseShellExecute = false;
            StringBuilder forwarded = new StringBuilder();
            foreach (string arg in args) forwarded.Append(Quote(arg)).Append(' ');
            start.Arguments = forwarded.ToString();
            using (Process child = Process.Start(start))
            {
                Log(false, "已启动主程序，进程 " + child.Id);
                child.WaitForExit();
                Log(child.ExitCode != 0, "主程序退出，退出码 " + child.ExitCode);
                return child.ExitCode;
            }
        }
        catch (Exception error)
        {
            try { Log(true, error.ToString()); } catch { }
            if (!check && Array.IndexOf(args, "--startup-check") < 0)
                MessageBox.Show("程序启动失败：" + error.Message + "\n\n请检查磁盘空间及缓存目录写入权限。", "按键助手", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return 1;
        }
    }

    private static string Relative(string name)
    {
        if (!name.StartsWith(PackageInfo.ArchiveRoot + "/", StringComparison.Ordinal))
            throw new InvalidDataException("压缩包根目录不符。");
        return name.Substring(PackageInfo.ArchiveRoot.Length + 1);
    }

    private static string SafePath(string root, string relative)
    {
        string result = Path.GetFullPath(Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar)));
        if (!result.StartsWith(root + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("压缩包包含越界路径。");
        return result;
    }

    private static void Verify(string root)
    {
        using (Stream input = Assembly.GetExecutingAssembly().GetManifestResourceStream("checksums.tsv"))
        using (StreamReader reader = new StreamReader(input, Encoding.UTF8))
        {
            string line;
            while ((line = reader.ReadLine()) != null)
            {
                int split = line.IndexOf('\t');
                string file = SafePath(root, line.Substring(split + 1));
                using (SHA256 sha = SHA256.Create())
                using (FileStream content = File.OpenRead(file))
                    if (Hex(sha.ComputeHash(content)) != line.Substring(0, split))
                        throw new InvalidDataException("缓存文件校验失败：" + Path.GetFileName(file));
            }
        }
    }

    private static string Hex(byte[] data) { return BitConverter.ToString(data).Replace("-", "").ToLowerInvariant(); }

    private static string Quote(string value)
    {
        StringBuilder result = new StringBuilder("\"");
        int slashes = 0;
        foreach (char c in value)
        {
            if (c == '\\') { slashes++; continue; }
            result.Append('\\', c == '"' ? slashes * 2 + 1 : slashes);
            result.Append(c);
            slashes = 0;
        }
        result.Append('\\', slashes * 2).Append('"');
        return result.ToString();
    }

    private static void Log(bool failed, string message)
    {
        using (Mutex mutex = new Mutex(false, "Local\\KeyboardMacroSingleLog"))
        {
            bool locked = false;
            try
            {
                try { locked = mutex.WaitOne(TimeSpan.FromSeconds(30)); }
                catch (AbandonedMutexException) { locked = true; }
                if (!locked) throw new TimeoutException("等待启动日志写入超时。");
                Directory.CreateDirectory(logRoot);
                File.AppendAllText(Path.Combine(logRoot, failed ? "错误.log" : "运行.log"),
                    DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + " [" + operation + "] " + message + Environment.NewLine, Encoding.UTF8);
            }
            finally { if (locked) mutex.ReleaseMutex(); }
        }
    }
}
