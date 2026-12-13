from pathlib import Path
from hashlib import sha256
import json
import lzma
import struct
import uuid
import os
import re
import subprocess
import tempfile
import argparse

parser = argparse.ArgumentParser()
parser.add_argument('--usb-report', action='store_true')
parser.add_argument('--usb-winusb', action='store_true')
args = parser.parse_args()
usb = args.usb_report or args.usb_winusb
revision = 'cpupe' if args.usb_winusb else ('usb-report' if usb else 'ufs-winpe')

workspace = Path.cwd()
root = Path((workspace / 'work/fresh-build-path').read_text().strip())
fv = root / 'Build/camelliaPkg/DEBUG_CLANGPDB/FV'
firmware = (fv / 'SILICIUM_UEFI.fd').read_bytes()
assert firmware == (root / 'Mu-camellia.bin').read_bytes() and len(firmware) == 0x200000
baseline = 'setuppe' if args.usb_winusb else ('ufs-winpe' if usb else 'ufs-scramble')
compact = (fv / 'FVMAIN_COMPACT.Fv').read_bytes()
if usb:
    record = b'CAMELLIA-USB-HO1' + bytes(4) + b'MUSB-EP0-V01'
    assert compact == firmware[:0x1ff000] and struct.unpack_from('<Q', compact, 32)[0] == len(compact)
    assert firmware[0x1ff000:] == record.ljust(4096, b'\xff')
else:
    assert firmware == compact
# Verify the actual compressed content inside the final FD against this build.
guided = uuid.UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf').bytes_le
sections = [m.start() - 4 for m in re.finditer(re.escape(guided), firmware)
            if m.start() >= 4 and firmware[m.start()-1] == 2]
assert len(sections) == 1
sec = sections[0]
length = int.from_bytes(firmware[sec:sec+3], 'little')
offset, attrs = struct.unpack_from('<HH', firmware, sec+20)
assert attrs & 1 and 24 <= offset < length and sec + length <= len(firmware)
decoded = lzma.decompress(firmware[sec+offset:sec+length], format=lzma.FORMAT_ALONE)
inner = (fv / 'FVMAIN.Fv').read_bytes()
assert decoded.endswith(inner) and inner[40:44] == b'_FVH'
for module in ('BdsDxe', 'MtkUfsHcDxe', 'UfsPassThruDxe'):
    payloads = list((fv / 'Ffs').glob('*' + module + '/*.pe32'))
    assert len(payloads) == 1, (module, payloads)
    payload = payloads[0].read_bytes()
    assert len(payload) >= 268 and inner.count(payload) == 1, module
    if module == 'BdsDxe':
        for marker in (b'WINPE STARTIMAGE RETURNED', b'STARTING ARM64 WINDOWS BOOT MANAGER',
                       b'CHECK BOOTAA64 EFI', b'TAKEOVER IDLE STATUS'):
            assert marker in payload, marker
        if usb:
            for marker in (b'CAMELLIA-USB/1', b'USB PREBOOT OFFLINE', b'Camellia UEFI report',
                           b'camellia00000001', b'REPORT COMPLETE'):
                assert marker in payload, marker
    print(f'{module} PE section in final compressed FV:', sha256(payload).hexdigest())

mapping = (fv / 'FVMAIN_COMPACT.Fv.map').read_text()
symbols = {}
names = ('SecEntry', 'CamelliaEnableMmuAndMark', 'CamelliaMmuAccessProbe', '_ModuleEntryPoint', 'MainEntryPoint', 'SecVectorTable')
for name in names:
    addresses = {int(value, 16) for value in re.findall(r'^\s+0x([0-9a-fA-F]+)\s+' + re.escape(name) + r'\s*$', mapping, re.M)}
    assert len(addresses) == 1, (name, addresses)
    symbols[name] = addresses.pop()
first_instruction = int.from_bytes(firmware[:4], 'little')
assert first_instruction & 0xFC000000 == 0x14000000
assert 0xA0000000 + (first_instruction & 0x03FFFFFF) * 4 == symbols['_ModuleEntryPoint']
target = workspace / f'work/{revision}.fd'
target.write_bytes(firmware)
(workspace / f'work/{revision}-symbols.json').write_text(json.dumps(symbols, indent=2) + '\n')
(workspace / f'work/{revision}.fvmap').write_text(mapping)
secmap = (fv / 'Ffs/9AFFB503-E643-4141-8B90-17E8588B1D35Sec/9AFFB503-E643-4141-8B90-17E8588B1D35.map').read_text()

def disassemble(start, size):
    return subprocess.check_output([
        'aarch64-linux-gnu-objdump', '-D', '-b', 'binary', '-m', 'aarch64',
        '--adjust-vma=0xA0000000', f'--start-address={start}',
        f'--stop-address={start+size}', str(target),
    ], text=True)

