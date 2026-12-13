from pathlib import Path
import hashlib,re
img=Path('outputs/setup.img')
if img.stat().st_size != 736<<20:
    raise ValueError('Expected a 736 MiB FAT volume')
with img.open('rb') as f:
    sha=hashlib.file_digest(f,'sha256').hexdigest()
root=Path(Path('work/fresh-build-path').read_text().strip())
p=root/'Platforms/Xiaomi/camelliaPkg/Library/BootManagerLib/CamelliaUsbReport.c'
words=','.join('0x'+sha[i:i+8] for i in range(0,64,8))
s,n=re.subn(r'(STATIC CONST UINT32 Expected\[8\] = \{\s*)[0-9a-fx,]+',lambda m:m[1]+words,p.read_text())
if n!=1:
    raise ValueError('Missing or ambiguous digest array')
p.write_text(s)
Path('outputs/setup.sha256').write_text(sha+'\n')
print(sha)
