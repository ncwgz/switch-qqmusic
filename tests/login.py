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
        if path == '/aac':
            assert not ck
            data = self.server.aac
            self.send_response(200)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            return self.wfile.write(data)
        if path == '/file':
            assert not ck and self.path == '/file?private=test_link'
            host = self.headers['Host']
            self.server.requests.append(host)
            if host == 'example.invalid':
                return self.respond(404, 'x'*64)
            assert host == 'backup.invalid'
            data = self.server.tone
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            return self.wfile.write(data)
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
            if method in ('AddSonglist','DelSonglist'):
                assert request['module'] == 'music.musicasset.PlaylistDetailWrite'
                assert request['param'] == dict(dirId=201,tid=0,bFmtUtf8=True,v_songInfo=[dict(songId=77,songType=5)])
                code = 0 if method == 'AddSonglist' else 1
                return self.respond(200,json.dumps(dict(code=0,req_1=dict(code=0,data=dict(retCode=code)))))
            if method == 'DoSearchForQQMusicDesktop':
                return self.respond(200, '{"req_1":{"code":0,"data":{"body":{"song":{"list":[]}}}}}')
            if method == 'GetPlaylistByUin':
                return self.respond(200, json.dumps({'req_1': {'code': 0, 'data': {'v_playlist': [
                    {'tid': str(100+i), 'dirId': 10+i, 'title': 'test_playlist', 'songNum': 2} for i in range(9)]}}}))
            if method == 'get_radio_track':
                assert request['module'] == 'music.radioProxy.MbTrackRadioSvr'
                assert request['param'] == {'id': 99, 'num': 5, 'from': 0, 'scene': 0, 'song_ids': []}
                assert payload['comm']['authst'] == 'test_music'
                assert str(payload['comm']['qq']) == '987654321'
                n = self.server.radio
                self.server.radio += 1
                if n == 7:
                    return self.respond(503, 'test_failure')
                if n == 1:
                    return self.respond(200, '{"code":40000,"message":"test_top"}')
                if n == 2:
                    return self.respond(200, '{"req_1":{"code":2001,"msg":"test_private"}}')
                first = dict(mid='test_first', title='test_name', interval=210,
                             singer=[dict(name='test_artist')], file=dict(media_mid='test_file'))
                second = dict(track=dict(songMid='test_second', songname='test_title'))
                data = {0: {'tracks': [first, first, {}, second]}, 3: {'retcode': 900},
                        4: {'tracks': []}, 5: {}, 6: {'tracks': [{'name': 'test_bad'}]}}[n]
                return self.respond(200, json.dumps({'req_1': {'code': 0, 'data': data}}))
            if method == 'GetRecommendFeed':
                assert request['module'] == 'music.playlist.PlaylistSquare'
                assert request['param'] == {'From': 0, 'Size': 25}
                basic = dict(id=12345678901, title='test_public', creator=dict(nick='test_creator'),
                             cover=dict(default_url='https://example.invalid/p'), song_cnt=1)
                items = [{'Ad': {}}, {'Playlist': {'basic': basic}}]
                return self.respond(200, json.dumps({'req_1': {'code': 0, 'data': {'List': items}}}))
            if method == 'CgiGetDiss':
                param = request['param']
                tid = param['disstid']
                assert type(tid) is int and param['orderlist'] is True
                assert param['song_num'] == 100 and param['userinfo'] and param['tag']
                data = {'songlist': []}
                if tid == 0:
                    assert param['dirid'] in (201, 11, 12) and param['enc_host_uin'] == 'test_owner'
                    if param['dirid'] == 11:
                        assert param['onlysonglist'] is True
                        data = {'songlist': [{'mid': 'test_first'}, {'songInfo': {'songMid': 'test_second'}}]}
                elif tid == 100:
                    assert param['dirid'] == 0 and param['song_begin'] in (0, 1)
                    second = param['song_begin'] == 1
                    data = {'songlist': [{'track': {'mid': 'test_two'}} if second else {'mid': 'test_one'}],
                            'total_song_num': 2, 'hasmore': int(not second)}
                elif tid == 103:
                    data = {'code': 40000, 'songlist': []}
                elif tid == 104:
                    data = {'songlist': [{'no_mid': 1}]}
                elif tid == 105:
                    data = {'songlist': [{'mid': 'repeat'}], 'hasmore': 1}
                elif tid == 12345678901:
                    data = {'songList': [{'songmid': 'test_song', 'songname': 'test_title'}]}
                else:
                    assert tid in (101, 102)
                return self.respond(200, json.dumps({'req_1': {'code': 0, 'data': data}}))
            if method == 'get_recommend_feed':
                assert request['param'] == dict(direction=0, page=1, s_num=0, v_cache=[])
                if not self.server.feed:
                    self.server.feed = True
                    return self.respond(200, '{"req_2":{"code":40000,"msg":"test_private_message"}}')
                song = {'mid': 'test_track', 'interval': 2, 'file': {'media_mid': 'test_media'}}
                shelf = {'v_niche': [{'v_card': [{'track': song},
                        {'playlist': {'basic': {'id': 501, 'title': 'test_card'}}}]}]}
                return self.respond(200, json.dumps({'req_2': {'code': 0, 'data': {'v_shelf': [shelf]}}}))
            assert method == 'CgiGetVkey' and request['param']['filename']
            track = request['param']['songmid'][0]
            if self.server.feed:
                assert request['param']['filename'] == ['M800test_media.mp3']
            if track == 'test_missing':
                return self.respond(200, '{"msg":"test_private_message"}')
            if track == 'test_invalid':
                return self.respond(200, '{"req_1":{"code":"test_secret"}}')
            if track == 'test_top_error':
                return self.respond(200, '{"code":2001}')
            if track == 'test_http':
                return self.respond(503, '<html>test_private_html</html>')
            url = 'file?private=test_link' if track == 'test_track' else ''
            if track == 'test_aac' and request['param']['filename'] == ['C400test_aac.m4a']:
                url = 'https://backup.invalid/aac'
            item_code = 104003 if track == 'test_item_error' else 0
            return self.respond(200, json.dumps({'code': 0, 'req_1': {'code': 0, 'data': {
                'midurlinfo': [{'result': item_code, 'purl': url}],
                'sip': ['https://example.invalid/', 'https://example.invalid', 'https://backup.invalid/']}}}))
        assert not ck
        assert json.loads(body)['req']['param']['code'] == 'test_code'
        self.respond(200, '{"req":{"code":0,"data":{"musicid":987654321,"musickey":"test_music","encryptUin":"test_owner"}}}')


