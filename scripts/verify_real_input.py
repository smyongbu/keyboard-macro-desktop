"""编译独立接收窗口，真实走 Windows 发键和消息队列；仅用于明确授权的本机验收。"""
from pathlib import Path
import argparse,os,subprocess,json,time,hashlib,ctypes
ROOT=Path(__file__).resolve().parents[1]
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--keyboard-playback',action='store_true',help='只验收键盘动作回放和停止')
    args=parser.parse_args()
    output=ROOT/'logs'/('真实发键-'+time.strftime('%Y%m%d-%H%M%S'));output.mkdir(parents=True)
    base=Path(os.environ.get('KEYBOARD_MACRO_MSVC_ROOT',str(ROOT.parents[3]/'X86/MSVC2022')))
    vc=sorted((base/'VC/Tools/MSVC').iterdir())[-1];sdk=base/'Windows Kits/10';version=sorted((sdk/'Include').iterdir())[-1].name
    env=dict(os.environ);env['PATH']=str(vc/'bin/Hostx64/x64')+os.pathsep+env['PATH']
    env['INCLUDE']=';'.join(str(p) for p in [vc/'include',*(sdk/'Include'/version/n for n in ['ucrt','shared','um','winrt'])])
    env['LIB']=';'.join(str(p) for p in [vc/'lib/x64',sdk/'Lib'/version/'ucrt/x64',sdk/'Lib'/version/'um/x64'])
    exe=output/'KeyboardMacroInputProbe.exe'
    subprocess.run([str(vc/'bin/Hostx64/x64/cl.exe'),'/nologo','/std:c++17','/EHsc','/utf-8','/O2','/MT','/W4','/DUNICODE','/D_UNICODE',str(ROOT/'NativeHost/real_input_probe.cpp'),'/Fo:'+str(output/'probe.obj'),'/Fe:'+str(exe),'/link','/SUBSYSTEM:WINDOWS','user32.lib','shell32.lib','shlwapi.lib','ole32.lib','version.lib','advapi32.lib','imm32.lib'],env=env,cwd=output,check=True)
    env['KEYBOARD_MACRO_REAL_TEST_ROOT']=str(output)
    if args.keyboard_playback:env['KEYBOARD_MACRO_PLAYBACK_CHECK']='1'
    try:result=subprocess.run([str(exe)],env=env,cwd=output,timeout=35)
    finally:
        # 仅发送释放，避免测试进程异常退出留下修饰键；不发送任何新的按下。
        for key in [0x11,0x10,0x7c,0x7d,0x7e]:ctypes.windll.user32.keybd_event(key,0,2,0)
    report=json.loads((output/'真实发键验收.json').read_text(encoding='utf-8'))
    report['engine_sha256']=hashlib.sha256((ROOT/'NativeHost/engine.h').read_bytes()).hexdigest()
    (output/'真实发键验收.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(str(output/'真实发键验收.json'));print(json.dumps(report,ensure_ascii=False,indent=2),flush=True)
    if result.returncode:raise SystemExit(result.returncode)
if __name__=='__main__':main()
