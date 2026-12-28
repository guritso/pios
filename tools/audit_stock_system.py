"""Read-only /System metadata on an offline FAT image. Never open the live card."""
import argparse
import json
import stat
from pathlib import Path
from pyfatfs.PyFat import PyFat
from pyfatfs._exceptions import PyFATException

def inspect(image,offset=0):
    if not stat.S_ISREG(Path(image).stat().st_mode):
        raise ValueError("use a verified, offline regular image, not a device")
    if offset<0 or offset%512:raise ValueError("offset must be a non-negative sector boundary")
    fat=PyFat(offset=offset);fat.open(image,read_only=True)
    try:
        try: entry=fat.root_dir.get_entry("System")
        except PyFATException as e:
            if e.errno==2:return {"exists":False}
            raise
        out={"exists":True,"directory":bool(entry.is_directory()),
             "read_only":bool(entry.is_read_only()),"hidden":bool(entry.is_hidden()),
             "system_attribute":bool(entry.is_system())}
        if out["directory"]:
            dirs,files,special=entry.get_entries()
            out.update(directories=len(dirs),files=len(files),
                       hidden_children=sum(bool(e.is_hidden()) for e in (*dirs,*files)),
                       volume_labels=sum(bool(e.is_volume_id()) for e in special))
        return out
    finally:fat.close()

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image",type=Path)
    parser.add_argument("--offset",type=int,default=0,help="FAT partition start in bytes")
    args=parser.parse_args()
    print(json.dumps(inspect(args.image,args.offset),sort_keys=True))
