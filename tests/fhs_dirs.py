"""Real Thumb ELF: account defaults, XDG overrides and non-destructive mkdir."""
import subprocess, sys, tempfile
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from arm import Vita
from tty_wire import foreground_id

def result(v,cmd):
    text=v.command(cmd)
    ticket=foreground_id(text)
    if not ticket:return text.strip()
    for _ in range(120):
        text=v.command("@wait "+ticket)
        if text.startswith("done\\n"):return text[5:].strip()
        assert text=="pending",(cmd,text)
    raise AssertionError(("timeout",cmd))

def check(v,cmd,expected):
    got=result(v,cmd);assert got==expected,(cmd,got,expected)

def main():
    with tempfile.TemporaryDirectory() as d:
        d=Path(d); exe=d/"dirs.elf"; card=d/"card.img"
        subprocess.run(["clang","--target=arm-none-eabi","-fuse-ld=lld","-Os","-mthumb","-march=armv5te","-ffreestanding","-nostdlib","-fno-pie","-fno-unwind-tables","-fno-asynchronous-unwind-tables","-Wall","-Wextra","-Werror","-Iinclude","-Iusr","-Wl,-T,arch/arm/user.ld","-Wl,-e,_start","-Wl,--gc-sections","-Wl,-n","tests/fhs_dirs_app.c","usr/user_rt.c","-o",str(exe)],check=True)
        subprocess.run(["mkfs.fat","-C","-F","16",str(card),"16384"],check=True,capture_output=True)
        with PyFatFS(str(card)) as fs:fs.writebytes("/dirs.elf",exe.read_bytes())
        for disk in (None,card):
            v=Vita(disk)
            try:
                check(v,"echo $HOME","/root")
                check(v,"echo $XDG_RUNTIME_DIR","/run/user/0")
                check(v,"echo $PATH","/usr/bin:/bin")
                if disk:check(v,"/sd/dirs.elf","FHS SDK PASS")
            finally:v.close()
        subprocess.run(["fsck.fat","-n",str(card)],check=True,capture_output=True)
    print("PASS real Thumb SDK directory paths, runtime defaults, override, UID switch, mkdir and FAT integrity")
if __name__=="__main__":main()
