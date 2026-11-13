"""从单个 EXE 验证释放、复用、恢复、错误日志及真实窗口；不使用实际用户配置。"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('executable', type=Path)
    args = parser.parse_args()
    source = args.executable.resolve()
    work = ROOT / 'logs' / ('单文件验收-' + time.strftime('%Y%m%d-%H%M%S'))
    alone = work / '只有一个文件 含空格'
    alone.mkdir(parents=True)
    exe = alone / source.name
    shutil.copy2(source, exe)
    assert len(list(alone.iterdir())) == 1
    cache, data = work / '隔离缓存', work / '隔离配置'
    data.mkdir()
    seed = {'profiles': [{'id': 1, 'name': '单文件验收配置', 'program': '', 'macros': []}],
            'selectedProfile': 1, 'selectedMacro': None, 'showMacroNames': True, 'macroEnabled': False}
    (data / '配置.json').write_text(json.dumps(seed, ensure_ascii=False), encoding='utf-8')
    env = {**os.environ, 'KEYBOARD_MACRO_SINGLE_CACHE': str(cache), 'KEYBOARD_MACRO_DATA_ROOT': str(data),
           'PYTHONUTF8': '1', 'PYTHONDONTWRITEBYTECODE': '1'}
    results = {}

    def run(*arguments, expected=0):
        started = time.monotonic()
        result = subprocess.run([str(exe), *arguments], cwd=alone, env=env, timeout=180)
        assert result.returncode == expected, (arguments, result.returncode)
        return round(time.monotonic() - started, 2)

    results['first_extract_seconds'] = run('--single-check')
    package = next(p for p in cache.iterdir() if p.is_dir() and p.name != 'logs')
    script = package / 'app.js'
    stamp = script.stat().st_mtime_ns
    results['cached_check_seconds'] = run('--single-check')
    assert stamp == script.stat().st_mtime_ns, '复用缓存时不应重写文件'
    results['cache_reused'] = True
    script.unlink()
    run('--single-check')
    assert script.exists()
    results['missing_file_repaired'] = True
    original = script.read_bytes()
    script.write_bytes(b'X' + original[1:])
    run('--single-check', expected=1)
    assert '缓存文件校验失败' in (cache / 'logs/错误.log').read_text(encoding='utf-8-sig')
    results['corruption_detected_and_logged'] = True
    script.unlink()
    run('--single-check')
    processes = [subprocess.Popen([str(exe), '--single-check'], cwd=alone, env=env) for _ in range(2)]
    assert [process.wait(timeout=180) for process in processes] == [0, 0]
    results['concurrent_start'] = True
    run('--webview-check')
    run('--startup-check')
    ui = json.loads((package / 'logs/启动验收.json').read_text(encoding='utf-8'))
    assert all(ui.get(key) is True for key in ('title', 'fonts', 'controls', 'macroDisabled', 'demoDisabled'))
    results['real_window'] = ui
    saved = json.loads((data / '配置.json').read_text(encoding='utf-8'))
    assert saved['profiles'][0]['name'] == seed['profiles'][0]['name'] and saved['macroEnabled'] is False
    results['existing_config_preserved'] = True
    assert len(list(alone.iterdir())) == 1, 'EXE 所在目录不应生成配套文件'
    # 复用正式包验收，覆盖自带 Python、配置读写、日志、字体与宿主。
    subprocess.run([str(ROOT / '.venv/Scripts/python.exe'), '-X', 'utf8',
                    str(ROOT / 'scripts/verify_windows_package.py'), str(package)], env=env, check=True, timeout=240)
    results['portable_package_regression'] = True
    results['executable'] = str(source)
    results['package'] = str(package)
    report = work / '验收结果.json'
    report.write_text(json.dumps(results, ensure_ascii=False, indent=2), encoding='utf-8')
    print(report)
    print(json.dumps(results, ensure_ascii=False, indent=2), flush=True)


if __name__ == '__main__':
    main()
