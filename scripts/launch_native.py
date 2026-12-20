"""当前 C++ 源码一键编译与启动入口。"""
from pathlib import Path
import sys,subprocess,time,traceback
ROOT=Path(__file__).resolve().parents[1]

def launch_desktop(exe, args):
    try:
        subprocess.Popen([str(exe), *args], cwd=ROOT)
    except OSError as error:
        if error.winerror != 740:
            raise
        import ctypes
        from ctypes import wintypes
        shell_execute = ctypes.windll.shell32.ShellExecuteW
        shell_execute.argtypes = [wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                  wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_int]
        shell_execute.restype = wintypes.HINSTANCE
        result = shell_execute(None, 'runas', str(exe), subprocess.list2cmdline(args), str(ROOT), 1)
        if (result or 0) <= 32:
            raise RuntimeError('未能以管理员权限启动按键助手，请检查 Windows 的授权提示。') from error

def main():
    logs=ROOT/'logs';logs.mkdir(exist_ok=True)
    operation=str(time.time_ns())
    def log(message,error=False):
        path=logs/('开发环境错误.log' if error else '开发环境运行.log')
        if path.exists() and path.stat().st_size>=1024*1024:path.replace(path.with_suffix('.log.1'))
        with path.open('a',encoding='utf-8') as f:f.write(time.strftime('%Y-%m-%d %H:%M:%S')+f' [{operation}] {message}\n')
    try:
        log('开始编译 C++ 当前源码')
        if '--simulate-failure' in sys.argv:raise RuntimeError('开发环境可控失败测试')
        args=sys.argv[1:]
        build=[sys.executable,'-X','utf8',str(ROOT/'scripts/build_native.py')]
        if '--check' in args:
            subprocess.run([*build,'--check'],cwd=ROOT,check=True)
        else:
            subprocess.run(build,cwd=ROOT,check=True)
            import xml.etree.ElementTree as ET
            version=ET.parse(ROOT/'Version.props').findtext('./PropertyGroup/Version')
            exe=ROOT/'dist/native'/f'按键助手-{version}-win-x64-C++.exe'
            launch_desktop(exe, args)
        log('源码编译和入口检查通过');return 0
    except Exception:
        log(traceback.format_exc(),True);return 1
if __name__=='__main__':raise SystemExit(main())
