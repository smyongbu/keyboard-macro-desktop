"""本地构建 C++ 单文件版；Python 仅作为开发工具，不进入成品。"""
from pathlib import Path
import tempfile
import base64, re
import argparse, hashlib, json, os, subprocess, xml.etree.ElementTree as ET

ROOT=Path(__file__).resolve().parents[1]
CSS = re.compile(r'<link rel="stylesheet" href="([a-z-]+[.]css)[?]v=[0-9]+">')
SCRIPT = re.compile(r'<script src="([a-z-]+[.]js)[?]v=[0-9]+" defer></script>')


def desktop_page(version):
    """只为桌面版合并静态资源，保留加载顺序和内容安全策略。"""
    page = (ROOT / 'index.html').read_text(encoding='utf-8-sig')
    styles = CSS.findall(page)
    scripts = SCRIPT.findall(page)
    if not styles or scripts != ['recorder.js', 'app.js']:
        raise ValueError('桌面版样式或脚本入口不完整。')
    page = SCRIPT.sub('', CSS.sub('', page))
    if '<link rel="stylesheet"' in page or '<script' in page:
        raise ValueError('桌面版仍有未处理的资源。')

    def inline(tag, filenames):
        blocks, hashes = [], []
        for name in filenames:
            source = (ROOT / name).read_text(encoding='utf-8-sig')
            if name == 'app.js':
                token = "demo = params.get('dev') === '1'"
                if source.count(token) != 1:
                    raise ValueError('无法确认演示分支，拒绝构建。')
                source = source.replace(token, 'demo = false')
            if f'</{tag}' in source.lower():
                raise ValueError(f'{name} 包含无法直接嵌入的结束标签。')
            digest = base64.b64encode(hashlib.sha256(source.encode()).digest()).decode()
            hashes.append(f"'sha256-{digest}'")
            blocks.append(f'<{tag}>{source}</{tag}>')
        return '\n'.join(blocks), ' '.join(hashes)

    css, style_hashes = inline('style', styles)
    js, script_hashes = inline('script', scripts)
    replacements = {
        '<html lang="zh-CN">': '<html lang="zh-CN" class="desktop-host starting" data-native>',
        '<span id="app-version">开发网页</span>': f'<span id="app-version">{version}</span>',
        "default-src 'self'": "default-src 'none'",
        "script-src 'self'": f"script-src {script_hashes}",
        "style-src 'self'": f"style-src {style_hashes}",
        "connect-src 'self'": "connect-src 'none'",
        '</head>': css + '\n</head>',
        '</body>': js + '\n</body>',
    }
    for token, value in replacements.items():
        if page.count(token) != 1:
            raise ValueError(f'桌面模板标记缺失或重复：{token}')
        page = page.replace(token, value)
    if len(page.encode('utf-16-le')) >= 2 * 1024 * 1024:
        raise ValueError('桌面页面超出 WebView2 内存导航大小限制。')
    return page.encode('utf-8')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check',action='store_true')
    args=parser.parse_args()
    candidates=[Path(os.environ['KEYBOARD_MACRO_MSVC_ROOT'])] if os.environ.get('KEYBOARD_MACRO_MSVC_ROOT') else []
    candidates += [Path(ROOT.anchor)/'X86/MSVC2022']
    for variable in ['ProgramFiles','ProgramFiles(x86)']:
        if os.environ.get(variable):candidates+=list((Path(os.environ[variable])/'Microsoft Visual Studio').glob('*/*'))
    base=next((p for p in candidates if (p/'VC/Tools/MSVC').is_dir()),None)
    if base is None:raise RuntimeError('未找到便携 MSVC 和 Windows SDK，请设置 KEYBOARD_MACRO_MSVC_ROOT。')
    vc=sorted((base/'VC/Tools/MSVC').iterdir())[-1]
    sdk=Path(os.environ.get('KEYBOARD_MACRO_WINDOWS_SDK',str(base/'Windows Kits/10')))
    if not sdk.is_dir():sdk=Path(os.environ.get('ProgramFiles(x86)',''))/'Windows Kits/10'
    sdk_version=sorted((sdk/'Include').iterdir())[-1].name
    env=dict(os.environ)
    env['INCLUDE']=';'.join(str(p) for p in [vc/'include',*(sdk/'Include'/sdk_version/n for n in ('ucrt','shared','um','winrt'))])
    env['LIB']=';'.join(str(p) for p in [vc/'lib/x64',sdk/'Lib'/sdk_version/'ucrt/x64',sdk/'Lib'/sdk_version/'um/x64'])
    env['PATH']=str(vc/'bin/Hostx64/x64')+os.pathsep+str(sdk/'bin'/sdk_version/'x64')+os.pathsep+env['PATH']
    web=Path(os.environ.get('KEYBOARD_MACRO_WEBVIEW_SDK',str(Path.home()/'.nuget/packages/microsoft.web.webview2/1.0.4191.47')))
    lock=json.loads((ROOT/'NativeHost/dependencies.json').read_text(encoding='utf-8'))
    for folder,files in [(ROOT/'NativeHost/third_party/nlohmann',lock['json']['files']),(web,lock['webview2']['files'])]:
        for name,expected in files.items():
            if hashlib.sha256((folder/name).read_bytes()).hexdigest()!=expected:raise ValueError('编译依赖校验失败：'+name)
    out=ROOT/'dist'/('native-check' if args.check else 'native')
    out.mkdir(parents=True,exist_ok=True)
    props=ET.parse(ROOT/'Version.props')
    version=props.findtext('./PropertyGroup/Version')
    resources=['#include <windows.h>']
    icon = (ROOT / 'assets/按键助手图标-v4.ico').as_posix()
    resources.append(f'1 ICON "{icon}"')
    disabled_icon = (ROOT / 'assets/按键助手托盘-宏关闭.ico').as_posix()
    resources.append(f'2 ICON "{disabled_icon}"')
    licenses='nlohmann/json v3.12.0 (MIT)\n'+(ROOT/'NativeHost/third_party/nlohmann/LICENSE.MIT').read_text(encoding='utf-8')+'\nWebView2 SDK 1.0.4191.47\n'+(web/'LICENSE.txt').read_text(encoding='utf-8-sig')+'\n'+(web/'NOTICE.txt').read_text(encoding='utf-8-sig')
    licenses += '\nQuickInput 2026-11-26, keyboard branch of Input::State (adapted), ChiyukiGana/Quickinput\n' + (ROOT/'NativeHost/third_party/quickinput/LICENSE').read_text(encoding='utf-8')
    (out/'licenses.txt').write_text(licenses,encoding='utf-8')
    resources.append(f'107 RCDATA "{(out/"licenses.txt").as_posix()}"')
    page = out / 'index.html'
    page.write_bytes(desktop_page(version))
    resources.append(f'101 RCDATA "{page.as_posix()}"')
    numbers=','.join(version.split('.')+['0'])
    resources.append(f'''1 VERSIONINFO
FILEVERSION {numbers}
PRODUCTVERSION {numbers}
BEGIN
 BLOCK "StringFileInfo" BEGIN BLOCK "080404b0" BEGIN
 VALUE "FileVersion", "{version}.0\\0"
 VALUE "ProductVersion", "{version}\\0"
 VALUE "ProductName", "按键助手\\0"
 VALUE "FileDescription", "按键助手 C++ 单文件版\\0"
 VALUE "OriginalFilename", "按键助手-{version}.exe\\0"
 END END
 BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x804, 1200 END
END''')
    (out/'app.rc').write_text('\n'.join(resources),encoding='utf-16')
    def run(cmd):subprocess.run([str(x) for x in cmd],cwd=out,env=env,check=True)
    run([sdk/'bin'/sdk_version/'x64/rc.exe','/nologo','/fo',out/'app.res',out/'app.rc'])
    executable=out/f'按键助手-{version}.exe'
    run([vc/'bin/Hostx64/x64/cl.exe','/nologo','/std:c++17','/EHsc','/utf-8','/O2','/MT','/W4','/DUNICODE','/D_UNICODE',
         '/I'+str(web/'build/native/include'),'/I'+str(out),ROOT/'NativeHost/main.cpp',
         '/Fo:'+str(out/'main.obj'),'/Fe:'+str(executable),out/'app.res',
         '/link','/SUBSYSTEM:WINDOWS','/MANIFEST:EMBED',"/MANIFESTUAC:level='requireAdministrator' uiAccess='false'",web/'build/native/x64/WebView2LoaderStatic.lib',
         'user32.lib','shell32.lib','shlwapi.lib','ole32.lib','oleaut32.lib','version.lib','advapi32.lib','psapi.lib','comctl32.lib','oleacc.lib','gdi32.lib','gdiplus.lib','dwmapi.lib'])
    print(str(executable),executable.stat().st_size,hashlib.sha256(executable.read_bytes()).hexdigest(),flush=True)
    if args.check:
        (ROOT/'logs').mkdir(exist_ok=True)
        data=Path(tempfile.mkdtemp(prefix='native-build-check-',dir=ROOT/'logs'))
        # 自检使用测试输入收集器，无需管理员权限。
        subprocess.run([str(executable),'--check'],
                       env={**env,'KEYBOARD_MACRO_DATA_ROOT':str(data),'__COMPAT_LAYER':'RunAsInvoker'},check=True)

if __name__=='__main__':main()
