"""Two-pass NOR backup protocol. CLI is read-only. The separate USB console
can supply a signed trial handler for the writer-enabled RAM agent."""
from contextlib import contextmanager
import fcntl
import hashlib
import os
from pathlib import Path
import struct
import sys
import time
import zlib

MAGIC=0x31525650
ACK=0x4b434150
SIZE=4*1024*1024
BLOCK=4096
FRAME=struct.Struct('<4I')
REPLY=struct.Struct('<3I')

def check_header(transport,phase,offset):
    magic,got_phase,got_offset,crc=FRAME.unpack(transport.read_exact(FRAME.size))
    if (magic,got_phase,got_offset)!=(MAGIC,phase,offset):
        raise ValueError(f'invalid USB frame: phase {got_phase}, offset {got_offset}')
    return crc

def ack(transport,phase,offset):
    transport.send(REPLY.pack(ACK,phase,offset))

def transfer(transport,out,reference=None,*,install=None):
    out.mkdir(mode=0o700)
    os.umask(0o077)
    transport.send(b'\0')
    lcd=check_header(transport,0,SIZE)
    print(f'BACKUP: LCD status {lcd:#010x}; two independent 4 MiB reads',flush=True)
    ack(transport,0,SIZE)
    paths=[];digests=[]
    try:
        for phase in (1,2):
            path=out/f'read{phase}.bin';sha=hashlib.sha256()
            with path.open('xb') as f:
                for off in range(0,SIZE,BLOCK):
                    crc=check_header(transport,phase,off)
                    data=transport.read_exact(BLOCK)
                    if len(data)!=BLOCK or zlib.crc32(data)!=crc:
                        raise ValueError(f'CRC/size mismatch pass {phase} offset {off:#x}')
                    if f.write(data)!=BLOCK:raise IOError('short host file write')
                    sha.update(data)
                    ack(transport,phase,off+BLOCK)
                    if (off+BLOCK)%262144==0:
                        print(f'READ {phase}/2 {(off+BLOCK)*100//SIZE:3d}% ({off+BLOCK}/{SIZE} bytes ACK)',flush=True)
                f.flush();os.fsync(f.fileno())
            if path.stat().st_size!=SIZE:raise IOError('wrong saved dump size')
            paths.append(path);digests.append(sha.hexdigest())
            print(f'PASS {phase}: {SIZE} B SHA256 {digests[-1]}',flush=True)
        if check_header(transport,3,SIZE)!=0:raise ValueError('unexpected verify CRC')
        if digests[0]!=digests[1] or paths[0].read_bytes()!=paths[1].read_bytes():
            raise ValueError('two readbacks differ')
        # Rehash actual durable host file contents, not only the incoming stream.
        if any(hashlib.sha256(p.read_bytes()).hexdigest()!=digests[0] for p in paths):
            raise ValueError('saved host-file SHA mismatch')
        if reference is not None and paths[0].read_bytes()!=reference:
            raise ValueError('flash differs from expected image')
        if install is not None:
            install.validate(paths[0].read_bytes())
        ack(transport,3,SIZE)
        if install is not None:
            return install.send(transport)
        if check_header(transport,4,SIZE)!=0:raise ValueError('unexpected done CRC')
        print('VERIFIED two identical readbacks; safe to disconnect; NO NOR/SD writes',flush=True)
        return digests[0]
    except Exception:
        try:transport.send(REPLY.pack(0,0,0))
        except Exception:pass
        raise

class Bulk:
    def __init__(self,dev):
        self.dev=dev;self.pending=bytearray()
    def read_exact(self,n):
        while len(self.pending)<n:
            # SDK emits short final packets; accumulate without treating them as EOF.
            data=bytes(self.dev.read(0x83,max(64,min(4096,n-len(self.pending))),timeout=getattr(self,"timeout",12000)))
            if not data:raise IOError('empty USB transfer')
            self.pending.extend(data)
        out=bytes(self.pending[:n]);del self.pending[:n];return out
    def send(self,data):
        if self.dev.write(0x02,data,timeout=5000)!=len(data):
            raise IOError('short USB write')

@contextmanager
def sealed_agent(binary, expected):
    """Pin the validated bytes across the USB wait and spd_dump exec."""
    if not binary or len(binary) >= 0x100000 or hashlib.sha256(binary).hexdigest() != expected:
        raise ValueError('recovery binary hash mismatch')
    fd = os.memfd_create('pios-recovery', os.MFD_ALLOW_SEALING | os.MFD_CLOEXEC)
    try:
        if os.write(fd, binary) != len(binary):
            raise IOError('short recovery image write')
        # Some Linux Python builds omit the names from <linux/fcntl.h>.
        # Use the same Linux UAPI and fail closed if sealing is unsupported.
        add_seals = getattr(fcntl, 'F_ADD_SEALS', 1024 + 9)
        seals = (getattr(fcntl, 'F_SEAL_WRITE', 8) | getattr(fcntl, 'F_SEAL_GROW', 4) |
                 getattr(fcntl, 'F_SEAL_SHRINK', 2) | getattr(fcntl, 'F_SEAL_SEAL', 1))
        fcntl.fcntl(fd, add_seals, seals)
        os.lseek(fd, 0, os.SEEK_SET)
        yield Path('/proc/self/fd') / str(fd), fd
    finally:
        os.close(fd)


