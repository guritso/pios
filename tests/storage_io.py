from pathlib import Path
import sys,tempfile,subprocess,os
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path('tests').resolve()))
from local_session import Boot,card_create
Path('build').mkdir(exist_ok=True)
elf=Path('build/storage-io-probe.elf')
subprocess.run(['clang','--target=arm-none-eabi','-fuse-ld=lld','-Os','-mthumb',
                '-march=armv5te','-ffreestanding','-nostdlib','-fno-pie',
                '-fno-stack-protector','-Iinclude','-Iusr',
                '-Wl,-T,arch/arm/user.ld','-Wl,-e,_start','-Wl,-n',
                '-Wl,--strip-all','-Wl,--gc-sections','tests/storage_io_probe.c',
                'usr/user_rt.c','-o',str(elf)],check=True,env=dict(os.environ,TMPDIR=str(Path('build').resolve())))
with tempfile.TemporaryDirectory(dir='build') as td:
    card,_=card_create(Path(td),None)
    with PyFatFS(str(card)) as f:
        f.writebytes('/probe.elf',elf.read_bytes())
    boot=Boot(card)
    try:
        boot.step(100);boot.wait(boot.has_prompt)
        boot.command('/sd/probe.elf > /sd/witness');boot.step(250);boot.wait(boot.has_prompt)
        print(boot.text())
    finally:boot.close()
    with PyFatFS(str(card),read_only=True) as f:
        names={n.lower():n for n in f.listdir('/')}
        witness=f.readbytes('/'+names['witness']); print(witness)
        assert witness==b'RMS IO PASS\n'
        assert f.readbytes('/'+names['rms.dat'])==b'abc\0\0Z\0\0'
        assert f.readbytes('/'+names['keep.dat'])==b'KEEP'
        assert not f.listdir('/'+names['dir'])
print("ARM FAT fixture: shrink, preserve offset, zero-fill gaps/extension, fsync, read-only rejection, exact rename and no overwrite PASS")
