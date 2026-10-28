namespace KeyboardMacro;

internal static class RuntimePaths
{
    internal static bool IsPackaged(string root) => File.Exists(Path.Combine(root, "应用清单.json"));

    internal static string Python(string root)
    {
        var path = IsPackaged(root)
            ? Path.Combine(root, "runtime", "python", "python.exe")
            : Path.Combine(root, ".venv", "Scripts", "python.exe");
        if (!File.Exists(path)) throw new FileNotFoundException("缺少配套 Python 运行环境，请完整解压程序包后重试。", path);
        return path;
    }

    internal static string WebViewData()
    {
        var overridden = Environment.GetEnvironmentVariable("KEYBOARD_MACRO_DATA_ROOT");
        return !string.IsNullOrWhiteSpace(overridden)
            ? Path.Combine(Path.GetFullPath(overridden), "WebView2")
            : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "按键助手", "WebView2");
    }
}
