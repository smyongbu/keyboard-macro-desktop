"""验证开发页和实际引用的界面资源不会复用旧缓存。"""
from http.client import HTTPConnection
import re
from threading import Thread
import unittest

import dev


class PreviewCacheTest(unittest.TestCase):
    def test_page_and_assets_are_not_cached(self):
        server = dev.create_server(0)
        self.addCleanup(server.server_close)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)

        def fetch(path):
            client = HTTPConnection(*server.server_address, timeout=3)
            try:
                client.request('GET', path)
                response = client.getresponse()
                self.assertEqual(response.status, 200, path)
                self.assertEqual(response.getheader('Cache-Control'), 'no-store', path)
                return response.read().decode('utf-8')
            finally:
                client.close()

        page = fetch('/?dev=1')
        assets = re.findall(r'(?:href|src)="([^"]+\.(?:css|js)\?v=\d+)"', page)
        self.assertTrue(any(asset.startswith('style.css?') for asset in assets))
        self.assertTrue(any(asset.startswith('app.js?') for asset in assets))
        for asset in assets:
            fetch('/' + asset)
