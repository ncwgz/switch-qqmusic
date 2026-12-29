"""Offline integration test for QR login with real libcurl and a temporary test CA."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
from urllib.parse import urlsplit, parse_qs

CALLBACK = ('https://ssl.ptlogin2.graph.qq.com/check_sig?pttype=1&uin=987654321'
            '&service=ptqrlogin&nodirect=0&ptsigx=test_sig&s_url=https%3A%2F%2Fgraph.qq.com&extra=kept')
JUMP = 'https://graph.qq.com/oauth2.0/login_jump?test=1'
KEY = 'p_skey=test_key; Domain=.graph.qq.com; Path=/; Secure; HttpOnly'
CASES = iter(['states', 'direct', 'jump', 'missing', 'bad_host', 'bad_location', 'bad_state', 'broken'])
CODES = iter([66, 67, 65])


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def respond(self, status, body='', location=None, cookies=()):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body.encode())))
        if location:
            self.send_header('Location', location)
        for cookie in cookies:
            self.send_header('Set-Cookie', cookie)
        self.end_headers()
        self.wfile.write(body.encode())

    def do_GET(self):
        path = urlsplit(self.path).path
        ck = self.headers.get('Cookie', '')
        assert 'partial' not in ck
        if path == '/ptqrshow':
            assert not ck
            self.server.case = next(CASES)
            return self.respond(200, 'image', cookies=['qrsig=test_qr; Secure; Path=/; HttpOnly'])
        case = self.server.case
        if path == '/ptqrlogin':
            assert 'qrsig=test_qr' in ck
            if case == 'states':
                return self.respond(200, f'ptuiCB("{next(CODES)}","0","","0","status","")')
            if case == 'broken':
                return self.respond(200, "ptuiCB('0','0','test_truncated")
            link = CALLBACK.replace('.com/', '.com.invalid/') if case == 'bad_host' else CALLBACK
            return self.respond(200, f"ptuiCB('0','0','{link}','0','ok','')",
                                cookies=['shared=ok; Domain=.qq.com; Path=/; Secure'])
        if path == '/check_sig':
            assert 'https://' + self.headers['Host'] + self.path == CALLBACK
            assert ck == 'shared=ok'
            if case == 'bad_location':
                return self.respond(302, location=JUMP.replace('.com/', '.com.invalid/'))
            cookies = [] if case in ('missing', 'jump') else [
                KEY, 'p_skey=; Max-Age=0; Path=/; Secure', 'pt4_token=test_aux; Domain=graph.qq.com; Path=/']
            return self.respond(302, location=JUMP, cookies=cookies)
        if path == '/oauth2.0/login_jump':
            assert case in ('missing', 'jump') and self.headers['Host'] == 'graph.qq.com'
            return self.respond(200, 'ok', cookies=[KEY] if case == 'jump' else [])
        raise AssertionError('Unexpected GET')

    def do_POST(self):
        body = self.rfile.read(int(self.headers['Content-Length'])).decode()
        ck = self.headers.get('Cookie', '')
        if self.path == '/oauth2.0/authorize':
            assert 'p_skey=test_key' in ck and 'qrsig' not in ck
            if self.server.case == 'direct':
                assert 'pt4_token=test_aux' in ck
            state = parse_qs(body)['state'][0] if self.server.case != 'bad_state' else 'mismatch'
            return self.respond(302, location='https://y.qq.com/portal/wx_redirect.html?'
                                'login_type=1&code=test_code&state=' + state)
        assert self.path == '/cgi-bin/musicu.fcg'
        try:
            payload = json.loads(body)
        except json.JSONDecodeError as exc:
            print('Invalid request JSON:', exc.msg, 'at end of body:', exc.pos == len(body))
            return self.respond(400, '{}')
        if 'req' not in payload:
            assert 'qm_keyst=test_music' in ck
            request = payload.get('req_1') or payload['req_2']
            method = request['method']
            if method == 'DoSearchForQQMusicDesktop':
                return self.respond(200, '{"req_1":{"code":0,"data":{"body":{"song":{"list":[]}}}}}')
            if method == 'GetPlaylistByUin':
                return self.respond(200, '{"req_1":{"code":0,"data":{"v_playlist":[]}}}')
            if method == 'CgiGetDiss':
                return self.respond(200, '{"req_1":{"code":0,"data":{"songlist":[]}}}')
            if method == 'GetRecommendFeed':
                return self.respond(200, '{"req_2":{"code":900,"msg":"test_private_message"}}')
            assert method == 'CgiGetVkey' and request['param']['filename']
            track = request['param']['songmid'][0]
            if track == 'test_missing':
                return self.respond(200, '{"msg":"test_private_message"}')
            if track == 'test_invalid':
                return self.respond(200, '{"req_1":{"code":"test_secret"}}')
            if track == 'test_top_error':
                return self.respond(200, '{"code":2001}')
            if track == 'test_http':
                return self.respond(503, '<html>test_private_html</html>')
            url = 'file?private=test_link' if track == 'test_track' else ''
            item_code = 104003 if track == 'test_item_error' else 0
            return self.respond(200, json.dumps({'code': 0, 'req_1': {'code': 0, 'data': {
                'midurlinfo': [{'result': item_code, 'purl': url}],
                'sip': ['https://example.invalid/']}}}))
        assert not ck
        assert json.loads(body)['req']['param']['code'] == 'test_code'
        self.respond(200, '{"req":{"code":0,"data":{"musicid":987654321,"musickey":"test_music"}}}')


def run():
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        binary = work / 'login'
        subprocess.run(['g++', '-std=c++17', '-Isrc', 'tests/login.cpp', 'src/api.cpp',
                        'src/util.cpp', 'src/http.cpp', '-Wl,--wrap=curl_easy_perform',
                        '-lcurl', '-o', binary], cwd=root, check=True)
        (work / 'romfs:').mkdir()
        logs = work / 'sdmc:/switch/qqmusic/logs'
        logs.mkdir(parents=True)
        (logs / 'app.log').write_text('test_preexisting_log')
        (work / 'partial.txt').write_text('qm_keyst=partial;')
        ca = work / 'romfs:/cacert.pem'
        hosts = ['ssl.ptlogin2.qq.com', 'ssl.ptlogin2.graph.qq.com', 'graph.qq.com', 'u.y.qq.com']
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                        '-subj', '/CN=local-test', '-addext', 'subjectAltName=' +
                        ','.join('DNS:' + h for h in hosts), '-keyout', 'key.pem', '-out', ca],
                       cwd=work, check=True, stderr=subprocess.PIPE)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(ca, work / 'key.pem')
        with ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                result = subprocess.run([binary], cwd=work, capture_output=True, timeout=20,
                                        env=dict(os.environ, TEST_PORT=str(server.server_port)))
                assert b'test_' not in result.stdout and b'ptsigx=' not in result.stdout
                print(result.stdout.decode(), result.stderr.decode())
                result.check_returncode()
                trace = (logs / 'verbose.log').read_text()
                for marker in ('test_', 'old_capture', 'disabled_', '987654321', 'https://', 'ptsigx',
                               'p_skey', 'qm_keyst', 'musickey', 'Cookie:', 'authst'):
                    assert marker not in trace, marker
                for marker in ('vkey http=200 curl=0', 'vkey http=503', 'body=markup', 'req_1=missing',
                               'req_1=invalid', 'top=2001', 'item=104003', 'purl=empty', 'purl=relative',
                               'v_playlist=array count=0', 'playlist_songs received=0', 'req_2=900',
                               'recommend v_shelf=missing', 'search received=0'):
                    assert marker in trace, marker
                print('Verbose log tests passed')
                assert b'test_key' not in (work / 'saved.txt').read_bytes()
            finally:
                server.shutdown()


if __name__ == '__main__':
    run()
