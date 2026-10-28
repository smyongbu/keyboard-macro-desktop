"""正式前端的本地开发入口，仅监听回环地址，不接入真实键盘执行。"""
from pathlib import Path
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import argparse
import ctypes
import functools
import json
import sys
import webbrowser
import datetime
import uuid
import socket
import os
from urllib.parse import urlsplit, parse_qs

ROOT = Path(__file__).resolve().parent
OPERATION = uuid.uuid4().hex[:8]
DATA_ROOT = Path(os.environ['KEYBOARD_MACRO_DATA_ROOT']) if os.environ.get('KEYBOARD_MACRO_DATA_ROOT') else Path(os.environ.get('LOCALAPPDATA', ROOT)) / '键盘宏'
STATE_FILE = DATA_ROOT / '配置.json'
MAX_STATE_BYTES = 1024 * 1024
PACKAGED = (ROOT / '应用清单.json').is_file()

def read_state():
    if not STATE_FILE.is_file():
        return None
    return json.loads(STATE_FILE.read_text(encoding='utf-8'))

def write_state(payload):
    DATA_ROOT.mkdir(parents=True, exist_ok=True)
    temporary = STATE_FILE.with_suffix('.json.part')
    temporary.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding='utf-8')
    temporary.replace(STATE_FILE)

def executable_display_name(path):
    """读取 Windows 程序文件的正式名称，失败时退回文件名。"""
    fallback = Path(path).stem
    if sys.platform != 'win32':
        return fallback
    try:
        version = ctypes.windll.version
        size = version.GetFileVersionInfoSizeW(path, None)
        if not size:
            return fallback
        data = ctypes.create_string_buffer(size)
        if not version.GetFileVersionInfoW(path, 0, size, data):
            return fallback

        value_pointer = ctypes.c_void_p()
        value_length = ctypes.c_uint()
        translations = []
        if version.VerQueryValueW(data, r'\VarFileInfo\Translation', ctypes.byref(value_pointer), ctypes.byref(value_length)):
            words = ctypes.cast(value_pointer, ctypes.POINTER(ctypes.c_ushort))
            for index in range(0, value_length.value // 2, 2):
                translations.append((words[index], words[index + 1]))
        translations.extend([(0x0804, 0x04B0), (0x0409, 0x04B0)])

        seen = set()
        for language, codepage in translations:
            if (language, codepage) in seen:
                continue
            seen.add((language, codepage))
            for field in ('FileDescription', 'ProductName'):
                query = fr'\StringFileInfo\{language:04x}{codepage:04x}\{field}'
                if not version.VerQueryValueW(data, query, ctypes.byref(value_pointer), ctypes.byref(value_length)):
                    continue
                value = ctypes.wstring_at(value_pointer, value_length.value).rstrip('\0').strip()
                if value:
                    return value
    except (OSError, ValueError):
        pass
    return fallback


def visible_windows():
    """返回当前桌面上具有可见主窗口的程序，并按可执行文件去重。"""
    if sys.platform != 'win32':
        return []
    user32 = ctypes.windll.user32
    kernel32 = ctypes.windll.kernel32
    results = []
    seen = set()
    enum_proc = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)

    def collect(hwnd, _):
        if not user32.IsWindowVisible(hwnd) or user32.GetWindow(hwnd, 4):
            return True
        length = user32.GetWindowTextLengthW(hwnd)
        if length <= 0:
            return True
        title_buffer = ctypes.create_unicode_buffer(length + 1)
        user32.GetWindowTextW(hwnd, title_buffer, length + 1)
        title = title_buffer.value.strip()
        if not title:
            return True
        process_id = ctypes.c_ulong()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(process_id))
        process = kernel32.OpenProcess(0x1000, False, process_id.value)
        if not process:
            return True
        try:
            path_buffer = ctypes.create_unicode_buffer(32768)
            size = ctypes.c_ulong(len(path_buffer))
            if not kernel32.QueryFullProcessImageNameW(process, 0, path_buffer, ctypes.byref(size)):
                return True
            executable_path = path_buffer.value
            executable = Path(executable_path).name
        finally:
            kernel32.CloseHandle(process)
        key = executable.casefold()
        if key not in seen:
            seen.add(key)
            results.append({
                'name': executable_display_name(executable_path),
                'title': title,
                'executable': executable,
                'pid': process_id.value,
            })
        return True

    callback = enum_proc(collect)
    if not user32.EnumWindows(callback, 0):
        raise ctypes.WinError()
    return sorted(results, key=lambda item: (item['name'].casefold(), item['executable'].casefold()))

