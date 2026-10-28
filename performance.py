"""按键助手性能检测：低频、只读进程采样，自动输出对照报告。"""
from __future__ import annotations

import argparse
import csv
import ctypes
import datetime as dt
import functools
import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import traceback
import uuid

ROOT = Path(__file__).resolve().parent
INTERVAL = 2.0
PHASES = {1: '关闭宏对照', 2: '开启宏空打', 3: '开启宏命中'}
TIMINGS = ('输入回调含后续钩子', '发键调用', '调度迟到', '序列排队', '界面心跳迟到', '输入到回调延迟')
HOTKEY_HELP = 'Ctrl+Shift+F6 标记关闭宏对照；F7 标记开启宏空打；F8 标记开启宏命中；F9 结束（均需 Ctrl+Shift）。'


def stamp():
    return dt.datetime.now().astimezone().isoformat(timespec='milliseconds')


def inventory():
    """进程名、父 PID、线程数来自一次快照，避免逐个打开全机进程查询路径。"""
    from ctypes import wintypes
    class Entry(ctypes.Structure):
        _fields_ = [('size', wintypes.DWORD), ('usage', wintypes.DWORD), ('pid', wintypes.DWORD),
                    ('heap', ctypes.c_size_t), ('module', wintypes.DWORD), ('threads', wintypes.DWORD),
                    ('parent', wintypes.DWORD), ('priority', wintypes.LONG), ('flags', wintypes.DWORD),
                    ('name', wintypes.WCHAR * 260)]
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(Entry)]
    kernel.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(Entry)]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel.CreateToolhelp32Snapshot(2, 0)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        item = Entry()
        item.size = ctypes.sizeof(item)
        if not kernel.Process32FirstW(handle, ctypes.byref(item)):
            raise ctypes.WinError(ctypes.get_last_error())
        result = {}
        while True:
            result[item.pid] = {'名称': item.name, '父进程': item.parent, '线程数': item.threads,
                                '基准优先级': item.priority}
            if not kernel.Process32NextW(handle, ctypes.byref(item)):
                error = ctypes.get_last_error()
                if error != 18:  # ERROR_NO_MORE_FILES
                    raise ctypes.WinError(error)
                return result
    finally:
        kernel.CloseHandle(handle)


@functools.lru_cache(maxsize=1)
def clock_api():
    from ctypes import wintypes
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(ctypes.c_uint64)] * 4
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    return kernel


def process_clock(pid):
    # LIMITED_INFORMATION 足以读取计时；避免受限 WebView 查询失败后反复全机扫描。
    kernel = clock_api()
    handle = kernel.OpenProcess(0x1000, False, pid)
    if not handle:
        error = ctypes.get_last_error()
        if error != 5:
            raise ctypes.WinError(error)
        # 部分受限 WebView 不开放查询句柄。使用 psutil 的公开 API 回退，
        # oneshot 合并创建时间与 CPU 的系统查询；调用方每轮只取一次。
        import psutil
        process = psutil.Process(pid)
        with process.oneshot():
            created = process.create_time()
            cpu = process.cpu_times()
        return round(created, 3), cpu.user + cpu.system
    try:
        created, exited, system, user = (ctypes.c_uint64() for _ in range(4))
        if not kernel.GetProcessTimes(handle, ctypes.byref(created), ctypes.byref(exited), ctypes.byref(system), ctypes.byref(user)):
            raise ctypes.WinError(ctypes.get_last_error())
        return round(created.value / 10000000 - 11644473600, 3), (system.value + user.value) / 10000000
    finally:
        kernel.CloseHandle(handle)


def available_memory():
    class Memory(ctypes.Structure):
        _fields_ = [('size', ctypes.c_uint32), ('load', ctypes.c_uint32)] + [
            (k, ctypes.c_uint64) for k in ('total', 'available', 'page_total', 'page_free', 'virtual_total', 'virtual_free', 'extended')]
    memory = Memory()
    memory.size = ctypes.sizeof(memory)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(memory)):
        raise OSError('无法读取系统可用内存。')
    return memory.available