for name in ('CamelliaMmuAccessProbe', 'CamelliaEnableMmuAndMark'):
    matches = re.findall(r'^([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+\d+\s+.*\(\.text\$' + name + r'\)\s*$', secmap, re.M)
    assert len(matches) == 1, (name, matches)
    offset, size = [int(value, 16) for value in matches[0]]
    assert offset + 0xA0000000 == symbols[name]
    asm = disassemble(symbols[name], size)
    (workspace / f'work/{revision}-{name}.disasm').write_text(asm)
    assert not re.search(r'\b(?:sp|ldp|stp|bl|blr)\b', asm)
    if name == 'CamelliaMmuAccessProbe':
        assert asm.count('msr\tsctlr_el1') == 2 and asm.count('msr\tsctlr_el2') == 2
        assert asm.count('dc\tcivac, x0') == 1 and asm.count('dc\tivac, x0') == 1
        assert 'str\tx1, [x0]' in asm and 'str\tw1, [x0]' in asm
        assert len(re.findall(r'^\s*[0-9a-fA-F]+:\s+[0-9a-fA-F]{8}\s+ret\b', asm, re.M)) == 1
    else:
        assert asm.count('msr\tsctlr_el1') == 1 and asm.count('msr\tsctlr_el2') == 1
        assert not re.search(r'\b(?:ldr|str|wfe)\b', asm)
        assert len(re.findall(r'^\s*[0-9a-fA-F]+:\s+[0-9a-fA-F]{8}\s+ret\b', asm, re.M)) == 2
    print(asm)

vector_start = symbols['SecVectorTable']
assert vector_start % 0x800 == 0
vector_assembly = disassemble(vector_start, 0x800)
(workspace / f'work/{revision}-vectors.disasm').write_text(vector_assembly)
instructions = [(int(address, 16), asm) for address, asm in re.findall(r'^\s*([0-9a-fA-F]+):\s+[0-9a-fA-F]{8}\s+(.+)$', vector_assembly, re.M)]
for index in range(16):
    slot_start = vector_start + index * 128
    slot = [(address, asm) for address, asm in instructions if slot_start <= address < slot_start+128]
    calls = [address for address, asm in slot if asm.startswith('bl\t')]
    assert len(calls) == 1
    for level in (1, 2):
        clears = [address for address, asm in slot if asm.startswith(f'msr\tsctlr_el{level}, x4')]
        assert len(clears) == 1 and clears[0] < calls[0]
    assert not any(re.match(r'(?:ldr|ldp|str|stp)\b', asm) for address, asm in slot if address < calls[0])
print('Verified both access paths, cache maintenance and all 16 exception slots.')

paths = ['Resources/MuPatches/Camellia-UfsReadOnly.patch', 'build_uefi.py', 'Resources/MuPatches/Camellia-MmuProgress.patch',
    'Platforms/Xiaomi/camelliaPkg', 'Resources/Configs/camellia.toml',
    'Resources/DTBs/camellia.dtb', 'Silicon/Silicium/SiliciumPkg/Sec/Sec.c',
    'Silicon/Silicium/SiliciumPkg/Sec/AArch64/Exception.S',
    'Silicon/Silicium/SiliciumPkg/Library/MemoryInitPeiLib/MemoryInitPei.c']
subprocess.run(['git', '-c', 'core.whitespace=cr-at-eol', 'diff', 'HEAD', '--check', '--', *paths, ':(exclude)Resources/MuPatches/Camellia-UfsReadOnly.patch', ':(exclude)Resources/MuPatches/Camellia-MmuProgress.patch'], cwd=root, check=True)
patch = subprocess.check_output(['git', 'diff', '--binary', 'HEAD', '--', *paths], cwd=root)
patch_path = workspace / f'outputs/camellia-mu-hotjump-{revision}-source.patch'
if usb:
    for path in ('CamelliaUsbReport.c', 'CamelliaUsbReport.h', 'preboot-usb-report-init.c',
                 'preboot-ufs-sysfs.h'):
        assert f'/{path}'.encode() in patch, path
    patch_path.write_bytes(patch)
else:
    assert patch_path.read_bytes() == patch, 'build checkout differs from the cumulative source patch'
assert subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip() == '5588e3fe68159d37e795c42c7840e323d06b8dc2'
index_fd, index_name = tempfile.mkstemp(prefix='camellia-data-probe-index-', dir='/var/tmp')
os.close(index_fd)
os.unlink(index_name)
try:
    env = dict(os.environ, GIT_INDEX_FILE=index_name)
    subprocess.run(['git', 'read-tree', 'HEAD'], cwd=root, env=env, check=True)
    subprocess.run(['git', '-c', 'core.whitespace=cr-at-eol', 'apply', '--cached', '--check', str(patch_path)], cwd=root, env=env, check=True)
finally:
    Path(index_name).unlink(missing_ok=True)
print('Cumulative patch applies to:', subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, text=True).strip())
print('FD SHA256:', sha256(firmware).hexdigest())
print('Patch SHA256:', sha256(patch).hexdigest())
print('Symbols:', json.dumps({name: hex(value) for name, value in symbols.items()}))

build_report = (root / 'Build/camelliaPkg/DEBUG_CLANGPDB/BUILD_REPORT.TXT').read_text()
for name in ('MtkUfsHcDxe', 'UfsPassThruDxe', 'ScsiBus', 'ScsiDisk'):
    assert 'Module Name:          ' + name in build_report, name
assert len(firmware) == 0x200000
print('Verified fresh board host, UFS PassThru, SCSI bus/disk included in FV.')
