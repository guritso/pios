"""Only manipulate disposable FAT images: no NOR functions are linked here."""
from pathlib import Path
import ctypes, subprocess, tempfile
from pyfatfs.PyFatFS import PyFatFS
with tempfile.TemporaryDirectory() as tmp:
    d=Path(tmp); bridge=d/"claim.c"
    bridge.write_text('#include "boot/vita/sd_claim.h"\nint claim(void){const char *p=0;return sd_claim_once(&p);}\n')
    so=d/"fixture.so"
    subprocess.run(["cc","-shared","-fPIC","-O2","-I.",str(bridge),"tools/syscfg_image.c","vendor/fatfs/ff.c","vendor/fatfs/ffunicode.c","-o",str(so)],check=True)
    lib=ctypes.CDLL(str(so));FR_OK,FR_NO_FILE,FR_EXIST=0,4,8
    for i,(entries,code,renamed) in enumerate((
        ([],FR_NO_FILE,None),(["boot/update.ab"],FR_OK,"boot"),(["update.ab"],FR_OK,""),
        (["boot/update.ab","update.ab"],FR_EXIST,None),
        (["boot/update.ab","update.run"],FR_EXIST,None),
        (["update.ab","boot/update.run"],FR_EXIST,None),
        (["boot/update.ab","boot/update.run"],FR_EXIST,None),
    )):
        image=d/f"{i}.img"
        subprocess.run(["mkfs.fat","-C","-F","16",str(image),"16384"],check=True,capture_output=True)
        with PyFatFS(str(image)) as fs:
            if i:fs.makedir("boot")
            for n,p in enumerate(entries):fs.writebytes(p,bytes([n+1]))
        with image.open("r+b") as f:
            assert not lib.img_mount(1,f.fileno(),1)
            assert lib.claim()==code,(entries,code)
            if renamed is not None:assert lib.claim()==FR_NO_FILE
            assert not lib.img_close(1)
        with PyFatFS(str(image),read_only=True) as fs:
            if renamed is None:
                for n,p in enumerate(entries):assert fs.readbytes(p)==bytes([n+1])
            else:
                prefix=(renamed+"/") if renamed else ""
                names={name.lower():name for name in fs.listdir(renamed or "/")}
                assert "update.ab" not in names and fs.readbytes(prefix+names["update.run"])==b"\x01"
        subprocess.run(["fsck.fat","-n",str(image)],check=True,capture_output=True)
print("PASS canonical/legacy boot inbox, collisions and single claim on target FatFs")
