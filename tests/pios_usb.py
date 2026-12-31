"""Offline USB tests with a synthetic board, keys and flash contents."""
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP

Model = runpy.run_path('tests/nor_v2.py')['Model']
import pios_usb as ui
v = ui.v
seed = bytes(range(32))
key = v.ab.keys(seed)[1]
payload = bytes(4)+v.MAGIC+bytes(range(251))*19
bundle = v.sign(payload, 2, seed)
flash = bytearray(b'\xff'*v.TOTAL)
struct.pack_into('<I', flash, 0, 0xe59ff01c)
struct.pack_into('<I', flash, 36, v.STAGE)
struct.pack_into('<4I32s', flash, v.STAGE+4, v.TAG, v.BASE, v.BANK, v.NV, key)
flash[v.BASE:v.BASE+v.BANK] = v.slot(v.sign(payload, 1, seed), key, True)
trial = ui.Trial(bundle, key)
trial.validate(bytes(flash))
assert trial.target == 1
try:
    ui.Trial(bundle[:-1]+b'!', key)
except ValueError:
    pass
else:
    raise AssertionError('accepted damaged kernel')


class Cable:
    def __init__(self):
        self.rx = bytearray()
        self.sent = []
    def send(self, data):
        self.rx.extend(data)
    def read_exact(self, n):
        ack = [0,4096,len(bundle),0xab000001][len(self.sent)]
        self.sent.append(ack)
        return struct.pack('<II', 0x32494241, ack)


wire = Cable()
trial.send(wire)
assert wire.rx == struct.pack('<II',0x32494241,len(bundle))+bundle+b'CMIT'
with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    (directory/'pub').write_bytes(key)
    subprocess.run(['make','-s','vita-usb-installer','RECOVERY_OUT='+tmp,'AB_PUBLIC='+tmp+'/pub'],check=True)
    code = (directory/'install.bin').read_bytes()
    rows = subprocess.check_output(['llvm-nm',directory/'install.elf'],text=True)
    sym = {r[2]:int(r[0],16) for line in rows.splitlines() if len(r:=line.split())==3}
    for outcome in ('commit','cancel','corrupt'):
        board = Model(bytes(flash))
        cpu = board.cpu
        cpu.mem_write(0x14000000,code)
        cpu.reg_write(UC_ARM_REG_SP,0x143c0000)
        cpu.reg_write(UC_ARM_REG_LR,0x143ff000)
        cpu.reg_write(UC_ARM_REG_R0,0)
        frames = []
        def screen(c,pc,size,user):
            if pc == sym['recovery_progress']:
                frames.append(tuple(c.reg_read(r) for r in
                                    (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2)))
            c.reg_write(UC_ARM_REG_R0,0)
            c.reg_write(UC_ARM_REG_PC,c.reg_read(UC_ARM_REG_LR))
        for name in ('recovery_progress','recovery_lcd_present'):
            cpu.hook_add(UC_HOOK_CODE,screen,begin=sym[name],end=sym[name])
        rx = wire.rx.copy()
        if outcome == 'cancel':
            rx[-1] ^= 1
        if outcome == 'corrupt':
            rx[-5] ^= 1
        replies = []
        def io(c,pc,size,user):
            addr,n = c.reg_read(UC_ARM_REG_R0),c.reg_read(UC_ARM_REG_R1)
            if pc == sym['usb_read']:
                n = min(n,63)
                assert len(rx)>=n
                c.mem_write(addr,bytes(rx[:n]))
                del rx[:n]
            else:
                magic,ack = struct.unpack('<II',c.mem_read(addr,n))
                assert magic==0x32494241
                replies.append(ack)
            c.reg_write(UC_ARM_REG_R0,n)
            c.reg_write(UC_ARM_REG_PC,c.reg_read(UC_ARM_REG_LR))
        for name in ('usb_read','usb_write'):
            cpu.hook_add(UC_HOOK_CODE,io,begin=sym[name],end=sym[name])
        cpu.emu_start(sym['receive_kernel'],0x143ff000,timeout=30000000,count=200000000)
        assert cpu.reg_read(UC_ARM_REG_PC)==0x143ff000
        expected = flash.copy()
        if outcome == 'commit':
            expected[v.BASE+v.BANK:v.STAGE] = v.slot(bundle,key,False)
            assert replies == wire.sent, replies
            assert [n for state,n,total in frames if state==8] == list(range(0,v.BANK+1,32768))
            assert [n for state,n,total in frames if state==9] == [0,len(bundle)]
            assert [frame[0] for frame in frames[-2:]] == [10,11]

        else:
            assert not any(state in (8,9,10,11) for state,n,total in frames)
            assert replies[-1]==0xffffffff and not board.write_requests
        assert board.flash == expected and board.sr1==0x38
        print('ARM USB', outcome, 'OK')