class Session:
    def __init__(self, root=ROOT):
        self.id = uuid.uuid4().hex[:8]
        self.directory = root / 'logs' / '性能检测' / (dt.datetime.now().strftime('%Y%m%d-%H%M%S-') + self.id)
        self.directory.mkdir(parents=True)

    def log(self, text, error=False):
        name = '错误.log' if error else '运行.log'
        with (self.directory / name).open('a', encoding='utf-8') as f:
            f.write(f'{stamp()} [{self.id}] {text}\n')


class Delta:
    """首个读数为预热；以 PID＋创建时间隔离 PID 复用。"""
    def __init__(self):
        self.previous = {}

    def take(self, identity, when, cpu, read, write):
        old = self.previous.get(identity)
        self.previous[identity] = (when, cpu, read, write)
        if old is None or when <= old[0]:
            return None, None, None
        elapsed = when - old[0]
        return (round(max(0, cpu - old[1]) / elapsed * 100, 3),
                round(max(0, read - old[2]) / elapsed, 1),
                round(max(0, write - old[3]) / elapsed, 1))


class Sampler:
    def __init__(self, psutil, target):
        self.api, self.target = psutil, target
        self.monitor = psutil.Process()
        self.delta = Delta()
        self.cores = psutil.cpu_count() or 1
        self.known_children = {}
        self.target_created = process_clock(target.pid)[0]
        self.api.cpu_percent(percpu=True)  # 首次系统计数也只预热。

    def process(self, process, metadata):
        api = self.api
        row = {'进程': process.pid}
        try:
            with process.oneshot():
                created, cpu = self.clock(process.pid)
                identity = (process.pid, created)
                memory = process.memory_info()
                row.update(名称=metadata.get('名称', '已退出'), 私有内存MiB=round(memory.private / 1048576, 2),
                           工作集MiB=round(memory.rss / 1048576, 2), 线程数=metadata.get('线程数'),
                           基准优先级=metadata.get('基准优先级'))
            percent, _, _ = self.delta.take(identity, time.monotonic(), cpu,
                                                    0, 0)
            row.update(单核CPU百分比=percent, 整机CPU百分比=None if percent is None else round(percent / self.cores, 3))
        except (api.Error, OSError) as error:
            row['读取失败'] = type(error).__name__
        return row

    @staticmethod
    def group(rows):
        valid = [r for r in rows if '读取失败' not in r]
        def total(key):
            values = [r.get(key) for r in valid]
            # 任一进程预热或读取失败时，不将不完整总量误报为完整的零占用。
            return round(sum(values), 3) if valid and len(valid) == len(rows) and all(v is not None for v in values) else None
        return {'进程数': len(rows), '读取失败数': len(rows) - len(valid),
                **{k: total(k) for k in ('单核CPU百分比', '整机CPU百分比', '私有内存MiB', '工作集MiB', '线程数')},
                '进程明细': rows}

    def sample(self):
        started = time.monotonic()
        self.clocks = {}
        entries = inventory()
        if self.target.pid not in entries or self.clock(self.target.pid)[0] != self.target_created:
            raise self.api.NoSuchProcess(self.target.pid)
        parents, family_ids = {self.target.pid}, set()
        while parents:
            children = {pid for pid, info in entries.items() if info['父进程'] in parents}
            children -= family_ids | {self.target.pid}
            family_ids.update(children)
            parents = children
        vanished = []
        for pid in family_ids:
            try:
                created = self.clock(pid)[0]
                identity = (pid, created)
                if identity not in self.known_children:
                    self.known_children[identity] = self.api.Process(pid)
            except self.api.NoSuchProcess:
                continue
            except (self.api.AccessDenied, OSError):
                vanished.append({'进程': pid, '读取失败': 'AccessDenied'})
        # 已确认属于助手的子进程，即使父进程先退出也继续跟踪到它自身退出。
        for key in list(self.known_children):
            try:
                if key[0] not in entries or self.clock(key[0])[0] != key[1]:
                    del self.known_children[key]
            except OSError:
                pass  # 在实际读数中明确标记失败，而不是从合计中悄悄漏掉。
            except self.api.NoSuchProcess:
                del self.known_children[key]
        host = self.process(self.target, entries.get(self.target.pid, {}))
        family = self.group([host] + [self.process(p, entries.get(p.pid, {})) for p in self.known_children.values()] + vanished)
        games = []
        for pid, info in entries.items():
            if info['名称'].casefold() == 'dnf.exe':
                try:
                    games.append(self.process(self.api.Process(pid), info))
                except self.api.NoSuchProcess:
                    continue
        monitor = self.process(self.monitor, entries.get(self.monitor.pid, {}))
        cores = self.api.cpu_percent(percpu=True)
        result = {'时间': stamp(), '助手主程序': host, '助手全部进程': family,
                  'DNF': self.group(games), '检测器': monitor,
                  '系统整机CPU百分比': round(sum(cores) / max(1, len(cores)), 2),
                  '最忙逻辑核百分比': max(cores, default=None),
                  '系统可用内存MiB': round(available_memory() / 1048576, 2)}
        result['本次采样耗时毫秒'] = round((time.monotonic() - started) * 1000, 2)
        return result

    def clock(self, pid):
        if pid not in self.clocks:
            self.clocks[pid] = process_clock(pid)
        return self.clocks[pid]


