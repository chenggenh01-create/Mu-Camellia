from pathlib import Path
from hashlib import sha1, sha256
import gzip, json, struct
import argparse

parser = argparse.ArgumentParser()
parser.add_argument('--usb-report', action='store_true')
parser.add_argument('--usb-winusb', action='store_true')
args = parser.parse_args()
usb = args.usb_report or args.usb_winusb
revision = 'cpupe' if args.usb_winusb else ('usb-report' if usb else 'ufs-winpe')

release = Path('inputs')
original = (release / 'camellia-preboot-uefi-v2026.10.26.img').read_bytes()
assert sha256(original).hexdigest() == '1fc459383672b0e1c6df7687bba8342e9ec12bf230a7df98b461407190d1b939'
fd = Path(f'work/{revision}.fd').read_bytes()
known = (release / 'SILICIUM_UEFI-hotjump-known-good.fd').read_bytes()
module = (release / 'uefi_jump-known-good.ko').read_bytes()
init_path = 'work/cpu-init' if usb else 'work/preboot-ufs-sysfs-init'
init = Path(init_path).read_bytes()
symbols = json.loads(Path(f'work/{revision}-symbols.json').read_text())
if usb:
    record = b'CAMELLIA-USB-HO1' + bytes(4) + b'MUSB-EP0-V01'
    assert fd[0x1ff000:] == record.ljust(4096, b'\xff')
    assert b'/tmp/camellia-usb-ready.fd' in init and b'functionfs' in init
else:
    assert sha256(init).hexdigest() == '43c3c98471ce640283252b051f17e9e2fbeb1606f9ebd5fbf61496672e9f8222'
assert len(fd) == len(known) == 0x200000
assert fd[0x28:0x2c] == b'_FVH'
assert init[:4] == b'\x7fELF' and init[4:6] == b'\x02\x01'
assert struct.unpack_from('<H', init, 18)[0] == 183
assert b'preboot: UFS awake, runtime PM and clock gating pinned; O_DIRECT read passed' in init
main = symbols['MainEntryPoint'] - 0xA0000000
assert fd[main:main+16] == bytes.fromhex('0000e0d20000c0f20004b4f2000080f2')
assert fd[main:main+0x80].count(struct.pack('<Q', symbols['SecEntry'])) == 1
assert sha256(module).hexdigest() == 'bec844cf909a8032efe33b58c879ba6ff499036263c824672a47afdc9f3a71c6'

def align(n, p):
    return (n + p - 1) // p * p

ks, ka, rs, ra, ss, sa, tags, page, version = struct.unpack_from('<9I', original, 8)
rec, recovery_offset, hs, ds, da = struct.unpack_from('<IQIIQ', original, 1632)
assert (ka, ra, tags, da, page, version, hs, ss, rec) == (0x40080000, 0x51100000, 0x47c80000, 0x47c80000, 2048, 2, 1660, 0, 0)
ramdisk_start = page + align(ks, page)
dtb_start = ramdisk_start + align(rs, page)
kernel = original[page:page+ks]
dtb = original[dtb_start:dtb_start+ds]
old_ramdisk = original[ramdisk_start:ramdisk_start+rs]
archive = gzip.decompress(old_ramdisk)

def entries(data):
    offset = 0
    while offset + 110 <= len(data):
        header = data[offset:offset+110]
        assert header[:6] in (b'070701', b'070702')
        fields = [int(header[6+i*8:14+i*8], 16) for i in range(13)]
        size, name_size = fields[6], fields[11]
        assert name_size > 0
        name_end = offset + 110 + name_size
        assert data[name_end-1] == 0
        name = data[offset+110:name_end-1].decode()
        content_start = align(name_end, 4)
        content_end = content_start + size
        assert content_end <= len(data)
        yield name, data[content_start:content_end], header, data[offset+110:content_start]
        offset = align(content_end, 4)
        if name == 'TRAILER!!!':
            assert not any(data[offset:])
            return
    raise AssertionError('Missing CPIO trailer')

before = list(entries(archive))
assert len({name for name, *_ in before}) == len(before)
fd_names = [name for name, content, *_ in before if content == known]
init_names = [name for name, *_ in before if name.lstrip('./') == 'init']
assert len(fd_names) == len(init_names) == 1
original_init = next(content for name, content, *_ in before if name == init_names[0])
assert any(content == module for _, content, *_ in before)
updates = {fd_names[0]: fd, init_names[0]: init}
updated = bytearray()
for name, content, header, name_and_padding in before:
    newcontent = updates.get(name, content)
    h = bytearray(header)
    if name in updates:
        h[54:62] = f'{len(newcontent):08x}'.encode()
        if header[:6] == b'070702':
            h[102:110] = f'{sum(newcontent) & 0xffffffff:08x}'.encode()
    updated += h + name_and_padding + newcontent
    updated += b'\0' * (-len(updated) % 4)
