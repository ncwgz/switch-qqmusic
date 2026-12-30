"""Build an optional, unsigned ExeFS forwarder for an authorized application build.
Usage: python3 scripts/forwarder.py /path/to/nx-hbloader release/forwarder
"""
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REV = '82b95122c5ae8dc059bf23893ba7623c72c86773'
TARGET = 'sdmc:/switch/qqmusic/switch-qqmusic.nro'
base = Path(__file__).resolve().parents[1]
src, out = map(Path, sys.argv[1:])
if subprocess.check_output(['git', '-C', src, 'rev-parse', 'HEAD'], text=True).strip() != REV:
    sys.exit('Expected switchbrew/nx-hbloader at ' + REV)
out.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    for item in ['Makefile', 'hbl.json', 'source/main.c', 'source/trampoline.s', 'LICENSE.md']:
        dest = root / item
        dest.parent.mkdir(exist_ok=True)
        dest.write_bytes(subprocess.check_output(['git', '-C', src, 'show', REV+':'+item]))
    # Never inherit the upstream system applet's ID for a standalone launcher.
    config = root/'hbl.json'
    manifest = json.loads(config.read_text())
    for suffix in ('', '_range_min', '_range_max'):
        manifest.pop('title_id'+suffix)
        manifest['program_id'+suffix] = '0x0000000000000000'
    manifest['name'] = 'qqmusic'
    manifest['filesystem_access']['content_owner_ids'] = []
    config.write_text(json.dumps(manifest,indent=2))
    f = root/'source/main.c'
    code = f.read_text().replace('sdmc:/hbmenu.nro', TARGET)
    # A stand-alone launcher must exit after the client returns.
    code = code.replace('// Unmap previous NRO.', 'svcExitProcess();')
    code = code.replace('static char g_innerheap[0x4000]', 'static char g_innerheap[0x40000]')
    code = code.replace('    smExit(); // Close SM', '''
    // Show the expected SD path before allocating the client heap.
    if (R_FAILED(fsdevMountSdmc()) || access(DEFAULT_NRO, R_OK) != 0) {
        if (R_SUCCEEDED(appletInitialize())) {
            ErrorApplicationConfig message;
            if (R_SUCCEEDED(errorApplicationCreate(&message,
                "QQ Music - missing file:\\n" DEFAULT_NRO,
                "Copy the client NRO to:\\n" DEFAULT_NRO)))
                errorApplicationShow(&message);
            appletExit();
        }
        svcExitProcess();
    }
    fsdevUnmountDevice("sdmc");
    smExit(); // Close SM''')
    f.write_text(code)
    subprocess.run(['make', '-j2', 'RELEASE=1'], cwd=root, check=True)
    assert TARGET.encode() in (root/'hbl.elf').read_bytes()
    package = (root/'hbl.nsp').read_bytes()
    assert package.startswith(b'PFS0') and b'main.npdm' in package and b'NSO0' in package
    (out/'forwarder.exefs.pfs0').write_bytes(package)
    shutil.copy(root/'LICENSE.md',out/'nx-hbloader-LICENSE.md')
    shutil.copy(config,out/'manifest.template.json')
    shutil.copy(base/'icon.jpg',out)
    shutil.copy(base/'switch-qqmusic.nacp',out/'control.nacp')
    shutil.copy(base/'FORWARDER.md',out)
    print('ExeFS PFS0', hashlib.sha256(package).hexdigest())
