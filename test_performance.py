"""验证计量口径、数据缺失和真实 Windows 子进程高占用；不发送按键。"""
import datetime as dt
import json
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import time
import unittest

import performance as perf


class PerformanceChecks(unittest.TestCase):
    def test_cpu_units_and_pid_reuse(self):
        counter = perf.Delta()
        self.assertEqual(counter.take((12, 1), 10, 90, 1000, 2000), (None, None, None))
        self.assertEqual(counter.take((12, 1), 12, 91, 3000, 4000), (50, 1000, 1000))
        self.assertIsNone(counter.take((12, 2), 13, 300, 0, 0)[0])

    def test_partial_process_group_is_not_zero(self):
        self.assertIsNone(perf.Sampler.group([])['单核CPU百分比'])
        rows = [{'单核CPU百分比': 25}, {'读取失败': 'AccessDenied'}]
        value = perf.Sampler.group(rows)
        self.assertIsNone(value['单核CPU百分比'])
        self.assertEqual(value['读取失败数'], 1)
        self.assertIsNone(perf.Sampler.group([{'单核CPU百分比': None}])['单核CPU百分比'])

    def test_internal_log_excludes_other_pid_and_boundary(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            def row(when, session, data):
                return json.dumps({'时间': dt.datetime.fromtimestamp(when, dt.timezone.utc).isoformat(),
                                   '操作编号': session, '数据': data}, ensure_ascii=False)
            lines = [row(90, 'mine', {'类型': '开始', '进程': 3}),
                     row(90, 'other', {'类型': '开始', '进程': 4}),
                     row(100.5, 'mine', {'类型': '采样', '区间毫秒': 1000}),
                     row(101.5, 'mine', {'类型': '采样', '区间毫秒': 1000}),
                     row(101.5, 'other', {'类型': '采样', '区间毫秒': 1000}), '{部分写入']
            (root / '运行.jsonl').write_text('\n'.join(lines), encoding='utf-8')
            actual = perf.internal_timings(root, 3, 100, 102)
            self.assertEqual(len(actual), 1)
            self.assertEqual(actual[0]['结束时间戳'], 101.5)

    @staticmethod
    def sample(phase, cpu, seconds=1):
        group = {'单核CPU百分比': cpu, '整机CPU百分比': None if cpu is None else cpu / 20,
                 '私有内存MiB': 100, '线程数': 8, '进程数': 3, '读取失败数': 0}
        return {'阶段': phase, '区间秒': seconds, '助手全部进程': group, 'DNF': {}, '检测器': {}}

    def test_weighted_average_and_missing_baseline(self):
        rows = [self.sample('未标记', 10, 1), self.sample('未标记', 50, 3), self.sample('未标记', None, 5)]
        result = perf.summarize(rows, [], '自检', 20)
        self.assertEqual(result['助手CPU']['平均'], 40)
        self.assertEqual(result['助手CPU']['有效秒数'], 4)
        self.assertTrue(any('三段对照不足' in x for x in result['观察提示']))
        self.assertTrue(any('未采到内部耗时' in x for x in result['观察提示']))
        self.assertNotIn('正常', str(result))

    def test_high_cpu_and_callback_spike_are_visible(self):
        rows = [self.sample(phase, cpu) for phase, cpu in ((perf.PHASES[1], 1), (perf.PHASES[3], 80)) for _ in range(9)]
        internal = [{'发键调用': {'次数': 2, '总毫秒': 21, '最大毫秒': 20}}]
        result = perf.summarize(rows, internal, '自检', 20)
        self.assertEqual(result['内部耗时']['发键调用']['平均毫秒'], 10.5)
        self.assertTrue(any('半个逻辑核' in x for x in result['观察提示']))
        self.assertTrue(any('发键调用出现超过' in x for x in result['观察提示']))
        self.assertTrue(any('+79.00' in x for x in result['观察提示']))

    def test_no_repeat_and_no_markers_cannot_look_like_valid_contrast(self):
        rows = [self.sample('未标记', 2) for _ in range(9)]
        internal = [{'发键调用': {'次数': 0, '总毫秒': 0, '最大毫秒': 0}}]
        result = perf.summarize(rows, internal, '自检', 20)
        self.assertTrue(any('未记录实际发键' in x for x in result['观察提示']))
        self.assertFalse(result['阶段对照']['未标记']['有效对照'])

    @unittest.skipUnless(sys.platform == 'win32', '仅 Windows 计数 API')
    def test_live_child_load_is_detected(self):
        import psutil
        # 被测进程只创建忙碌子进程，检测器在树外；能够抓到真实子进程负载。
        child_code = 'import time\nstop=time.monotonic()+12\nwhile time.monotonic()<stop: pass'
        parent_code = 'import subprocess,sys,time\np=subprocess.Popen([sys.executable,"-c",sys.argv[1]])\nprint(p.pid,flush=True)\np.wait()'
        parent = subprocess.Popen([sys.executable, '-c', parent_code, child_code], stdout=subprocess.PIPE, text=True)
        child_pid = int(parent.stdout.readline().strip())
        try:
            sampler = perf.Sampler(psutil, psutil.Process(parent.pid))
            sampler.sample()
            time.sleep(1.3)
            sample = sampler.sample()
            family = sample['助手全部进程']
            self.assertGreater(family['单核CPU百分比'], 20, '检测未抓到真实 CPU 忙循环')
            self.assertGreaterEqual(family['进程数'], 2)
            self.assertNotIn(sampler.monitor.pid, [r['进程'] for r in family['进程明细']])
            self.assertAlmostEqual(family['整机CPU百分比'], family['单核CPU百分比'] / sampler.cores, delta=0.01)
            self.assertGreater(family['私有内存MiB'], 0)
        finally:
            for pid in (child_pid, parent.pid):
                try:
                    psutil.Process(pid).terminate()
                except psutil.Error:
                    pass
            parent.communicate(timeout=5)

    @unittest.skipUnless(sys.platform == 'win32', '仅 Windows 热键 API')
    def test_hotkey_message_and_release(self):
        messages = queue.Queue()
        with perf.Hotkeys(messages) as keys:
            # 发送给检测器自身消息队列，不向系统或游戏注入按键。
            self.assertTrue(perf.ctypes.windll.user32.PostThreadMessageW(keys.thread_id, 0x0312, 3, 0))
            action, _ = messages.get(timeout=2)
            self.assertEqual(action, 3)
        self.assertFalse(keys.worker.is_alive())
        with perf.Hotkeys(queue.Queue()) as again:
            self.assertTrue(again.worker.is_alive(), '上次退出未释放热键')

    def test_report_handles_absent_game_and_timing(self):
        with tempfile.TemporaryDirectory() as tmp:
            session = perf.Session(Path(tmp))
            sample = self.sample('未标记', 0)
            sample.update(时间='自检', 检测器={'单核CPU百分比': 0}, 系统整机CPU百分比=1,
                          最忙逻辑核百分比=10, 本次采样耗时毫秒=2)
            summary = perf.summarize([sample], [], '自检', 20)
            perf.save_report(session, [sample], summary)
            text = (session.directory / '性能报告.txt').read_text(encoding='utf-8-sig')
            self.assertIn('未采集', text)
            self.assertIn('没有测量 FPS', text)
            self.assertEqual(json.loads((session.directory / '报告.json').read_text(encoding='utf-8'))['样本数'], 1)
            session.log('正常自检')
            session.log('可控失败', error=True)
            self.assertNotIn('可控失败', (session.directory / '运行.log').read_text(encoding='utf-8'))
            self.assertIn(session.id, (session.directory / '错误.log').read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