class Hotkeys:
    """阻塞等待 Windows 消息；只接收四个标记热键，不安装键盘钩子。"""
    def __init__(self, messages):
        self.messages = messages
        self.ready = threading.Event()
        self.failure = None
        self.thread_id = None
        self.worker = threading.Thread(target=self.run, name='性能检测标记', daemon=True)

    def __enter__(self):
        self.worker.start()
        if not self.ready.wait(5):
            raise RuntimeError('性能标记热键初始化超时。')
        if self.failure:
            raise RuntimeError(self.failure)
        return self

    def run(self):
        from ctypes import wintypes
        user = ctypes.WinDLL('user32', use_last_error=True)
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        user.RegisterHotKey.argtypes = [wintypes.HWND, ctypes.c_int, wintypes.UINT, wintypes.UINT]
        user.UnregisterHotKey.argtypes = [wintypes.HWND, ctypes.c_int]
        user.GetMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
        user.GetMessageW.restype = wintypes.BOOL
        registered = []
        try:
            self.thread_id = kernel.GetCurrentThreadId()
            for identity, key in enumerate(range(0x75, 0x79), 1):  # F6～F9
                if not user.RegisterHotKey(None, identity, 0x4006, key):  # Ctrl+Shift，禁止长按重复
                    raise RuntimeError(f'Ctrl+Shift+F{identity + 5} 已被其他程序占用，未开始检测。')
                registered.append(identity)
            self.ready.set()
            message = wintypes.MSG()
            while True:
                result = user.GetMessageW(ctypes.byref(message), None, 0, 0)
                if result == 0:
                    break
                if result == -1:
                    raise RuntimeError('读取性能标记热键失败。')
                if message.message == 0x0312:
                    self.messages.put((int(message.wParam), time.monotonic()))
                    user.MessageBeep(0x40)
        except Exception as error:
            self.failure = str(error)
            self.messages.put(('error', self.failure))
        finally:
            for identity in registered:
                user.UnregisterHotKey(None, identity)
            self.ready.set()

    def __exit__(self, *_):
        if self.thread_id and self.worker.is_alive():
            ctypes.windll.user32.PostThreadMessageW(self.thread_id, 0x0012, 0, 0)
        self.worker.join(3)


