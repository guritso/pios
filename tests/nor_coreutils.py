"""Run recovery and optional signed coreutils under the NOR configuration."""
from pathlib import Path
import sys
import tempfile
from pyfatfs.PyFatFS import PyFatFS
from local_session import Boot, card_create, text_boot

def lookup(boot,name):
    v=boot.v
    v.cpu.mem_write(v.buffer,('/bin/'+name+'\0').encode())
    return v.call('bin_lookup',v.buffer)

text_boot(None,missing_card=True)
with tempfile.TemporaryDirectory() as folder:
    root=Path(folder)
    for installed in (False,True):
        if installed:
            card,key=card_create(root,None,package_files=[('coreutils',sys.argv[1])],fat32=True)
            with PyFatFS(str(card)) as fs:
                fs.writebytes('/lines',b'first\nlast\n')
        else:
            card,key=root/'absent',None
        b=Boot(card,key)
        try:
            b.step(80)
            b.wait(b.has_prompt)
            for command in ('sh','pkg','cat','ls','mount','bt','bootctl','wc'):
                assert lookup(b,command),command
            for name in ('head','tail'):
                assert bool(lookup(b,name))==installed,name
            if installed:
                b.command("df -h")
                b.wait(lambda: "FS Size Used Free" in b.text())
                assert "SD scan" not in b.text()
                for command,expected in [('head','first'),('tail','last')]:
                    b.command(command+' -n 1 /lines')
                    b.wait(lambda:any(line[2]==expected for line in b.v.lines))
        finally:
            b.close()
print('NOR recovery without SD and signed head/tail from coreutils passed')
