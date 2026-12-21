"""用现有按键助手界面源码生成 B 站 Toy 可上传的单文件 HTML。"""
import argparse
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import re
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT.parent / "网页体验版" / "按键助手-网页体验版.html"
CSS = re.compile(r'<link rel="stylesheet" href="([a-z-]+[.]css)[?]v=[0-9]+">')
SCRIPT = re.compile(r'<script src="([a-z-]+[.]js)[?]v=[0-9]+" defer></script>')
CSP = re.compile(r'(<meta http-equiv="Content-Security-Policy" content=")[^"]+(">)')


def embed(tag, name):
    source = (ROOT / name).read_text(encoding="utf-8-sig")
    if f"</{tag}" in source.lower():
        raise ValueError(f"{name} 包含无法直接嵌入的结束标签")
    return f"<{tag}>{source}</{tag}>"


def web_note_style():
    styles = embed("style", "assets/web-note.css")
    font_path = "fonts/MacroNote.woff2"
    if styles.count(font_path) != 1:
        raise ValueError("未能定位网页说明字体")
    font = (ROOT / "assets" / font_path).read_bytes()
    return styles.replace(font_path, "data:font/woff2;base64," + base64.b64encode(font).decode("ascii"))


def build():
    template = (ROOT / "index.html").read_text(encoding="utf-8-sig")
    version = ET.parse(ROOT / "Version.props").findtext("./PropertyGroup/Version")
    styles = [embed("style", name) for name in CSS.findall(template)]
    scripts = [embed("script", name) for name in SCRIPT.findall(template)]
    if not styles or not scripts:
        raise ValueError("未找到体验页所需的样式或脚本")

    style_blocks = iter(styles)
    page = CSS.sub(lambda _match: next(style_blocks), template)
    page = SCRIPT.sub("", page)
    script_blocks = "\n".join(scripts)
    if page.count("</body>") != 1:
        raise ValueError("网页正文结束标签不唯一")
    # 说明只随单文件网页导出，放在软件窗口外。
    note = (ROOT / "assets/web-note.html").read_text(encoding="utf-8-sig")
    page = page.replace("</head>", web_note_style() + "\n</head>")
    page = page.replace("</body>", note + "\n" + script_blocks + "\n</body>")

    # 独立网页没有宿主桥接或后端，允许浏览器的批注工具加载界面。
    page, count = CSP.subn("", page)
    if count != 1:
        raise ValueError("网页内容安全策略的位置不唯一")
    page = page.replace('<html lang="zh-CN">', '<html lang="zh-CN" data-web-experience>')
    page = page.replace("<title>按键助手</title>", "<title>按键助手 · 网页体验版</title>")
    page = page.replace('id="app-version">开发网页', f'id="app-version">{version}')

    page, count = re.subn(r'<br>官网：<a[^>]+>[^<]+</a>', "", page)
    if count != 1:
        raise ValueError("未能清理设置里的站外链接")
    for field in ("profile-rename-input", "dialog-input"):
        page, count = re.subn(rf'id="{field}"', f'id="{field}" disabled', page)
        if count != 1:
            raise ValueError(f"未能停用自由文本输入框 {field}")

    license_text = (ROOT / "LICENSE").read_text(encoding="utf-8")
    if "-->" in license_text:
        raise ValueError("许可证包含无法直接嵌入的结束符")
    page += "\n<!-- 按键助手 · GPL-3.0-only\n" + license_text + "\n-->\n"

    payload = page.encode("utf-8")
    if len(payload) > 1_000_000:
        raise ValueError("Toy 的入口 HTML 超过 1 MB")
    OUTPUT.parent.mkdir(exist_ok=True)
    OUTPUT.write_bytes(payload)
    print(f"{OUTPUT}（{OUTPUT.stat().st_size:,} 字节）")


def serve():
    class ExperienceHandler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path.split("?", 1)[0] != "/":
                self.send_error(404)
                return
            payload = OUTPUT.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(payload)

    with ThreadingHTTPServer(("127.0.0.1", 47844), ExperienceHandler) as server:
        print("体验页 http://127.0.0.1:47844/", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serve", action="store_true", help="用本机 HTTP 地址打开网页进行批注")
    args = parser.parse_args()
    build()
    if args.serve:
        serve()
