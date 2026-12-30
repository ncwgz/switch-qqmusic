"""Headless ARM64 smoke tests. Requires unicorn, pyelftools and ffmpeg.
Run from the project root with the NRO and its matching unstripped ELF.
The ARM code comes from the NRO. The ELF supplies addresses and relocation metadata.
No Horizon boot, live QQ connection, user cookies or real speakers.
"""
from pathlib import Path
import array
import hashlib
import json
import struct
import subprocess
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_INVALID
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_PC, UC_ARM64_REG_LR, UC_ARM64_REG_SP

BASE = 0x10000000
END = 0x15000000
BRIDGE = END + 4
HEAP = 0x20000000
STACK = 0x31000000


class SwitchTest:
    def __init__(self):
        self.cpu = u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.cursor = HEAP
        self.sizes = {}
        self.threads = {}
        self.pending = []
        self.buffers = []
        self.pcm = bytearray()
        self.transfers = []
        self.events = []
        self.fallback_success = False
        self.symbols = {}
        data = Path("switch-qqmusic.nro").read_bytes()
        assert data[16:20] == b"NRO0"
        print("NRO SHA256", hashlib.sha256(data).hexdigest())
        image = bytearray(data[:struct.unpack_from("<I", data, 24)[0]])
        with open("switch-qqmusic.elf", "rb") as src:
            elf = ELFFile(src)
            for segment in elf.iter_segments(type="PT_LOAD"):
                start, n = segment["p_vaddr"], segment["p_filesz"]
                skip = 0x100 if start == 0 else 0
                assert image[start+skip:start+n] == segment.data()[skip:], "ELF differs from NRO"
            for reloc in elf.get_section_by_name(".relr.dyn").iter_relocations():
                off = reloc["r_offset"]
                val, = struct.unpack_from("<Q", image, off)
                struct.pack_into("<Q", image, off, BASE + val)
            for sym in elf.get_section_by_name(".symtab").iter_symbols():
                if sym["st_info"]["type"] == "STT_FUNC" and sym["st_value"]:
                    self.symbols[sym.name] = BASE + sym["st_value"]
        u.mem_map(BASE, END-BASE)
        u.mem_write(BASE, bytes(image))
        u.mem_map(END, 4096)
        u.mem_write(END, bytes.fromhex("c0035fd6") * 2)
        u.mem_map(HEAP, 0x4000000)
        u.mem_map(STACK - 0x800000, 0x800000)
        u.hook_add(UC_HOOK_MEM_INVALID, self.fault)
        self.stubs()
        self.http = self.alloc(104)
        self.call("_ZN3qqm10HttpClientC1", self.http, 0)
        self.api = self.alloc(248)
        self.call("_ZN3qqm10QQMusicApiC1", self.api, self.http)
        self.string("123456", self.api + 112)
        self.string("1234567", self.api + 176)
        self.qword(self.api + 208, 123456)
        self.string("test-session", self.api + 216)
        self.player = self.alloc(4096)
        self.call("_ZN3qqm6PlayerC1", self.player)
        assert self.call("_ZN3qqm6Player4init", self.player, 0) == 1

    def fault(self, u, access, address, size, value, data):
        print("Memory fault", hex(address), "PC", hex(self.pc()-BASE), "LR", hex(self.lr()-BASE))
        return False

    def alloc(self, n, alignment=16):
        p = (self.cursor + alignment - 1) & -alignment
        self.cursor = p + max(n, 16)
        assert self.cursor < HEAP + 0x4000000
        self.sizes[p] = n
        return p

    def qword(self, ptr, val=None):
        if val is None:
            return struct.unpack("<Q", self.cpu.mem_read(ptr, 8))[0]
        self.cpu.mem_write(ptr, struct.pack("<Q", val))

    def string(self, text="", ptr=None):
        # devkitA64 libstdc++ string, including the 15-byte small-string case.
        ptr = ptr or self.alloc(32)
        data = text.encode()
        dest = ptr + 16 if len(data) <= 15 else self.alloc(len(data)+1)
        self.qword(ptr, dest)
        self.qword(ptr+8, len(data))
        if dest != ptr + 16:
            self.qword(ptr+16, len(data))
        self.cpu.mem_write(dest, data + b"\0")
        return ptr

    def read_string(self, ptr):
        n = self.qword(ptr+8)
        assert n < 2000000
        return bytes(self.cpu.mem_read(self.qword(ptr), n)).decode()

    def pc(self):
        return self.cpu.reg_read(UC_ARM64_REG_PC)

    def lr(self):
        return self.cpu.reg_read(UC_ARM64_REG_LR)

    def x(self, index):
        return self.cpu.reg_read(UC_ARM64_REG_X0+index)

    def args(self, *values):
        for i, v in enumerate(values):
            self.cpu.reg_write(UC_ARM64_REG_X0+i, v)

    def address(self, name):
        if name in self.symbols:
            return self.symbols[name]
        matches = {v for k,v in self.symbols.items() if k.startswith(name) and "." not in k}
        assert len(matches) == 1, (name, matches)
        return matches.pop()

    def hook(self, name, fn):
        addr = name if isinstance(name, int) else self.address(name)

        def invoke(u, pc, size, data):
            ret = fn()
            if ret is not None:
                self.args(ret)
                u.reg_write(UC_ARM64_REG_PC, self.lr())
        self.cpu.hook_add(UC_HOOK_CODE, invoke, begin=addr, end=addr)

    def call(self, name, *values, result=0):
        self.args(*values)
        self.cpu.reg_write(UC_ARM64_REG_X0 + 8, result)
        self.cpu.reg_write(UC_ARM64_REG_SP, STACK - 0x100)
        self.cpu.reg_write(UC_ARM64_REG_LR, END)
        try:
            self.cpu.emu_start(self.address(name), END, timeout=60000000, count=150000000)
            assert self.pc() == END, "emulation timeout"
        except Exception:
            print("Failure in", name, "PC", hex(self.pc()-BASE), "LR", hex(self.lr()-BASE))
            raise
        return self.x(0)

    def enter(self, target, args, result):
        self.pending.append((self.lr(), result))
        self.args(*args)
        self.cpu.reg_write(UC_ARM64_REG_LR, BRIDGE)
        self.cpu.reg_write(UC_ARM64_REG_PC, target)

    def resume(self):
        pc, value = self.pending.pop()
        self.cpu.reg_write(UC_ARM64_REG_LR, pc)
        return value

    def create(self):
        self.threads[self.x(0)] = (self.x(1), self.x(2))
        return 0

    def launch(self):
        fn, arg = self.threads[self.x(0)]
        self.enter(fn, [arg], 0)

    def append(self):
        desc = self.x(0)
        assert desc not in self.buffers and len(self.buffers) < 4
        self.buffers.append(desc)
        address, capacity, size = struct.unpack("<QQQ", self.cpu.mem_read(desc+8, 24))
        assert address % 4096 == 0 and 0 < size <= capacity == 4096
        self.pcm.extend(self.cpu.mem_read(address, size))
        return 0

    def release(self):
        self.qword(self.x(0), self.buffers.pop(0))
        self.cpu.mem_write(self.x(1), struct.pack("<I", 1))
        return 0

    def post(self):
        self.request = json.loads(self.read_string(self.x(2)))
        r = self.x(8)
        self.qword(r, 200)
        self.string(json.dumps(self.response), r+24)
        self.string("", r+56)
        self.string("", r+88)
        return 0

    def stream(self):
        self.transfers.append(("stream", self.read_string(self.x(1))))
        ptr = self.alloc(len(self.payload))
        self.cpu.mem_write(ptr, self.payload)
        self.qword(self.x(6), len(self.payload))
        self.enter(self.x(2), [ptr, len(self.payload), self.x(3)], int(self.success))

    def download(self):
        self.transfers.append(("download", self.read_string(self.x(1))))
        if not self.fallback_success:
            return 0
        buf = self.alloc(len(self.tone))
        self.cpu.mem_write(buf, self.tone)
        for i, ptr in enumerate([buf, buf + len(self.tone), buf + len(self.tone)]):
            self.qword(self.x(2) + i*8, ptr)
        return 1

    def realloc(self):
        old, n = self.x(0), self.x(1)
        p = self.alloc(n)
        if old:
            self.cpu.mem_write(p, bytes(self.cpu.mem_read(old, min(n, self.sizes[old]))))
        return p

    def log(self):
        self.events.append(bytes(self.cpu.mem_read(self.x(0), 144)).split(b"\0")[0].decode())
        return 0

    def stubs(self):
        self.hook(BRIDGE, self.resume)
        self.hook("malloc", lambda: self.alloc(self.x(0)))
        self.hook("calloc", lambda: self.alloc(self.x(0)*self.x(1)))
        self.hook("realloc", self.realloc)
        self.hook("aligned_alloc", lambda: self.alloc(self.x(1), self.x(0)))
        reent = self.alloc(4096)
        self.hook("__getreent", lambda: reent)
        self.hook("curl_easy_init", lambda: self.alloc(16))
        self.hook("_ZN3qqm4logf", self.log)
        self.hook("_ZN3qqm10HttpClient8postJson", self.post)
        self.hook("_ZN3qqm10HttpClient14downloadStream", self.stream)
        self.hook("_ZN3qqm10HttpClient8downloadE", self.download)
        self.qr4 = "_ZNK3qqm10HttpClient10lastStatusEv" in self.symbols
        if self.qr4:
            self.hook("_ZNK3qqm10HttpClient10lastStatusEv", lambda: 200 if self.success else 404)
        self.hook("threadCreate", self.create)
        self.hook("threadStart", self.launch)
        self.hook("audoutAppendAudioOutBuffer", self.append)
        self.hook("audoutWaitPlayFinish", self.release)
        self.hook("audoutGetSampleRate", lambda: 48000)
        self.hook("audoutGetChannelCount", lambda: 2)
        self.hook("audoutGetPcmFormat", lambda: 2)
        self.hook("audoutGetDeviceState", lambda: 1)
        self.hook("stat", lambda: -1)
        self.hook("rename", lambda: -1)
        for name in ("free", "mkdir", "fopen", "unlink", "threadClose", "threadWaitForExit",
                     "mutexLock", "mutexUnlock", "audoutInitialize", "audoutStartAudioOut",
                     "audoutStopAudioOut", "audoutExit",
                     "_ZN3qqm8verbosef", "_ZN3qqm14verboseEnabled"):
            self.hook(name, lambda: 0)

    def playlists(self, items):
        self.response = {"code": 0, "req_1": {"code": 0, "data": {"v_playlist": items}}}
        vector = self.alloc(24)
        assert self.call("_ZN3qqm10QQMusicApi11myPlaylists", self.api, vector, self.string())
        return (self.qword(vector+8) - self.qword(vector)) // 136

    def check_playlists(self):
        self.response = {"req_1": {"code": 0, "data": {"List": [{"Playlist": {
            "basic": {"id": 12345678901, "title": "Test", "song_cnt": 2}}}]}}}
        items, error = self.alloc(24), self.string()
        assert self.call("_ZN3qqm10QQMusicApi20recommendedPlaylists", self.api, items, error)
        assert self.qword(items+8) - self.qword(items) == 136
        assert self.request["req_1"]["param"] == {"From": 0, "Size": 25}
        self.response = {"req_1": {"code": 0, "data": {"songlist": [
            {"mid": "first"}, {"songInfo": {"songMid": "second"}}], "total_song_num": 2}}}
        songs = self.alloc(24)
        assert self.call("_ZN3qqm10QQMusicApi13playlistSongs", self.api, self.qword(items), songs, error)
        assert self.request["req_1"]["param"]["disstid"] == 12345678901
        assert self.qword(songs+8) - self.qword(songs) == 2*216
        assert self.read_string(self.qword(songs)+216) == "second"
        print("PASS: recommended playlist card -> numeric ID -> 2 songs, including nested songInfo")

    def check_ui(self):
        # Offsets from ui.cpp DWARF, libnx PadState and SwkbdArgCommon.
        ui = self.alloc(8192)
        self.hook("svcGetSystemTick", lambda: 123456789)
        self.hook("_ZN3qqm10nowSeconds", lambda: 0)
        self.call("_ZN3qqm2UiC1", ui)
        assert self.call("_ZN3qqm6Player4init", ui+1032, 0) == 1
        self.hook("_ZN3qqm10QQMusicApi5lyric", lambda: 0)
        pixels = set()
        track = {}

        def rect():
            x, y, w, h = struct.unpack("<iiii", self.cpu.mem_read(self.x(1), 16))
            if y <= 102 < y+h and self.ink in (38,96,31):
                track.update((i,self.ink) for i in range(x,x+w))
            if self.ink == 12:
                pixels.update((a, b) for a in range(x, x+w) for b in range(y, y+h))
            return 0

        def color():
            self.ink = self.x(1) & 0xff
            return 0

        self.hook("SDL_SetRenderDrawColor", color)
        self.hook("SDL_RenderFillRect", rect)
        self.call("_ZN3qqm2Ui13drawPlayGlyph", ui, 100, 100, 0)
        assert pixels == {(x, 200-y) for x, y in pixels}
        widths = [sum(a == x for a, b in pixels) for x in range(94, 111)]
        assert widths[0] == 21 and widths[-1] == 1 and widths == sorted(widths, reverse=True)
        pixels.clear()
        self.call("_ZN3qqm2Ui13drawPlayGlyph", ui, 100, 100, 1)
        assert (95, 100) in pixels and (104, 100) in pixels and (100, 100) not in pixels
        print("PASS: SDL rectangles form a symmetric right-pointing play triangle and separate pause bars")

        # Sample the actual center scanline of both progress bars.
        for height in (4,5):
            for buffered, expected in ((0,38),(60,96),(100,96)):
                track.clear()
                self.call("_ZN3qqm2Ui12drawProgress", ui, 100, 100, 100, height, 25, buffered)
                assert track[110] == 31 and track[140] == expected
                assert track[180] == (96 if buffered == 100 else 38)
        print("PASS: footer and player played, buffered and empty track colors")

        def pad():
            self.qword(self.x(0)+16, self.buttons)
            self.qword(self.x(0)+24, 0)
            return 0

        def press(button):
            self.buttons = button
            self.call("_ZN3qqm2Ui11handleInput", ui)

        query = "中文 テスト 한글 ABC"

        def keyboard():
            config = self.x(0)
            assert self.qword(config) & 0xffffffff == 8  # SwkbdType_All
            assert self.cpu.mem_read(config+26, 1) == b"\1"
            self.cpu.mem_write(self.x(1), query.encode() + b"\0")
            return 0

        self.hook("padUpdate", pad)
        for name in ("swkbdCreate", "swkbdConfigSetInitialText", "swkbdClose"):
            self.hook(name, lambda: 0)
        self.hook("swkbdShow", keyboard)
        poll = "_ZN3qqm2Ui9pollAsync"
        self.response = {"req_1": {"code": 0, "data": {"List": [{"Playlist": {
            "basic": {"id": 12345678901+i, "title": "Test", "song_cnt": 1}}} for i in range(6)]}}}
        press(8)  # refresh home
        self.call(poll, ui)
        press(1 << 14)  # enter grid
        press(1 << 15)  # second row
        self.response = {"req_1": {"code": 0, "data": {"songlist": [{"mid": "first"}]}}}
        press(1)
        assert self.request["req_1"]["param"]["disstid"] == 12345678906
        self.call(poll, ui)
        assert self.qword(ui+608) & 0xffffffff == 4
        press(2)  # B
        assert self.qword(ui+608) & 0xffffffff == 0
        print("PASS: Y refresh -> second row -> A opens playlist -> B returns to home")
        self.cpu.mem_write(ui+608, struct.pack("<I", 1))  # Search
        self.cpu.mem_write(ui+620, b"\0")
        tracks = [{"mid": f"song{i}", "name": "Test"} for i in range(3)]
        self.response = {"req_1": {"code": 0, "data": {"body": {"song": {"list": tracks}}}}}
        press(1)
        assert self.request["req_1"]["param"]["query"] == query
        update = "_ZN3qqm2Ui11updateQueue"
        self.call(poll, ui)
        assert self.qword(ui+608) & 0xffffffff == 2
        print("PASS: SwkbdType_All, dictionary enabled, mixed-language UTF-8 search through the mocked applet")
        press(1 << 15)  # Down
        press(1)        # A
        assert self.qword(ui+608) & 0xffffffff == 5
        assert self.qword(ui+280) - self.qword(ui+272) == 3*216
        self.response = {"req_1": {"code": 0, "data": {"sip": ["https://one.invalid/"],
                         "midurlinfo": [{"result": 0, "purl": "fixture.mp3"}]}}}

        def play(index):
            self.call(update, ui)
            assert self.request["req_1"]["param"]["songmid"] == [f"song{index}"], self.request
            self.pcm.clear()
            self.call(poll, ui)
            assert 95000 < len(self.pcm)//4 < 100000
            assert self.cpu.mem_read(ui+1032+725, 1) == b"\1"
            self.call(poll, ui)  # lyrics

        play(1)
        play(2)
        play(0)
        press(8)  # shuffle
        assert self.qword(ui+352) & 0xffffffff == 1
        press(8)  # repeat one
        play(0)
        press(1 << 14)
        play(1)
        press(1 << 12)
        play(0)
        press(8)  # back to list loop
        press(2)  # return to results, continue in background
        play(1)
        assert self.qword(ui+608) & 0xffffffff == 2
        print("PASS: continued playing without leaving search results")
        print("PASS: select second search result -> next -> wrap -> Y modes -> repeat -> manual next/previous")

        if not any("QQMusicApi6forYou" in name for name in self.symbols):
            return

        def radio(*ids):
            self.response = {"req_1": {"code": 0, "data": {"tracks": [
                {"mid": f"song{i}", "name": f"Track {i}"} for i in ids]}}}

        def shown():
            return [self.read_string(p) for p in range(self.qword(ui+3184), self.qword(ui+3192), 216)]

        playback = self.response
        press(1 << 12)  # back to navigation
        press(1 << 15)
        press(1 << 15)  # guest: login / home / For You
        before = self.request
        press(1)
        assert self.qword(ui+608) & 0xffffffff == 9 and self.request == before and not shown()
        # Supply only synthetic user/session fields, as in the API tests.
        self.string("123456", ui+784+112)
        self.qword(ui+784+208, 123456)
        self.string("test-session", ui+784+216)
        press(1 << 12)
        press(1 << 13)  # signed-in: home / For You
        radio(10, 11, 11)
        press(1)
        assert self.request["req_1"]["method"] == "get_radio_track"
        assert self.request["req_1"]["param"]["id"] == 99
        self.call(poll, ui)
        assert shown() == ["song10", "song11"]
        press(1 << 15)
        press(1)
        assert self.cpu.mem_read(ui+352, 1) == b"\3"  # continuous radio
        self.response = playback
        play(11)
        radio(11, 12, 13)
        self.call(update, ui)
        assert self.request["req_1"]["method"] == "get_radio_track"
        self.call(poll, ui)
        assert shown() == ["song12", "song13"]
        self.response = playback
        play(12)
        press(2)  # return while playing
        radio(13, 14)
        press(8)  # manually request a fresh batch
        self.call(poll, ui)
        assert shown() == ["song14"]
        self.response = playback
        play(13)  # active snapshot still includes 13
        play(14)  # use the refreshed batch without a second request
        assert self.qword(ui+608) & 0xffffffff == 9
        radio(14)
        self.call(update, ui)
        self.call(poll, ui)
        assert shown() == ["song14"] and "没有新的推荐" in self.read_string(ui+3216)
        self.call(update, ui)
        assert self.cpu.mem_read(ui+672, 1) == b"\0"  # no retry loop
        self.response = {"req_1": {"code": 40000}}
        press(8)
        self.call(poll, ui)
        assert shown() == ["song14"] and "40000" in self.read_string(ui+3216)
        radio(15)
        press(8)
        self.call(poll, ui)
        assert shown() == ["song15"] and not self.read_string(ui+3216)
        print("PASS: For You guest gating, personalized radio, batch rollover, deduplication, refresh, failure and retry")
        press(1)  # select 15, then skip before its URL worker result is consumed
        self.response = playback
        self.call(update, ui)
        assert self.request["req_1"]["param"]["songmid"] == ["song15"]
        press(1 << 14)
        self.pcm.clear()
        self.call(poll, ui)
        assert not self.pcm
        radio(16)
        self.call(update, ui)
        self.call(poll, ui)
        assert shown() == ["song16"]
        self.response = playback
        play(16)
        print("PASS: skipping at the end of a batch discards the stale playback URL")

        # Drive v0.6 controls and observe system calls without requiring Horizon.
        minus, down, left = 1 << 11, 1 << 15, 1 << 12
        press(minus)
        for _ in range(4):
            press(down)
        press(1)  # insert a duplicate at the tail
        assert self.qword(ui+280)-self.qword(ui+272)==2*216
        press(minus)
        press(1)
        press(down)
        press(left)
        assert self.qword(ui+344)==1  # current follows its slot, even for duplicate MIDs
        press(4)
        assert self.qword(ui+344)==0 and self.qword(ui+280)-self.qword(ui+272)==216
        press(2)
        for _ in range(5):
            press(down)
        press(left)  # off -> stop after this track
        press(minus)
        press(minus)
        for _ in range(11):
            press(down)
        press(1)  # sound panel
        press(1)  # enable
        right = 1 << 14
        for _ in range(5):
            press(down)
            press(right)
        press(down)
        press(1)
        press(left)
        for _ in range(9):
            press(down)
        press(right)
        sound = ui+1032+960
        assert self.cpu.mem_read(sound,16) == bytes([1]*6+[255]+[0]*8+[1])
        press(2)
        press(2)
        press(left)
        assert self.cpu.mem_read(sound,2) == bytes([0,1])
        press(minus)
        print("PASS: sound toggle, five levels, signed EQ and return navigation")
        calls = []
        focus = [1]
        self.hook("appletGetFocusState", lambda: focus[0])
        self.hook("appletSetMediaPlaybackState", lambda: calls.append(self.x(0)) or 0)
        tick = "_ZN3qqm2Ui13tickListening"
        def simulate(state, foreground):
            self.cpu.mem_write(ui+1032+720, struct.pack("<I", state))
            focus[0] = foreground
            self.call(tick,ui)
        simulate(2,1)
        simulate(2,1)
        simulate(3,1)
        simulate(2,1)
        simulate(2,3)
        simulate(2,1)
        simulate(4,1)
        assert calls == [1,0,1,0,1,0], calls
        self.call(update,ui)
        assert self.cpu.mem_read(ui+364,2) == bytes(2)
        assert self.qword(ui+1032+720) & 0xffffffff == 0
        print("PASS: queue insert/move/remove, media-state calls on play/pause/focus, sleep stops radio")

    def run(self):
        count = self.playlists([{"tid": i+100, "title": "Test"} for i in range(9)])
        print("Playlists (9 synthetic items plus local favorites):", count)
        assert count == (10 if self.qr4 else 1)
        self.response = {"code": 0, "req_2": {"code": 40000}}
        error = self.string()
        assert not self.call("_ZN3qqm10QQMusicApi14dailyRecommend", self.api, self.alloc(24), error, 0)
        print("Recommendation 40000:", self.read_string(error))
        if self.qr4:
            assert self.request["req_2"]["method"] == "get_recommend_feed"
            assert "40000" in self.read_string(error)
            shelf = {"v_niche": [{"v_card": [{"track": {"mid": "track", "interval": 2}}]}]}
            self.response = {"code": 0, "req_2": {"code": 0, "data": {"v_shelf": [shelf]}}}
            vec = self.alloc(24)
            assert self.call("_ZN3qqm10QQMusicApi14dailyRecommend", self.api, vec, error, 0)
            assert self.qword(vec+8) - self.qword(vec) == 216
            print("Synthetic recommendation parsed: 1")
        song = self.alloc(216)
        self.call("_ZN3qqm10QQMusicApi9parseSong", self.string(json.dumps({
            "mid": "test-song", "name": "Fixture", "file": {"media_mid": "test-file"}})), result=song)
        print("Parsed media field:", self.read_string(song+32))
        self.response = {"code": 0, "req_1": {"code": 0, "data": {
            "sip": ["https://one.invalid/", "https://two.invalid/"],
            "midurlinfo": [{"result": 0, "purl": "fixture.mp3"}]}}}
        result = self.alloc(512)
        self.call("_ZN3qqm10QQMusicApi7songUrl", self.api, song, 2, result=result)
        print("Request filename:", self.request["req_1"]["param"]["filename"])
        assert self.request["req_1"]["param"]["filename"] == [
            "M500test-file.mp3" if self.qr4 else "M500test-song.mp3"]
        assert self.read_string(result) == "https://one.invalid/fixture.mp3"
        self.payload = b"x"*64
        self.success = False
        self.call("_ZN3qqm6Player7playUrl", self.player, result, song)
        print("Failed stream, 64-byte error body:", self.transfers, self.read_string(self.player+656))
        assert self.qword(self.player+720) & 0xffffffff == 5 and not self.pcm
        assert self.transfers[1][1] == ("https://two.invalid/fixture.mp3" if self.qr4 else self.transfers[0][1])
        self.tone = subprocess.check_output([
            "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=2",
            "-ac", "2", "-b:a", "128k", "-f", "mp3", "pipe:1"])
        if self.qr4:
            self.fallback_success = True
            self.call("_ZN3qqm6Player7playUrl", self.player, result, song)
            assert self.qword(self.player+720) & 0xffffffff == 4
            assert self.transfers[3] == ("download", "https://two.invalid/fixture.mp3")
            assert 95000 < len(self.pcm)//4 < 100000 and not self.buffers
            print("PASS: 404 followed by successful alternate:", len(self.pcm)//4, "frames")
            self.pcm.clear()
            self.fallback_success = False
        self.payload = self.tone
        self.success = True
        self.call("_ZN3qqm6Player7playUrl", self.player, result, song)
        pcm = array.array('h', self.pcm)[::2]
        print("Direct stream audio frames:", len(pcm))
        assert self.qword(self.player+720) & 0xffffffff == 4
        assert not self.buffers and 95000 < len(pcm) < 100000 and max(pcm) > 500
        crossings = sum(a <= 0 < b for a,b in zip(pcm, pcm[1:]))
        assert 860 < crossings < 940, crossings
        print("PASS: NRO produced stereo PCM and reached Finished.")
        # Repeat the identical synthetic stream through all five effects and ten bands.
        self.cpu.mem_write(self.player+960, bytes([1]+[5]*5+[2]*10))
        self.pcm.clear()
        self.call("_ZN3qqm6Player7playUrl", self.player, result, song)
        wet = array.array('h', self.pcm)[::2]
        assert len(wet) == len(pcm) and max(wet) > max(pcm)*1.25 and max(map(abs, wet)) <= 32000
        print("PASS: NRO stereo DSP with five effects and ten EQ boosts")
        if any("recommendedPlaylists" in name for name in self.symbols):
            self.check_playlists()
            self.check_ui()


if __name__ == "__main__":
    SwitchTest().run()