def internal_timings(log_root, pid, start, end):
    """只合并本次目标 PID、检测时间内的完整区间，忽略旧日志及跨边界采样。"""
    sessions, found = set(), []
    for path in (log_root / '运行.jsonl.1', log_root / '运行.jsonl'):
        if not path.exists():
            continue
        for line in path.read_text(encoding='utf-8-sig', errors='replace').splitlines():
            try:
                row = json.loads(line)
                data, session = row['数据'], row['操作编号']
                if data.get('类型') == '开始' and data.get('进程') == pid:
                    sessions.add(session)
                when = dt.datetime.fromisoformat(row['时间']).timestamp()
                interval = float(data.get('区间毫秒', 0)) / 1000
                if session in sessions and data.get('类型') == '采样' and start <= when - interval and when <= end:
                    found.append({'结束时间戳': when, **data})
            except (ValueError, KeyError, TypeError):
                continue
    return found


def statistics(rows, group, key):
    values = [(r['区间秒'], r.get(group, {}).get(key)) for r in rows]
    values = [(duration, value) for duration, value in values if value is not None]
    seconds = sum(d for d, _ in values)
    return {'有效秒数': round(seconds, 2),
            '平均': round(sum(d * v for d, v in values) / seconds, 3) if seconds else None,
            '峰值': max((v for _, v in values), default=None)}


def summarize(samples, internal, reason, cores):
    phases = {}
    for phase in ('未标记', *PHASES.values()):
        rows = [r for r in samples if r.get('阶段') == phase]
        if not rows:
            continue
        phases[phase] = {'采样数': len(rows), '有效对照': phase in PHASES.values() and statistics(rows, '助手全部进程', '单核CPU百分比')['有效秒数'] >= 8,
                         '助手CPU': statistics(rows, '助手全部进程', '单核CPU百分比'),
                         '助手整机CPU': statistics(rows, '助手全部进程', '整机CPU百分比'),
                         '助手私有内存MiB': statistics(rows, '助手全部进程', '私有内存MiB'),
                         '助手线程数': statistics(rows, '助手全部进程', '线程数'),
                         '游戏CPU': statistics(rows, 'DNF', '单核CPU百分比')}
    timings = {}
    for key in TIMINGS:
        metrics = [r[key] for r in internal if isinstance(r.get(key), dict)]
        count = sum(r.get('次数', 0) for r in metrics)
        timings[key] = {'次数': count, '平均毫秒': round(sum(r.get('总毫秒', 0) for r in metrics) / count, 3) if count else None,
                        '最大毫秒': max((r.get('最大毫秒', 0) for r in metrics if r.get('次数', 0)), default=None)}
    cpu = statistics(samples, '助手全部进程', '单核CPU百分比')
    notes = []
    if any(r.get('助手全部进程', {}).get('读取失败数', 0) for r in samples):
        notes.append('部分助手进程读取失败，合计占用不完整；不能按零占用理解。')
    if cpu['有效秒数'] == 0:
        notes.append('缺少有效助手 CPU 区间，不能判断资源占用。')
    observer = statistics(samples, '检测器', '单核CPU百分比')
    if (observer['平均'] or 0) >= 5:
        notes.append('检测器自身平均占用超过单核 5%；对照时需考虑观察开销，不宜把本次结果当成无检测器时的精确表现。')
    if (cpu['峰值'] or 0) >= 50:
        notes.append('助手全部进程出现至少半个逻辑核的 CPU 占用；请对照发生时段，不能单凭这一阈值认定掉帧。')
    for key in ('输入回调含后续钩子', '发键调用', '调度迟到'):
        if (timings[key]['最大毫秒'] or 0) >= 16.7:
            notes.append(f'{key}出现超过 16.7 毫秒的尖峰；16.7 毫秒仅为 60 FPS 的一帧参考预算，尚无游戏帧时间因果证据。')
    if not all(phases.get(p, {}).get('有效对照') for p in PHASES.values()):
        notes.append('三段对照不足：每段至少保留 8 秒稳定样本，阶段切换后的前 2 秒不计入该段。')
    if not internal:
        notes.append('本次未采到内部耗时。当前助手若是普通模式，可关闭后再次运行性能检测入口，自动启动诊断模式。')
    elif timings['发键调用']['次数'] == 0:
        notes.append('本次检测窗口内未记录实际发键，不能评价连发期间的性能；请在检测结束前完成连发操作。')
    if not any(r.get('DNF', {}).get('进程数', 0) for r in samples):
        notes.append('本次没有读取到 DNF 进程，只能检查助手在本次场景的资源占用，尚未检测游戏战斗。')
    baseline = phases.get(PHASES[1], {})
    hit = phases.get(PHASES[3], {})
    if baseline.get('有效对照') and hit.get('有效对照'):
        left, right = baseline['助手CPU']['平均'], hit['助手CPU']['平均']
        if left is not None and right is not None:
            notes.append(f'命中段相对关闭宏段，助手平均单核 CPU 改变 {right - left:+.2f} 个百分点；比较需保持同一游戏场景。')
    notes.append('此报告没有测量 FPS、GPU 或驱动耗时；助手指标偏低不能证明是游戏自身的问题。')
    return {'结束原因': reason, '逻辑核数': cores, '样本数': len(samples), '阶段对照': phases,
            '助手CPU': cpu, '助手整机CPU': statistics(samples, '助手全部进程', '整机CPU百分比'),
            '助手私有内存MiB': statistics(samples, '助手全部进程', '私有内存MiB'),
            '助手线程数': statistics(samples, '助手全部进程', '线程数'),
            '检测器CPU': statistics(samples, '检测器', '单核CPU百分比'),
            '检测器私有内存MiB': statistics(samples, '检测器', '私有内存MiB'),
            '内部采样数': len(internal), '内部耗时': timings, '观察提示': notes}


