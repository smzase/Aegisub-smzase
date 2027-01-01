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
import wave


class HeadlessTest(unittest.TestCase):
    """No editor, profile initialization, TCP listener or display required."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.config = self.root / 'config.json'
        self.token = secrets.token_hex(24)
        self.policy = {'Enabled': True, 'Transport': 'stdio', 'Headless': True, 'Token': self.token,
                       'Allow Editing': True, 'Allow Files': True}

    def run_session(self, *requests, token=None, denied=False):
        self.config.write_text(json.dumps({'MCP': self.policy}), encoding='utf-8')
        before = self.config.read_bytes()
        env = dict(os.environ, AEGISUB_USER_DIR=str(self.root), AEGISUB_DATA_DIR=str(self.root),
                   AEGISUB_CONFIG=str(self.config), AEGISUB_MCP_TOKEN=self.token if token is None else token)
        for key in ('DISPLAY', 'WAYLAND_DISPLAY'):
            env.pop(key, None)
        data = ''.join(json.dumps({'jsonrpc': '2.0', 'id': i, 'method': method, 'params': params},
                                  ensure_ascii=False) + '\n' for i, (method, params) in enumerate(requests))
        result = subprocess.run([executable, '--mcp-headless'], cwd=self.root, env=env,
                                input=data, encoding='utf-8', capture_output=True, timeout=20)
        self.assertEqual(self.config.read_bytes(), before)
        if denied:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')
            self.assertNotIn(self.token, result.stderr)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        replies = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([r['id'] for r in replies], list(range(len(requests))))
        return replies

    @staticmethod
    def tool(name, /, **arguments):
        return 'tools/call', {'name': name, 'arguments': arguments}

    def test_requires_explicit_opt_in_and_current_token(self):
        for token in ('', 'wrong'):
            self.run_session(('ping', {}), token=token, denied=True)
        self.policy['Enabled'] = False
        self.run_session(('ping', {}), denied=True)
        self.policy.update(Enabled=True, Transport='http')
        self.run_session(('ping', {}), denied=True)
        self.policy.update(Transport='stdio', Headless=False)
        self.run_session(('ping', {}), denied=True)
        del self.policy['Headless']
        self.run_session(('ping', {}), denied=True)
        self.policy['Transport'] = 'headless'
        self.assertEqual(self.run_session(('ping', {}))[0]['result'], {})

    def test_tool_permissions(self):
        self.policy.update({'Allow Editing': False, 'Allow Files': False})
        init, tools, edit, save = self.run_session(
            ('initialize', {'protocolVersion': '2025-11-25'}), ('tools/list', {}),
            self.tool('update_lines', lines=[{'row': 1, 'text': 'test'}]), self.tool('save_subtitles'))
        self.assertIn('Headless', init['result']['instructions'])
        self.assertTrue(all(t['annotations']['readOnlyHint'] for t in tools['result']['tools']))
        self.assertIn('error', edit)
        self.assertIn('error', save)
        for edit, files in ((True, False), (False, True)):
            self.policy.update({'Allow Editing': edit, 'Allow Files': files})
            tools, attach = self.run_session(('tools/list', {}), self.tool('add_attachment'))
            names = {t['name'] for t in tools['result']['tools']}
            self.assertEqual('play_audio' in names, edit)
            self.assertEqual('list_media_tracks' in names, files)
            self.assertNotIn('add_attachment', names)
            self.assertIn('error', attach)

    def test_private_project_with_explicit_save(self):
        path = self.root / '字幕.ass'
        tools, edit, undo, redo, save, second = self.run_session(
            ('tools/list', {}), self.tool('update_lines', lines=[{'row': 1, 'text': '你好 🌍'}]),
            self.tool('undo'), self.tool('redo'), self.tool('save_subtitles', path=str(path)),
            self.tool('update_lines', lines=[{'row': 1, 'text': 'unsaved'}]))
        names = {t['name'] for t in tools['result']['tools']}
        self.assertTrue({'play_audio', 'control_playback'} <= names)
        self.assertEqual(edit['result']['structuredContent']['changed'], 1)
        self.assertFalse(undo['result']['structuredContent']['modified'])
        self.assertTrue(redo['result']['structuredContent']['modified'])
        self.assertFalse(save['result']['structuredContent']['modified'])
        self.assertEqual(second['result']['structuredContent']['changed'], 1)
        initial, opened, read, overwrite = self.run_session(
            self.tool('list_lines'), self.tool('open_file', kind='subtitles', path=str(path)),
            self.tool('list_lines'), self.tool('save_subtitles'))
        self.assertEqual(initial['result']['structuredContent']['lines'][0]['text'], '')
        self.assertFalse(opened['result']['structuredContent']['modified'])
        self.assertEqual(read['result']['structuredContent']['lines'][0]['text'], '你好 🌍')
        self.assertTrue(overwrite['result']['isError'])
        self.assertEqual(set(self.root.iterdir()), {path, self.config})

    def test_video_playback_without_audio_device(self):
        video, seek, png, play, stop, edit, line = self.run_session(
            self.tool('create_dummy_video', width=320, height=180), self.tool('seek_video', frame=24),
            self.tool('get_video_frame', mode='composited', max_size=160),
            self.tool('control_playback', action='play'), self.tool('control_playback', action='stop'),
            self.tool('update_lines', lines=[{'row': 1, 'start_ms': 500, 'end_ms': 1000}]),
            self.tool('control_playback', action='play_line'))
        self.assertEqual(video['result']['structuredContent']['width'], 320)
        self.assertEqual(seek['result']['structuredContent']['time_ms'], 1000)
        self.assertEqual(png['result']['structuredContent']['frame'], 24)
        self.assertEqual(png['result']['content'][0]['mimeType'], 'image/png')
        self.assertTrue(play['result']['structuredContent']['video_playing'])
        self.assertFalse(play['result']['structuredContent']['audio_playing'])
        self.assertFalse(stop['result']['structuredContent']['video_playing'])
        self.assertTrue(line['result']['structuredContent']['video_playing'])

    def test_audio_timing_and_silence(self):
        source = self.root / 'sample.wav'
        with wave.open(str(source), 'wb') as audio:
            audio.setparams((1, 2, 48000, 0, 'NONE', 'NONE'))
            audio.writeframes(bytes(9600) + b'\x00\x10' * 4800 + bytes(19200))
        opened, commands, silence, close, unavailable = self.run_session(
            self.tool('open_file', kind='audio', path=str(source)), self.tool('list_commands'),
            self.tool('detect_silence', start_ms=0, end_ms=400, min_duration_ms=100),
            self.tool('close_file', kind='audio'), self.tool('run_command', name='audio/commit/stay'))
        self.assertEqual(opened['result']['structuredContent']['audio_path'], str(source))
        available = {c['name'] for c in commands['result']['structuredContent']['commands'] if c['enabled']}
        self.assertIn('audio/commit/stay', available)
        self.assertEqual(silence['result']['structuredContent']['intervals'], [
            {'start_ms': 0, 'end_ms': 100}, {'start_ms': 200, 'end_ms': 400}])
        self.assertTrue(unavailable['result']['isError'])

    def test_timing_preview_and_atomic_undo(self):
        tc = self.root / 'vfr.txt'
        tc.write_text('# timecode format v2\n0\n100\n300\n500\n750\n1100\n1600\n2100\n2700\n3400\n4400\n', encoding='ascii')
        anchors = dict(rows=[1, 2], source_start_ms=1000, source_end_ms=3000,
                       target_start_ms=1200, target_end_ms=3600)
        replies = self.run_session(
            self.tool('open_file', kind='timecodes', path=str(tc)),
            self.tool('update_lines', lines=[{'row': 1, 'start_ms': 1000, 'end_ms': 2000}]),
            self.tool('insert_lines', lines=[{'text': 'B', 'start_ms': 2100, 'end_ms': 3000}]),
            self.tool('shift_times', rows=[1, 2], delta_frames=1, preview=True),
            self.tool('process_timing', rows=[2, 1], max_gap_ms=100, preview=True),
            self.tool('retime_lines', preview=True, **anchors), self.tool('retime_lines', **anchors),
            self.tool('undo'), self.tool('list_lines'))
        _, _, initial, shifted, joined, preview, applied, undo, read = [
            r['result']['structuredContent'] for r in replies]
        self.assertEqual(shifted['changes'][0]['start_ms'], 1350)
        self.assertEqual(joined['changes'][0]['end_ms'], 2050)
        self.assertEqual(joined['changes'][1]['start_ms'], 2050)
        self.assertEqual(preview['changes'][1]['start_ms'], 2520)
        self.assertEqual(preview['revision'], initial['revision'])
        self.assertEqual(applied['changed'], 2)
        self.assertEqual(undo['revision'], initial['revision'])
        self.assertEqual([line['start_ms'] for line in read['lines']], [1000, 2100])

    def test_font_overrides_and_attachment_round_trip(self):
        image = self.root / '画面.png'
        copy = self.root / 'copy.png'
        ass = self.root / 'test.ass'
        replies = self.run_session(
            self.tool('create_style', name='Caption', copy_from='Default', font='Example', bold=True),
            self.tool('update_lines', lines=[{'row': 1, 'text': r'{\rCaption}Caption'}]),
            self.tool('list_fonts'), self.tool('create_dummy_video', width=320, height=180),
            self.tool('export_video_frame', mode='raw', path=str(image)),
            self.tool('add_attachment', path=str(image)), self.tool('save_subtitles', path=str(ass)),
            self.tool('open_file', kind='subtitles', path=str(ass)), self.tool('delete_attachment', index=0),
            self.tool('undo'), self.tool('extract_attachment', index=0, path=str(copy)))
        for reply in replies:
            self.assertIn('structuredContent', reply['result'], reply)
        fonts = replies[2]['result']['structuredContent']['fonts']
        caption = next(font for font in fonts if font['font'] == 'Example')
        self.assertEqual(caption['weight'], 700)
        self.assertEqual(caption['override_rows'], [1])
        self.assertEqual(image.read_bytes(), copy.read_bytes())

    def test_commands_and_srt_export(self):
        source = self.root / 'input.srt'
        source.write_text('1\n00:00:01,000 --> 00:00:02,000\nHello\n\n', encoding='utf-8-sig')
        output = self.root / 'output.srt'
        opened, commands, denied, duplicate, export = self.run_session(
            self.tool('open_file', kind='subtitles', path=str(source)), self.tool('list_commands'),
            self.tool('run_command', name='audio/commit/stay'), self.tool('run_command', name='edit/line/duplicate'),
            self.tool('export_file', kind='subtitles', path=str(output)))
        self.assertEqual(opened['result']['structuredContent']['total_rows'], 1)
        audio = [cmd for cmd in commands['result']['structuredContent']['commands'] if cmd['name'].startswith('audio/')]
        self.assertTrue(audio)
        self.assertFalse(any(cmd['enabled'] for cmd in audio))
        self.assertTrue(denied['result']['isError'])
        self.assertEqual(duplicate['result']['structuredContent']['total_rows'], 2)
        self.assertEqual(export['result']['structuredContent']['path'], str(output))
        self.assertIn('Hello', output.read_text(encoding='utf-8-sig'))
        self.assertEqual(set(self.root.iterdir()), {source, output, self.config})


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

    def test_legacy_stdio_shares_editor_without_http(self):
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
