"""MCP regression checks. Run with a desktop session: python tests/mcp.py path/to/aegisub"""

import http.client
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import unittest


class McpTest(unittest.TestCase):
    def launch(self, edit=False, files=False, http=False):
        # Keep the test out of both installed and portable profiles.
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0))
            self.port = sock.getsockname()[1]
        self.token = secrets.token_hex(24)
        config = self.root / 'config.json'
        mcp = {'Enabled': True, 'Port': self.port, 'Token': self.token,
               'Allow Editing': edit, 'Allow Files': files}
        if http:
            mcp['Transport'] = 'http'
        config.write_text(json.dumps({
            'App': {'Language': 'en_US', 'First Start': False,
                    'Auto': {'Check For Updates': False, 'Save on Every Change': True}},
            'MCP': mcp,
        }), encoding='utf-8')
        env = dict(os.environ, AEGISUB_USER_DIR=str(self.root), AEGISUB_DATA_DIR=str(self.root),
                   AEGISUB_CONFIG=str(config))
        process = subprocess.Popen([executable], cwd=self.root, env=env)
        self.addCleanup(process.wait, timeout=10)
        self.addCleanup(process.terminate)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            self.assertIsNone(process.poll(), 'Aegisub exited during startup')
            if not http:
                probe = self.stdio([{'jsonrpc': '2.0', 'id': 1, 'method': 'ping'}])
                if probe.returncode == 0:
                    self.assertEqual(json.loads(probe.stdout)['result'], {})
                    return
                time.sleep(0.1)
                continue
            try:
                self.assertEqual(self.request('ping')['result'], {})
                return
            except ConnectionRefusedError:
                time.sleep(0.1)
        self.fail('MCP startup timed out')

    def request(self, method, params=None, *, token=None, status=200):
        body = json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': method, 'params': params or {}})
        conn = http.client.HTTPConnection('127.0.0.1', self.port, timeout=10)
        try:
            conn.request('POST', '/mcp', body, {
                'Authorization': 'Bearer ' + (token or self.token),
                'Content-Type': 'application/json',
                'Accept': 'application/json, text/event-stream',
            })
            response = conn.getresponse()
            self.assertEqual(response.status, status)
            if status == 200:
                return json.load(response)
        finally:
            conn.close()

    def call(self, name, **args):
        return self.request('tools/call', {'name': name, 'arguments': args})['result']

    def stdio(self, messages, token=None):
        data = ''.join(json.dumps(msg, ensure_ascii=False) + '\n' for msg in messages)
        return subprocess.run([executable, '--mcp-stdio'], input=data, capture_output=True,
                              encoding='utf-8', timeout=10, cwd=self.root,
                              env=dict(os.environ, AEGISUB_MCP_TOKEN=token or self.token))

    def test_default_stdio_shares_editor_without_http(self):
        self.launch(edit=True)
        with socket.socket() as sock:
            sock.settimeout(1)
            self.assertNotEqual(sock.connect_ex(('127.0.0.1', self.port)), 0)
        ping = {'jsonrpc': '2.0', 'id': 1, 'method': 'ping'}
        denied = self.stdio([ping], token='wrong')
        self.assertNotEqual(denied.returncode, 0)
        self.assertEqual(denied.stdout, '')
        edit = {'name': 'update_lines', 'arguments': {'lines': [{'row': 1, 'text': '你好'}]}}
        response = self.stdio([
            {'jsonrpc': '2.0', 'method': 'notifications/initialized'},
            ping,
            {'jsonrpc': '2.0', 'id': 'edit', 'method': 'tools/call', 'params': edit},
        ])
        self.assertEqual(response.returncode, 0, response.stderr)
        replies = [json.loads(line) for line in response.stdout.splitlines()]
        self.assertEqual([reply['id'] for reply in replies], [1, 'edit'])
        self.assertEqual(replies[1]['result']['structuredContent']['changed'], 1)
        read = {'jsonrpc': '2.0', 'id': 2, 'method': 'tools/call', 'params': {'name': 'list_lines'}}
        result = json.loads(self.stdio([read]).stdout)['result']['structuredContent']
        self.assertEqual(result['lines'][0]['text'], '你好')

    def test_read_only(self):
        self.launch(http=True)
        self.request('tools/list', token='wrong', status=401)
        tools = self.request('tools/list')['result']['tools']
        self.assertTrue(all(tool['annotations']['readOnlyHint'] for tool in tools))
        for name in ('update_lines', 'run_command', 'save_subtitles', 'open_file'):
            self.assertIn('error', self.request('tools/call', {'name': name}))
        self.assertEqual(self.call('list_lines')['structuredContent']['lines'][0]['text'], '')

    def test_atomic_edits_and_explicit_save(self):
        self.launch(edit=True, files=True, http=True)
        path = self.root / '字幕.ass'
        saved = self.call('save_subtitles', path=str(path))['structuredContent']
        original = path.read_bytes()
        patch = {'row': 1, 'text': '字幕'}
        batch = [patch, {'row': 2, 'text': 'out of range'}]
        self.assertTrue(self.call('update_lines', lines=batch)['isError'])
        page = self.call('list_lines')['structuredContent']
        self.assertEqual(page['revision'], saved['revision'])
        self.assertEqual(page['lines'][0]['text'], '')
        args = dict(project_id=saved['project_id'], expected_revision=saved['revision'])
        self.assertEqual(self.call('update_lines', lines=[patch], **args)['structuredContent']['changed'], 1)
        self.assertTrue(self.call('delete_lines', rows=[1], **args)['isError'])
        self.assertEqual(self.call('list_lines')['structuredContent']['lines'][0]['text'], '字幕')
        self.assertTrue(self.call('save_subtitles')['isError'])
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse(self.call('undo')['structuredContent']['modified'])


if __name__ == '__main__':
    executable = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
