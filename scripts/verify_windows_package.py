"""使用包内运行时验证成品；全部配置与界面验收均隔离，不向游戏发键。"""
from pathlib import Path
import argparse
import json
import shutil
import os
import socket
import subprocess
import tempfile
import time
import urllib.error
import urllib.request


def execute(command, root, environment, timeout=90):
    result = subprocess.run([str(x) for x in command], cwd=root, env=environment,
                            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'成品检查失败，退出码 {result.returncode}：\n{result.stdout}\n{result.stderr}')
    return result.stdout


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('package', type=Path)
    args = parser.parse_args()
    root = args.package.resolve()
    manifest = json.loads((root / '应用清单.json').read_text(encoding='utf-8'))
    app, python = root / manifest['executable'], root / 'runtime/python/python.exe'
    if not app.is_file() or not python.is_file():
        raise FileNotFoundError('成品或自带运行时缺失。')
    with tempfile.TemporaryDirectory(prefix='keyboard-macro-check-', ignore_cleanup_errors=True) as temporary:
        data = Path(temporary)
        seed = {'profiles': [{'id': 1, 'name': '验收配置', 'program': '', 'macros': []}],
                'selectedProfile': 1, 'selectedMacro': None, 'showMacroNames': True, 'macroEnabled': False}
        (data / '配置.json').write_text(json.dumps(seed, ensure_ascii=False), encoding='utf-8')
        env = {**os.environ, 'KEYBOARD_MACRO_DATA_ROOT': str(data), 'PYTHONUTF8': '1',
               'DOTNET_MULTILEVEL_LOOKUP': '0', 'PYTHONDONTWRITEBYTECODE': '1'}
        version = execute([shutil.which('pwsh') or 'powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', Path(__file__).with_name('inspect_windows_file.ps1'), '-Path', app], root, env)
        metadata = json.loads(version)
        runtime = json.loads(execute([app, '--runtime-check'], root, env))
        assert runtime['clr'].startswith('4.') and runtime['x64'] is True
        assert not (root / 'coreclr.dll').exists() and not (root / 'hostfxr.dll').exists()
        assert not list(root.glob('Presentation*.dll'))
        assert (root / (app.name + '.config')).is_file()
        if not metadata['FileVersion'].startswith(manifest['version'] + '.') or not metadata['ProductVersion'].startswith(manifest['version']):
            raise RuntimeError('实际 EXE 版本与应用清单不一致。')
        execute([app, '--precision-check'], root, env)
        execute([app, root, '--diagnostics-check'], root, env)
        execute([python, '-X', 'utf8', root / 'dev.py', '--verify-only'], root, env)
        execute([python, '-X', 'utf8', root / 'performance.py', '--check'], root, env)
        with socket.socket() as reserved:
            reserved.bind(('127.0.0.1', 0))
            port = reserved.getsockname()[1]
        server = subprocess.Popen([str(python), '-X', 'utf8', str(root / 'dev.py'), '--no-browser', '--port', str(port)],
                                  cwd=root, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            base = f'http://127.0.0.1:{port}'
            for attempt in range(80):
                try:
                    with urllib.request.urlopen(base + '/api/state', timeout=1) as response:
                        assert json.load(response)['state']['macroEnabled'] is False
                    break
                except (OSError, urllib.error.URLError):
                    if server.poll() is not None:
                        raise RuntimeError('成品内置服务未能启动。')
                    time.sleep(0.1)
            else:
                raise TimeoutError('成品服务启动超时。')
            for path in ('/', '/?dev=1'):
                with urllib.request.urlopen(base + path) as response:
                    html = response.read().decode('utf-8')
                    assert "style-src 'self';" in html and 'unsafe-inline' not in html
            with urllib.request.urlopen(base + '/app.js') as response:
                assert 'demo = false' in response.read().decode('utf-8')
            request = urllib.request.Request(base + '/api/state', data=json.dumps(seed).encode(), headers={'Content-Type': 'application/json'})
            with urllib.request.urlopen(request) as response:
                assert json.load(response)['saved'] is True
            malformed = urllib.request.Request(base + '/api/state', data=b'{bad', headers={'Content-Type': 'application/json'})
            try:
                urllib.request.urlopen(malformed)
                raise AssertionError('无效配置被错误接受。')
            except urllib.error.HTTPError as error:
                assert error.code == 400
            with urllib.request.urlopen(base + '/api/windows') as response:
                assert isinstance(json.load(response)['windows'], list)
            with urllib.request.urlopen(base + '/fonts.css') as response:
                css = response.read().decode('utf-8')
                assert 'system-ui' in css and '@font-face' not in css and 'url(' not in css
            assert not list(root.rglob('*.otf')) and not list(root.rglob('*.woff*'))
            failed = subprocess.run([str(python), '-X', 'utf8', str(root / 'dev.py'), '--no-browser', '--port', str(port)],
                                    cwd=root, env=env, capture_output=True, timeout=10)
            assert failed.returncode != 0
            assert '开发服务启动失败' in (root / 'logs/错误.log').read_text(encoding='utf-8')
        finally:
            server.terminate()
            server.communicate(timeout=10)
        # 真正启动成品 WebView2 窗口，验收系统字体及界面桥接，然后自动退出。
        webview = subprocess.run([str(app), '--webview-check'], cwd=root, env=env, capture_output=True, timeout=15)
        if webview.returncode:
            if os.environ.get('GITHUB_ACTIONS') != 'true':
                raise RuntimeError('本机缺少 WebView2，请先运行包内的微软安装程序。')
            execute([root / '安装WebView2.exe', '/silent', '/install'], root, env, timeout=180)
        execute([app, root, '--startup-check'], root, env, timeout=65)
        ui = json.loads((root / 'logs/启动验收.json').read_text(encoding='utf-8'))
        assert all(ui.get(key) is True for key in ('title', 'fonts', 'controls', 'macroDisabled', 'demoDisabled'))
        report = {'version': manifest['version'], 'metadata': metadata, 'runtime': runtime, 'startup': ui,
                  'result': '通过：自带运行时、发键边界、性能自检、配置读写、可控失败、正式策略及真实界面加载；未发送真实按键。'}
        (root.parent / ('验收结果-' + manifest['version'] + '.json')).write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
        print(json.dumps(report, ensure_ascii=False), flush=True)


if __name__ == '__main__':
    main()
