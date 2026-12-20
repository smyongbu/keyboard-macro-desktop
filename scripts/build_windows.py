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
FILES = ('index.html', 'app.js', 'style.css', 'sidebar.css', 'window.css', 'fonts.css', 'recorder.js', 'recorder.css',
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
    return version, f'按键助手-{version}-win-x64'


def reuse_dependencies(source, package):
    expected = source.with_suffix(source.suffix + '.sha256').read_text(encoding='utf-8-sig').split()[0]
    if hashlib.sha256(source.read_bytes()).hexdigest() != expected:
        raise ValueError('旧包校验失败，禁止复用。')
    with zipfile.ZipFile(source) as archive:
        prefix = source.stem + '/'
        manifest = json.loads(archive.read(prefix + '应用清单.json'))
        if manifest['python'] != PYTHON_VERSION or manifest['python_sha256'] != PYTHON_SHA256:
            raise ValueError('旧包 Python 版本或来源哈希不符。')
        checksums = json.loads(archive.read(prefix + '文件校验.json'))
        copied = set()
        for item in archive.infolist():
            if item.is_dir() or not item.filename.startswith(prefix):
                continue
            relative = item.filename[len(prefix):]
            if not relative.startswith('runtime/python/') and relative != '安装WebView2.exe':
                continue
            target = (package / relative).resolve()
            if not target.is_relative_to(package.resolve()):
                raise ValueError('旧包路径越界。')
            data = archive.read(item)
            if checksums.get(relative) != hashlib.sha256(data).hexdigest():
                raise ValueError('旧包依赖损坏：' + relative)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            copied.add(relative)
        if not {'runtime/python/python.exe', 'runtime/python/python313._pth', '安装WebView2.exe'} <= copied:
            raise ValueError('旧包缺少运行依赖。')


def copy_dependency_licenses(package):
    assets = json.loads((ROOT / 'DesktopHost/obj/project.assets.json').read_text(encoding='utf-8'))
    for library, info in assets['libraries'].items():
        if info['type'] != 'package' or library.lower().startswith('microsoft.netframework.referenceassemblies'):
            continue
        for folder in assets['packageFolders']:
            directory = Path(folder) / info['path']
            if not directory.is_dir():
                continue
            destination = package / 'licenses' / library.replace('/', '-')
            files = [p for p in directory.rglob('*') if p.is_file() and
                     (p.name.lower().startswith(('license', 'third-party', 'thirdpartynotice', 'notice')) or p.suffix == '.nuspec')]
            for source in files:
                target = destination / source.relative_to(directory)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(source, target)
            if not files:
                raise FileNotFoundError('依赖许可信息缺失：' + library)
            break
        else:
            raise FileNotFoundError('依赖缓存缺失：' + library)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--reuse-package', type=Path, help='复用已校验旧 ZIP 内的 Python 和 WebView2 安装器，避免重复下载')
    args = parser.parse_args()
    version, title = plan()
    if args.check:
        print(f'构建清单通过：{title}；正式源码齐全，使用系统字体。')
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
    if not args.reuse_package:
        download(f'https://www.python.org/ftp/python/{PYTHON_VERSION}/{embedded_zip.name}', embedded_zip, PYTHON_SHA256)
    run(['dotnet', 'restore', 'DesktopHost/KeyboardMacro.csproj', '--locked-mode'])
    run(['dotnet', 'build', 'DesktopHost/KeyboardMacro.csproj', '-c', 'Release',
         '--no-restore', '-p:DebugType=None', '-p:DebugSymbols=false', '-o', package])
    executable = title + '.exe'
    (package / 'KeyboardMacro.exe').rename(package / executable)
    (package / 'KeyboardMacro.exe.config').rename(package / (executable + '.config'))
    for name in FILES:
        shutil.copy2(ROOT / name, package / name)
    # 发布副本明确关闭演示分支，URL 参数不能启用开发数据。
    script = (package / 'app.js').read_text(encoding='utf-8-sig')
    token = "demo = params.get('dev') === '1'"
    if script.count(token) != 1:
        raise RuntimeError('无法确认演示入口位置，停止发布。')
    (package / 'app.js').write_text(script.replace(token, 'demo = false'), encoding='utf-8')
    python = package / 'runtime/python'
    python.mkdir(parents=True)
    if args.reuse_package:
        reuse_dependencies(args.reuse_package.resolve(), package)
    else:
        with zipfile.ZipFile(embedded_zip) as archive:
            archive.extractall(python)
        (python / 'python313._pth').write_text('python313.zip\n.\nLib/site-packages\n../..\n', encoding='utf-8')
        run([sys.executable, '-m', 'pip', 'install', '--disable-pip-version-check', '--only-binary=:all:',
             '--no-compile', '--no-deps', '--require-hashes', '-r', 'requirements-windows.lock',
             '--target', python / 'Lib/site-packages'])
    copy_dependency_licenses(package)
    manifest = {'product': '按键助手', 'version': version, 'architecture': 'win-x64', 'executable': executable,
                'python': PYTHON_VERSION, 'python_sha256': PYTHON_SHA256,
                'desktop_runtime': 'Windows .NET Framework 4.8', 'bundled_dotnet': False,
                'source_revision': os.environ.get('GITHUB_SHA', 'local-development')}
    (package / '应用清单.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    for name, module in (('启动性能检测.cmd', 'performance.py'), ('启动卡顿诊断.cmd', 'diagnose.py')):
        command = ('@echo off\r\nsetlocal\r\nchcp 65001 >nul\r\n'
                   f'"%~dp0runtime\\python\\python.exe" -X utf8 "%~dp0{module}" %*\r\n'
                   'set "result=%ERRORLEVEL%"\r\nif not "%result%"=="0" pause\r\nexit /b %result%\r\n')
        (package / name).write_bytes(command.encode('ascii'))
    installer = package / '安装WebView2.exe'
    if not args.reuse_package:
        download('https://go.microsoft.com/fwlink/p/?LinkId=2124703', installer)
    run([shutil.which('pwsh') or 'powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ROOT / 'scripts/inspect_windows_file.ps1', '-Path', installer, '-Installer'])
    instructions = (f'按键助手 {version} · Windows x64 便携版\n\n'
                    f'完整解压到可写文件夹，双击“{executable}”启动。不要只拷贝 EXE，也不要在压缩包内直接运行。\n'
                    '使用 Windows 自带 .NET Framework 4.8，附带 Python；无需安装 .NET 8 或开发 SDK。Windows 10 1903及更新版本、Windows 11 自带 Framework 4.8或更新版本，旧系统需先补装。若缺少 WebView2，运行“安装WebView2.exe”。\n'
                    '原有配置仍保存在 %LOCALAPPDATA%\\键盘宏\\配置.json，升级时保留。\n'
                    '性能检测：关闭助手后运行“启动性能检测.cmd”；按 Ctrl+Shift+F6/F7/F8 标记关闭宏、空打、命中，F9 结束。\n'
                    '卡顿诊断：运行“启动卡顿诊断.cmd”。\n'
                    '运行／错误日志位于解压目录 logs。使用系统字体，第三方依赖许可证随包保留。\n'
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