def physical(out,image,expected,port,*,reference=None,install=None,connected=None,after_flash=False):
    import usb.core,usb.util
    root=Path(__file__).resolve().parents[1]
    sys.path.insert(0,str(root/'tools'))
    from boot import BOOT_KEY,devices,device_id,usb_lock,upload_ram
    import re,subprocess,tempfile
    if port is None and install is not None:
        raise ValueError('explicit port required to install')
    if port is not None and not re.fullmatch(r'[0-9]+-[0-9]+(?:\.[0-9]+)*',port):
        raise ValueError('explicit USB sysfs port required (for example 3-1)')
    image=image.resolve(strict=True)
    elf=image.with_suffix('.elf')
    binary=image.read_bytes()
    if not binary or len(binary)>=0x100000:raise ValueError('invalid recovery size')
    with tempfile.TemporaryDirectory() as folder:
        check=Path(folder)/'check.bin'
        subprocess.run(['llvm-objcopy','-O','binary',elf,check],check=True)
        if check.read_bytes()!=binary:raise ValueError('ELF differs from binary')
    syms=subprocess.check_output(['llvm-nm',elf],text=True)
    out=out.resolve()
    if out.is_relative_to(root):raise ValueError('keep NOR backup outside the repo')
    if not out.parent.is_dir():raise ValueError('output parent directory missing')
    if out.exists():raise FileExistsError('require fresh private output directory')
    names={r.split()[-1] for r in syms.splitlines() if r.strip()}
    if install is None:
        if names & {'nor_program','nor_erase','ab_install','ab_install_stream','ab_confirm','sd_update_boot','receive_kernel'}:
            raise ValueError('unexpected mutation symbol')
    elif not {'receive_kernel','vita_install','nor_program','nor_erase'} <= names:
        raise ValueError('not a USB installer')
    if out.exists():raise FileExistsError('require fresh private output directory')
    tools=Path(os.getenv('PIOS_USB_BIN',Path.home()/'VITA-IV/projetos/02-monitor-pc/bin')).resolve()
    with sealed_agent(binary,expected) as (pinned,fd), usb_lock():
        nodes=devices()
        if len(nodes)>1:raise RuntimeError('multiple devices')
        old=device_id(nodes[0]) if nodes else None
        if connected is not None:
            if install is not None or not connected or connected != old:
                raise ValueError('expected the selected read-only USB connection')
            old=None
        if after_flash or (reference is not None and old and not connected):
            print('\nVERIFY ONLY - the flash transfer has ended. Do not repeat the write.')
            print('1. Disconnect the USB cable.')
            print('2. Remove the battery from the phone.')
            print('3. Put the battery back in with USB still disconnected.')
            print('4. ' + BOOT_KEY + ' and reconnect to the same USB port.')
            print('5. Wait for the blue screen to say "Safe to disconnect".', flush=True)
        elif connected:
            print('Read only - checking selected device',connected,flush=True)
        else:
            print('Signed kernel trial' if install else 'Read only', '-',BOOT_KEY,'and connect within 150s.',flush=True)
        till=time.monotonic()+150
        candidate=None
        while time.monotonic()<till:
            nodes=devices()
            if len(nodes)>1:raise RuntimeError('multiple devices')
            if nodes and device_id(nodes[0])!=old:
                chosen=device_id(nodes[0])
                if connected and chosen!=connected:raise RuntimeError('selected USB device changed')
                if port is None:port=chosen.split(':',1)[0]
                if chosen.split(':',1)[0]!=port:raise RuntimeError('unexpected USB port')
                if chosen!=candidate:
                    candidate=chosen
                    since=time.monotonic()
                elif time.monotonic()-since>=.7:
                    break
            else:
                if connected:raise RuntimeError('selected device disconnected')
                candidate=None
            time.sleep(.08)
        else:raise RuntimeError('fresh USB connection timeout')
        upload_ram(tools,pinned,expected=chosen,pass_fds=(fd,))
        till=time.monotonic()+8
        while time.monotonic()<till:
            devs=list(usb.core.find(find_all=True,idVendor=0x1782,idProduct=0x4d00))
            if len(devs)>1:raise RuntimeError('multiple devices')
            if devs:
                dev=devs[0]
                if f'{dev.bus}-'+'.'.join(map(str,dev.port_numbers))!=port:raise RuntimeError('wrong USB port')
                break
            time.sleep(.1)
        else:raise RuntimeError('USB recovery agent absent')
        try:
            # FDL1 + SDK agent share the existing configuration; avoid a gratuitous reset.
            usb.util.claim_interface(dev,0)
            return transfer(Bulk(dev),out,reference,install=install)
        finally:
            usb.util.dispose_resources(dev)
