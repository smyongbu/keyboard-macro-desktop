"""GitHub Actions Windows 便携包构建入口；本机可用 --check 检查构建清单。"""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import urllib.request
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]
PYTHON_VERSION = '3.13.15'
PYTHON_SHA256 = 'd1f04d990aee1253d8569e8e5104e30fa9f5fa830899f14843448872d936a2cf'
FONTS = ('SourceHanSansSC-Normal.otf', 'SourceHanSansSC-Regular.otf', 'SourceHanSansSC-Medium.otf')
FILES = ('index.html', 'app.js', 'style.css', 'sidebar.css', 'window.css', 'fonts.css',
         'dev.py', 'diagnose.py', 'performance.py', 'test_performance.py')


def run(command, **kwargs):
    print('执行：' + ' '.join(str(x) for x in command), flush=True)
    subprocess.run([str(x) for x in command], cwd=ROOT, check=True, **kwargs)


def download(url, target, expected=None):
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists() and expected and hashlib.sha256(target.read_bytes()).hexdigest() == expected:
        return
    partial = target.with_suffix(target.suffix + '.part')
    with urllib.request.urlopen(url, timeout=120) as response, partial.open('wb') as output:
        shutil.copyfileobj(response, output)
    if expected and hashlib.sha256(partial.read_bytes()).hexdigest() != expected:
        raise RuntimeError('下载校验失败：' + target.name)
    partial.replace(target)