def log(message, error=False):
    directory = ROOT / 'logs'
    directory.mkdir(exist_ok=True)
    with (directory / ('错误.log' if error else '运行.log')).open('a', encoding='utf-8') as file:
        file.write(f'{datetime.datetime.now().isoformat(timespec="seconds")} [{OPERATION}] {message}\n')

def main():
    parser = argparse.ArgumentParser(description='按键助手界面开发入口')
    parser.add_argument('--verify-only', action='store_true')
    parser.add_argument('--no-browser', action='store_true')
    parser.add_argument('--port', type=int, default=47843)
    args = parser.parse_args()
    log('开始检查界面开发入口')
    for name in ('index.html', 'style.css', 'sidebar.css', 'window.css', 'fonts.css', 'app.js'):
        if not (ROOT / name).is_file():
            log('缺少界面文件：' + name, error=True)
            print('缺少界面文件：' + name, file=sys.stderr)
            return 1
        (ROOT / name).read_text(encoding='utf-8')
    if args.verify_only:
        log('检查通过，未打开界面')
        print('检查通过：Python、中文路径和正式前端文件可用。')
        return 0

    class Handler(SimpleHTTPRequestHandler):
        def do_GET(self):
            path = self.path.split('?', 1)[0]
            if path in ('/', '/index.html'):
                page = (ROOT / 'index.html').read_text(encoding='utf-8')
                if not PACKAGED and parse_qs(urlsplit(self.path).query).get('dev') == ['1']:
                    page = page.replace("style-src 'self';", "style-src 'self' 'unsafe-inline';")
                payload = page.encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
                return
            if path == '/api/state':
                try:
                    payload = json.dumps({'state': read_state()}, ensure_ascii=False).encode('utf-8')
                    self.send_response(200)
                except Exception as error:
                    log('读取配置失败：' + str(error), error=True)
                    payload = json.dumps({'error': '无法读取本地配置。'}, ensure_ascii=False).encode('utf-8')
                    self.send_response(500)
                self.send_header('Content-Type', 'application/json; charset=utf-8')
                self.send_header('Cache-Control', 'no-store')
                self.send_header('Content-Length', str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
                return
            if path == '/api/windows':
                try:
                    payload = json.dumps({'windows': visible_windows()}, ensure_ascii=False).encode('utf-8')
                    self.send_response(200)
                except Exception as error:
                    log('读取已打开程序失败：' + str(error), error=True)
                    payload = json.dumps({'error': '无法读取已打开的程序。'}, ensure_ascii=False).encode('utf-8')
                    self.send_response(500)
                self.send_header('Content-Type', 'application/json; charset=utf-8')
                self.send_header('Cache-Control', 'no-store')
                self.send_header('Content-Length', str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
                return
            font_files = {'/assets/fonts/SourceHanSansSC-Normal.otf', '/assets/fonts/SourceHanSansSC-Regular.otf', '/assets/fonts/SourceHanSansSC-Medium.otf'}
            if path not in ('/style.css', '/sidebar.css', '/window.css', '/fonts.css', '/app.js', '/favicon.ico') and path not in font_files:
                self.send_error(404)
                return
            super().do_GET()

        def do_POST(self):
            path = self.path.split('?', 1)[0]
            if path != '/api/state':
                self.send_error(404)
                return
            try:
                length = int(self.headers.get('Content-Length', '0'))
                if length <= 0 or length > MAX_STATE_BYTES:
                    raise ValueError('配置大小无效')
                payload = json.loads(self.rfile.read(length).decode('utf-8'))
                if not isinstance(payload, dict) or not isinstance(payload.get('profiles'), list):
                    raise ValueError('配置格式无效')
                write_state(payload)
                response = json.dumps({'saved': True}, ensure_ascii=False).encode('utf-8')
                self.send_response(200)
            except Exception as error:
                log('保存配置失败：' + str(error), error=True)
                response = json.dumps({'error': '无法保存本地配置。'}, ensure_ascii=False).encode('utf-8')
                self.send_response(400)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Content-Length', str(len(response)))
            self.end_headers()
            self.wfile.write(response)

        def log_message(self, *_):
            pass

    class Server(ThreadingHTTPServer):
        allow_reuse_address = False

        def server_bind(self):
            if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
                self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            super().server_bind()

    try:
        server = Server(('127.0.0.1', args.port), functools.partial(Handler, directory=str(ROOT)))
    except OSError:
        log('开发服务启动失败：端口不可用', error=True)
        print('无法启动：开发端口已占用。请关闭之前的开发窗口或使用 --port 指定其他端口。', file=sys.stderr)
        return 1
    url = f'http://127.0.0.1:{args.port}/?dev=1'
    print('按键助手界面已启动：' + url, flush=True)
    log('界面开发服务启动成功')
    if not args.no_browser:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
