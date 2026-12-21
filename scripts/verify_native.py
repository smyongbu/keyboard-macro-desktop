"""隔离验证 C++ 单文件成品；不发送真实按键。"""
from pathlib import Path
import json,os,subprocess,time,shutil,sys,hashlib,xml.etree.ElementTree as ET
ROOT=Path(__file__).resolve().parents[1]
def main():
    version=ET.parse(ROOT/'Version.props').findtext('./PropertyGroup/Version')
    source=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else ROOT/'dist/native'/f'按键助手-{version}.exe'
    root=ROOT/'logs'/('C++验收-'+time.strftime('%Y%m%d-%H%M%S'))
    alone=root/'仅一个文件 中文 空格';alone.mkdir(parents=True)
    exe=alone/source.name;shutil.copy2(source,exe)
    data=root/'隔离配置';data.mkdir()
    state={'profiles':[{'id':1,'name':'C++兼容配置','program':'','macros':[]},{'id':2,'name':'独立配置','program':'','macros':[]}],'inputMethod':'sendInput','selectedProfile':1,'selectedMacro':None,'showMacroNames':True,'macroEnabled':False}
    (data/'按键助手配置.json').write_text(json.dumps(state,ensure_ascii=False),encoding='utf-8')
    env={**os.environ,'KEYBOARD_MACRO_DATA_ROOT':str(data)}
    for mode in [['--check'],['--webview-dialog-check'],['--startup-check']]:
        result=subprocess.run([str(exe),*mode],cwd=alone,env=env,timeout=90)
        if result.returncode:
            receipt_path = data / '启动验收.json'
            if receipt_path.is_file():
                print(receipt_path.read_text(encoding='utf-8'), flush=True)
            raise RuntimeError(f'{mode} 失败：{result.returncode}，查看 {data}')
    receipt=json.loads((data/'启动验收.json').read_text(encoding='utf-8'))
    preflight=json.loads((data/'WebView2检测验收.json').read_text(encoding='utf-8'));assert all(preflight.values())
    guide=json.loads((data/'WebView2引导窗口验收.json').read_text(encoding='utf-8'));assert all(guide.values())
    assert all(receipt.get(k) for k in ['firstFrame','webResizeCommands','webViewReservesResizeEdges','resizeUpdatesWebView','title','fonts','controls','macroDisabled','demoDisabled','apiSave','apiWindows','programPickerReady','shortcutSettings','playbackVerified','nativeFrame','resizeEdges','minimize'])
    config=data/'按键助手配置'
    assert not (data/'按键助手配置.json').exists()
    assert not (config/'配置索引.json').exists()
    settings=json.loads((config/'软件设置.json').read_text(encoding='utf-8'))
    assert settings['profileFiles'] and all((config/name).is_file() for name in settings['profileFiles'])
    backup=data/'按键助手配置'/'旧版备份'/'按键助手配置.json'
    assert json.loads(backup.read_text(encoding='utf-8'))==state
    assert len(list(alone.iterdir()))==1
    import struct
    pe=exe.read_bytes();offset=struct.unpack_from('<I',pe,0x3c)[0]
    assert struct.unpack_from('<H',pe,offset+24)[0]==0x20b
    assert struct.unpack_from('<II',pe,offset+24+112+14*8)==(0,0),'不应包含 CLR 入口'
    assert b'Microsoft.Windows.Common-Controls' in pe,'系统引导对话框的清单必须内嵌，不能依赖额外文件'
    licenses=subprocess.check_output([str(exe),'--licenses']).decode('utf-8')
    assert all(name in licenses for name in ('nlohmann/json','QuickInput','GNU GENERAL PUBLIC LICENSE'))
    failed=subprocess.run([str(exe),'--check','--simulate-failure'],env=env,timeout=10)
    assert failed.returncode==1
    assert '可控失败测试' in (data/'logs/错误.log').read_text(encoding='utf-8')
    report={'exe':str(source),'bytes':source.stat().st_size,'sha256':hashlib.sha256(source.read_bytes()).hexdigest(),'webview_detection':preflight,'webview_guide':guide,'ui':receipt,'core':json.loads((data/'C++自检.json').read_text(encoding='utf-8'))}
    (root/'验收结果.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(report,ensure_ascii=False),flush=True)
if __name__=='__main__':main()
