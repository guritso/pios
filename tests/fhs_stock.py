"""Offline metadata, FAT RO attr and a genuinely nonempty directory are distinct."""
import hashlib, subprocess, tempfile
from pathlib import Path
from pyfatfs.PyFat import PyFat
from pyfatfs.PyFatFS import PyFatFS
from pyfatfs.FATDirectoryEntry import FATDirectoryEntry
from fhs_dirs import check
from arm import Vita
from audit_stock_system import inspect

with tempfile.TemporaryDirectory() as tmp:
    image=Path(tmp)/"card.img"
    subprocess.run(["mkfs.fat","-C","-F","16",str(image),"16384"],check=True,capture_output=True)
    assert inspect(image)=={"exists":False}
    with PyFatFS(str(image)) as fs:
        fs.makedir("System");fs.makedir("HasFiles");fs.writebytes("HasFiles/a",b"sample")
    fat=PyFat();fat.open(image)
    node=fat.root_dir.get_entry("System")
    node.attr|=FATDirectoryEntry.ATTR_READ_ONLY
    fat.update_directory_entry(fat.root_dir);fat.close()
    before=hashlib.sha256(image.read_bytes()).digest()
    report=inspect(image)
    assert report["read_only"] and report["directory"] and report["files"]==report["directories"]==0,report
    assert before==hashlib.sha256(image.read_bytes()).digest()
    v=Vita(image)
    try:
        check(v,"rmdir /sd/System","EACCES")
        check(v,"rmdir /sd/HasFiles","ENOTEMPTY")
    finally:v.close()
    subprocess.run(["fsck.fat","-n",str(image)],check=True,capture_output=True)
print("PASS read-only stock directory inspection, EACCES vs ENOTEMPTY, intact FAT")