# Full-image path: simulate the pinned FDL2 adapter and an uncertain reply.
from unittest.mock import Mock, patch
with tempfile.TemporaryDirectory() as tmp, patch.object(ui,'STOCK',ui.digest(flash)):
    root = Path(tmp)
    base = bytes(flash)
    replacement = base[v.STAGE:v.STAGE+52]+b'new loader'
    link = Mock()
    link.dump.side_effect = [base,bytes(v.TOTAL),base,base]
    link.send.side_effect = TimeoutError('uncertain')
    for mode, error in [('mismatch',ValueError),('timeout',TimeoutError)]:
        try:
            ui.full_write(link,'3-1',root/mode,'loader',replacement,key,base)
        except error:
            pass
        else:
            raise AssertionError(mode)
        assert link.send.call_count == int(mode=='timeout')
    target = (root/'timeout/expected.bin').read_bytes()
    assert target[:v.STAGE]==base[:v.STAGE] and target[v.NV:]==base[v.NV:]
    link.send.assert_called_once_with(0x10000000,target,4096)
print('FDL2: mismatching backups blocked, uncertain write never retried')

with tempfile.TemporaryDirectory() as tmp, patch.object(ui,'STOCK',ui.digest(flash)):
    root = Path(tmp)
    live = base[:-1]+b'x'
    image = base[:v.STAGE]+replacement.ljust(v.NV-v.STAGE,b'\xff')+base[v.NV:]
    installed = ui.compose('install',live,image,key,base)
    assert installed[:v.NV]==image[:v.NV] and installed[v.NV:]==live[v.NV:]
    assert ui.compose('restore',installed,base,key,base)==base
    for offset in (0,v.BASE+200,v.STAGE+4,v.NV):
        bad = bytearray(image)
        bad[offset] ^= 1
        try:
            ui.compose('install',live,bytes(bad),key,base)
        except ValueError:
            continue
        raise AssertionError('accepted damaged installation image')
    with patch.object(ui, 'QUEUE', root/'usb/queued.bin'):
        for data in (bundle,payload):
            (root/'input').write_bytes(data)
            ui.main(['queue',str(root/'input')])
            assert ui.QUEUE.read_bytes()==data
        assert list(ui.QUEUE.parent.iterdir())==[ui.QUEUE]
print('Unified CLI: queue replacement, reset/slot/loader/NV checks, install and restore OK')

candidate = base[:v.BASE+v.BANK]+v.slot(bundle,key,False)+base[v.STAGE:]
assert ui.inspect(candidate,key,allow_trial=True)==(1,0)
for image, allow in [(candidate,False),
                     (candidate[:v.BASE]+v.slot(bundle,key,True)+candidate[v.BASE+v.BANK:],True),
                     (candidate[:v.BASE]+bytes([255])*v.BANK+candidate[v.BASE+v.BANK:],True)]:
    try:
        ui.inspect(image,key,allow_trial=allow)
    except ValueError:
        continue
    raise AssertionError("accepted unsafe trial")
