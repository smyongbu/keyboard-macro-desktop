"""从 Adobe 官方仓库恢复已固定校验值的构建字体。"""
import hashlib
import urllib.request
from pathlib import Path

FONTS = {'SourceHanSansSC-Medium.otf': '1df61d31687d04fd2f928a3bb6ca6cd61f0e988cc267cf317f32406edbb49f70', 'SourceHanSansSC-Normal.otf': '7e5b7e586262f5e187c3397935b3a0dfbe28e08a916be0f60ec7fee2b50abd6d', 'SourceHanSansSC-Regular.otf': 'f1d8611151880c6c336aabeac4640ef434fa13cbfbf1ffe82d0a71b2a5637256'}
root = Path(__file__).resolve().parents[1] / 'assets' / 'fonts'
root.mkdir(parents=True, exist_ok=True)
for name, expected in FONTS.items():
    target = root / name
    if target.exists() and hashlib.sha256(target.read_bytes()).hexdigest() == expected:
        continue
    url = 'https://raw.githubusercontent.com/adobe-fonts/source-han-sans/release/OTF/SimplifiedChinese/' + name
    data = urllib.request.urlopen(url, timeout=120).read()
    if hashlib.sha256(data).hexdigest() != expected:
        raise RuntimeError('官方字体 SHA-256 不匹配：' + name)
    temporary = target.with_suffix('.otf.part')
    temporary.write_bytes(data)
    temporary.replace(target)
    print('已校验字体：' + name)