updated += b'\0' * (-len(updated) % 512)
updated = bytes(updated)
after = list(entries(updated))
assert [n for n, *_ in before] == [n for n, *_ in after]
changed = [n for (n, old, *_), (_, new, *_) in zip(before, after) if old != new]
assert set(changed) == set(updates)
for (name, content, header, names), (_, newcontent, newheader, newnames) in zip(before, after):
    assert header[:54] == newheader[:54] and header[62:102] == newheader[62:102]
    assert names == newnames
    if name not in updates:
        assert content == newcontent and header == newheader
ramdisk = gzip.compress(updated, compresslevel=9, mtime=0)

def image_id(ramdisk_data):
    digest = sha1()
    for part in (kernel, ramdisk_data, b'', b'', dtb):
        digest.update(part)
        digest.update(struct.pack('<I', len(part)))
    return digest.digest().ljust(32, b'\0')

assert original[576:608] == image_id(old_ramdisk)
raw=Path('work/linear.dtb').read_bytes()
assert int.from_bytes(raw[4:8],'big')==len(raw)
wrap=bytearray(dtb[:64])
struct.pack_into('>I',wrap,4,len(raw)+64)
struct.pack_into('>I',wrap,32,len(raw))
dtb=bytes(wrap)+raw
tail=dtb.ljust(align(len(dtb),page),bytes(1))
assert len(tail)==len(original[dtb_start:]) and not any(original[dtb_start+ds:])
header = bytearray(original[:page])
struct.pack_into('<I',header,1648,len(dtb))
struct.pack_into('<I', header, 16, len(ramdisk))
header[576:608] = image_id(ramdisk)
padded = ramdisk.ljust(align(len(ramdisk), page), b'\0')
image = bytes(header) + original[page:ramdisk_start] + padded + tail
assert len(image) < 0x4000000
new_dtb_start = ramdisk_start + len(padded)
assert image[page:ramdisk_start] == original[page:ramdisk_start]
assert image[new_dtb_start:] == tail
assert gzip.decompress(image[ramdisk_start:ramdisk_start+len(ramdisk)]) == updated
check_header = bytearray(image[:page])
check_header[16:20] = original[16:20]
check_header[576:608] = original[576:608]
check_header[1648:1652]=original[1648:1652]
assert check_header == original[:page]
output = Path(f'outputs/boot-camellia-mu-hotjump-{revision}.img')
output.write_bytes(image)
assert output.read_bytes() == image
report = {
    'image': output.name, 'image_size': len(image), 'image_sha256': sha256(image).hexdigest(),
    'fd_sha256': sha256(fd).hexdigest(), 'changed_cpio_files': changed,
    'preboot_init_sha256': sha256(init).hexdigest(),
    'kernel_sha256': sha256(kernel).hexdigest(), 'dtb_sha256': sha256(dtb).hexdigest(),
    'loader_module_sha256': sha256(module).hexdigest(),
    'symbols': {name: hex(addr) for name, addr in symbols.items()},
    'source_patch': f'camellia-mu-hotjump-{revision}-source.patch',
    'source_patch_sha256': sha256(Path(f'outputs/camellia-mu-hotjump-{revision}-source.patch').read_bytes()).hexdigest(),
    'expected_screen': 'UFS LINK HANDOFF. Report includes WinPE scan stage and status. STARTING ARM64 WINDOWS BOOT MANAGER is immediately before StartImage.',
    'storage': 'Read-only UFS SCSI. WinPE requires four files on one UFS filesystem. No WinPE payload embedded.',
    'boot_header_version': version, 'page_size': page, 'kernel_address': hex(ka),
    'ramdisk_address': hex(ra), 'dtb_address': hex(da),
}
if usb:
    report['usb_report'] = 'Terminal UEFI report on EP0, VID:PID 1209:0001, string pages and CRC32.'
    report['collector_sha256'] = sha256(Path('outputs/read-camellia-usb-report.py').read_bytes()).hexdigest()
Path(f'outputs/camellia-{revision}-verification.json').write_text(json.dumps(report, indent=2)+'\n')
print(json.dumps(report, indent=2))
