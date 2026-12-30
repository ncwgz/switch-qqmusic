"""Exercise the ARM64 NRO's display code with simulated Switch/SDL endpoints.
Run from the project root after make, with the dependencies of nro_smoke.py.
"""
import struct
from pathlib import Path
from nro_smoke import SwitchTest


class DisplayTest(SwitchTest):
    def resize(self, w, h):
        self.requests.append((w, h))
        self.output = (w, h)
        return 0

    def dimensions(self, native=False):
        w, h = (1280, 720) if native and self.reject_hd else self.output
        for i, n in enumerate((w, h), 1):
            self.cpu.mem_write(self.x(i), struct.pack("<i", n))
        return 0

    def font(self, start):
        i = 2 if start else 1
        assert self.x(i+1) == self.x(i+2)
        self.fonts.append((self.x(i), self.x(i+1)))
        return self.alloc(32) if start else 0

    def image(self):
        path = bytes(self.cpu.mem_read(self.x(0), 32)).split(b'\0')[0].decode()
        assert path in ('romfs:/brand.png', 'romfs:/brand-hd.png')
        data = Path(path.replace('romfs:/', 'romfs/')).read_bytes()
        p = self.alloc(len(data))
        self.cpu.mem_write(p, data)
        self.qword(self.x(1), len(data))
        return p

    def start(self):
        self.mode, self.reject_hd = 0, False
        self.requests, self.fonts, self.rects, self.copies = [], [], [], []
        self.art = {'album': 300}
        self.fetches = []
        tls = self.alloc(16384)  # zero-initialized per-thread flags in stb_image
        self.hook('__aarch64_read_tp', lambda: tls)
        self.hook('svcGetSystemTick', lambda: 1234)
        self.hook('appletGetOperationMode', lambda: self.mode)
        self.fail_create_hd = False
        def create_window():
            self.resize(self.x(3), self.x(4))
            return 0 if self.fail_create_hd and self.x(3) == 1920 else self.alloc(32)
        self.hook('SDL_CreateWindow', create_window)
        self.hook('SDL_GetError', lambda: 0)
        self.hook('SDL_SetWindowSize', lambda: self.resize(self.x(1), self.x(2)))
        self.hook('SDL_GetWindowSize', self.dimensions)
        self.hook('SDL_GetRendererOutputSize', self.dimensions)
        self.hook('nwindowGetDefault', lambda: 1)
        self.hook('nwindowGetDimensions', lambda: self.dimensions(True))
        self.hook('SDL_CreateRenderer', lambda: self.alloc(32))
        self.hook('SDL_RWFromConstMem', lambda: self.alloc(32))
        self.hook('TTF_OpenFontDPIRW', lambda: self.font(True))
        self.hook('TTF_SetFontSizeDPI', lambda: self.font(False))
        self.hook('SDL_LoadFile', self.image)
        self.hook('SDL_CreateTexture', lambda: self.x(3))
        for name in ('SDL_SetRenderDrawBlendMode', 'SDL_RenderSetViewport', 'SDL_SetRenderDrawColor',
                     'SDL_UpdateTexture', 'SDL_free', 'SDL_DestroyTexture', 'SDL_FreeSurface'):
            self.hook(name, lambda: 0)
        def rect(arg):
            return struct.unpack('<iiii', self.cpu.mem_read(self.x(arg), 16))
        self.hook('SDL_RenderFillRect', lambda: self.rects.append(rect(1)) or 0)
        self.hook('SDL_RenderCopy', lambda: self.copies.append((self.x(1), rect(3))) or 0)
        self.hook('_ZN3qqm11CoverLoader3get', lambda: self.art.get(self.read_string(self.x(1)), 0))
        self.hook('_ZN3qqm11CoverLoader7request', lambda: self.fetches.append(
            (self.read_string(self.x(1)), self.read_string(self.x(2)))) or 0)
        # The surface already contains glyphs at output DPI. A second scale would blur text.
        surface = self.alloc(128)
        self.cpu.mem_write(surface+16, struct.pack('<ii', 123, 30))
        self.labels = []
        def draw_text():
            self.labels.append(bytes(self.cpu.mem_read(self.x(1), 48)).split(b'\0')[0].decode())
            return surface
        def measure():
            self.cpu.mem_write(self.x(2), struct.pack('<i', 123))
            return 0
        self.hook('TTF_SizeUTF8', measure)
        self.hook('TTF_RenderUTF8_Blended', draw_text)
        self.hook('SDL_CreateTextureFromSurface', lambda: 1234)

    def new_ui(self):
        self.ui = self.alloc(8192)
        self.call('_ZN3qqm2UiC1', self.ui)
        # DWARF Ui::pl_font_.address and Player::state_ (same layout as nro_smoke).
        self.qword(self.ui+3048+16, self.alloc(16))
        self.cpu.mem_write(self.ui+1032+720, struct.pack('<I', 2))  # Playing
        self.cpu.mem_write(self.ui+364, b'\1')  # active queue

    def check(self, docked, hd):
        self.mode = int(docked)
        self.fonts.clear()
        ui = self.ui
        def playback():
            return bytes(self.cpu.mem_read(ui+1032, 976)) + bytes(self.cpu.mem_read(ui+272, 104))
        before = playback()
        assert self.call('_ZN3qqm2Ui11syncDisplay', ui)
        expected = (1920, 1080) if hd else (1280, 720)
        assert self.output == expected
        assert self.fonts == [(pt, 108 if hd else 72) for pt in (14, 17, 21, 27, 44)], self.fonts
        counts = len(self.requests), len(self.fonts)
        self.call('_ZN3qqm2Ui11syncDisplay', ui)
        assert counts == (len(self.requests), len(self.fonts)) and before == playback()
        logical = self.call('_ZN3qqm2Ui5textW', ui, self.string('lyrics'), self.qword(ui+3088))
        assert logical == (82 if hd else 123)
        self.rects.clear()
        self.copies.clear()
        self.call('_ZN3qqm2Ui7drawNav', ui)
        assert self.labels[-1].endswith('1080p' if hd else '720p'), self.labels[-1]
        assert self.rects[0] == ((0, 0, 312, 1080) if hd else (0, 0, 208, 720))
        assert self.copies[0] == ((60, (30, 36, 60, 60)) if hd else (40, (20, 24, 40, 40)))
        assert self.copies[1] == (1234, (105 if hd else 70, 48 if hd else 32, 123, 30))
        self.call('_ZN3qqm2Ui8fillRect', ui, 0, 0, 1280, 720, 0)
        assert self.rects[-1] == (0, 0, *expected)
        self.fetches.clear()
        def cover():
            self.call('_ZN3qqm2Ui9drawCover', ui, 80, 96, 320, self.string('album'), self.string('thumb'), 1)
        cover()
        dst = (120, 144, 480, 480) if hd else (80, 96, 320, 320)
        assert self.copies[-1] == (300, dst)
        if hd:
            assert self.fetches == [('hd500_album', 'https://y.gtimg.cn/music/photo_new/T002R500x500M000album.jpg')]
            self.art['hd500_album'] = 500
            cover()
            assert self.copies[-1] == (500, dst)
            del self.art['hd500_album']
        else:
            assert not self.fetches
        print('PASS: mode', self.mode, 'output', expected, 'fonts, nav, cover, unchanged playback state')

    def run(self):
        self.start()
        self.new_ui()
        self.check(False, False)
        self.check(True, True)
        self.check(False, False)
        assert self.requests == [(1280, 720), (1920, 1080), (1280, 720)]
        self.new_ui()
        self.check(True, True)
        self.new_ui()
        self.reject_hd = True
        self.check(True, False)
        assert self.requests[-2:] == [(1920, 1080), (1280, 720)]
        self.reject_hd = False
        self.fail_create_hd = True
        self.new_ui()
        self.check(True, False)
        assert self.requests[-2:] == [(1920, 1080), (1280, 720)]
        print('PASS: handheld/docked startup, hot switching, native size mismatch and 720p fallback')


if __name__ == '__main__':
    DisplayTest().run()
