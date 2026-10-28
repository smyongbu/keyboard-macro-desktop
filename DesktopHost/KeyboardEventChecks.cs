namespace KeyboardMacro;

// 在真实 SendKey 调用边界截获参数，不向系统或游戏注入测试按键。
internal static class KeyboardEventChecks
{
    internal static void Run()
    {
        (uint Key, bool Extended)[] cases = [
            (0x58, false), (0x41, false), (0x57, false), (0x44, false),
            (0x11, false), (0x10, false), (0x12, false), (0x0D, false),
            (0x25, true), (0x26, true), (0x27, true), (0x28, true),
            (0x21, true), (0x22, true), (0x23, true), (0x24, true),
            (0x2D, true), (0x2E, true), (0x5B, true), (0x6F, true), (0x7B, false)
        ];
        foreach (var invalid in new uint[] { 0, 255, uint.MaxValue })
        {
            var sent = false;
            var rejected = false;
            try { MacroEngine.SendKey(invalid, false, (_, _, _, _) => sent = true); }
            catch (ArgumentOutOfRangeException) { rejected = true; }
            Require(rejected && !sent, "非法虚拟键不得到达系统输入接口");
        }
        foreach (var item in cases)
        {
            var events = new List<(byte Key, byte Scan, uint Flags)>();
            void Capture(byte key, byte scan, uint flags, UIntPtr extra) => events.Add((key, scan, flags));
            MacroEngine.SendKey(item.Key, false, Capture);
            MacroEngine.SendKey(item.Key, true, Capture);
            Require(events.Count == 2, "每次按键必须成对产生按下和释放");
            foreach (var entry in events)
            {
                Require(entry.Key == item.Key && entry.Key is >= 1 and <= 254,
                    $"keybd_event 虚拟键无效：期望 {item.Key}，实际 {entry.Key}");
                Require(entry.Scan != 0, "缺少硬件扫描码");
                Require((entry.Flags & ~3u) == 0, "keybd_event 不应使用 SendInput 专用扫描码标记");
            }
            var extended = item.Extended ? 1u : 0u;
            Require(events[0].Flags == extended && events[1].Flags == (extended | 2u), "按下、释放或扩展键标记错误");
            Require(events[0].Scan == events[1].Scan, "按下和释放的扫描码不匹配");
        }
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }
}