def run():
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        binary = work / 'login'
        import shlex
        flags = shlex.split(os.environ.get('FFMPEG_FLAGS', '-lavformat -lavcodec -lswresample -lavutil'))
        subprocess.run(['g++', '-std=c++17', '-Isrc', 'tests/login.cpp', 'src/api.cpp',
                        '-Itests/mock', '-Ithird_party', '-pthread', 'src/player.cpp', 'src/stream.cpp',
                        'src/decoder.cpp', 'src/aac.cpp', 'src/audio_out.cpp', 'src/cache.cpp', 'src/util.cpp', 'src/http.cpp', '-Wl,--wrap=curl_easy_perform', '-Wl,--wrap=fwrite',
                        '-lcurl', *flags, '-o', binary], cwd=root, check=True)
        (work / 'romfs:').mkdir()
        logs = work / 'sdmc:/switch/qqmusic/logs'
        logs.mkdir(parents=True)
        (logs.parent / 'cache/audio').mkdir(parents=True)
        (logs / 'app.log').write_text('test_preexisting_log')
        (work / 'partial.txt').write_text('qm_keyst=partial;')
        ca = work / 'romfs:/cacert.pem'
        hosts = ['ssl.ptlogin2.qq.com', 'ssl.ptlogin2.graph.qq.com', 'graph.qq.com', 'u.y.qq.com', 'example.invalid', 'backup.invalid']
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                        '-subj', '/CN=local-test', '-addext', 'subjectAltName=' +
                        ','.join('DNS:' + h for h in hosts), '-keyout', 'key.pem', '-out', ca],
                       cwd=work, check=True, stderr=subprocess.PIPE)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(ca, work / 'key.pem')
        with ThreadingHTTPServer(('127.0.0.1', 0), Fixture) as server:
            server.requests = []
            server.feed = False
            server.radio = 0
            server.tone = subprocess.check_output([
                'ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=44100:duration=2',
                '-ac', '2', '-b:a', '128k', '-f', 'mp3', 'pipe:1'])
            for ext, fmt in [('m4a','ipod'),('aac','adts'),('flac','flac')]:
                subprocess.run(['ffmpeg','-v','error','-f','lavfi','-i','sine=frequency=800:sample_rate=44100:duration=4',
                                '-ac','2','-metadata','REPLAYGAIN_TRACK_GAIN=-6 dB','-f',fmt,work/('fixture.'+ext)],check=True)
            server.aac = (work/'fixture.m4a').read_bytes()
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                result = subprocess.run([binary], cwd=work, capture_output=True, timeout=20,
                                        env=dict(os.environ, TEST_PORT=str(server.server_port)))
                assert b'test_' not in result.stdout and b'ptsigx=' not in result.stdout
                print(result.stdout.decode(), result.stderr.decode())
                result.check_returncode()
                assert (logs.parent / 'cache/audio/stream.m4a').read_bytes() == server.aac
                assert server.radio == 8
                assert server.requests == ['example.invalid', 'backup.invalid', 'example.invalid', 'backup.invalid']
                assert (logs.parent / 'cache/audio/fallback.mp3').read_bytes() == server.tone
                assert (logs.parent / 'cache/audio/primary.mp3').read_bytes() == server.tone
                assert not list((logs.parent / 'cache/audio').glob('missing*'))
                trace = (logs / 'verbose.log').read_text()
                for marker in ('test_', 'old_capture', 'disabled_', '987654321', 'https://', 'ptsigx',
                               'p_skey', 'qm_keyst', 'musickey', 'Cookie:', 'authst'):
                    assert marker not in trace, marker
                for marker in ('playback-v1', 'rx final=1', 'cache_write ms=', 'fwrite_max_ms=',
                               'decode start codec=flac', 'audio event=sample', 'min_ahead_B=',
                               'preload start', 'preload decoded', 'audio event=gap pos_ms=121',
                               'gap_max_ms=125.00', 'dsp_max_ms=', 'vkey http=200 curl=0', 'vkey http=503', 'body=markup', 'req_1=missing',
                               'req_1=invalid', 'top=2001', 'item=104003', 'purl=empty', 'purl=relative',
                               'v_playlist=array count=9', 'playlist_songs received=0', 'req_2=40000',
                               'for_you received=4 parsed=2', 'for_you tracks=missing', 'for_you http=503',
                               'recommend_playlists array=1 received=2 parsed=1', 'recommend shelves=1 parsed=1', 'primary_http=404 retry=alternate', 'search received=0'):
                    assert marker in trace, marker
                print('Verbose log tests passed')
                assert b'test_key' not in (work / 'saved.txt').read_bytes()
            finally:
                server.shutdown()


if __name__ == '__main__':
    run()
