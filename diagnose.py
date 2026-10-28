"""启动当前源码的卡顿采样模式；不改动用户宏配置。"""
from pathlib import Path
import argparse
import datetime
import json
import os
import shutil
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parent
LOG_ROOT = ROOT / 'logs' / '卡顿诊断'
OPERATION = uuid.uuid4().hex[:8]
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)


def log(message, error=False):
    LOG_ROOT.mkdir(parents=True, exist_ok=True)
    path = LOG_ROOT / ('启动错误.log' if error else '启动运行.log')
    if path.exists() and path.stat().st_size >= 1024 * 1024:
        path.replace(path.with_suffix(path.suffix + '.1'))
    with path.open('a', encoding='utf-8') as output:
        output.write(f'{datetime.datetime.now().astimezone().isoformat()} [{OPERATION}] {message}\n')


def run_command(command):
    result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=120,
                            encoding='utf-8', errors='replace', creationflags=NO_WINDOW)
    if result.returncode:
        raise RuntimeError('检查命令失败：\n' + (result.stdout + result.stderr)[-6000:])
    return result


def prepare_app():
    """检查并编译当前源码；调用方先确认没有正在运行的助手。"""
    manifest = ROOT / '应用清单.json'
    if manifest.is_file():
        name = json.loads(manifest.read_text(encoding='utf-8'))['executable']
        if Path(name).name != name or not name.endswith('.exe'):
            raise RuntimeError('应用清单中的启动文件无效。')
        app = ROOT / name
        if not app.is_file():
            raise RuntimeError('缺少程序文件，请完整解压程序包。')
        log('便携包运行环境已就绪，无需本机 SDK。')
        return app
    dotnet = shutil.which('dotnet')
    if not dotnet:
        raise RuntimeError('未找到 .NET SDK，请使用原有开发环境启动。')
    for name in ('DesktopHost/KeyboardMacro.csproj', 'dev.py', 'index.html', 'app.js'):
        if not (ROOT / name).is_file():
            raise RuntimeError('缺少源码文件：' + name)
    log('开始编译当前源码')
    run_command([dotnet, 'build', str(ROOT / 'DesktopHost/KeyboardMacro.csproj'),
                 '-c', 'Release', '--nologo', '--no-restore'])
    app = ROOT / 'DesktopHost/bin/Release/net8.0-windows/KeyboardMacro.exe'
    if not app.is_file():
        raise RuntimeError('编译后未找到当前源码入口。')
    log('源码编译完成')
    return app


def main(argv=None):
    parser = argparse.ArgumentParser(description='按键助手卡顿诊断：仅增加采样，不改变发键策略')
    parser.add_argument('--check', action='store_true', help='编译并自检，不打开界面、不发送按键')
    args = parser.parse_args(argv)
    started = time.monotonic()
    try:
        log('开始检查卡顿诊断入口')
        if sys.platform != 'win32':
            raise RuntimeError('卡顿诊断只支持 Windows。')
        # 避免旧实例锁住编译输出，也避免两份宏同时运行。只查询，不关闭进程。
        result = run_command(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command',
                              "@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -eq 'KeyboardMacro' -or $_.ProcessName -like '按键助手-*' }).Count"])
        if int(result.stdout.strip() or '0'):
            raise RuntimeError('请先关闭已打开的按键助手，再启动诊断。')
        app = prepare_app()
        if args.check:
            run_command([str(app), str(ROOT), '--diagnostics-check'])
            log(f'诊断自检通过，耗时 {time.monotonic() - started:.2f} 秒；未打开界面、未发送按键')
            print('检查通过：编译、并发采样、正常/错误日志、自动停止和无效目录处理。游戏掉帧尚未验证。')
        else:
            child = subprocess.Popen([str(app), str(ROOT), '--diagnostics'], cwd=ROOT,
                                     creationflags=NO_WINDOW)
            log(f'已启动诊断模式，进程编号 {child.pid}；界面启动结果请核对桌面日志')
            print('已启动卡顿诊断。请保持原有宏设置，依次测试关闭宏攻击、开启宏空打、开启宏命中。')
            print('每段约 10 秒，采样最长 5 分钟；结束后关闭助手即可。')
        return 0
    except Exception as error:
        message = str(error)
        try:
            log(f'诊断启动失败，耗时 {time.monotonic() - started:.2f} 秒：{message}', error=True)
        except OSError:
            pass
        print('卡顿诊断未启动：' + message, file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