def plan():
    version = ET.parse(ROOT / 'Version.props').findtext('./PropertyGroup/Version')
    if not version or len(version.split('.')) != 3 or not all(x.isdigit() for x in version.split('.')):
        raise ValueError('Version.props 版本必须为三段数字。')
    for name in FILES:
        if not (ROOT / name).is_file():
            raise FileNotFoundError(name)
    for name in (*FONTS, 'LICENSE.txt'):
        if not (ROOT / 'assets/fonts' / name).is_file():
            raise FileNotFoundError(name)
    return version, f'按键助手-{version}-win-x64'


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    version, title = plan()
    if args.check:
        print(f'构建清单通过：{title}；正式源码、三个字体及许可证齐全。')
        return
    if sys.platform != 'win32':
        raise RuntimeError('Windows 包必须在 Windows 构建环境中生成。')
    output = ROOT / 'dist'
    package = output / title
    if package.exists():
        raise FileExistsError('版本目录已存在，不覆盖旧成品：' + str(package))
    package.mkdir(parents=True)
    cache = ROOT / 'logs/构建缓存'
    embedded_zip = cache / f'python-{PYTHON_VERSION}-embed-amd64.zip'
    download(f'https://www.python.org/ftp/python/{PYTHON_VERSION}/{embedded_zip.name}', embedded_zip, PYTHON_SHA256)
    run(['dotnet', 'restore', 'DesktopHost/KeyboardMacro.csproj', '--runtime', 'win-x64'])
    run(['dotnet', 'publish', 'DesktopHost/KeyboardMacro.csproj', '-c', 'Release', '-r', 'win-x64',
         '--self-contained', 'true', '--no-restore', '-p:DebugType=None', '-p:DebugSymbols=false', '-o', package])
    executable = title + '.exe'
    (package / 'KeyboardMacro.exe').rename(package / executable)
    for name in FILES:
        shutil.copy2(ROOT / name, package / name)
    # 发布副本明确关闭演示分支，URL 参数不能启用开发数据。
    script = (package / 'app.js').read_text(encoding='utf-8-sig')
    token = "demo = params.get('dev') === '1'"
    if script.count(token) != 1:
        raise RuntimeError('无法确认演示入口位置，停止发布。')
    (package / 'app.js').write_text(script.replace(token, 'demo = false'), encoding='utf-8')
    shutil.copytree(ROOT / 'assets', package / 'assets')
    python = package / 'runtime/python'
    python.mkdir(parents=True)
    with zipfile.ZipFile(embedded_zip) as archive:
        archive.extractall(python)
    (python / 'python313._pth').write_text('python313.zip\n.\nLib/site-packages\n../..\n', encoding='utf-8')
    run([sys.executable, '-m', 'pip', 'install', '--disable-pip-version-check', '--only-binary=:all:',
         '--no-compile', '--no-deps', '--require-hashes', '-r', 'requirements-windows.lock',
         '--target', python / 'Lib/site-packages'])
    manifest = {'product': '按键助手', 'version': version, 'architecture': 'win-x64', 'executable': executable,
                'python': PYTHON_VERSION, 'python_sha256': PYTHON_SHA256,
                'source_revision': os.environ.get('GITHUB_SHA', 'local-development')}
    (package / '应用清单.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    for name, module in (('启动性能检测.cmd', 'performance.py'), ('启动卡顿诊断.cmd', 'diagnose.py')):
        command = ('@echo off\r\nsetlocal\r\nchcp 65001 >nul\r\n'
                   f'"%~dp0runtime\\python\\python.exe" -X utf8 "%~dp0{module}" %*\r\n'
                   'set "result=%ERRORLEVEL%"\r\nif not "%result%"=="0" pause\r\nexit /b %result%\r\n')
        (package / name).write_bytes(command.encode('ascii'))
    installer = package / '安装WebView2.exe'
    download('https://go.microsoft.com/fwlink/p/?LinkId=2124703', installer)
    run([shutil.which('pwsh') or 'powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ROOT / 'scripts/inspect_windows_file.ps1', '-Path', installer, '-Installer'])
    instructions = (f'按键助手 {version} · Windows x64 便携版\n\n'
                    f'完整解压到可写文件夹，双击“{executable}”启动。不要只拷贝 EXE，也不要在压缩包内直接运行。\n'
                    '已附带 .NET 与 Python 运行环境，无需开发 SDK。若缺少 WebView2，运行“安装WebView2.exe”安装微软运行时。\n'
                    '原有配置仍保存在 %LOCALAPPDATA%\\键盘宏\\配置.json，升级时保留。\n'
                    '性能检测：关闭助手后运行“启动性能检测.cmd”；按 Ctrl+Shift+F6/F7/F8 标记关闭宏、空打、命中，F9 结束。\n'
                    '卡顿诊断：运行“启动卡顿诊断.cmd”；紧急关闭宏：Ctrl+Shift+F12。\n'
                    '运行／错误日志位于解压目录 logs。字体和第三方依赖许可证随包保留。\n'
                    '当前没有声称修复 DNF 命中掉帧；SteamOS/Wine 兼容性未验证。\n'
                    '卸载：退出软件后删除解压目录即可；用户配置不会自动删除。\n')
    (package / '使用说明.txt').write_text(instructions, encoding='utf-8-sig')
    run([sys.executable, '-X', 'utf8', 'scripts/verify_windows_package.py', package])
    # 清理本次新建构建目录中的验收产物，保留源码目录的日志和用户配置。
    generated_logs = package / 'logs'
    if generated_logs.exists():
        assert generated_logs.resolve().is_relative_to(package.resolve()) and generated_logs.name == 'logs'
        shutil.rmtree(generated_logs)
    for path in list(package.rglob('__pycache__')):
        assert path.resolve().is_relative_to(package.resolve())
        shutil.rmtree(path)
    files = {str(p.relative_to(package)).replace('\\', '/'): hashlib.sha256(p.read_bytes()).hexdigest()
             for p in package.rglob('*') if p.is_file()}
    (package / '文件校验.json').write_text(json.dumps(files, ensure_ascii=False, indent=2), encoding='utf-8')
    archive = output / (title + '.zip')
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zip_file:
        for path in sorted(package.rglob('*')):
            if path.is_file():
                zip_file.write(path, path.relative_to(output))
    checksum = hashlib.sha256(archive.read_bytes()).hexdigest()
    (output / (archive.name + '.sha256')).write_text(checksum + '  ' + archive.name + '\n', encoding='utf-8')
    print(json.dumps({'package': str(archive), 'sha256': checksum, 'bytes': archive.stat().st_size}, ensure_ascii=False), flush=True)


if __name__ == '__main__':
    main()
