"""当前 C++ 源码一键编译与启动入口。"""
from pathlib import Path
import os,sys,subprocess,time,traceback
ROOT=Path(__file__).resolve().parents[1]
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
        subprocess.run([sys.executable,'-X','utf8',str(ROOT/'scripts/build_native.py')],cwd=ROOT,check=True)
        import xml.etree.ElementTree as ET
        version=ET.parse(ROOT/'Version.props').findtext('./PropertyGroup/Version')
        exe=ROOT/'dist/native'/f'按键助手-{version}-win-x64-C++.exe'
        env=dict(os.environ);args=sys.argv[1:]
        if '--check' in args:
            env['KEYBOARD_MACRO_DATA_ROOT']=str(logs/('源码检查-'+operation))
            subprocess.run([str(exe),'--check'],cwd=ROOT,env=env,check=True)
        else:subprocess.Popen([str(exe),*args],cwd=ROOT,env=env)
        log('源码编译和入口检查通过');return 0
    except Exception:
        log(traceback.format_exc(),True);return 1
if __name__=='__main__':raise SystemExit(main())
