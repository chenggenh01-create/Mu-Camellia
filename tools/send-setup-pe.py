from pathlib import Path
import ctypes, struct, hashlib, runpy, time, argparse
folder=Path(__file__).resolve().parent
api=runpy.run_path(str(folder/'read-camellia-usb-report.py'))
size=736<<20
sha=(folder/'setup.sha256').read_text().strip() if (folder/'setup.sha256').exists() else ''
def media():
    return (folder/'setup.img').open('rb')
def transfer(req,data=b'',block=0):
    incoming=req==0x50
    length=16 if incoming else len(data)
    setup=api['SetupPacket'](0xc0 if incoming else 0x40,req,block&65535,block>>16,length)
    buf=ctypes.create_string_buffer(data,max(length,1))
    used=usb.w.ULONG()
    if not usb.winusb.WinUsb_ControlTransfer(usb.winusb_handle,setup,buf,length,ctypes.byref(used),None):
        raise ctypes.WinError(ctypes.get_last_error())
    if used.value!=length: raise IOError(('short USB transfer',used.value,length))
    return buf.raw[:length]
def status():
    magic,state,pos,total=struct.unpack('<4I',transfer(0x50))
    if magic!=0x31455043 or total!=size or pos>size or pos%4096: raise ValueError('unexpected receiver')
    print('Receiver',state,pos,'/',total,flush=True)
    return state,pos
def send(f):
    state,pos=status()
    if state==1:
        f.seek(pos)
        while pos<size:
            chunk=f.read(4096)
            if len(chunk)!=4096: raise IOError('short image')
            transfer(0x51,chunk,pos//4096)
            pos+=4096
            if pos%(16<<20)==0:
                usb.check_winusb_target()
                if status()!=(1,pos): raise IOError('offset mismatch')
        if status()!=(1,size): raise IOError('upload incomplete')
        transfer(0x52)
        print('Waiting for device digest',flush=True)
        time.sleep(20)
    for i in range(30):
        try: state,pos=status()
        except OSError:
            time.sleep(2)
            continue
        if state==3 and pos==size:
            if args.boot:
                usb.check_serial()
                transfer(0x53)
                print('Boot command acknowledged',flush=True)
            return
        if state!=2: raise IOError(('receiver state',state))
        time.sleep(1)
    raise TimeoutError('verification not confirmed')
if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--boot',action='store_true')
    parser.add_argument('--status',action='store_true')
    args=parser.parse_args()
    usb=api['WindowsUsb']()
    try:
        usb.open()
        if not usb.winusb_handle: raise RuntimeError('WinUSB unavailable')
        usb.check_serial()
        if args.status: status()
        else:
            with media() as f:
                h=hashlib.sha256()
                for b in iter(lambda:f.read(1<<20),b''):h.update(b)
                if f.tell()!=size or h.hexdigest()!=sha: raise IOError('wrong PE image')
                send(f)
    finally: usb.close()
