from pathlib import Path
import struct,hashlib,subprocess
b=Path('inputs/camellia-preboot-uefi-v2026.10.26.img').read_bytes()
if hashlib.sha256(b).hexdigest()!='1fc459383672b0e1c6df7687bba8342e9ec12bf230a7df98b461407190d1b939':
    raise ValueError('Unsupported preboot image')
k,_,ram,_,second,_,_,page=struct.unpack_from('<8I',b,8)
assert not second
off=page+sum((n+page-1)//page*page for n in (k,ram))
size=struct.unpack_from('<I',b,1648)[0]
dtb=Path('work/linear.dtb')
dtb.write_bytes(b[off+64:off+size])
node='/reserved-memory/camellia-fb@9c000000'
for args in [['-c',node],['-t','x',node,'reg','0','9c000000','0','1000000'],[node,'no-map']]:
    subprocess.run(['fdtput',*args[:2],str(dtb),*args[2:]] if args[0]=='-t' else ['fdtput','-c',str(dtb),node] if args[0]=='-c' else ['fdtput',str(dtb),*args],check=True)
