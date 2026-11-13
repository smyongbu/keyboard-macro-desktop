"""从微软官方 NuGet 源恢复固定哈希的 WebView2 SDK，仅用于构建。"""
from pathlib import Path
import json,hashlib,urllib.request,zipfile,io
ROOT=Path(__file__).resolve().parents[1]
def main():
    lock=json.loads((ROOT/'NativeHost/dependencies.json').read_text(encoding='utf-8'))['webview2']
    destination=ROOT/'logs/native-sdk'/lock['version']
    if all((destination/name).is_file() and hashlib.sha256((destination/name).read_bytes()).hexdigest()==sha for name,sha in lock['files'].items()):
        print(destination);return
    data=urllib.request.urlopen(f'https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/{lock["version"]}/microsoft.web.webview2.{lock["version"]}.nupkg',timeout=90).read()
    if hashlib.sha256(data).hexdigest()!=lock['package_sha256']:raise ValueError('SDK 下载校验失败')
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        for info in archive.infolist():
            target=(destination/info.filename).resolve()
            if not target.is_relative_to(destination.resolve()):raise ValueError('SDK压缩包路径越界')
            if info.is_dir():continue
            target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(archive.read(info))
    for name,sha in lock['files'].items():
        if hashlib.sha256((destination/name).read_bytes()).hexdigest()!=sha:raise ValueError('SDK文件校验失败')
    print(destination)
if __name__=='__main__':main()
