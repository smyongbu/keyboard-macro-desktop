"""把校验通过的原始便携 ZIP 封装为单个 EXE，不上传、不改变包内业务代码。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    archive = args.archive.resolve()
    expected = archive.with_suffix(archive.suffix + '.sha256').read_text(encoding='utf-8-sig').split()[0]
    digest = hashlib.file_digest(archive.open('rb'), 'sha256').hexdigest()
    if digest != expected:
        raise ValueError('输入便携包 SHA-256 不符，停止封装。')
    props = ET.parse(ROOT / 'Version.props')
    app_version = props.findtext('./PropertyGroup/Version')
    revision = props.findtext('./PropertyGroup/SingleFileRevision')
    version = app_version + '.' + revision
    work = ROOT / 'dist' / ('single-' + version)
    work.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive) as package:
        names = [item for item in package.infolist() if not item.is_dir()]
        roots = {item.filename.split('/')[0] for item in names}
        if len(roots) != 1:
            raise ValueError('便携包必须只有一个根目录。')
        prefix = roots.pop()
        manifest = json.loads(package.read(prefix + '/应用清单.json'))
        if manifest['version'] != app_version:
            raise ValueError('便携包版本与正式版本不符。')
        checksums = []
        declared = json.loads(package.read(prefix + '/文件校验.json'))
        for item in names:
            relative = item.filename[len(prefix) + 1:]
            if '\\' in relative or any(part in ('', '.', '..') for part in relative.split('/')):
                raise ValueError('压缩包路径异常：' + relative)
            if relative.startswith(('logs/', '__pycache__/')):
                raise ValueError('输入包包含运行产物，拒绝封装。')
            sha = hashlib.sha256(package.read(item)).hexdigest()
            if relative != '文件校验.json' and declared.get(relative) != sha:
                raise ValueError('包内文件与原校验清单不符：' + relative)
            checksums.append(sha + '\t' + relative)
    (work / 'checksums.tsv').write_text('\n'.join(checksums) + '\n', encoding='utf-8')
    # Win10/11 自带的 .NET Framework 启动器，不依赖用户额外安装开发环境。
    metadata = ('using System.Reflection;\n'
                f'[assembly: AssemblyVersion("{version}")]\n'
                f'[assembly: AssemblyFileVersion("{version}")]\n'
                f'[assembly: AssemblyInformationalVersion("{version}")]\n'
                '[assembly: AssemblyProduct("按键助手单文件版")]\n'
                '[assembly: AssemblyTitle("按键助手单文件启动器")]\n'
                '[assembly: AssemblyDescription("内含完整便携运行环境，首次启动释放到用户缓存目录")]\n'
                'internal static class PackageInfo {\n'
                f' internal const string Version = "{version}";\n'
                f' internal const string ArchiveRoot = "{prefix}";\n'
                f' internal const string Executable = "{manifest["executable"]}";\n'
                '}\n')
    (work / 'PackageInfo.cs').write_text(metadata, encoding='utf-8-sig')
    output = args.output or ROOT.parent / '编译程序' / f'按键助手-{version}-win-x64-单文件.exe'
    output = output.resolve()
    if output.exists():
        raise FileExistsError('不覆盖已有成品：' + str(output))
    output.parent.mkdir(parents=True, exist_ok=True)
    csc = Path(os.environ['WINDIR']) / 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    intermediate = work / 'single.exe'
    subprocess.run([str(csc), '/nologo', '/target:winexe', '/platform:x64', '/optimize+',
                    '/reference:System.IO.Compression.dll', '/reference:System.IO.Compression.FileSystem.dll',
                    '/reference:System.Windows.Forms.dll', f'/out:{intermediate}',
                    f'/resource:{archive},payload.zip', f'/resource:{work / "checksums.tsv"},checksums.tsv',
                    str(work / 'PackageInfo.cs'), str(ROOT / 'scripts/SingleFileLauncher.cs')], check=True)
    import shutil
    shutil.copy2(intermediate, output)
    print(json.dumps({'path': str(output), 'version': version, 'payload_version': app_version,
                      'bytes': output.stat().st_size,
                      'sha256': hashlib.file_digest(output.open('rb'), 'sha256').hexdigest()}, ensure_ascii=False))


if __name__ == '__main__':
    main()