def number(value, suffix=''):
    return '未采集' if value is None else f'{value:.2f}{suffix}'


def save_report(session, samples, summary):
    directory = session.directory
    (directory / '报告.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding='utf-8')
    lines = ['按键助手性能检测报告', f'操作编号：{session.id}　结束原因：{summary["结束原因"]}',
             '范围：助手主程序＋它的 WebView／本地服务子进程；检测器占用另列。',
             f'CPU 口径：单核 100% = 占满一个逻辑核；本机 {summary["逻辑核数"]} 个逻辑核，整机百分比 = 单核百分比 ÷ 核数。',
             '私有内存合计优先用于判断占用；工作集合计可能重复统计共享页面。', '']
    lines.insert(5, f'资源每 {INTERVAL:g} 秒采样；CPU 为区间平均值，可能漏过短尖峰，显示 0 也可能低于系统计时粒度。')
    for title, key, unit in [('助手单核 CPU', '助手CPU', '%'), ('助手整机 CPU', '助手整机CPU', '%'),
                             ('助手私有内存', '助手私有内存MiB', ' MiB'), ('助手线程数', '助手线程数', ''),
                             ('检测器单核 CPU', '检测器CPU', '%'), ('检测器私有内存', '检测器私有内存MiB', ' MiB')]:
        value = summary[key]
        lines.append(f'{title}：平均 {number(value["平均"], unit)}，峰值 {number(value["峰值"], unit)}')
    lines.extend(['', '阶段对照（每段开头 2 秒及切换区间单列为预热，不混入对照）'])
    for phase, data in summary['阶段对照'].items():
        state = '未分段，不能作三段对照' if phase == '未标记' else ('样本足够' if data['有效对照'] else '样本不足')
        lines.append(f'{phase}：{data["采样数"]} 个样本，{state}；助手单核 CPU 平均 {number(data["助手CPU"]["平均"], "%")}，'
                     f'峰值 {number(data["助手CPU"]["峰值"], "%")}；私有内存峰值 {number(data["助手私有内存MiB"]["峰值"], " MiB")}；'
                     f'DNF 单核 CPU 平均 {number(data["游戏CPU"]["平均"], "%")}')
    lines.extend(['', f'内部耗时：有效采样 {summary["内部采样数"]} 段'])
    for key, value in summary['内部耗时'].items():
        lines.append(f'{key}：{value["次数"]} 次，平均 {number(value["平均毫秒"], " ms")}，最大 {number(value["最大毫秒"], " ms")}')
    lines.extend(['', '观察提示'] + ['• ' + note for note in summary['观察提示']])
    lines.extend(['', '明细见“采样.jsonl”和“采样数据.csv”；读取／采样失败见“错误.log”。',
                  '仅检测器自身使用空闲优先级；助手与游戏优先级、宏设置及发键方式均保持原值。',
                  '检测不读取游戏内存、窗口标题或实际按键内容。'])
    (directory / '性能报告.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8-sig')
    with (directory / '采样数据.csv').open('w', encoding='utf-8-sig', newline='') as output:
        writer = csv.writer(output)
        writer.writerow(['时间', '阶段', '区间秒', '助手单核CPU%', '助手整机CPU%', '助手私有内存MiB', '助手线程数', '助手进程数', 'DNF单核CPU%', '检测器单核CPU%', '系统CPU%', '最忙逻辑核%', '采样耗时ms'])
        for row in samples:
            app = row['助手全部进程']
            writer.writerow([row['时间'], row['阶段'], row['区间秒'], app['单核CPU百分比'], app['整机CPU百分比'], app['私有内存MiB'],
                             app['线程数'], app['进程数'], row['DNF'].get('单核CPU百分比'), row['检测器'].get('单核CPU百分比'),
                             row['系统整机CPU百分比'], row['最忙逻辑核百分比'], row['本次采样耗时毫秒']])


def capture(sampler, session, seconds, hotkeys=True):
    messages, samples = queue.Queue(), []
    start_wall = time.time()
    phase, phase_start = '未标记', time.monotonic()
    sampler.sample()  # 仅建立初始累计计数，不写成 CPU=0 的正式样本。
    last = started = time.monotonic()
    reason = '达到检测时长'
    keys = Hotkeys(messages) if hotkeys else None
    try:
        if keys:
            keys.__enter__()
        print(HOTKEY_HELP if hotkeys else '无热键自动检测模式。', flush=True)
        print('标记只记录阶段，不会切换宏；请手动开关宏。', flush=True)
        print(f'最多检测 {seconds} 秒，报告位置：{session.directory}', flush=True)
        with (session.directory / '采样.jsonl').open('a', encoding='utf-8') as output:
            while time.monotonic() - started < seconds:
                now = time.monotonic()
                wait = min(max(0, last + INTERVAL - now), max(0, started + seconds - now))
                try:
                    action, when = messages.get(timeout=wait)
                    if action == 'error':
                        raise RuntimeError(str(when))
                    if action == 4:
                        reason = '用户结束'
                        break
                    phase, phase_start = PHASES[action], when
                    session.log('阶段标记：' + phase)
                    print('已标记：' + phase, flush=True)
                    continue
                except queue.Empty:
                    pass
                now = time.monotonic()
                if now - last < INTERVAL * 0.95:
                    continue
                try:
                    row = sampler.sample()
                except sampler.api.NoSuchProcess:
                    reason = '助手已退出'
                    break
                row['区间秒'] = round(now - last, 4)
                row['阶段'] = phase if last >= phase_start + 2 or phase == '未标记' else '阶段切换预热'
                samples.append(row)
                output.write(json.dumps(row, ensure_ascii=False) + '\n')
                output.flush()
                if row['助手全部进程']['读取失败数']:
                    session.log('部分助手进程读取失败，本区间合计将标为未采集。', error=True)
                last = now
                if len(samples) % 5 == 0:
                    session.log(f'采样心跳：已保存 {len(samples)} 段，阶段={phase}')
                    print(f'已检测 {int(now - started)} 秒，{phase}，助手单核 CPU {number(row["助手全部进程"]["单核CPU百分比"], "%")}', flush=True)
    except KeyboardInterrupt:
        reason = '用户按 Ctrl+C 结束'
    except Exception as error:
        reason = '采样失败：' + str(error)
        session.log(traceback.format_exc(), error=True)
    finally:
        if keys:
            keys.__exit__()
    internal = internal_timings(ROOT / 'logs' / '卡顿诊断', sampler.target.pid, start_wall, time.time())
    summary = summarize(samples, internal, reason, sampler.cores)
    save_report(session, samples, summary)
    session.log(f'检测结束：{reason}，{len(samples)} 段样本，报告已保存。')
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description='按键助手性能检测：自动附加当前助手，或启动当前源码诊断模式。')
    parser.add_argument('--seconds', type=int, default=300)
    parser.add_argument('--pid', type=int, help='明确指定检测进程，主要用于开发复查')
    parser.add_argument('--no-hotkeys', action='store_true', help='不注册标记热键，按时长自动结束')
    parser.add_argument('--no-open', action='store_true', help='结束后不打开报告')
    parser.add_argument('--check', action='store_true', help='无界面自检，不启动助手或发送按键')
    parser.add_argument('--simulate-failure', action='store_true', help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    session = Session()
    try:
        session.log('开始性能检测入口检查')
        if args.simulate_failure:
            raise RuntimeError('性能检测入口可控失败。')
        if sys.platform != 'win32':
            raise RuntimeError('性能检测入口仅支持 Windows。')
        try:
            import psutil
        except ImportError as error:
            raise RuntimeError('性能检测依赖缺失，请在项目虚拟环境运行：python -m pip install -r requirements-performance.txt') from error
        if not 3 <= args.seconds <= 300:
            raise ValueError('检测时长需为 3～300 秒。')
        if args.check:
            import unittest
            suite = unittest.defaultTestLoader.discover(str(ROOT), pattern='test_performance.py')
            result = unittest.TextTestRunner(verbosity=2).run(suite)
            if not result.wasSuccessful():
                raise RuntimeError('性能检测自检未通过。')
            session.log('性能检测自检通过，未打开助手或发送按键。')
            print('性能检测自检通过。', flush=True)
            return 0
        # 仅降低检测器自身的调度优先级，助手与游戏的优先级保持原值。
        try:
            psutil.Process().nice(psutil.IDLE_PRIORITY_CLASS)
        except psutil.Error:
            session.log('无法降低检测器自身优先级，继续采集并单独报告观察开销。', error=True)
        if args.pid:
            target = psutil.Process(args.pid)
        else:
            targets = [psutil.Process(pid) for pid, info in inventory().items()
                       if info['名称'].casefold() == 'keyboardmacro.exe' or (info['名称'].startswith('按键助手-') and info['名称'].casefold().endswith('.exe'))]
            if len(targets) > 1:
                raise RuntimeError('检测到多份助手，请保留需要检测的一份后重试，避免混合占用。')
            if not targets:
                from diagnose import prepare_app
                print('正在检查并启动当前源码的诊断模式……', flush=True)
                child = subprocess.Popen([str(prepare_app()), str(ROOT), '--diagnostics'], cwd=ROOT)
                target = psutil.Process(child.pid)
            else:
                target = targets[0]
        session.log(f'已连接目标进程 {target.pid}，psutil={psutil.__version__}，时长={args.seconds}秒。')
        print('已连接助手。请在同一场景依次关闭宏攻击、开启宏空打、开启宏命中，每段至少 15 秒。', flush=True)
        summary = capture(Sampler(psutil, target), session, args.seconds, not args.no_hotkeys)
        report = session.directory / '性能报告.txt'
        print(f'性能报告已生成：{report}', flush=True)
        if not args.no_open:
            os.startfile(str(report))
        return 0 if summary['样本数'] and not summary['结束原因'].startswith('采样失败') else 2
    except Exception as error:
        session.log(traceback.format_exc(), error=True)
        print(f'性能检测失败：{error}\n详细原因见：{session.directory / "错误.log"}', file=sys.stderr, flush=True)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
